// Linux host window (SDL3), included by host_window.cpp in place of its Win32 window code.
// The SDL_Window* is DXVK native's HWND: D3D11Renderer::Init creates its swap chain on it (SDL3 WSI).
// Keyboard state is kept as Windows virtual-key codes, so input.cpp / keybinds.cpp read it through
// GetAsyncKeyState unchanged. Mouse look = SDL relative mouse mode while the window has focus.
#include <SDL3/SDL.h>

static std::atomic<HWND> g_hwnd;
static std::atomic<uint32_t> g_resizeW, g_resizeH;
static std::atomic<bool> g_dumpKeyRequest{ false }; // F8 (SCDA_DEBUG_KEYS): dump the next frame
static std::atomic<bool> g_focused{ false };
static std::atomic<bool> g_keyDown[256];

bool HostWindowFocused() { return g_focused.load(); }

SHORT GetAsyncKeyState(int vk)
{
    auto down = [](int k) { return k > 0 && k < 256 && g_keyDown[k].load(); };
    bool d = down(vk);
    if (vk == VK_SHIFT)
        d = down(VK_LSHIFT) || down(VK_RSHIFT);
    else if (vk == VK_CONTROL)
        d = down(VK_LCONTROL) || down(VK_RCONTROL);
    else if (vk == VK_MENU)
        d = down(VK_LMENU) || down(VK_RMENU);
    return d ? SHORT(0x8000) : SHORT(0);
}

