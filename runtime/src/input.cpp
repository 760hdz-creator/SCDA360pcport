// XamInput* and the local profile. Semantics follow Xenia (BSD): one offline profile, signed in
// locally, in user slot 0; its controller is pad 0 (pad.h: XInput, else SDL3) merged with the keyboard (while the game
// window has focus) and SCDA_AUTOPRESS.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <gpu/frame_queue.h>
#include <input.h>
#include <keybinds.h>
#include <pad.h>
#include <prompts.h>
#include <runtime.h>
#include <settings.h>

constexpr uint32_t kErrorSuccess = 0, kErrorDeviceNotConnected = 0x48F, kErrorNoSuchUser = 0x525;
constexpr uint64_t kLocalXuid = 0xE000000053434441ull; // offline XUID ('SCDA')

void StoreInputState(uint32_t addr, uint32_t packet, const XINPUT_GAMEPAD& g)
{
    GuestStore32(addr, packet);
    GuestStore16(addr + 4, g.wButtons);
    g_base[addr + 6] = g.bLeftTrigger;
    g_base[addr + 7] = g.bRightTrigger;
    GuestStore16(addr + 8, uint16_t(g.sThumbLX));
    GuestStore16(addr + 10, uint16_t(g.sThumbLY));
    GuestStore16(addr + 12, uint16_t(g.sThumbRX));
    GuestStore16(addr + 14, uint16_t(g.sThumbRY));
}

static std::atomic<float> g_keyboardMoveScale{ 1.0f };
void SetKeyboardMoveScale(float scale) { g_keyboardMoveScale = scale; }

int WheelMoveLevelStep(int level, int wheel)
{
    const int last = int(std::size(kWheelMoveLevels)) - 1;
    return std::clamp(level + wheel, 0, last);
}

WheelMode WheelModeForState(const char* stateName)
{
    static const char* const kMove[] = { "s_PlayerWalking", "s_Sneaking", "s_FirstPersonTargeting", "s_SideToWall",
        "s_SideToWallTargeting", "s_PlayerSwimming", "s_SwimInHole", "s_Carry" };
    if (!stateName)
        return WheelMode::None;
    for (const char* s : kMove)
        if (!strcmp(stateName, s))
            return WheelMode::Move;
    return strcmp(stateName, "s_DefuseNuclearBomb") ? WheelMode::None : WheelMode::Manipulator;
}

static std::atomic<WheelMode> g_wheelMode{ WheelMode::None };
void SetWheelMode(WheelMode mode) { g_wheelMode = mode; }
WheelMode WheelModeNow() { return g_wheelMode; }

int ManipulatorLevelStep(int level, int wheel) { return std::clamp(level + wheel, kManipulatorMin, kManipulatorMax); }

void ManipulatorTriggers(int level, uint8_t& lt, uint8_t& rt)
{
    lt = level < 0 ? 255 : 0;
    rt = level > 0 ? kManipulatorRt[std::min(level, kManipulatorMax)] : 0;
}

