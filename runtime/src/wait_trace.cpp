#include <platform/win32_compat.h>
#include <runtime.h>
#include <gpu_wake.h>
#include <gpu_state.h>
#include <gpu/frame_queue.h>
#include <query_pool.h>
#include "gpu/draw_state.h"
#include <unordered_set>
#include <bit>
#include <unordered_map>
#include <mutex>
#include <string>
std::string GuestFNameOf(uint32_t index); // fov.cpp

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

// SCDA_TRACE_CLEAR=1 (debug): each distinct D3D clear the title makes, once per colour target, flags,
// colour and call chain (return addresses, innermost first). sub_821FBD00(device, flags, rect, float4
// colour, z, stencil); device +12168 = RT0 surface, surface +28 = RB_COLOR_INFO.
extern "C" PPC_FUNC(__imp__sub_821FBD00);
PPC_FUNC(sub_821FBD00)
{
    static const bool trace = getenv("SCDA_TRACE_CLEAR") != nullptr;
    if (trace)
    {
        const uint32_t surface = GuestLoad32(ctx.r3.u32 + 12168);
        const uint32_t info = surface ? GuestLoad32(surface + 28) : 0;
        uint32_t c[4] = {}, chain[7] = { uint32_t(ctx.lr) };
        for (int i = 0; ctx.r6.u32 && i < 4; i++)
            c[i] = GuestLoad32(ctx.r6.u32 + 4 * i);
        uint32_t sp = ctx.r1.u32;
        for (int i = 1; i < 7 && sp && GuestRangeReadable(g_base + sp, 4); i++)
            if ((sp = GuestLoad32(sp)) != 0 && GuestRangeReadable(g_base + sp - 8, 8))
                chain[i] = GuestLoad32(sp - 8);
        static std::unordered_set<uint64_t> seen; // title render thread only
        uint64_t key = info ^ (uint64_t(ctx.r4.u32) << 32);
        for (uint32_t v : { c[0], c[1], c[2], c[3], chain[0], chain[1], chain[2], chain[3] })
            key = key * 0x100000001B3ull ^ v;
        if (seen.size() < 4000 && seen.insert(key).second)
            RuntimeLog("[clear] frame %u rt %08X flags %X colour %08X %08X %08X %08X z %g lr %08X %08X %08X %08X %08X %08X %08X\n",
                GuestLoad32(0x82CD01D4), info, ctx.r4.u32, c[0], c[1], c[2], c[3], ctx.f1.f64,
                chain[0], chain[1], chain[2], chain[3], chain[4], chain[5], chain[6]);
    }
    __imp__sub_821FBD00(ctx, base);
}

// SCDA_TRACE_LIGHTS=<title frame> (debug): the light list the mask routine sub_8271BA08(scene) sorts
// (scene +1536 -> +48, {light, next}), every 200 frames from that frame on. light +0 = light actor: +1464
// flags (0x10000000 shadow light, 0x20000000 mask list, 0x00020000 projector list, 0x00100000 skipped,
// 0x80000000 character shadows), +1480 radius; light +144 fade (>= 1 with a radius: not in the mask).
extern "C" PPC_FUNC(__imp__sub_8271BA08);
PPC_FUNC(sub_8271BA08)
{
    static const uint32_t from = getenv("SCDA_TRACE_LIGHTS") ? uint32_t(atoi(getenv("SCDA_TRACE_LIGHTS"))) : 0;
    const uint32_t frame = GuestLoad32(0x82CD01D4);
    if (from && frame >= from && (frame - from) % 200 == 0)
    {
        const auto f = [](uint32_t a) { return std::bit_cast<float>(GuestLoad32(a)); };
        const uint32_t scene = GuestLoad32(ctx.r3.u32 + 1536);
        int n = 0;
        for (uint32_t e = GuestLoad32(scene + 48); e && n < 200; e = GuestLoad32(e + 4), n++)
        {
            const uint32_t light = GuestLoad32(e), actor = GuestLoad32(light);
            RuntimeLog("[light] frame %u #%d light %08X actor %08X %s flags %08X effect %u radius %g fade %g f148 %g f1484 %g f1488 %g f1492 %g f1520 %g\n",
                frame, n, light, actor, GuestFNameOf(GuestLoad32(actor + 0x20)).c_str(), GuestLoad32(actor + 1464), *(g_base + actor + 1414),
                f(actor + 1480), f(light + 144), f(light + 148), f(actor + 1484), f(actor + 1488), f(actor + 1492), f(actor + 1520));
        }
        RuntimeLog("[light] frame %u total %d arg %08X\n", frame, n, ctx.r5.u32);
    }
    __imp__sub_8271BA08(ctx, base);
}