static int VkFromScancode(SDL_Scancode sc)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
        return 'A' + (sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
        return '1' + (sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
        return VK_F1 + (sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
        return VK_NUMPAD0 + 1 + (sc - SDL_SCANCODE_KP_1);
    switch (sc)
    {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_KP_0: return VK_NUMPAD0;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return VK_RETURN;
    case SDL_SCANCODE_ESCAPE: return VK_ESCAPE;
    case SDL_SCANCODE_BACKSPACE: return VK_BACK;
    case SDL_SCANCODE_TAB: return VK_TAB;
    case SDL_SCANCODE_SPACE: return VK_SPACE;
    case SDL_SCANCODE_CAPSLOCK: return VK_CAPITAL;
    case SDL_SCANCODE_PAUSE: return VK_PAUSE;
    case SDL_SCANCODE_INSERT: return VK_INSERT;
    case SDL_SCANCODE_DELETE: return VK_DELETE;
    case SDL_SCANCODE_HOME: return VK_HOME;
    case SDL_SCANCODE_END: return VK_END;
    case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
    case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
    case SDL_SCANCODE_LEFT: return VK_LEFT;
    case SDL_SCANCODE_RIGHT: return VK_RIGHT;
    case SDL_SCANCODE_UP: return VK_UP;
    case SDL_SCANCODE_DOWN: return VK_DOWN;
    case SDL_SCANCODE_LSHIFT: return VK_LSHIFT;
    case SDL_SCANCODE_RSHIFT: return VK_RSHIFT;
    case SDL_SCANCODE_LCTRL: return VK_LCONTROL;
    case SDL_SCANCODE_RCTRL: return VK_RCONTROL;
    case SDL_SCANCODE_LALT: return VK_LMENU;
    case SDL_SCANCODE_RALT: return VK_RMENU;
    case SDL_SCANCODE_KP_MULTIPLY: return VK_MULTIPLY;
    case SDL_SCANCODE_KP_PLUS: return VK_ADD;
    case SDL_SCANCODE_KP_MINUS: return VK_SUBTRACT;
    case SDL_SCANCODE_KP_PERIOD: return VK_DECIMAL;
    case SDL_SCANCODE_KP_DIVIDE: return VK_DIVIDE;
    case SDL_SCANCODE_SEMICOLON: return VK_OEM_1;
    case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
    case SDL_SCANCODE_COMMA: return VK_OEM_COMMA;
    case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
    case SDL_SCANCODE_PERIOD: return VK_OEM_PERIOD;
    case SDL_SCANCODE_SLASH: return VK_OEM_2;
    case SDL_SCANCODE_GRAVE: return VK_OEM_3;
    case SDL_SCANCODE_LEFTBRACKET: return VK_OEM_4;
    case SDL_SCANCODE_BACKSLASH: return VK_OEM_5;
    case SDL_SCANCODE_RIGHTBRACKET: return VK_OEM_6;
    case SDL_SCANCODE_APOSTROPHE: return VK_OEM_7;
    default: return 0;
    }
}

static int VkFromMouseButton(uint8_t b)
{
    switch (b)
    {
    case SDL_BUTTON_LEFT: return VK_LBUTTON;
    case SDL_BUTTON_RIGHT: return VK_RBUTTON;
    case SDL_BUTTON_MIDDLE: return VK_MBUTTON;
    case SDL_BUTTON_X1: return VK_XBUTTON1;
    case SDL_BUTTON_X2: return VK_XBUTTON2;
    default: return 0;
    }
}

static void WindowThread(DisplaySettings s)
{
    // Scripted runs (SCDA_AUTOPRESS / SCDA_LAUNCH_DATA) never take focus when shown.
    const char* minimized = getenv("SCDA_MINIMIZED");
    const bool scripted = getenv("SCDA_AUTOPRESS") || getenv("SCDA_LAUNCH_DATA");
    if (scripted)
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        RuntimeLog("[window] SDL_Init(video) failed: %s\n", SDL_GetError());
        return;
    }
    // [Display] Monitor=<n>: 0 = the primary display, 1.. = the others in SDL order.
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    for (int i = 0, n = 1; displays && i < count; i++)
        if (displays[i] != SDL_GetPrimaryDisplay() && n++ == int(s.monitor))
            display = displays[i];
    SDL_free(displays);
    SDL_Rect work{ 0, 0, 1280, 720 };
    SDL_GetDisplayUsableBounds(display, &work);
    // Title bar and borders are the compositor's: leave room for a typical frame.
    auto [cw, ch] = WindowClientSize(uint32_t(work.w), uint32_t(std::max(work.h - 64, 240)));
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN;
    if (s.mode == DisplaySettings::Windowed)
        flags |= SDL_WINDOW_RESIZABLE;
    else
    {
        flags |= SDL_WINDOW_FULLSCREEN; // borderless desktop fullscreen (no mode change)
        SDL_Rect full{};
        SDL_GetDisplayBounds(display, &full);
        cw = uint32_t(full.w), ch = uint32_t(full.h);
    }
    SDL_Window* window = SDL_CreateWindow("Splinter Cell: Double Agent Recomp", int(cw), int(ch), flags);
    if (!window)
    {
        RuntimeLog("[window] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return;
    }
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    const bool startMinimized = minimized && *minimized != '0';
    if (startMinimized)
        SDL_MinimizeWindow(window);
    SDL_ShowWindow(window);
    // X11 (WSLg) ignores a minimize request on a window that is not mapped yet: ask again once shown.
    if (startMinimized)
        SDL_MinimizeWindow(window);
    // Scripted runs (SCDA_AUTOPRESS) never take the mouse: an unattended window must not trap the cursor.
    const bool mouseLook = LoadInputSettings(SettingsPath()).mouseLook && !getenv("SCDA_AUTOPRESS");
    static const bool debugKeys = getenv("SCDA_DEBUG_KEYS") != nullptr;
    RuntimeLog("[window] SDL3 %s window %ux%u on display %u\n", SDL_GetCurrentVideoDriver(), cw, ch, unsigned(display));
    g_hwnd = HWND(window);
    // Windowed mode takes the mouse only after a click in the game area, so the title bar stays usable
    // (same as host_window.cpp). Focus loss frees it.
    const bool windowed = s.mode == DisplaySettings::Windowed;
    bool clickHeld = false, held = false;
    const auto hold = [&]
    {
        held = mouseLook && g_focused && !OverlayOpen() && (!windowed || clickHeld);
        SDL_SetWindowRelativeMouseMode(window, held);
    };
    int wheelRest = 0; // wheel in 1/120 steps like WM_MOUSEWHEEL
    SDL_Event e;
    while (SDL_WaitEvent(&e))
    {
        // F1 or L3+R3 (SDL_EVENT_USER kOverlayToggleMessage) opens and closes the Extra Settings menu
        // (Esc closes it too); while it is open the mouse is free and input events go to the menu.
        const bool f1 = e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && (e.key.scancode == SDL_SCANCODE_F1 ||
            (e.key.scancode == SDL_SCANCODE_ESCAPE && OverlayOpen() && !OverlayCapturingKey()));
        const bool user = e.type == SDL_EVENT_USER && (e.user.code == int32_t(kOverlayToggleMessage) ||
            (e.user.code == int32_t(kOverlayOpenMessage) && !OverlayOpen()));
        if (f1 || user)
        {
            OverlayToggle();
            hold();
            continue;
        }
        if (OverlaySdlEvent(&e))
            continue;
        switch (e.type)
        {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            // Guest threads have no shutdown path: end the process.
            RuntimeLog("[window] closed by user\n");
            ExitProcess(0);
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            if (e.window.data1 > 0 && e.window.data2 > 0)
            {
                g_resizeH = uint32_t(e.window.data2);
                g_resizeW = uint32_t(e.window.data1);
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            g_focused = true;
            hold();
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            g_focused = false;
            for (auto& k : g_keyDown)
                k = false;
            clickHeld = false;
            hold();
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (int vk = VkFromScancode(e.key.scancode))
            {
                const bool down = e.type == SDL_EVENT_KEY_DOWN;
                g_keyDown[vk] = down;
                if (down && !e.key.repeat && debugKeys)
                {
                    // SCDA_DEBUG_KEYS=1: F9 occlusion queries all visible, F11 culling off, F8 dumps the next frame.
                    if (vk == VK_F1 + 7)
                    {
                        g_dumpKeyRequest = true;
                        RuntimeLog("[debug] F8: dumping the next frame\n");
                    }
                    else if (vk == VK_F1 + 8 || vk == VK_F1 + 10)
                    {
                        std::atomic<bool>& flag = vk == VK_F1 + 8 ? g_debugQueriesVisible : g_debugNoCull;
                        flag = !flag;
                        RuntimeLog("[debug] %s: %s\n", vk == VK_F1 + 8 ? "queries all visible (F9)" : "culling off (F11)", flag ? "on" : "off");
                    }
                }
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (mouseLook && !held && !OverlayOpen() && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            {
                clickHeld = true; // this click takes the mouse, it is not a game input
                hold();
                break;
            }
            if (int vk = VkFromMouseButton(e.button.button))
                g_keyDown[vk] = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (held)
                MouseAccumulate(int(e.motion.xrel), int(e.motion.yrel), 0);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            wheelRest += int(e.wheel.y * 120.0f);
            MouseAccumulate(0, 0, wheelRest / 120);
            wheelRest %= 120;
            break;
        default:
            break;
        }
    }
}

static void HostClientSize(HWND hwnd, uint32_t& w, uint32_t& h)
{
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(reinterpret_cast<SDL_Window*>(hwnd), &pw, &ph);
    w = uint32_t(std::max(pw, 1));
    h = uint32_t(std::max(ph, 1));
}

static void HostSetTitle(HWND hwnd, const char* title)
{
    // SDL window calls belong on the window thread on some backends: hand it over.
    struct Arg { SDL_Window* w; std::string t; };
    auto* a = new Arg{ reinterpret_cast<SDL_Window*>(hwnd), title };
    SDL_RunOnMainThread([](void* p)
    {
        auto* a = static_cast<Arg*>(p);
        SDL_SetWindowTitle(a->w, a->t.c_str());
        delete a;
    }, a, false);
}