XINPUT_GAMEPAD KeyboardGamepad(bool (*down)(int vk))
{
    const KeyBindings kb = CurrentKeyBindings();
    auto held = [&](KeyAction a)
    {
        for (int vk : kb.keys[int(a)])
            if (down(vk))
                return true;
        return false;
    };
    static const struct { KeyAction action; uint16_t button; } kButtons[] = {
        { KeyAction::A, XINPUT_GAMEPAD_A }, { KeyAction::B, XINPUT_GAMEPAD_B }, { KeyAction::X, XINPUT_GAMEPAD_X },
        { KeyAction::Y, XINPUT_GAMEPAD_Y }, { KeyAction::Start, XINPUT_GAMEPAD_START }, { KeyAction::Back, XINPUT_GAMEPAD_BACK },
        { KeyAction::Up, XINPUT_GAMEPAD_DPAD_UP }, { KeyAction::Down, XINPUT_GAMEPAD_DPAD_DOWN },
        { KeyAction::Left, XINPUT_GAMEPAD_DPAD_LEFT }, { KeyAction::Right, XINPUT_GAMEPAD_DPAD_RIGHT },
        { KeyAction::LB, XINPUT_GAMEPAD_LEFT_SHOULDER }, { KeyAction::RB, XINPUT_GAMEPAD_RIGHT_SHOULDER },
        { KeyAction::LS, XINPUT_GAMEPAD_LEFT_THUMB }, { KeyAction::RS, XINPUT_GAMEPAD_RIGHT_THUMB },
    };
    XINPUT_GAMEPAD g{};
    for (auto& b : kButtons)
        if (held(b.action))
            g.wButtons |= b.button;
    if (held(KeyAction::Reload) && WeaponOut()) // on foot A is Action: R must not open doors
        g.wButtons |= XINPUT_GAMEPAD_A;
    // Walk (held): the movement keys deflect the left stick only to WalkSpeed (Sam's speed follows the stick).
    // Never inside the title's stick dead zone (kMinKeyboardMove, issue #35).
    const float move = std::max(kMinKeyboardMove, g_keyboardMoveScale * (held(KeyAction::Walk) ? kb.walkSpeed : 1.0f));
    const int16_t full = int16_t(32767.0f * move);
    auto axis = [&](KeyAction neg, KeyAction pos, int16_t max) { return int16_t((held(pos) ? max : 0) - (held(neg) ? max : 0)); };
    g.sThumbLX = axis(KeyAction::MoveLeft, KeyAction::MoveRight, full);
    g.sThumbLY = axis(KeyAction::MoveBack, KeyAction::MoveForward, full);
    g.sThumbRX = axis(KeyAction::LookLeft, KeyAction::LookRight, 32767);
    g.sThumbRY = axis(KeyAction::LookDown, KeyAction::LookUp, 32767);
    g.bLeftTrigger = held(KeyAction::LT) ? 255 : 0;
    g.bRightTrigger = held(KeyAction::RT) ? 255 : 0;
    return g;
}

static std::atomic<int> g_mouseDx, g_mouseDy, g_mouseWheel;

void MouseAccumulate(int dx, int dy, int wheel)
{
    g_mouseDx += dx;
    g_mouseDy += dy;
    g_mouseWheel += wheel;
}

void MouseTake(int& dx, int& dy, int& wheel)
{
    dx = g_mouseDx.exchange(0);
    dy = g_mouseDy.exchange(0);
    wheel = g_mouseWheel.exchange(0);
}

void MouseToStick(int dx, int dy, float sensitivity, bool invertY, int16_t& rx, int16_t& ry)
{
    auto stick = [&](int d) { return int16_t(std::clamp(d * sensitivity / 50.0f, -1.0f, 1.0f) * 32767.0f); };
    rx = stick(dx);
    ry = stick(invertY ? dy : -dy);
}

void MouseToLook(int dx, int dy, float sensitivity, bool invertY, float& aMouseX, float& aMouseY)
{
    aMouseX = float(dx) * sensitivity * kMouseUnitsPerCount / 40000.0f;
    aMouseY = float(invertY ? -dy : dy) * sensitivity * kMouseUnitsPerCount / 25000.0f;
}

static std::atomic<uint64_t> g_lookLiveMs{ 0 };
static std::mutex g_lookLock;
static float g_lookX = 0, g_lookY = 0;
void MouseLookSetLive(bool live) { g_lookLiveMs = live ? GetTickCount64() : 0; }
bool MouseLookLive() { const uint64_t t = g_lookLiveMs; return t && GetTickCount64() - t < 500; }
void MouseLookAdd(float x, float y)
{
    std::lock_guard<std::mutex> lock(g_lookLock);
    g_lookX += x, g_lookY += y;
}
void MouseLookTake(float& x, float& y)
{
    std::lock_guard<std::mutex> lock(g_lookLock);
    x = g_lookX, y = g_lookY;
    g_lookX = g_lookY = 0;
}

