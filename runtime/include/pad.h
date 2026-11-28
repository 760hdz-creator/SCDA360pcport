// Host controller behind guest pad 0: XInput pad 0 when connected (Xbox pads, Steam Input /
// DS4Windows virtual pads), else the first SDL3 gamepad (DualShock 4, DualSense, Switch Pro, ...)
// mapped to the Xbox 360 layout. Built without SDL3 (external/SDL missing): XInput only.
#pragma once
#ifdef _WIN32
#include <windows.h>
#include <xinput.h>
#else
#include <platform/win32_compat.h>
// xinput.h subset (same layout and bits).
struct XINPUT_GAMEPAD
{
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY;
};
#define XINPUT_GAMEPAD_DPAD_UP 0x0001
#define XINPUT_GAMEPAD_DPAD_DOWN 0x0002
#define XINPUT_GAMEPAD_DPAD_LEFT 0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT 0x0008
#define XINPUT_GAMEPAD_START 0x0010
#define XINPUT_GAMEPAD_BACK 0x0020
#define XINPUT_GAMEPAD_LEFT_THUMB 0x0040
#define XINPUT_GAMEPAD_RIGHT_THUMB 0x0080
#define XINPUT_GAMEPAD_LEFT_SHOULDER 0x0100
#define XINPUT_GAMEPAD_RIGHT_SHOULDER 0x0200
#define XINPUT_GAMEPAD_A 0x1000
#define XINPUT_GAMEPAD_B 0x2000
#define XINPUT_GAMEPAD_X 0x4000
#define XINPUT_GAMEPAD_Y 0x8000
#define XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE 7849
#define XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE 8689
#define XINPUT_GAMEPAD_TRIGGER_THRESHOLD 30
#endif
#include <cstdint>

// Which pad answered: its button prompts (prompts.h).
enum class PadKind { None, Xbox, PS4, PS5 };
// Current state of the pad; false (and an idle g) when none is connected. Thread-safe.
bool PadGetState(XINPUT_GAMEPAD& g, PadKind* kind = nullptr);
// Motor speeds (0..65535) held until changed, as XInputSetState. Thread-safe.
void PadSetVibration(uint16_t low, uint16_t high);

// SDL gamepad state -> XINPUT_GAMEPAD. buttons[SDL_GAMEPAD_BUTTON_COUNT] and
// axes[SDL_GAMEPAD_AXIS_COUNT] are indexed by SDL_GamepadButton / SDL_GamepadAxis. Positional
// face buttons (south A, east B, west X, north Y); Share/Create and the touchpad click are Back,
// Options Start; stick Y flips to up-positive; triggers 0..32767 -> 0..255.
XINPUT_GAMEPAD PadFromSdl(const bool* buttons, const int16_t* axes);
