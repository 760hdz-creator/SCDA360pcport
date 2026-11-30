#include <platform/win32_compat.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <keybinds.h>
#include <settings.h>

namespace {

struct ActionInfo
{
    const char* pad;   // older [Keys] name
    const char* name;  // [Keys] name the menu writes
    const char* label; // what the button does (Common.lin controller page: Mode0 on foot / Mode2 weapon out)
};
const ActionInfo kActions[] = {
    { "A", "Action", "Action / Reload" },
    { "B", "Posture", "Crouch / Stand" },
    { "X", "Equip", "Equip / Unequip" },
    { "Y", "Jump", "Jump / Climb" },
    { "Start", "Pause", "Pause menu" },
    { "Back", "OPSAT", "OPSAT" },
    { "Up", "WaveVision", "Wave vision" },
    { "Down", "Whistle", "Whistle" },
    { "Left", "NightVision", "Night vision" },
    { "Right", "ThermalVision", "Thermal vision" },
    { "LB", "QuickOPSAT", "Quick OPSAT" },
    { "RB", "Inventory", "Switch weapon / Inventory (hold)" },
    { "LS", "Shoulder", "Back to wall / Switch shoulder" },
    { "RS", "Zoom", "Zoom / Scope" },
    { "LT", "AltFire", "Alt fire / Knock out" },
    { "RT", "Fire", "Fire / Knife kill" },
    { "MoveForward", "MoveForward", "Move forward" },
    { "MoveBack", "MoveBack", "Move back" },
    { "MoveLeft", "MoveLeft", "Move left" },
    { "MoveRight", "MoveRight", "Move right" },
    { "LookUp", "LookUp", "Look up" },
    { "LookDown", "LookDown", "Look down" },
    { "LookLeft", "LookLeft", "Look left" },
    { "LookRight", "LookRight", "Look right" },
    { "Walk", "Walk", "Walk slowly (hold)" },
    { "Reload", "Reload", "Reload (weapon out)" },
    { "QuickSave", "QuickSave", "Quick save" },
    { "QuickLoad", "QuickLoad", "Quick load" },
};
static_assert(sizeof(kActions) / sizeof(kActions[0]) == size_t(KeyAction::Count));

// Name <-> code. The first entry for a code is the name written back; later ones only parse.
const struct { const char* name; int vk; } kKeyNames[] = {
    { "Space", VK_SPACE }, { "Enter", VK_RETURN }, { "Escape", VK_ESCAPE }, { "Tab", VK_TAB }, { "Backspace", VK_BACK },
    { "Shift", VK_SHIFT }, { "LShift", VK_LSHIFT }, { "RShift", VK_RSHIFT },
    { "Ctrl", VK_CONTROL }, { "LCtrl", VK_LCONTROL }, { "RCtrl", VK_RCONTROL },
    { "Alt", VK_MENU }, { "LAlt", VK_LMENU }, { "RAlt", VK_RMENU }, { "CapsLock", VK_CAPITAL },
    { "Up", VK_UP }, { "Down", VK_DOWN }, { "Left", VK_LEFT }, { "Right", VK_RIGHT },
    { "Insert", VK_INSERT }, { "Delete", VK_DELETE }, { "Home", VK_HOME }, { "End", VK_END },
    { "PageUp", VK_PRIOR }, { "PageDown", VK_NEXT },
    { "NumpadDecimal", VK_DECIMAL }, { "NumpadPlus", VK_ADD }, { "NumpadMinus", VK_SUBTRACT },
    { "NumpadStar", VK_MULTIPLY }, { "NumpadSlash", VK_DIVIDE },
    { "Semicolon", VK_OEM_1 }, { "Equals", VK_OEM_PLUS }, { "Comma", VK_OEM_COMMA }, { "Minus", VK_OEM_MINUS },
    { "Period", VK_OEM_PERIOD }, { "Slash", VK_OEM_2 }, { "Backquote", VK_OEM_3 }, { "LBracket", VK_OEM_4 },
    { "Backslash", VK_OEM_5 }, { "RBracket", VK_OEM_6 }, { "Quote", VK_OEM_7 },
    { "Mouse1", VK_LBUTTON }, { "Mouse2", VK_RBUTTON }, { "Mouse3", VK_MBUTTON }, { "Mouse4", VK_XBUTTON1 }, { "Mouse5", VK_XBUTTON2 },
    { "return", VK_RETURN }, { "esc", VK_ESCAPE }, { "control", VK_CONTROL },
    { "lmb", VK_LBUTTON }, { "rmb", VK_RBUTTON }, { "mmb", VK_MBUTTON },
};

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(tolower(c)); });
    return s;
}