bool StickIdle(int16_t x, int16_t y, int deadzone)
{
    return int64_t(x) * x + int64_t(y) * y <= int64_t(deadzone) * deadzone;
}

std::vector<AutoPress> ParseAutoPress(const char* text)
{
    static const struct { const char* name; uint16_t button; } kNames[] = {
        { "A", XINPUT_GAMEPAD_A }, { "B", XINPUT_GAMEPAD_B }, { "X", XINPUT_GAMEPAD_X }, { "Y", XINPUT_GAMEPAD_Y },
        { "START", XINPUT_GAMEPAD_START }, { "BACK", XINPUT_GAMEPAD_BACK }, { "UP", XINPUT_GAMEPAD_DPAD_UP },
        { "DOWN", XINPUT_GAMEPAD_DPAD_DOWN }, { "LEFT", XINPUT_GAMEPAD_DPAD_LEFT }, { "RIGHT", XINPUT_GAMEPAD_DPAD_RIGHT },
        { "LB", XINPUT_GAMEPAD_LEFT_SHOULDER }, { "RB", XINPUT_GAMEPAD_RIGHT_SHOULDER },
        { "LS", XINPUT_GAMEPAD_LEFT_THUMB }, { "RS", XINPUT_GAMEPAD_RIGHT_THUMB },
    };
    std::vector<AutoPress> out;
    std::string s = text ? text : "";
    for (size_t pos = 0; pos <= s.size();)
    {
        size_t end = s.find(',', pos);
        if (end == std::string::npos)
            end = s.size();
        std::string item = s.substr(pos, end - pos);
        pos = end + 1;
        size_t colon = item.find(':');
        if (colon == std::string::npos)
            continue;
        std::string name = item.substr(colon + 1);
        name.erase(0, name.find_first_not_of(' '));
        for (auto& c : name)
            c = char(toupper((unsigned char)c));
        int frame = atoi(item.c_str());
        int frames = int(kAutoPressFrames);
        if (size_t c2 = name.find(':'); c2 != std::string::npos)
        {
            frames = atoi(name.c_str() + c2 + 1);
            name.resize(c2);
        }
        if (frame < 0 || frames <= 0)
            continue;
        for (auto& n : kNames)
            if (name == n.name)
                out.push_back({ uint32_t(frame), n.button, uint32_t(frames), -1, 0 });
        static const char* const kAxes[] = { "LX", "LY", "RX", "RY", "LT", "RT" };
        size_t eq = name.find('=');
        if (eq == std::string::npos)
            continue;
        float value = float(atof(name.c_str() + eq + 1));
        name.resize(eq);
        for (int a = 0; a < 6; a++)
            if (name == kAxes[a] && value >= (a < 4 ? -1.0f : 0.0f) && value <= 1.0f)
                out.push_back({ uint32_t(frame), 0, uint32_t(frames), a, value });
    }
    return out;
}

void AutoPressApply(const std::vector<AutoPress>& script, uint32_t frame, XINPUT_GAMEPAD& g)
{
    for (auto& p : script)
    {
        if (frame < p.frame || frame >= p.frame + p.frames)
            continue;
        g.wButtons |= p.buttons;
        int16_t stick = int16_t(std::lround(p.value * 32767.0f));
        if (p.value < 0)
            stick = int16_t(std::lround(p.value * 32768.0f));
        switch (p.axis)
        {
        case 0: g.sThumbLX = stick; break;
        case 1: g.sThumbLY = stick; break;
        case 2: g.sThumbRX = stick; break;
        case 3: g.sThumbRY = stick; break;
        case 4: g.bLeftTrigger = uint8_t(std::lround(p.value * 255.0f)); break;
        case 5: g.bRightTrigger = uint8_t(std::lround(p.value * 255.0f)); break;
        }
    }
}

