// Linux build, step 2 (headless boot, docs/linux_plan.md): entry points of the parts not ported
// yet. Each one is replaced by the real Linux implementation as that part lands:
//   window + keyboard   -> SDL3 host window (HostWindowStart, HostWindowFocused, GetAsyncKeyState)
//   gamepad             -> pad.cpp on SDL3 (PadGetState, PadSetVibration)
//   button prompts      -> prompts.cpp without GDI+ (Prompt*)
//   profiler / watch    -> profiler.cpp (Windows thread sampling; may stay Windows-only)
#ifndef _WIN32
#include <cstdint>
#include <vector>
#include <pad.h>
#include <prompts.h>
#include <runtime.h>

bool PadGetState(XINPUT_GAMEPAD& g, PadKind* kind)
{
    g = {};
    if (kind)
        *kind = PadKind::None;
    return false;
}

void PadSetVibration(uint16_t, uint16_t) {}

void PromptNoteInput(PadKind, bool, bool) {}
PromptStyle CurrentPromptStyle() { return PromptStyle::Xbox; }
bool PromptPatchContinueBmp(std::vector<uint8_t>&, PromptStyle) { return false; }
bool PromptPatchConsoleDialog(std::vector<uint8_t>&, const char*, const char*) { return false; }
int PromptIconIndex(uint64_t, uint32_t, uint32_t) { return -1; }
const char* PromptIconName(int) { return ""; }
bool PromptRedraw(int, PromptStyle, std::vector<uint32_t>&, uint32_t, uint32_t) { return false; }

void OverlayRequestOpen() {} // shortcut: no F1 menu on Linux yet
void ProfilerStart() {}
void WatchStart() {}
#endif
