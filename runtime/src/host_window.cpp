#include <platform/win32_compat.h>
#ifdef _WIN32
#include <psapi.h>
#endif
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <gpu/d3d11_renderer.h>
#include <gpu_state.h>
#include <gpu/draw_state.h>
#include <gpu/shader_compiler.h>
#include <host_window.h>
#include <input.h>
#include <overlay.h>
#include <runtime.h>


#ifndef _WIN32
#include <platform/sdl_window.inc>
#else
// The n-th display (0 = primary, then the others in EnumDisplayMonitors order); the primary when
// there is no such display.
static HMONITOR DisplayMonitor(uint32_t n)
{
    std::vector<HMONITOR> all;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL
    {
        reinterpret_cast<std::vector<HMONITOR>*>(p)->push_back(m);
        return TRUE;
    }, LPARAM(&all));
    const HMONITOR primary = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    std::vector<HMONITOR> ordered{ primary };
    for (HMONITOR m : all)
        if (m != primary)
            ordered.push_back(m);
    return n < ordered.size() ? ordered[n] : primary;
}

static std::atomic<HWND> g_hwnd;
static std::atomic<uint32_t> g_resizeW, g_resizeH;
static bool g_mouseLook;   // capture the cursor and feed raw motion to the right stick
static std::atomic<bool> g_cursorHeld{ false }; // cursor hidden and clipped to the client area now
static bool g_windowed;    // [Display] Mode=windowed
// Windowed mode takes the cursor only after a click in the game area. Taking it on focus made the window
// run off the screen when it was dragged: the click on the title bar clipped the cursor to the client
// area, which moved the window, which moved the clip area, and so on. Focus loss or a drag frees it.
static bool g_clickHeld;
static std::atomic<bool> g_swallowButtons{ false }; // the click that took the cursor is not a game input
static std::atomic<bool> g_dumpKeyRequest{ false }; // F8 (SCDA_DEBUG_KEYS): dump the next frame

// Mouse look while the window is in the foreground: the cursor is hidden and kept inside the
// client area; Alt+Tab (focus loss) releases it.
static void HoldCursor(HWND hwnd, bool hold)
{
    if (hold)
    {
        RECT rc;
        GetClientRect(hwnd, &rc);
        MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&rc), 2);
        ClipCursor(&rc);
    }
    else
        ClipCursor(nullptr);
    if (hold != g_cursorHeld)
        ShowCursor(hold ? FALSE : TRUE);
    g_cursorHeld = hold;
}

static bool WantHold() { return g_mouseLook && !OverlayOpen() && (!g_windowed || g_clickHeld); }