uint16_t AutoPressButtons(const std::vector<AutoPress>& script, uint32_t frame)
{
    XINPUT_GAMEPAD g{};
    AutoPressApply(script, frame, g);
    return g.wButtons;
}

static std::atomic<bool> g_weaponOut;
void SetWeaponOut(bool out) { g_weaponOut = out; }
bool WeaponOut() { return g_weaponOut; }

static std::atomic<int> g_quickRequest{ int(QuickRequest::None) };
void RequestQuick(QuickRequest request) { g_quickRequest = int(request); }
QuickRequest TakeQuickRequest() { return QuickRequest(g_quickRequest.exchange(int(QuickRequest::None))); }

void PollQuickKeys(bool (*down)(int vk))
{
    static bool wasSave = false, wasLoad = false;
    const KeyBindings kb = CurrentKeyBindings();
    auto held = [&](KeyAction a)
    {
        for (int vk : kb.keys[int(a)])
            if (down(vk))
                return true;
        return false;
    };
    const bool save = held(KeyAction::QuickSave), load = held(KeyAction::QuickLoad);
    if (save && !wasSave)
        RequestQuick(QuickRequest::Save);
    if (load && !wasLoad)
        RequestQuick(QuickRequest::Load);
    wasSave = save, wasLoad = load;
}

static std::atomic<bool> g_inputBlocked, g_waitRelease;
void SetInputBlocked(bool blocked)
{
    if (!blocked && g_inputBlocked)
        g_waitRelease = true; // the closing L3+R3 / Esc is still held
    g_inputBlocked = blocked;
}
bool InputBlocked() { return g_inputBlocked; }

void FilterMenuShortcut(XINPUT_GAMEPAD& g, bool escapeDown, bool& waitRelease)
{
    constexpr WORD thumbs = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
    if (waitRelease && (g.wButtons || escapeDown))
    {
        g = XINPUT_GAMEPAD{};
        return;
    }
    waitRelease = false;
    if ((g.wButtons & thumbs) == thumbs)
        g.wButtons &= ~thumbs;
}

#ifdef _WIN32
bool HostMouseButtonsLive(); // host_window.cpp
static bool KeyDown(int vk)
{
    const bool button = vk == VK_LBUTTON || vk == VK_RBUTTON || (vk >= VK_MBUTTON && vk <= VK_XBUTTON2);
    return (GetAsyncKeyState(vk) & 0x8000) != 0 && (!button || HostMouseButtonsLive());
}
#else
static bool KeyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
#endif

// SCDA_AUTOKEY=<frame>:<key>[:<frames>],...: scripted keys (keybinds.h names) through the [Keys]
// bindings, for end-to-end key tests. Held kAutoPressFrames unless <frames> is given.
struct AutoKey
{
    uint32_t frame, frames;
    int vk;
};
static std::vector<AutoKey> g_autoKeys;
static uint32_t g_autoKeyFrame;
static bool AutoKeyDown(int vk)
{
    for (const AutoKey& k : g_autoKeys)
        if (k.vk == vk && g_autoKeyFrame >= k.frame && g_autoKeyFrame < k.frame + k.frames)
            return true;
    return false;
}
static std::vector<AutoKey> ParseAutoKeys(const char* text)
{
    std::vector<AutoKey> out;
    std::string s = text ? text : "";
    for (size_t pos = 0; pos < s.size();)
    {
        size_t end = s.find(',', pos);
        if (end == std::string::npos)
            end = s.size();
        const std::string item = s.substr(pos, end - pos);
        pos = end + 1;
        const size_t c1 = item.find(':');
        if (c1 == std::string::npos)
            continue;
        const size_t c2 = item.find(':', c1 + 1);
        std::string name = item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
        for (auto& c : name)
            c = char(tolower((unsigned char)c));
        const int vk = KeyCodeFromName(name);
        const int frames = c2 == std::string::npos ? int(kAutoPressFrames) : atoi(item.c_str() + c2 + 1);
        if (vk && frames > 0)
            out.push_back({ uint32_t(atoi(item.c_str())), uint32_t(frames), vk });
    }
    return out;
}

