#include <platform/win32_compat.h>
#include <runtime.h>
#include <gpu_wake.h>
#include <gpu_state.h>
#include <gpu/frame_queue.h>
#include <query_pool.h>

// Guest GPU waits (callers of the D3D spin-wait sub_821FA428), for SCDA_TIMELINE: one 'A' event at
// return for waits over 100 us; a = function address, b = duration us.
// sub_821F33A8 waits for the GPU fence at writeback +4 (ring position), sub_821F3440 for ring space.
extern "C" PPC_FUNC(__imp__sub_821F33A8);
extern "C" PPC_FUNC(__imp__sub_821F3440);
extern "C" PPC_FUNC(__imp__sub_821F4088);
extern "C" PPC_FUNC(__imp__sub_8220A638);

static void TimedWait(PPCFunc* wait, uint32_t address, PPCContext& ctx, uint8_t* base)
{
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    wait(ctx, base);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    const uint32_t us = uint32_t((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    if (us > 100)
        TimelineEvent('A', address, us);
}

// sub_821F33A8(device, position, generation) polls *(*(device + 10768) + 4) (frame_queue.h
// g_earlyFenceAddress). 'a' event: a = position, b = generation.
PPC_FUNC(sub_821F33A8)
{
    static const bool early = getenv("SCDA_EARLY_FENCES") != nullptr; // opt-in, see frame_queue.h
    if (early && !g_earlyFenceAddress)
        g_earlyFenceAddress = GuestPhysical(PPC_LOAD_U32(ctx.r3.u32 + 10768) + 4);
    static const bool allowed = getenv("SCDA_NO_RING_RELEASE") == nullptr; // =1: wait for the renderer (old behaviour)
    if (allowed && g_ringRelease.load(std::memory_order_relaxed))
    {
        const uint32_t word = GuestPhysical(PPC_LOAD_U32(ctx.r3.u32 + 10768) + 4);
        if (g_parsedRing.address.load(std::memory_order_relaxed) != word)
        {
            g_parsedRing.position = 0;
            g_parsedRing.address = word;
        }
        // Until the CP has parsed that far; after 5 s leave it to the title's own wait (and its hang check).
        for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < 5000;)
        {
            const uint32_t seen = GpuProgressValue();
            const uint64_t parsed = g_parsedRing.position.load(std::memory_order_acquire);
            if (!(parsed >> 32))
                break;
            if (RingPositionPassed(uint32_t(parsed), ctx.r4.u32, ctx.r5.u32))
                return;
            // Never accept the guest word here: its lap counter has 2 bits, and a renderer 4 laps behind looks current.
            GpuProgressWait(seen, 1);
        }
    }
    TimelineEvent('a', ctx.r4.u32, ctx.r5.u32);
    TimedWait(__imp__sub_821F33A8, 0x821F33A8, ctx, base);
}
PPC_FUNC(sub_821F3440) { TimedWait(__imp__sub_821F3440, 0x821F3440, ctx, base); }
// sub_821F4088(device, fence, flags) waits until the fence word *(*(device + 10768)) passes fence
// (device + 10780 = last fence issued). SCDA_TRACE_GPU_WAIT=1: log each wait over 100 ms.
PPC_FUNC(sub_821F4088)
{
    static const bool trace = getenv("SCDA_TRACE_GPU_WAIT") != nullptr;
    const uint32_t dev = ctx.r3.u32, fence = ctx.r4.u32;
    const ULONGLONG t0 = trace ? GetTickCount64() : 0;
    TimedWait(__imp__sub_821F4088, 0x821F4088, ctx, base);
    if (trace && GetTickCount64() - t0 > 100)
        RuntimeLog("[gpuwait] fence 0x%X took %llu ms: word 0x%08X (at 0x%08X) issued 0x%X\n", fence,
            (unsigned long long)(GetTickCount64() - t0), PPC_LOAD_U32(PPC_LOAD_U32(dev + 10768)), PPC_LOAD_U32(dev + 10768),
            PPC_LOAD_U32(dev + 10780));
}
PPC_FUNC(sub_8220A638) { TimedWait(__imp__sub_8220A638, 0x8220A638, ctx, base); }

// sub_821FA428 is one iteration of D3D's GPU spin-wait (8x db16cyc, then a 5 s hang check; r3 = 1
// keep waiting, 0 = hung). The recompiled spin pins a host core (issue #4: ~60% of the main thread),
// so after a short spin the thread sleeps until the GPU makes progress (gpu_wake.h) or 1 ms passes.
// SCDA_NO_GPU_WAIT_SLEEP=1 = old pure spin.
extern "C" PPC_FUNC(__imp__sub_821FA428);
PPC_FUNC(sub_821FA428)
{
    static const bool spinOnly = getenv("SCDA_NO_GPU_WAIT_SLEEP") != nullptr;
    thread_local uint32_t spins;
    thread_local LONGLONG lastCall;
    const uint32_t seen = GpuProgressValue();
    __imp__sub_821FA428(ctx, base);
    if (spinOnly || ctx.r3.u32 == 0)
        return;
    static const LONGLONG newWaitGap = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart / 10000; }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (now.QuadPart - lastCall > newWaitGap) // > 100 us since this thread's last iteration: a new wait
        spins = 0;
    if (++spins > 32)
        GpuProgressWait(seen, 1);
    else
        YieldProcessor();
    QueryPerformanceCounter(&now);
    lastCall = now.QuadPart;
}