std::mutex g_lock;
KeyBindings g_bindings = DefaultKeyBindings();
std::atomic<unsigned> g_version{ 0 };

} // namespace

// PC version layout (manual: Solo controls) with GitHub issue #1's changes: OPSAT Tab/O, Jump Space,
// Action F, Zoom Z, Quick OPSAT Shift/M, Posture C. Each PC key goes to the pad input that does the
// same thing on the 360 (Common.lin Mode0/Mode2). Arrows stay on the d-pad (menus).
KeyBindings DefaultKeyBindings()
{
    KeyBindings b;
    auto set = [&](KeyAction a, std::initializer_list<int> vks) { b.keys[int(a)] = vks; };
    set(KeyAction::A, { 'F', VK_RETURN });                 // Action; Reload with a weapon out
    set(KeyAction::B, { 'C', VK_BACK, VK_INSERT, VK_NUMPAD0 }); // Posture; back in menus
    set(KeyAction::X, { 'E', VK_MBUTTON });                 // Equip / use
    set(KeyAction::Y, { VK_SPACE });                        // Jump
    set(KeyAction::Start, { VK_ESCAPE });
    set(KeyAction::Back, { VK_TAB, 'O' });                  // OPSAT
    set(KeyAction::Up, { VK_UP, '4' });                     // Wave vision
    set(KeyAction::Down, { VK_DOWN, 'X', VK_DELETE, VK_DECIMAL }); // Whistle
    set(KeyAction::Left, { VK_LEFT, '2' });                 // Night vision
    set(KeyAction::Right, { VK_RIGHT, '3' });               // Thermal vision
    set(KeyAction::LB, { VK_SHIFT, 'M' });                  // Quick OPSAT
    set(KeyAction::RB, { VK_CONTROL });                     // Switch weapon / inventory (hold)
    set(KeyAction::LS, { 'Q' });                            // Back to wall / switch shoulder
    set(KeyAction::RS, { 'Z', '1' });                       // Zoom / scope
    set(KeyAction::LT, { VK_RBUTTON });                     // Alt fire / knock out
    set(KeyAction::RT, { VK_LBUTTON });                     // Fire / knife kill
    set(KeyAction::MoveForward, { 'W', VK_NUMPAD0 + 8 });
    set(KeyAction::MoveBack, { 'S', VK_NUMPAD0 + 2 });
    set(KeyAction::MoveLeft, { 'A', VK_NUMPAD0 + 4 });
    set(KeyAction::MoveRight, { 'D', VK_NUMPAD0 + 6 });
    set(KeyAction::LookUp, { 'I' });
    set(KeyAction::LookDown, { 'K' });
    set(KeyAction::LookLeft, { 'J' });
    set(KeyAction::LookRight, { 'L' });
    set(KeyAction::Walk, { VK_CAPITAL });
    set(KeyAction::Reload, { 'R' });
    set(KeyAction::QuickSave, { VK_F1 + 4 }); // F5
    set(KeyAction::QuickLoad, { VK_F1 + 7 }); // F8
    return b;
}

int KeyCodeFromName(const std::string& n)
{
    if (n.size() == 1 && (isalpha((unsigned char)n[0]) || isdigit((unsigned char)n[0])))
        return toupper((unsigned char)n[0]);
    if (n.size() >= 2 && n[0] == 'f' && isdigit((unsigned char)n[1]))
    {
        const int f = atoi(n.c_str() + 1);
        return f >= 2 && f <= 24 ? VK_F1 + f - 1 : 0; // F1 is the menu key
    }
    if (n.rfind("numpad", 0) == 0 && n.size() == 7 && isdigit((unsigned char)n[6]))
        return VK_NUMPAD0 + (n[6] - '0');
    for (auto& k : kKeyNames)
        if (n == Lower(k.name))
            return k.vk;
    return 0;
}