#ifndef _WIN32
bool HostWindowFocused(); // platform host window (SDL3)
static bool GameWindowFocused() { return HostWindowFocused(); }
#else
static bool GameWindowFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
#endif

// XamInputGetState(UserIndex, Flags, X_INPUT_STATE*)
SCDA_IMPORT(XamInputGetState)
{
    uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    if ((user != 0 && user != 0xFF) || !out)
    {
        ctx.r3.u64 = kErrorDeviceNotConnected;
        return;
    }
    // SCDA_AUTOPRESS=<script> or @<file> holding the script (long soak scripts).
    static const std::vector<AutoPress> script = []
    {
        const char* env = getenv("SCDA_AUTOPRESS");
        if (env && env[0] == '@')
        {
            std::string text;
            if (FILE* f = fopen(env + 1, "rb"))
            {
                char buf[4096];
                for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
                    text.append(buf, n);
                fclose(f);
            }
            for (auto& c : text)
                if (c == '\n' || c == '\r')
                    c = ',';
            return ParseAutoPress(text.c_str());
        }
        return ParseAutoPress(env);
    }();
    static const InputSettings mouse = []
    {
        const auto path = SettingsPath();
        InputSettings s = LoadInputSettings(path);
        LoadKeyBindings();
        return s;
    }();
    XINPUT_GAMEPAD g{};
    PadKind kind = PadKind::None;
    // A scripted run ignores the physical pad as well, so A/B runs stay identical. [Input] Gamepad=0 ignores it always.
    bool connected = script.empty() && mouse.gamepad && PadGetState(g, &kind);
    // [Input] GamepadSensitivity: right stick (camera) scale. A stick resting inside the deadzone is left
    // alone, so drift scaled past the deadzone cannot turn the camera or lock out the mouse (StickIdle below).
    if (connected && mouse.gamepadSensitivity != 1.0f && !StickIdle(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE))
    {
        auto scale = [&](SHORT v) { return SHORT(std::clamp(float(v) * mouse.gamepadSensitivity, -32767.0f, 32767.0f)); };
        g.sThumbRX = scale(g.sThumbRX);
        g.sThumbRY = scale(g.sThumbRY);
    }
    const bool padActive = connected && (g.wButtons || g.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ||
        g.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD || !StickIdle(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) ||
        !StickIdle(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE));
    bool keyboardActive = false;
    int dx, dy, wheel;
    MouseTake(dx, dy, wheel); // drained every poll so unfocused motion never piles up
    // Issue #38: the wheel speed level applies only while Sam walks (WheelMode::Move: not paused, not at a
    // keypad, lock, computer or menu). Everywhere else WASD gets full deflection, so a low level cannot
    // leave it below a menu's or minigame's threshold.
    static int wheelLevel = int(std::size(kWheelMoveLevels)) - 1;
    const WheelMode mode = WheelModeNow();
    const bool manipulator = mouse.mouseLook && mouse.wheelMoveSpeed && mode == WheelMode::Manipulator;
    const bool wheelSpeed = mouse.mouseLook && mouse.wheelMoveSpeed && MouseLookLive() && !manipulator; // wheel picks the level
    const bool gameplay = wheelSpeed && mode == WheelMode::Move;                                         // the level applies
    SetKeyboardMoveScale(gameplay ? kWheelMoveLevels[wheelLevel] : 1.0f);
    // Issue #39: each time the mine assembly arm opens, its wheel level starts at stop.
    static int manipulatorLevel = 0;
    static bool wasManipulator = false;
    if (manipulator && !wasManipulator)
        manipulatorLevel = 0;
    wasManipulator = manipulator;
    // A scripted run ignores the keyboard and mouse, so typing elsewhere cannot leak into it.
    if (script.empty() && GameWindowFocused())
    {
        if (!InputBlocked())
            PollQuickKeys(KeyDown);
        XINPUT_GAMEPAD k = KeyboardGamepad(KeyDown);
        keyboardActive = k.wButtons || k.bLeftTrigger || k.bRightTrigger || k.sThumbLX || k.sThumbLY || k.sThumbRX || k.sThumbRY ||
            (mouse.mouseLook && (dx || dy || wheel));
        g.wButtons |= k.wButtons;
        g.bLeftTrigger |= k.bLeftTrigger;
        g.bRightTrigger |= k.bRightTrigger;
        if (!connected || StickIdle(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE))
            g.sThumbLX = k.sThumbLX, g.sThumbLY = k.sThumbLY;
        if (!connected || StickIdle(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE))
        {
            int16_t rx = 0, ry = 0;
            static const bool forceStick = getenv("SCDA_MOUSE_STICK") != nullptr; // A/B: old mapping
            if (mouse.mouseLook && mouse.mouseDirect && MouseLookLive() && !InputBlocked() && !forceStick)
            {
                float ax, ay;
                MouseToLook(dx, dy, mouse.mouseSensitivity, mouse.mouseInvertY, ax, ay);
                MouseLookAdd(ax, ay);
            }
            else if (mouse.mouseLook)
                MouseToStick(dx, dy, mouse.mouseSensitivity, mouse.mouseInvertY, rx, ry);
            g.sThumbRX = rx ? rx : k.sThumbRX;
            g.sThumbRY = ry ? ry : k.sThumbRY;
        }
        // Issue #35: in gameplay (direct mouse path live) the wheel sets the keyboard move speed;
        // elsewhere (menus) it scrolls with the d-pad.
        if (manipulator)
        {
            if (wheel)
            {
                manipulatorLevel = ManipulatorLevelStep(manipulatorLevel, wheel);
                RuntimeLog("[input] manipulator level %d\n", manipulatorLevel);
            }
            uint8_t lt, rt;
            ManipulatorTriggers(manipulatorLevel, lt, rt);
            g.bLeftTrigger = std::max(g.bLeftTrigger, lt);
            g.bRightTrigger = std::max(g.bRightTrigger, rt);
        }
        else if (wheelSpeed && wheel)
        {
            wheelLevel = WheelMoveLevelStep(wheelLevel, wheel);
            if (gameplay)
                SetKeyboardMoveScale(kWheelMoveLevels[wheelLevel]);
            RuntimeLog("[input] wheel move speed %d/%d\n", wheelLevel + 1, int(std::size(kWheelMoveLevels)));
        }
        else if (mouse.mouseLook && wheel)
            g.wButtons |= wheel > 0 ? XINPUT_GAMEPAD_DPAD_UP : XINPUT_GAMEPAD_DPAD_DOWN;
    }
    PromptNoteInput(kind, padActive, keyboardActive);
    if (InputBlocked())
        g = XINPUT_GAMEPAD{};
    else
    {
        bool wait = g_waitRelease;
        FilterMenuShortcut(g, script.empty() && GameWindowFocused() && KeyDown(VK_ESCAPE), wait);
        g_waitRelease = wait;
    }
    AutoPressApply(script, uint32_t(Frames().FramesEnded()), g);
    static const bool autoKeys = [] { g_autoKeys = ParseAutoKeys(getenv("SCDA_AUTOKEY")); return !g_autoKeys.empty(); }();
    if (autoKeys)
    {
        g_autoKeyFrame = uint32_t(Frames().FramesEnded());
        PollQuickKeys(AutoKeyDown);
        const XINPUT_GAMEPAD k = KeyboardGamepad(AutoKeyDown);
        g.wButtons |= k.wButtons;
        g.bLeftTrigger = std::max(g.bLeftTrigger, k.bLeftTrigger);
        g.bRightTrigger = std::max(g.bRightTrigger, k.bRightTrigger);
        if (k.sThumbLX || k.sThumbLY)
            g.sThumbLX = k.sThumbLX, g.sThumbLY = k.sThumbLY;
        if (k.sThumbRX || k.sThumbRY)
            g.sThumbRX = k.sThumbRX, g.sThumbRY = k.sThumbRY;
    }
    // SCDA_TRACE_INPUT=1: every poll (frame, host thread, mouse delta, foreground, sticks/buttons).
    static const bool trace = getenv("SCDA_TRACE_INPUT") != nullptr;
    if (trace)
        RuntimeLog("[input] frame %llu tid %lu dx %d dy %d wheel %d fg %d btn %04x rx %d ry %d lx %d ly %d live %d\n",
            (unsigned long long)Frames().FramesEnded(), GetCurrentThreadId(), dx, dy, wheel, int(GameWindowFocused()),
            g.wButtons, g.sThumbRX, g.sThumbRY, g.sThumbLX, g.sThumbLY, int(gameplay) + 2 * int(manipulator));
    // The packet number changes whenever the state does.
    static std::mutex m;
    static XINPUT_GAMEPAD last{};
    static uint32_t packet = 1;
    {
        std::lock_guard lock(m);
        if (memcmp(&g, &last, sizeof(g)))
        {
            last = g;
            packet++;
        }
        StoreInputState(out, packet, g);
    }
    ctx.r3.u64 = kErrorSuccess;
}