// Mouse buttons are read with GetAsyncKeyState: a click on the title bar or frame is not a game input.
bool HostMouseButtonsLive()
{
    HWND hwnd = g_hwnd.load();
    if (!hwnd)
        return false;
    if (g_swallowButtons.load())
    {
        for (int vk : { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2 })
            if (GetAsyncKeyState(vk) & 0x8000)
                return false;
        g_swallowButtons = false;
    }
    if (g_cursorHeld)
        return true;
    if (g_mouseLook)
        return false; // windowed, before the click that takes the cursor
    POINT pt;
    RECT rc;
    GetCursorPos(&pt);
    ScreenToClient(hwnd, &pt);
    GetClientRect(hwnd, &rc);
    return PtInRect(&rc, pt) != FALSE;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    // F1 or L3+R3 (kOverlayToggleMessage) opens and closes the Extra Settings menu (Esc closes it too);
    // while it is open the cursor is free and mouse/keyboard messages go to the menu, not the game.
    if ((msg == WM_KEYDOWN && !(lp & (1 << 30)) && (wp == VK_F1 || (wp == VK_ESCAPE && OverlayOpen() && !OverlayCapturingKey()))) || msg == kOverlayToggleMessage ||
        (msg == kOverlayOpenMessage && !OverlayOpen()))
    {
        OverlayToggle();
        if (g_mouseLook)
            HoldCursor(hwnd, WantHold() && GetForegroundWindow() == hwnd);
        return 0;
    }
    // SCDA_DEBUG_KEYS=1: F9 occlusion queries all visible, F11 culling off (F10 is a system key) (draw_state.h), toggled live;
    // F8 dumps the next frame (scda_frame_<n>.bmp; with SCDA_TRACE_DUMPED=1 also its full draw trace).
    static const bool debugKeys = getenv("SCDA_DEBUG_KEYS") != nullptr;
    if (debugKeys && msg == WM_KEYDOWN && !(lp & (1 << 30)) && wp == VK_F8)
    {
        g_dumpKeyRequest = true;
        RuntimeLog("[debug] F8: dumping the next frame\n");
        return 0;
    }
    if (debugKeys && msg == WM_KEYDOWN && !(lp & (1 << 30)) && (wp == VK_F9 || wp == VK_F11))
    {
        std::atomic<bool>& flag = wp == VK_F9 ? g_debugQueriesVisible : g_debugNoCull;
        flag = !flag;
        RuntimeLog("[debug] %s: %s\n", wp == VK_F9 ? "queries all visible (F9)" : "culling off (F11)", flag ? "on" : "off");
        return 0;
    }
    if (OverlayWndProc(hwnd, msg, wp, lp))
        return 0;
    switch (msg)
    {
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) // 0x0 client area: keep the swap chain at its last size
            return 0;
        g_resizeH = HIWORD(lp);
        g_resizeW = LOWORD(lp);
        if (g_cursorHeld)
            HoldCursor(hwnd, true);
        return 0;
    case WM_MOVE:
        if (g_cursorHeld)
            HoldCursor(hwnd, true);
        return 0;
    case WM_ACTIVATE:
        if (g_mouseLook)
        {
            if (LOWORD(wp) == WA_INACTIVE)
                g_clickHeld = false;
            HoldCursor(hwnd, LOWORD(wp) != WA_INACTIVE && WantHold());
        }
        break; // DefWindowProc gives the window keyboard focus
    case WM_ENTERSIZEMOVE: // dragging or resizing the window
        g_clickHeld = false;
        if (g_cursorHeld)
            HoldCursor(hwnd, false);
        return 0;
    case WM_EXITSIZEMOVE:
        if (WantHold() && GetForegroundWindow() == hwnd)
            HoldCursor(hwnd, true);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
        if (g_mouseLook && g_windowed && !g_cursorHeld && !OverlayOpen())
        {
            g_clickHeld = g_swallowButtons = true;
            HoldCursor(hwnd, true);
            return 0;
        }
        break;
    case WM_INPUT:
    {
        RAWINPUT raw;
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != UINT(-1) &&
            raw.header.dwType == RIM_TYPEMOUSE && g_cursorHeld && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
            MouseAccumulate(raw.data.mouse.lLastX, raw.data.mouse.lLastY, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_MOUSEWHEEL:
    {
        // Smooth-scroll mice and touchpads send deltas below WHEEL_DELTA: keep the remainder.
        static int wheelRest = 0;
        wheelRest += GET_WHEEL_DELTA_WPARAM(wp);
        MouseAccumulate(0, 0, wheelRest / WHEEL_DELTA);
        wheelRest %= WHEEL_DELTA;
        return 0;
    }
    case WM_CLOSE:
        // Guest threads have no shutdown path: end the process.
        RuntimeLog("[window] closed by user\n");
        ExitProcess(0);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void WindowThread(DisplaySettings s)
{
    g_windowed = s.mode == DisplaySettings::Windowed;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)) /* IDC_ARROW */;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"SCDARecompWindow";
    RegisterClassExW(&wc);

    DWORD style = s.mode == DisplaySettings::Windowed ? WS_OVERLAPPEDWINDOW : WS_POPUP;
    // [Display] Monitor=<n>: 0 = the primary display, 1.. = the others in enumeration order.
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(DisplayMonitor(s.monitor), &mi);
    RECT work = mi.rcWork;
    RECT frame{ 0, 0, 0, 0 };
    AdjustWindowRect(&frame, style, FALSE);
    auto [cw, ch] = WindowClientSize(uint32_t(work.right - work.left - (frame.right - frame.left)),
                                     uint32_t(work.bottom - work.top - (frame.bottom - frame.top)));
    RECT r{ 0, 0, LONG(cw), LONG(ch) };
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (s.mode != DisplaySettings::Windowed)
    {
        r = { 0, 0, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top };
        x = mi.rcMonitor.left;
        y = mi.rcMonitor.top;
    }
    else
    {
        AdjustWindowRect(&r, style, FALSE);
        if (s.monitor) // centred on the chosen display (CW_USEDEFAULT always picks the primary)
        {
            x = work.left + ((work.right - work.left) - (r.right - r.left)) / 2;
            y = work.top + ((work.bottom - work.top) - (r.bottom - r.top)) / 2;
        }
    }
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Splinter Cell: Double Agent Recomp", style, x, y,
        r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    // Test runs never pop up over the desktop. Scripted runs (SCDA_AUTOPRESS / SCDA_LAUNCH_DATA) open
    // off-screen without taking focus: still a normal, unoccluded window, so presents and timing match a
    // visible one. SCDA_MINIMIZED=1: start minimized instead (presents report occluded); =0: show normally.
    const char* minimized = getenv("SCDA_MINIMIZED");
    const bool scripted = getenv("SCDA_AUTOPRESS") || getenv("SCDA_LAUNCH_DATA");
    if (minimized && *minimized != '0')
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    else if (!minimized && scripted)
    {
        SetWindowPos(hwnd, HWND_BOTTOM, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    else
        ShowWindow(hwnd, SW_SHOW);
    // Scripted runs (SCDA_AUTOPRESS) never take the mouse: an unattended window must not trap the cursor.
    g_mouseLook = LoadInputSettings(SettingsPath()).mouseLook && !getenv("SCDA_AUTOPRESS");
    if (g_mouseLook)
    {
        RAWINPUTDEVICE rid{ 0x01 /* generic desktop */, 0x02 /* mouse */, 0, hwnd };
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        if (WantHold() && GetForegroundWindow() == hwnd)
            HoldCursor(hwnd, true);
    }
    g_hwnd = hwnd;
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0))
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

#endif // _WIN32

static void RenderThread(DisplaySettings s)
{
    RuntimeLog("[thread] renderer host %lu\n", GetCurrentThreadId());
    while (!g_hwnd.load())
        Sleep(1);
    HWND hwnd = g_hwnd.load();
#ifdef _WIN32
    RECT rc;
    GetClientRect(hwnd, &rc);
#else
    struct { uint32_t right, bottom; } rc;
    HostClientSize(hwnd, rc.right, rc.bottom);
#endif
    D3D11Renderer renderer;
    renderer.SetCleanGoggles(s.cleanGoggles);
    renderer.SetPresentPath(s.frameGeneration ? 2 : 0);
    g_ringRelease = s.parallelFrames;
    if (!renderer.Init(hwnd, rc.right, rc.bottom, s.vsync, UpscalingScale(s.upscaling, uint32_t(rc.bottom), s.scale), s.anisotropy, s.gpu))
    {
        RuntimeLog("[window] no Direct3D 11 device\n");
        return;
    }
    RuntimeLog("[window] frame rate cap %u fps (vsync %d, guest vblank %u Hz, host limit %u)\n", s.frameRate, s.vsync ? 1 : 0,
               s.frameRate > 30 ? s.frameRate * 4 : 60, s.frameRate > 30 ? s.frameRate : 0);
    OverlayAttach(renderer, hwnd, s);
    Frame frame;
    DWORD lastTitle = 0;
    for (;;)
    {
        if (uint32_t w = g_resizeW.exchange(0))
            renderer.Resize(w, g_resizeH.load());
        if (!Frames().PopFrame(frame))
        {
            // The title may be waiting for a query result before it swaps: run the queries it has
            // issued so far (partial frame), then collect results.
            Frames().FlushOpenIfWaiting();
            renderer.PollQueries();
            Sleep(1);
            continue;
        }
        // SCDA_TRACE_FRAME=<n>: log every draw and resolve of the first frame >= n (renderer development).
        static const long long traceFrame = getenv("SCDA_TRACE_FRAME") ? atoll(getenv("SCDA_TRACE_FRAME")) : -1;
        // First frame at or after n: the renderer may drop frame n itself.
        // Every Frame of that guest frame: its partial Frames hold most draws (each replays its log on
        // the renderer's state after the previous Frame).
        static long long tracedFrame = -1;
        if (tracedFrame < 0 && traceFrame >= 0 && (long long)frame.stats.frame >= traceFrame)
            tracedFrame = (long long)frame.stats.frame;
        const bool tracing = tracedFrame >= 0 && (long long)frame.stats.frame == tracedFrame;
        if (tracing)
        {
            // Register state per draw: the renderer's (end of the last frame) plus this frame's log.
            RegisterFile regs = renderer.Registers();
            size_t applied = 0;
            auto replay = [&](uint32_t end)
            {
                for (; applied < end && applied < frame.regWrites.size(); applied++)
                    if (frame.regWrites[applied].index == kRegClearAll)
                        regs.Clear();
                    else
                        regs.Set(frame.regWrites[applied].index, frame.regWrites[applied].value);
            };
            for (auto& d : frame.draws)
            {
                replay(d.regWritesEnd);
                RuntimeLog("[frame] draw prim %u src %u idx32 %d count %u base 0x%08X vs %016llx ps %016llx rt 0x%08X/0x%08X mode %u zctl 0x%08X zinfo 0x%08X\n",
                    d.primType, uint32_t(d.source), d.index32, d.indexCount, d.indexBase,
                    (unsigned long long)(d.vs ? d.vs->hash : 0), (unsigned long long)(d.ps ? d.ps->hash : 0),
                    regs[kRegRbSurfaceInfo], regs[kRegRbColorInfo], regs[kRegRbModeControl] & 7, regs[0x2200], regs[kRegRbDepthInfo]);
            }
            regs = renderer.Registers();
            applied = 0;
            for (auto& d : frame.draws)
            {
                replay(d.regWritesEnd);
                const RegisterFile& r = regs;
                RuntimeLog("[frame]  vte 0x%08X vp %08X %08X %08X %08X %08X %08X winoff 0x%08X scis 0x%08X 0x%08X blend 0x%08X mask 0x%08X\n",
                    r[0x2206], r[0x210F], r[0x2110], r[0x2111], r[0x2112], r[0x2113], r[0x2114], r[0x2080], r[0x2081], r[0x2082], r[0x2201], r[0x2104]);
                for (uint32_t i = 0; i < 18; i += 6) // fetch dwords 0-17: texture slots 0-2 / vertex slots 0-8
                    RuntimeLog("[frame]  fetch %2u: %08X %08X %08X %08X %08X %08X\n", i, r[0x4800 + i], r[0x4801 + i], r[0x4802 + i],
                        r[0x4803 + i], r[0x4804 + i], r[0x4805 + i]);
                if (d.vs)
                {
                    std::bitset<96> slots = ShaderVertexFetchSlots(*d.vs);
                    for (uint32_t slot = 0; slot < 96; slot++)
                    {
                        MemoryRange m;
                        if (slots[slot] && VertexFetchRange(r, slot, m))
                            RuntimeLog("[frame]  vertex slot %u: 0x%08X + %u\n", slot, m.physical, m.bytes);
                    }
                    for (uint32_t s : d.memory)
                        RuntimeLog("[frame]  snapshot %u\n", s);
                }
                for (uint32_t c = 20; c < 30; c++) // VS constants of the UI shaders (glyph rects)
                {
                    auto f = [&](uint32_t i) { return std::bit_cast<float>(r[0x4000 + c * 4 + i]); };
                    RuntimeLog("[frame]  c%u: %g %g %g %g\n", c, f(0), f(1), f(2), f(3));
                }
            }
            for (auto& r : frame.resolves)
                RuntimeLog("[frame] resolve @draw %u ctrl 0x%08X dest 0x%08X pitch 0x%08X info 0x%08X surf 0x%08X color 0x%08X depth 0x%08X clear 0x%08X zclear 0x%08X rect %d %d %d %d (%d)\n",
                    r.drawIndex, r.copyControl, r.destBase, r.destPitch, r.destInfo, r.surfaceInfo, r.colorInfo, r.depthInfo, r.colorClear, r.depthClear,
                    r.rect[0], r.rect[1], r.rect[2], r.rect[3], int(r.hasRect));
            RuntimeLog("[frame] frontbuffer 0x%08X\n", frame.frontbuffer);
        }
        // SCDA_DUMP_FRAME=<n>[,<n>...] (ascending): write the presented image of the first frame at or
        // after each n (the renderer may drop frames) to scda_frame_<frame>.bmp.
        static std::vector<uint64_t> dumpFrames = []
        {
            std::vector<uint64_t> v;
            for (const char* p = getenv("SCDA_DUMP_FRAME"); p && *p; p += strcspn(p, ",") + (p[strcspn(p, ",")] ? 1 : 0))
                v.push_back(strtoull(p, nullptr, 10));
            return v;
        }();
        static size_t nextDump = 0;
        // Partial Frames of the dumped guest frame arm the dump too (their resolves and draws feed
        // SCDA_DUMP_RESOLVES / SCDA_DUMP_DRAWS); the image is written by the rest of the frame.
        bool dumping = (nextDump < dumpFrames.size() && frame.stats.frame >= dumpFrames[nextDump]) || g_dumpKeyRequest;
        if (dumping)
        {
            renderer.DumpNextFrame("scda_frame_" + std::to_string(frame.stats.frame) + ".bmp");
            // SCDA_DUMP_BACKBUFFER=1: also the window image (post-processing, menu): scda_window_<n>.bmp.
            static const bool backBuffer = getenv("SCDA_DUMP_BACKBUFFER") != nullptr;
            if (backBuffer && !frame.partial)
                renderer.DumpNextBackBuffer("scda_window_" + std::to_string(frame.stats.frame) + ".bmp");
            if (!frame.partial)
                g_dumpKeyRequest = false;
            if (!frame.partial)
                while (nextDump < dumpFrames.size() && dumpFrames[nextDump] <= frame.stats.frame)
                    nextDump++;
        }
        dumping &= !frame.partial;
        // Renderer busy time (Present = execute + present), reported on [frame] lines since the last one.
        static LARGE_INTEGER qpf = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
        static uint64_t busyTicks = 0, busyDraws = 0, busyFrames = 0;
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        TimelineEvent('R', frame.partial, uint32_t(frame.draws.size()));
        renderer.Present(frame);
        TimelineEvent('r', frame.partial);
        QueryPerformanceCounter(&t1);
        busyTicks += t1.QuadPart - t0.QuadPart;
        busyDraws += renderer.LastDrawn();
        static int64_t presentTicks = 0; // renderer busy time of this present (all its Frames)
        presentTicks += t1.QuadPart - t0.QuadPart;
        if (frame.partial)
            continue;
        busyFrames++;
        static uint64_t presents = 0;
        static const ULONGLONG startTick = GetTickCount64();
        static const LARGE_INTEGER startQpc = t1; // [present] t: QPC (GetTickCount64 steps 10-16 ms)
        presents++;
        // SCDA_TRACE_PRESENT=1: one line per present (frame, draws, frontbuffer address, fallback).
        static const bool tracePresent = getenv("SCDA_TRACE_PRESENT") != nullptr;
        if (tracePresent)
            RuntimeLog("[present] %llu draws %u drawn %u skipped %u resolves %u fb %08X %s render %.2f t %.3f\n", (unsigned long long)frame.stats.frame, frame.stats.draws,
                renderer.LastDrawn(), renderer.LastSkipped(), frame.stats.resolves, frame.frontbuffer,
                renderer.LastPresentedFrontbuffer() ? "frontbuffer" : "target", 1000.0 * double(presentTicks) / double(qpf.QuadPart),
                double(t1.QuadPart - startQpc.QuadPart) / double(qpf.QuadPart));
        presentTicks = 0;
        // SCDA_RENDER_DELAY_MS=<ms>: sleep after every present of 500+ draws (gameplay, not loading
        // screens): a slow host GPU (llvmpipe) on a fast PC.
        static const unsigned renderDelay = getenv("SCDA_RENDER_DELAY_MS") ? unsigned(atoi(getenv("SCDA_RENDER_DELAY_MS"))) : 0;
        if (renderDelay && renderer.LastDrawn() >= 500)
            Sleep(renderDelay);
        if (dumping || tracing)
        {
            const double busyMs = 1000.0 * double(busyTicks) / double(qpf.QuadPart);
            RuntimeLog("[frame] %llu: drawn %u skipped %u resolved %u presented %s (present #%llu, %.1f s) render %.2f ms/frame %.2f us/draw\n",
                (unsigned long long)frame.stats.frame, renderer.LastDrawn(), renderer.LastSkipped(), renderer.LastResolved(),
                renderer.LastPresentedFrontbuffer() ? "frontbuffer" : "target", (unsigned long long)presents, (GetTickCount64() - startTick) / 1000.0,
                busyFrames ? busyMs / double(busyFrames) : 0.0, busyDraws ? 1000.0 * busyMs / double(busyDraws) : 0.0);
            busyTicks = busyDraws = busyFrames = 0;
        }
        if (GetTickCount() - lastTitle > 500)
        {
            lastTitle = GetTickCount();
            // SCDA_TRACE_GAMMA=1: display-controller registers (0x1800-0x1FFF, CPU MMIO writes land in
            // the register file in guest memory) logged when they change.
            static const bool traceGamma = getenv("SCDA_TRACE_GAMMA") != nullptr;
            if (traceGamma)
            {
                static uint32_t last[0x800];
                for (uint32_t i = 0; i < 0x800; i++)
                    if (uint32_t v = GuestLoad32(kGpuRegBase + (0x1800 + i) * 4); v != last[i])
                    {
                        RuntimeLog("[gamma] frame %llu dc reg %04X = %08X (was %08X)\n", (unsigned long long)frame.stats.frame, 0x1800 + i, v, last[i]);
                        last[i] = v;
                    }
            }
#ifdef _WIN32
            wchar_t title[200];
            swprintf(title, 200, L"Splinter Cell: Double Agent Recomp - frame %llu draws %u (drawn %u skipped %u) resolves %u shaders %u compiled %u failed %u",
                (unsigned long long)frame.stats.frame, frame.stats.draws, renderer.LastDrawn(), renderer.LastSkipped(),
                frame.stats.resolves, frame.stats.shaders,
                ShaderCompilerReadyCount(), ShaderCompilerFailedCount());
            SetWindowTextW(hwnd, title);
#else
            char title[200];
            snprintf(title, sizeof(title), "Splinter Cell: Double Agent Recomp - frame %llu draws %u (drawn %u skipped %u) resolves %u shaders %u compiled %u failed %u",
                (unsigned long long)frame.stats.frame, frame.stats.draws, renderer.LastDrawn(), renderer.LastSkipped(),
                frame.stats.resolves, frame.stats.shaders,
                ShaderCompilerReadyCount(), ShaderCompilerFailedCount());
            HostSetTitle(hwnd, title);
#endif
            // Leak watch: host memory and handles once a minute.
            static ULONGLONG lastMem = 0;
#ifdef _WIN32
            if (GetTickCount64() - lastMem > 60000)
            {
                lastMem = GetTickCount64();
                PROCESS_MEMORY_COUNTERS_EX pmc{ sizeof(pmc) };
                DWORD handles = 0;
                GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
                GetProcessHandleCount(GetCurrentProcess(), &handles);
                RuntimeLog("[mem] %.0f s: working set %zu MB, private %zu MB, handles %lu\n", (GetTickCount64() - startTick) / 1000.0,
                    size_t(pmc.WorkingSetSize >> 20), size_t(pmc.PrivateUsage >> 20), handles);
            }
#else
            (void)lastMem;
#endif
        }
    }
}

std::pair<uint32_t, uint32_t> WindowClientSize(uint32_t workW, uint32_t workH)
{
    uint32_t w = 1280, h = 720;
    if (w > workW || h > workH)
    {
        w = std::min(workW, workH * 16 / 9) / 16 * 16;
        h = w * 9 / 16;
    }
    return { w, h };
}

void HostWindowStart(const DisplaySettings& s)
{
    std::thread(WindowThread, s).detach();
    std::thread(RenderThread, s).detach();
}
