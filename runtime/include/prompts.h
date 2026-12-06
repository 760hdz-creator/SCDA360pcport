// In-game button prompts for the device in use. The title draws its prompts from 64x64 / 32x32
// DXT5 icon textures (menu.lin \Textures\Common\button_*.dds, btn_opsat_*.dds); the renderer knows
// them by BlockLinearHash (table: src/prompts_table.inc, tools/prompts/icon_hashes.py) and swaps
// in PlayStation or keyboard/mouse icons drawn here. Xbox keeps the game's own.
#pragma once
#include <cstdint>
#include <vector>
#include <pad.h>

enum class PromptStyle { Xbox, PS4, PS5, Keyboard };

// [Input] ButtonPrompts=Auto|Xbox|PlayStation|Keyboard (Auto: the device last used).
enum class PromptSetting { Auto, Xbox, PlayStation, Keyboard };
PromptSetting ParsePromptSetting(const char* value); // unknown -> Auto

// Auto: a keyboard/mouse input picks Keyboard, a pad input the pad's style; before any input, a
// connected pad, else Keyboard. A fixed setting wins; PlayStation means PS4 only for a DualShock 4
// (last PS pad seen), else PS5.
struct PromptTracker
{
    int last = -1;               // PromptStyle of the last input, -1 none yet
    PadKind lastPs = PadKind::None;
    void Note(PadKind pad, bool padActive, bool keyboardActive);
    PromptStyle Style(PromptSetting setting, PadKind connected) const;
};

// The runtime's tracker (XamInputGetState feeds it; the renderer reads it). Thread-safe.
void PromptNoteInput(PadKind pad, bool padActive, bool keyboardActive);
PromptStyle CurrentPromptStyle();

// Icon index for a texture's BlockLinearHash and size, -1 when it is not a prompt icon.
int PromptIconIndex(uint64_t blockHash, uint32_t width, uint32_t height);
const char* PromptIconName(int index);
// Redraws icon `index` for `style` over width*height RGBA8 texels (R in the low byte, straight
// alpha). False (texels untouched) for Xbox.
bool PromptRedraw(int index, PromptStyle style, std::vector<uint32_t>& texels, uint32_t width, uint32_t height);
// SCDA_PROMPT_SHEET=<file.ppm> (main): every icon, PS4 / PS5 / keyboard rows, on grey; compares the
// Windows (GDI+) and Linux (gdiplus_lite.h) drawing.
bool PromptWriteSheet(const char* path);
// Loading-screen strip Screens\<lang>\Continue.bmp has its A button baked in: redraw it for
// `style` in place (whole BMP file bytes). False (untouched) for Xbox or an unknown layout.
bool PromptPatchContinueBmp(std::vector<uint8_t>& file, PromptStyle style);
// Screens\<lang>\{LOADING,SAVING,DELETING,RETRIEVING}DATA.raw (500x311 x3 planar R/G/B, 8-bit)
// bake in "don't turn off your Xbox 360 console": redraw the body text to say PC, in place.
// `lang` is the folder (int/fra/deu/esp/ita/jap), `name` the file name. False (untouched) for
// any other file, an unknown language, or a layout we do not know. Applies to every prompt style.
bool PromptPatchConsoleDialog(std::vector<uint8_t>& file, const char* lang, const char* name);
