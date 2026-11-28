// Vd* (video) kernel HLE: records the GPU setup for the command processor and reports
// a 1280x720 widescreen display. Struct layouts follow Xenia's xboxkrnl_video.cc (BSD).
#include <windows.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <gpu_state.h>
#include <interrupts.h>
#include <runtime.h>

GpuState& Gpu()
{
    static GpuState state;
    return state;
}

static uint32_t g_systemCommandBuffer; // VdGetSystemCommandBuffer block, per title instance

// Title relaunch: forget the old instance's GPU setup (the ring first: the command processor
// idles until the new instance initializes one).
void VideoReset()
{
    GpuState& g = Gpu();
    g.ringBase = 0;
    g.ringSize = 0;
    g.rptrWriteback = 0;
    g.sysCmdBuf = 0;
    g.interruptCallback = 0;
    g.interruptContext = 0;
    g.pendingSwaps = 0;
    g.swapCounter = 0;
    g.swapsSubmitted = 0;
    g.swapsSeen = 0;
    g_systemCommandBuffer = 0;
}

// VdInitializeRingBuffer(PhysicalAddress, SizeLog2): ring bytes = 1 << (SizeLog2 + 3).
SCDA_IMPORT(VdInitializeRingBuffer)
{
    Gpu().ringSize = 1u << (ctx.r4.u32 + 3);
    Gpu().ringBase = GuestPhysical(ctx.r3.u32);
    RuntimeLog("[gpu] ring 0x%08X size 0x%X\n", Gpu().ringBase.load(), Gpu().ringSize.load());
}

// VdEnableRingBufferRPtrWriteBack(PhysicalAddress, BlockSizeLog2)
SCDA_IMPORT(VdEnableRingBufferRPtrWriteBack)
{
    Gpu().rptrWriteback = GuestPhysical(ctx.r3.u32);
    RuntimeLog("[gpu] rptr writeback 0x%08X\n", Gpu().rptrWriteback.load());
}

// Called once with 0 during engine init, then with the real address.
SCDA_IMPORT(VdSetSystemCommandBufferGpuIdentifierAddress)
{
    if (ctx.r3.u32)
        Gpu().sysCmdBuf = ctx.r3.u32;
}

// VdSetGraphicsInterruptCallback(Callback, Context)
SCDA_IMPORT(VdSetGraphicsInterruptCallback)
{
    Gpu().interruptCallback = ctx.r3.u32;
    Gpu().interruptContext = ctx.r4.u32;
    RuntimeLog("[gpu] interrupt callback 0x%08X ctx 0x%08X\n", ctx.r3.u32, ctx.r4.u32);
}

// X_VIDEO_MODE (0x30 bytes): width, height, interlaced, widescreen, hidef, refresh (float),
// video standard, two unknowns (0x4A, 0x01), 3 reserved.
static void FillVideoMode(uint32_t mode)
{
    memset(GuestPtr(mode), 0, 0x30);
    GuestStore32(mode + 0x00, 1280);
    GuestStore32(mode + 0x04, 720);
    GuestStore32(mode + 0x08, 0);
    GuestStore32(mode + 0x0C, 1);
    GuestStore32(mode + 0x10, 1);
    GuestStore32(mode + 0x14, 0x42700000); // 60.0f
    GuestStore32(mode + 0x18, 1);          // NTSC
    GuestStore32(mode + 0x1C, 0x4A);
    GuestStore32(mode + 0x20, 0x01);
}

SCDA_IMPORT(XGetVideoMode) { FillVideoMode(ctx.r3.u32); }
SCDA_IMPORT(VdQueryVideoMode) { FillVideoMode(ctx.r3.u32); }
SCDA_IMPORT(VdQueryVideoFlags) { ctx.r3.u64 = 7; } // widescreen | 1080 capable | 16:9

// shortcut: only the front buffer size is filled (u16 width/height at +0/+2).
SCDA_IMPORT(VdGetCurrentDisplayInformation)
{
    memset(GuestPtr(ctx.r3.u32), 0, 0x58);
    GuestStore16(ctx.r3.u32 + 0, 1280);
    GuestStore16(ctx.r3.u32 + 2, 720);
}

SCDA_IMPORT(VdGetCurrentDisplayGamma)
{
    if (ctx.r3.u32) GuestStore32(ctx.r3.u32, 2);
    if (ctx.r4.u32) GuestStore32(ctx.r4.u32, 0x400CCCCD); // 2.2f
}

SCDA_IMPORT(VdIsHSIOTrainingSucceeded) { ctx.r3.u64 = 1; }

// VdPersistDisplay(Unknown, u32* Result)
SCDA_IMPORT(VdPersistDisplay)
{
    if (ctx.r4.u32) GuestStore32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0;
}

