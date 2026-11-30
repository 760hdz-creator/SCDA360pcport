// Keyboard/mouse -> gamepad bindings ([Keys] in settings.ini, GitLab issue #1; PC-style defaults and
// the F1 > Controls tab: GitHub issue #1). Each action takes one or more keys, comma-separated:
// "Jump=Space". Key names: A-Z, 0-9, F2-F24 (F1 opens the menu), Space Enter Escape Tab Backspace
// Shift LShift RShift Ctrl LCtrl RCtrl Alt LAlt RAlt CapsLock Up Down Left Right Insert Delete Home
// End PageUp PageDown Numpad0-Numpad9 NumpadDecimal NumpadPlus NumpadMinus NumpadStar NumpadSlash
// Semicolon Equals Comma Minus Period Slash Backquote LBracket Backslash RBracket Quote, Mouse1
// (left) Mouse2 (right) Mouse3 (middle) Mouse4 Mouse5, None (unbound). Unknown names are ignored;
// an action left out keeps its default, minus any key the file gives to another action.
// Actions, by pad name or the game's name for that button (Common.lin controller page Mode0/Mode2):
// A=Action, B=Posture, X=Equip, Y=Jump, Start=Pause, Back=OPSAT, Up=WaveVision, Down=Whistle,
// Left=NightVision, Right=ThermalVision, LB=QuickOPSAT, RB=Inventory, LS=Shoulder, RS=Zoom,
// LT=AltFire, RT=Fire; MoveForward MoveBack MoveLeft MoveRight (left stick), LookUp LookDown
// LookLeft LookRight (right stick), Walk (held: the left stick at [Input] WalkSpeed, 0.1..1),
// Reload (A with a weapon out only), QuickSave, QuickLoad.
#pragma once
#include <string>
#include <utility>
#include <vector>

enum class KeyAction
{
    A, B, X, Y, Start, Back, Up, Down, Left, Right, LB, RB, LS, RS, LT, RT,
    MoveForward, MoveBack, MoveLeft, MoveRight, LookUp, LookDown, LookLeft, LookRight, Walk,
    Reload,    // A, only while a weapon is out (on foot A is Action)
    QuickSave, // the game's QuickSaveGame (pause menu QUICK SAVE)
    QuickLoad, // loads that quick save
    Count
};

struct KeyBindings
{
    std::vector<int> keys[int(KeyAction::Count)]; // virtual-key codes per action
    float walkSpeed = 0.5f;
};

KeyBindings DefaultKeyBindings();
// Defaults overridden by [Keys] key=value pairs (lowercased, as settings.cpp reads them). A key the
// file binds to one action is taken off every action the file leaves at its default.
KeyBindings ParseKeyBindings(const std::vector<std::pair<std::string, std::string>>& keys, float walkSpeed);
int KeyCodeFromName(const std::string& lowercaseName); // 0 when unknown ("none" too)
std::string KeyNameFromCode(int vk);                    // the [Keys] name ("Space", "Mouse1"); empty when it has none
std::string KeyListValue(const std::vector<int>& vks);  // "Enter,F,R" or "None"
const char* KeyActionName(KeyAction action);            // the [Keys] name the menu writes ("Jump")
const char* KeyActionPadName(KeyAction action);         // the older [Keys] name ("Y"), still read
const char* KeyActionLabel(KeyAction action);           // what it does in game ("Jump / climb")
// The bindings KeyboardGamepad uses (defaults until set). Any thread; returns a copy.
void SetKeyBindings(const KeyBindings& bindings);
KeyBindings CurrentKeyBindings();
// Bumped by every SetKeyBindings (keyboard prompt icons redraw when it changes).
unsigned KeyBindingsVersion();
// settings.ini [Keys] + [Input] WalkSpeed -> SetKeyBindings (first input poll, and the menu after a change).
void LoadKeyBindings();