// sub_8285D538(self, ?, flags) sets up (bit 0) and tears down (bit 1) the state for a batch of occlusion tests.
// When the title's pool of 2048 queries is empty (likely since the title runs ahead of the renderer, see sub_821F33A8) the first
// test returns before its set-up, yet the batch still runs the tear-down, which then calls through a null
// shader: skip a tear-down whose set-up never ran.
extern "C" PPC_FUNC(__imp__sub_8285D538);
PPC_FUNC(sub_8285D538)
{
    if ((ctx.r5.u32 & 3) == 2)
    {
        const uint32_t device = PPC_LOAD_U32(ctx.r3.u32 + 208);
        const uint32_t effect = PPC_LOAD_U32(PPC_LOAD_U32(device + 24824));
        if (effect && PPC_LOAD_U32(effect + 516) == 0)
            return;
    }
    __imp__sub_8285D538(ctx, base);
}

// The title's occlusion test pool (query_pool.h). With the title running ahead of the renderer
// (ring release, sub_821F33A8) the results come a frame later: on Okhotsk_02 (934 tests a frame)
// all 2048 slots were pending at every poll, ~270 tests a frame were dropped and hundreds of objects
// changed their visible bit every frame (GitHub #2: parts of the tower crane black in every third
// frame; without ring release at most 1764 slots are pending). The poll before a frame's tests (the
// one that returns to 0x826FBBFC) now repeats, sleeping on GPU progress in between, until the free
// slots hold a frame's tests (QueryPoolShort) or 50 ms have passed.
// SCDA_NO_QUERY_POOL_WAIT=1: old behaviour (A/B). SCDA_TRACE_VIS=<n> (debug): from the n-th poll on,
// one [vispoll] line a poll: caller, slots pending before it, results read, objects turned
// visible / hidden, tests since the poll before, ms waited.
static uint32_t g_visTests; // title render thread only
extern "C" PPC_FUNC(__imp__sub_8285E600);
PPC_FUNC(sub_8285E600)
{
    g_visTests++;
    __imp__sub_8285E600(ctx, base);
}
extern "C" PPC_FUNC(__imp__sub_82848260);
PPC_FUNC(sub_82848260)
{
    static const bool noWait = getenv("SCDA_NO_QUERY_POOL_WAIT") != nullptr;
    static const int traceFrom = getenv("SCDA_TRACE_VIS") ? atoi(getenv("SCDA_TRACE_VIS")) : 0;
    static int calls = 0, lines = 0;
    static uint32_t testsLastFrame = 0;
    const uint32_t lr = uint32_t(ctx.lr);
    const uint32_t tests = g_visTests;
    g_visTests = 0;
    if (tests)
        testsLastFrame = tests;
    const auto pendingSlots = [] () -> uint32_t
    {
        const uint32_t table = GuestLoad32(0x832810A4);
        uint32_t n = 0;
        for (uint32_t s = 0; table && s < kQueryPoolSlots; s++)
            n += GuestLoad32(table + s * 32 + 16) != 0;
        return n;
    };
    const bool trace = traceFrom && ++calls >= traceFrom && lines < 4000;
    struct Before { uint32_t slot, object, flags; };
    static std::vector<Before> before;
    before.clear();
    if (const uint32_t table = trace ? GuestLoad32(0x832810A4) : 0)
        for (uint32_t s = 0; s < kQueryPoolSlots; s++)
            if (const uint32_t e = table + s * 32; GuestLoad32(e + 16))
                before.push_back({ s, GuestLoad32(e + 12), GuestLoad32(e + 12) ? GuestLoad32(GuestLoad32(e + 12) + 232) : 0 });
    const ULONGLONG t0 = GetTickCount64();
    for (;;)
    {
        const uint32_t seen = GpuProgressValue();
        __imp__sub_82848260(ctx, base);
        if (noWait || lr != 0x826FBBFC || !QueryPoolShort(pendingSlots(), testsLastFrame) || GetTickCount64() - t0 >= 50)
            break;
        GpuProgressWait(seen, 1);
    }
    if (trace)
    {
        const uint32_t table = GuestLoad32(0x832810A4);
        int done = 0, off = 0, on = 0;
        for (const Before& b : before)
            if (!GuestLoad32(table + b.slot * 32 + 16))
            {
                done++;
                const uint32_t now = b.object ? GuestLoad32(b.object + 232) : 0;
                off += (b.flags & 0x800) && !(now & 0x800);
                on += !(b.flags & 0x800) && (now & 0x800);
            }
        lines++;
        RuntimeLog("[vispoll] call %d lr %08X frame %u pending %zu done %d on %d off %d tests %u waited %llu ms\n", calls, lr,
            GuestLoad32(0x82CD01D4), before.size(), done, on, off, tests, (unsigned long long)(GetTickCount64() - t0));
    }
}