SCDA_IMPORT(VdInitializeEngines) { ctx.r3.u64 = 1; }
SCDA_IMPORT(VdShutdownEngines) {}
SCDA_IMPORT(VdRetrainEDRAM) { ctx.r3.u64 = 0; }
SCDA_IMPORT(VdRetrainEDRAMWorker) { ctx.r3.u64 = 0; }
SCDA_IMPORT(VdEnableDisableClockGating) { ctx.r3.u64 = 0; }
SCDA_IMPORT(VdSetDisplayMode) { ctx.r3.u64 = 0; }
SCDA_IMPORT(VdInitializeScalerCommandBuffer) { ctx.r3.u64 = 0; }
SCDA_IMPORT(VdCallGraphicsNotificationRoutines) { ctx.r3.u64 = 0; }

// VdGetSystemCommandBuffer(u32* Buffer, u32* Value)
SCDA_IMPORT(VdGetSystemCommandBuffer)
{
    if (!g_systemCommandBuffer)
        g_systemCommandBuffer = GuestAllocPhysical(0x94, 0x1000);
    if (ctx.r3.u32) GuestStore32(ctx.r3.u32, g_systemCommandBuffer);
    if (ctx.r4.u32) GuestStore32(ctx.r4.u32, 0xBEEF0000);
}

// Host frame limiter for FrameRate above 30 (VideoSetFrameLimit): the guest vblank then runs at 4x the
// cap, so the title's 2-vblank flip interval alone would allow 2x the cap; this wait holds swaps to
// the cap on an even clock. Finer vblanks let a frame that misses 16.7 ms show at 20 ms instead of
// waiting for the next 33 ms slot. SCDA_FRAME_LIMIT=<hz> overrides (0 = off).
static std::atomic<uint32_t> g_frameLimitHz;
static const long g_frameLimitEnv = getenv("SCDA_FRAME_LIMIT") ? atol(getenv("SCDA_FRAME_LIMIT")) : -1;

void VideoSetFrameLimit(uint32_t hz) { g_frameLimitHz = hz; }

static void VideoFrameLimit()
{
    const uint32_t hz = g_frameLimitEnv >= 0 ? uint32_t(g_frameLimitEnv) : g_frameLimitHz.load();
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    static LONGLONG next;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!hz)
    {
        next = 0;
        return;
    }
    const LONGLONG period = freq.QuadPart / hz;
    if (next && now.QuadPart < next)
    {
        // Wait to just before the deadline, then spin.
        for (;;)
        {
            QueryPerformanceCounter(&now);
            const LONGLONG left = next - now.QuadPart;
            if (left <= 0)
                break;
            // High-resolution timer to ~0.5 ms before the deadline (Sleep(1) overshoots by up to
            // 1-2 ms and showed as frame jitter), then spin.
            static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (left > freq.QuadPart / 1000)
            {
                LARGE_INTEGER due;
                due.QuadPart = -((left - freq.QuadPart / 2000) * 10000000 / freq.QuadPart); // relative, 100 ns
                if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
                    WaitForSingleObject(timer, 100);
                else
                    Sleep(1);
            }
            else
                YieldProcessor();
        }
    }
    // Deadline-based (no drift); a late frame restarts the clock instead of bursting to catch up.
    next = (next && now.QuadPart - next < period) ? next + period : now.QuadPart + period;
}

// VdSwap(BufferPtr, ...): the game reserved 64 ring dwords at BufferPtr for the kernel's swap
// packet. Fill them with one NOP carrying kSwapMarker so the command processor flags the swap
// when it reaches this point in the stream. r4 points at the frontbuffer's texture fetch
// constant; its base address (dword 1) follows the marker.
SCDA_IMPORT(VdSwap)
{
    uint32_t buffer = ctx.r3.u32;
    uint32_t frontbuffer = ctx.r4.u32 ? GuestLoad32(ctx.r4.u32 + 4) & 0xFFFFF000 : 0;
    // Frame pacing: at most 2 swaps in flight ahead of vsync, as the hardware queue allows.
    // Bounded wait so a stopped interrupt thread can never deadlock the caller.
    for (int i = 0; i < 100 && Gpu().swapsSubmitted.load() > Gpu().swapsSeen.load() + 2; i++)
        Sleep(1);
    VideoFrameLimit();
    Gpu().swapsSubmitted++;
    GuestStore32(buffer, 0xC0000000u | (62u << 16) | (0x10u << 8)); // type 3 NOP, 63 payload dwords
    GuestStore32(buffer + 4, kSwapMarker);
    GuestStore32(buffer + 8, frontbuffer);
    for (uint32_t i = 3; i < 64; i++)
        GuestStore32(buffer + i * 4, 0);
    ctx.r3.u64 = 0;
}