std::string KeyNameFromCode(int vk)
{
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        return std::string(1, char(vk));
    if (vk > VK_F1 && vk <= VK_F1 + 23)
        return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9)
        return "Numpad" + std::to_string(vk - VK_NUMPAD0);
    for (auto& k : kKeyNames)
        if (k.vk == vk)
            return k.name;
    return {};
}

std::string KeyListValue(const std::vector<int>& vks)
{
    std::string out;
    for (int vk : vks)
        if (std::string n = KeyNameFromCode(vk); !n.empty())
            out += (out.empty() ? "" : ",") + n;
    return out.empty() ? "None" : out;
}

const char* KeyActionName(KeyAction action) { return kActions[int(action)].name; }
const char* KeyActionPadName(KeyAction action) { return kActions[int(action)].pad; }
const char* KeyActionLabel(KeyAction action) { return kActions[int(action)].label; }

KeyBindings ParseKeyBindings(const std::vector<std::pair<std::string, std::string>>& keys, float walkSpeed)
{
    KeyBindings b = DefaultKeyBindings();
    if (walkSpeed >= 0.1f && walkSpeed <= 1.0f)
        b.walkSpeed = walkSpeed;
    bool fromFile[int(KeyAction::Count)] = {};
    for (auto& [key, value] : keys)
        for (int a = 0; a < int(KeyAction::Count); a++)
        {
            // Lines that only restate the old (v0.1.6-v0.1.22) defaults, as the README sample had them,
            // keep the new defaults: A=Enter,Space would otherwise take Space from Jump.
            std::string plain = Lower(value);
            plain.erase(std::remove_if(plain.begin(), plain.end(), [](unsigned char c) { return isspace(c); }), plain.end());
            if ((key == "a" && plain == "enter,space") || (key == "walk" && plain == "shift"))
                break;
            if (key != Lower(kActions[a].pad) && key != Lower(kActions[a].name))
                continue;
            std::vector<int> vks;
            bool any = false;
            for (size_t p = 0; p <= value.size();)
            {
                size_t comma = value.find(',', p);
                if (comma == std::string::npos)
                    comma = value.size();
                std::string token = value.substr(p, comma - p);
                token.erase(std::remove_if(token.begin(), token.end(), [](unsigned char c) { return isspace(c); }), token.end());
                token = Lower(token);
                if (token == "none")
                    any = true;
                else if (const int vk = KeyCodeFromName(token))
                    vks.push_back(vk), any = true;
                p = comma + 1;
            }
            if (any) // "None" unbinds; only unknown names keeps the default
                b.keys[a] = vks, fromFile[a] = true;
        }
    // A key the file gives to an action leaves the defaults (old files: A=Enter,Space must not jump too).
    for (int a = 0; a < int(KeyAction::Count); a++)
    {
        if (fromFile[a])
            continue;
        auto& list = b.keys[a];
        list.erase(std::remove_if(list.begin(), list.end(), [&](int vk)
        {
            for (int o = 0; o < int(KeyAction::Count); o++)
                if (fromFile[o] && std::find(b.keys[o].begin(), b.keys[o].end(), vk) != b.keys[o].end())
                    return true;
            return false;
        }), list.end());
    }
    return b;
}

void SetKeyBindings(const KeyBindings& bindings)
{
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_bindings = bindings;
    }
    g_version++;
}

KeyBindings CurrentKeyBindings()
{
    std::lock_guard<std::mutex> lock(g_lock);
    return g_bindings;
}

unsigned KeyBindingsVersion() { return g_version; }

void LoadKeyBindings()
{
    const auto path = SettingsPath();
    SetKeyBindings(ParseKeyBindings(LoadSettingsSection(path, "keys"), LoadInputSettings(path).walkSpeed));
}