// SCDA_TRACE_DEFTEX=1 (debug): each distinct engine default texture sub_82847BB8(ctx, index) hands out, with
// its name and the first fetch dwords of its D3D texture.
extern "C" PPC_FUNC(__imp__sub_82847BB8);
PPC_FUNC(sub_82847BB8)
{
    static const bool on = getenv("SCDA_TRACE_DEFTEX") != nullptr;
    const uint32_t index = ctx.r4.u32;
    __imp__sub_82847BB8(ctx, base);
    if (!on)
        return;
    static std::mutex m;
    static std::unordered_set<uint64_t> seen;
    std::lock_guard lock(m);
    const uint32_t obj = ctx.r3.u32;
    if (!obj || !seen.insert(uint64_t(index) << 32 | obj).second)
        return;
    const uint32_t res = GuestLoad32(obj + 124), tex = res ? GuestLoad32(res + 48) : 0;
    RuntimeLog("[deftex] index %u obj %08X %s res %08X d3d %08X", index, obj, GuestFNameOf(GuestLoad32(obj + 0x20)).c_str(), res, tex);
    for (uint32_t i = 0; tex && i < 14; i++)
        RuntimeLog(" %08X", GuestLoad32(tex + i * 4));
    RuntimeLog("\n");
}

// SCDA_TRACE_MATMODE=<title frame> (debug): each distinct light interaction object sub_82875640(ctx, light, material)
// draws with from that frame on: +4 mode (0 = lightmap shader), +8 -> +20 lightmap, +24 baked shadow texture, callers.
extern "C" PPC_FUNC(__imp__sub_82875640);
PPC_FUNC(sub_82875640)
{
    static const uint32_t from = getenv("SCDA_TRACE_MATMODE") ? uint32_t(atoi(getenv("SCDA_TRACE_MATMODE"))) : 0;
    if (from && GuestLoad32(0x82CD01D4) >= from)
    {
        const uint32_t li = ctx.r4.u32, data = GuestLoad32(li + 8), lm = data ? GuestLoad32(data + 20) : 0, sh = data ? GuestLoad32(data + 24) : 0;
        const auto id = [](uint32_t t) { return t ? GuestLoad32(t + 4) | GuestLoad32(t + 8) : 0; };
        uint32_t lr[7] = {}, sp = GuestLoad32(ctx.r1.u32);
        for (int i = 0; i < 7 && sp; i++, sp = GuestLoad32(sp))
            lr[i] = GuestLoad32(sp - 8);
        uint64_t key = GuestLoad32(li) ^ uint64_t(GuestLoad32(li + 4)) << 32 ^ uint64_t(lm != 0) << 40 ^ uint64_t(sh != 0) << 41 ^ uint64_t(id(sh) != 0) << 42;
        for (const uint32_t a : lr)
            key = key * 1099511628211ull + a;
        static std::mutex m;
        static std::unordered_map<uint64_t, uint32_t> seen;
        std::lock_guard lock(m);
        const uint32_t n = ++seen[key];
        if (n == 1 || n == 1000)
            RuntimeLog("[matmode] x%u obj %08X vt %08X mode %u data %08X vt %08X lightmap %08X id %08X shadow %08X id %08X +60 %08X +72 %08X lr %08X %08X %08X %08X %08X %08X %08X\n",
                n, li, GuestLoad32(li), GuestLoad32(li + 4), data, data ? GuestLoad32(data) : 0, lm, id(lm), sh, id(sh), data ? GuestLoad32(data + 60) : 0,
                data ? GuestLoad32(data + 72) : 0, lr[0], lr[1], lr[2], lr[3], lr[4], lr[5], lr[6]);
    }
    __imp__sub_82875640(ctx, base);
}