// XamInputGetCapabilities(UserIndex, Flags, X_INPUT_CAPABILITIES*): a standard gamepad.
SCDA_IMPORT(XamInputGetCapabilities)
{
    uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    if ((user != 0 && user != 0xFF) || !out)
    {
        ctx.r3.u64 = kErrorDeviceNotConnected;
        return;
    }
    // Type @0, SubType @1, Flags @2, Gamepad @4 (12 bytes), Vibration @16: every control present.
    memset(g_base + out, 0xFF, 20);
    g_base[out + 0] = 1; // XINPUT_DEVTYPE_GAMEPAD
    g_base[out + 1] = 1; // XINPUT_DEVSUBTYPE_GAMEPAD
    GuestStore16(out + 2, 0);
    ctx.r3.u64 = kErrorSuccess;
}

// XamInputSetState(UserIndex, Flags, X_INPUT_VIBRATION*)
SCDA_IMPORT(XamInputSetState)
{
    uint32_t user = ctx.r3.u32, in = ctx.r5.u32;
    if ((user != 0 && user != 0xFF) || !in)
    {
        ctx.r3.u64 = kErrorDeviceNotConnected;
        return;
    }
    const uint16_t low = GuestLoad16(in), high = GuestLoad16(in + 2);
    static bool logged;
    if ((low || high) && !logged)
    {
        logged = true;
        RuntimeLog("[input] first vibration %u/%u\n", low, high);
    }
    PadSetVibration(low, high);
    ctx.r3.u64 = kErrorSuccess;
}

// XamUserGetSigninState(UserIndex): 1 = signed in locally.
SCDA_IMPORT(XamUserGetSigninState)
{
    ctx.r3.u64 = ctx.r3.u32 == 0 ? 1 : 0;
}

// XamUserGetXUID(UserIndex, TypeMask, u64* Xuid)
SCDA_IMPORT(XamUserGetXUID)
{
    if (ctx.r3.u32 != 0)
    {
        ctx.r3.u64 = kErrorNoSuchUser;
        return;
    }
    if (ctx.r5.u32)
        GuestStore64(ctx.r5.u32, kLocalXuid);
    ctx.r3.u64 = kErrorSuccess;
}
