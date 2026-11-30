#include "check.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <gpu/draw_state.h>
#include <keybinds.h>
#include <prompts.h>
#include <platform/win32_compat.h>
#include <settings.h>

static uint64_t Fnv(const uint8_t* p, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// The icon hash is FNV-1a over the DDS-order blocks, whatever the guest tiling and 8-in-16 endian.
TEST(block_linear_hash_ignores_tiling_and_endian)
{
    constexpr uint32_t kBlocks = 16; // 64x64 DXT5 = 16x16 blocks of 16 bytes
    std::vector<uint8_t> dds(kBlocks * kBlocks * 16);
    for (size_t i = 0; i < dds.size(); i++)
        dds[i] = uint8_t(i * 131 + (i >> 7));
    std::vector<uint8_t> guest(32 * 32 * 16); // tiled storage is 32x32 blocks
    for (uint32_t by = 0; by < kBlocks; by++)
        for (uint32_t bx = 0; bx < kBlocks; bx++)
        {
            uint8_t* dst = &guest[size_t(TiledTexelIndex(bx, by, kBlocks, 4)) * 16];
            const uint8_t* src = &dds[(size_t(by) * kBlocks + bx) * 16];
            for (int i = 0; i < 16; i += 2) // guest is 8-in-16 swapped
                dst[i] = src[i + 1], dst[i + 1] = src[i];
        }
    TextureFetch t;
    t.valid = t.tiled = true;
    t.format = 20, t.endian = 1, t.width = t.height = t.pitch = 64;
    CHECK_EQ(BlockLinearHash(t, guest.data()), Fnv(dds.data(), dds.size()));
    t.format = 6; // not DXT
    CHECK_EQ(BlockLinearHash(t, guest.data()), 0ull);
}

TEST(prompt_setting_parsed)
{
    CHECK(ParsePromptSetting("PlayStation") == PromptSetting::PlayStation);
    CHECK(ParsePromptSetting("keyboard") == PromptSetting::Keyboard);
    CHECK(ParsePromptSetting("XBOX") == PromptSetting::Xbox);
    CHECK(ParsePromptSetting("Auto") == PromptSetting::Auto);
    CHECK(ParsePromptSetting("junk") == PromptSetting::Auto);
    CHECK(ParsePromptSetting(nullptr) == PromptSetting::Auto);
}

// Auto follows the last device used; before any input, the connected pad, else the keyboard.
TEST(prompt_style_follows_last_device)
{
    PromptTracker t;
    CHECK(t.Style(PromptSetting::Auto, PadKind::None) == PromptStyle::Keyboard);
    CHECK(t.Style(PromptSetting::Auto, PadKind::PS5) == PromptStyle::PS5);
    t.Note(PadKind::PS5, false, false); // idle pad: no choice yet
    CHECK(t.last == -1);
    t.Note(PadKind::PS5, false, true);
    CHECK(t.Style(PromptSetting::Auto, PadKind::PS5) == PromptStyle::Keyboard);
    t.Note(PadKind::PS4, true, false);
    CHECK(t.Style(PromptSetting::Auto, PadKind::PS4) == PromptStyle::PS4);
    t.Note(PadKind::Xbox, true, false);
    CHECK(t.Style(PromptSetting::Auto, PadKind::Xbox) == PromptStyle::Xbox);
    t.Note(PadKind::None, true, false); // no pad: nothing to pick
    CHECK(t.Style(PromptSetting::Auto, PadKind::None) == PromptStyle::Xbox);
    // Fixed settings; PlayStation is PS4 only after a DualShock 4.
    CHECK(t.Style(PromptSetting::Keyboard, PadKind::Xbox) == PromptStyle::Keyboard);
    CHECK(t.Style(PromptSetting::Xbox, PadKind::PS4) == PromptStyle::Xbox);
    CHECK(t.Style(PromptSetting::PlayStation, PadKind::Xbox) == PromptStyle::PS4);
    PromptTracker fresh;
    CHECK(fresh.Style(PromptSetting::PlayStation, PadKind::None) == PromptStyle::PS5);
}

// Every table icon draws something for PlayStation and keyboard; Xbox keeps the game's texels.
TEST(prompt_icons_redraw)
{
    CHECK_EQ(PromptIconIndex(0x1234, 64, 64), -1);
    for (int i = 0; i < 64; i++)
    {
        const std::string name = PromptIconName(i);
        if (name == "?")
            break;
        const uint32_t size = name.rfind("btn_opsat_", 0) == 0 ? 32 : 64;
        for (PromptStyle s : { PromptStyle::Xbox, PromptStyle::PS4, PromptStyle::PS5, PromptStyle::Keyboard })
        {
            std::vector<uint32_t> texels(size * size, 0x12345678);
            const bool drawn = PromptRedraw(i, s, texels, size, size);
            CHECK(drawn == (s != PromptStyle::Xbox));
            // SCDA_DUMP_PROMPTS=<dir>: each drawn icon as <name>_<style>.rgba (RGBA8, size x size), for review.
            if (const char* dir = getenv("SCDA_DUMP_PROMPTS"); dir && drawn)
                if (FILE* f = fopen((std::string(dir) + "/" + name + "_" + std::to_string(int(s)) + ".rgba").c_str(), "wb"))
                {
                    fwrite(texels.data(), 4, texels.size(), f);
                    fclose(f);
                }
            uint32_t opaque = 0, clear = 0;
            for (uint32_t p : texels)
                opaque += (p >> 24) > 200, clear += (p >> 24) == 0;
            if (drawn && (opaque < size * size / 10 || clear < size * 2))
            {
                printf("icon %s style %d: opaque %u clear %u\n", name.c_str(), int(s), opaque, clear);
                CHECK(false);
            }
        }
    }
    CHECK(std::string(PromptIconName(0)) == "button_a");
}

// Keyboard icons follow the bindings: unbound (-), keys on the triggers (pair), a mouse side button on a
// face button, a long name in a half-width bumper cap.
TEST(prompt_keyboard_icons_follow_bindings)
{
    KeyBindings b = DefaultKeyBindings();
    b.keys[int(KeyAction::A)].clear();
    b.keys[int(KeyAction::LT)] = { 'G' };
    b.keys[int(KeyAction::RT)] = { 'H' };
    b.keys[int(KeyAction::B)] = { VK_XBUTTON1 };
    b.keys[int(KeyAction::LB)] = { VK_DECIMAL };
    b.keys[int(KeyAction::Left)] = { VK_LEFT };
    SetKeyBindings(b);
    for (int i = 0; std::string(PromptIconName(i)) != "?"; i++)
    {
        const std::string name = PromptIconName(i);
        const uint32_t size = name.rfind("btn_opsat_", 0) == 0 ? 32 : 64;
        std::vector<uint32_t> texels(size * size, 0);
        CHECK(PromptRedraw(i, PromptStyle::Keyboard, texels, size, size));
        uint32_t opaque = 0;
        for (uint32_t p : texels)
            opaque += (p >> 24) > 200;
        CHECK(opaque > size * size / 10);
    }
    SetKeyBindings(DefaultKeyBindings());
}

// Loading-screen Continue.bmp: the baked green A disc is replaced, the rest of the strip kept.
TEST(prompt_continue_bmp_patched)
{
    constexpr uint32_t w = 1280, h = 95, stride = w * 3, offset = 54;
    std::vector<uint8_t> bmp(offset + stride * h, 0x10);
    auto put32 = [&](size_t o, uint32_t v) { memcpy(&bmp[o], &v, 4); };
    bmp[0] = 'B', bmp[1] = 'M';
    put32(10, offset), put32(14, 40), put32(18, w), put32(22, h), put32(30, 0);
    bmp[26] = 1, bmp[27] = 0, bmp[28] = 24, bmp[29] = 0;
    auto px = [&](int x, int y) { return &bmp[offset + stride * size_t(h - 1 - y) + size_t(x) * 3]; };
    for (int y = 18; y <= 52; y++)
        for (int x = 84; x <= 118; x++)
            if ((x - 101) * (x - 101) + (y - 35) * (y - 35) <= 17 * 17)
                px(x, y)[0] = 0x20, px(x, y)[1] = 0xD0, px(x, y)[2] = 0x20; // green (BGR)
    std::vector<uint8_t> xbox = bmp;
    CHECK(!PromptPatchContinueBmp(xbox, PromptStyle::Xbox));
    CHECK(xbox == bmp);
    std::vector<uint8_t> ps = bmp;
    CHECK(PromptPatchContinueBmp(ps, PromptStyle::PS5));
    CHECK(ps.size() == bmp.size());
    uint32_t green = 0;
    for (int y = 14; y <= 56; y++)
        for (int x = 80; x <= 122; x++)
        {
            const uint8_t* p = &ps[px(x, y) - bmp.data()];
            green += p[1] > p[2] + 40 && p[1] > p[0] + 40 && p[1] > 110;
        }
    if (const char* dir = getenv("SCDA_DUMP_PROMPTS"))
        if (FILE* f = fopen((std::string(dir) + "/continue_ps5.bmp").c_str(), "wb"))
        {
            fwrite(ps.data(), 1, ps.size(), f);
            fclose(f);
        }
    CHECK(green < 20);
    CHECK(memcmp(&ps[px(300, 40) - bmp.data()], px(300, 40), 3) == 0); // text area untouched
    put32(18, 640);
    std::vector<uint8_t> other = bmp;
    CHECK(!PromptPatchContinueBmp(other, PromptStyle::PS5)); // unknown layout left alone
}

// Save/load dialogs (#30): the "Xbox 360 console" body is redrawn, title and rule kept, size kept.
TEST(prompt_console_dialog_patched)
{
    constexpr int w = 500, h = 311, plane = w * h;
    const uint8_t level[3] = { 181, 220, 196 };
    std::vector<uint8_t> raw(size_t(plane) * 3, 0);
    for (int p = 0; p < 3; p++)
    {
        for (int x = 24; x < 476; x++)
            raw[size_t(p) * plane + 63 * w + x] = uint8_t(level[p] / 2), raw[size_t(p) * plane + 40 * w + x] = 150; // rule, title
        for (int y = 80; y < 99; y++)
            for (int x = 28; x < 400; x += 3)
                raw[size_t(p) * plane + size_t(y) * w + x] = level[p]; // old body
    }
    std::vector<uint8_t> other = raw;
    CHECK(!PromptPatchConsoleDialog(other, "int", "PROFILECHANGE.raw"));
    CHECK(!PromptPatchConsoleDialog(other, "kor", "LOADINGDATA.raw"));
    CHECK(other == raw);
    for (const char* lang : { "int", "fra", "deu", "esp", "ita", "jap" })
        for (const char* name : { "LOADINGDATA.RAW", "savingdata.raw", "DELETINGDATA.raw", "RETRIEVINGDATA.raw" })
        {
            std::vector<uint8_t> out = raw;
            CHECK(PromptPatchConsoleDialog(out, lang, name));
            CHECK(out.size() == raw.size());
            for (int p = 0; p < 3; p++)
            {
                const size_t base = size_t(p) * plane;
                CHECK(memcmp(&out[base], &raw[base], 72 * w) == 0); // title + rule untouched
                uint8_t peak = 0;
                size_t ink = 0;
                for (int i = 72 * w; i < plane; i++)
                    peak = std::max(peak, out[base + i]), ink += out[base + i] > 64;
                CHECK(peak <= level[p] && peak + 8 >= level[p]); // same tint
                CHECK(ink > 300);
                CHECK(memcmp(&out[base + 72 * w], &raw[base + 72 * w], size_t(plane - 72 * w)) != 0);
            }
        }
    if (const char* dir = getenv("SCDA_DUMP_PROMPTS"))
    {
        const std::string src = std::string(SCDA_ROOT) + "/_install/game/System/Screens/";
        for (const char* lang : { "int", "fra", "deu", "esp", "ita" })
            for (const char* name : { "LOADINGDATA.raw", "RETRIEVINGDATA.raw" })
                if (FILE* f = fopen((src + lang + "/" + name).c_str(), "rb"))
                {
                    std::vector<uint8_t> real(size_t(plane) * 3);
                    const bool ok = fread(real.data(), 1, real.size(), f) == real.size();
                    fclose(f);
                    CHECK(ok && PromptPatchConsoleDialog(real, lang, name));
                    if (FILE* o = fopen((std::string(dir) + "/" + lang + "_" + name).c_str(), "wb"))
                    {
                        fwrite(real.data(), 1, real.size(), o);
                        fclose(o);
                    }
                }
    }
}

TEST(button_prompts_setting_read)
{
    CHECK(LoadInputSettings("C:/nonexistent/settings.ini").buttonPrompts == "Auto");
}
