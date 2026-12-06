// Magma UI fonts (menus): .mft glyph tables + "<name> <page>.tga" atlas pages, loaded by the Magma
// middleware. The five shipped fonts (Title_18, Title_55, Text_16, Text_25, lcd_14) carry Latin-1
// only. For Russian text (#43, [General] Language=Russian) each font gets the Cyrillic letters at load:
// Latin look-alikes (А В Е ... р с у х) reuse the font's own glyph; the rest are drawn from embedded OFL
// fonts (Russo One for Title_*, Roboto Condensed Medium for the others) at the font's cap height, into
// one extra page that Magma turns into a texture like its own pages.
//
// MagmaFont (RE, sub_82C12D48 parser / sub_82C13A98 Load / sub_82C135A8 LoadPages):
//   +8    char name[64]
//   +80   u16 glyph count            +84 glyph records, 24 bytes:
//         u16 char, u8 width, u8 height, s8 left, s8 top (above baseline), u16 advance (8.8),
//         float u0, v0, u1, v1 (integer part = page; box = bitmap + 0.5 px each side)
//   +88   u16* charmap[256] (Unicode high byte -> u16 glyph index[256]), +1112 u16 default glyph
//   +1128 u16 page widths[]   +1132 u16 page heights[]   +1136 u8 page count
//   +1140 u8* page pixels[] (8-bit alpha), filled by LoadPages, turned into textures and freed by Load.
// SCDA_TRACE_MAGMA_FONT=1 logs fonts, glyphs, pages and writes the pages as mfont_<name>_<n>.pgm.
#include <platform/win32_compat.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <runtime.h>
#include <settings.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../thirdparty/imgui/imstb_truetype.h"

extern "C" const unsigned char g_embed_RussoOne_cyr[];
extern "C" const unsigned int g_embed_RussoOne_cyr_size;
extern "C" const unsigned char g_embed_RobotoCondensedMedium_cyr[];
extern "C" const unsigned int g_embed_RobotoCondensedMedium_cyr_size;

extern "C" PPC_FUNC(__imp__sub_82C13A98); // MagmaFont::Load(this, path, name, ?) -> 1 on success
extern "C" PPC_FUNC(__imp__sub_82C135A8); // MagmaFont::LoadPages(this, path) -> 1 on success
// sub_8278D588 = guest malloc(size, flags), sub_821BC008 = guest free(ptr): declared by ppc_recomp_shared.h.

namespace
{
uint8_t GuestLoad8(uint32_t a) { return *(const uint8_t*)GuestPtr(a); }
void GuestStore8(uint32_t a, uint8_t v) { *(uint8_t*)GuestPtr(a) = v; }
void GuestStoreF(uint32_t a, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    GuestStore32(a, v);
}

bool Trace()
{
    static const bool on = getenv("SCDA_TRACE_MAGMA_FONT") != nullptr;
    return on;
}

// Cyrillic glyphs are added for Russian text, or with SCDA_LOC_PROBE (menu_hooks.cpp) to test them.
bool Wanted()
{
    static const bool on = RussianLanguage() || getenv("SCDA_LOC_PROBE");
    return on;
}

uint32_t GuestAlloc(PPCContext& ctx, uint8_t* base, uint32_t size)
{
    PPCContext saved = ctx;
    ctx.r3.u64 = size;
    ctx.r4.u64 = 0;
    sub_8278D588(ctx, base);
    const uint32_t p = ctx.r3.u32;
    ctx = saved;
    return p;
}

void GuestFree(PPCContext& ctx, uint8_t* base, uint32_t p)
{
    if (!p)
        return;
    PPCContext saved = ctx;
    ctx.r3.u64 = p;
    sub_821BC008(ctx, base);
    ctx = saved;
}

// Characters added: Ё А-я ё, № and the dashes, ellipsis and quotes Russian text uses.
std::vector<uint32_t> Codepoints()
{
    std::vector<uint32_t> cps = { 0x0401, 0x0451, 0x2116, 0x2013, 0x2014, 0x2026, 0x201C, 0x201D, 0x201E };
    for (uint32_t c = 0x0410; c <= 0x044F; c++)
        cps.push_back(c);
    return cps;
}

// Cyrillic letters drawn like a Latin-1 letter of the font: reuse that glyph.
uint32_t LookAlike(uint32_t cp)
{
    static const std::map<uint32_t, uint32_t> map = { { 0x0410, 'A' }, { 0x0412, 'B' }, { 0x0415, 'E' }, { 0x041A, 'K' }, { 0x041C, 'M' },
        { 0x041D, 'H' }, { 0x041E, 'O' }, { 0x0420, 'P' }, { 0x0421, 'C' }, { 0x0422, 'T' }, { 0x0425, 'X' }, { 0x0430, 'a' },
        { 0x0435, 'e' }, { 0x043E, 'o' }, { 0x0440, 'p' }, { 0x0441, 'c' }, { 0x0443, 'y' }, { 0x0445, 'x' }, { 0x0401, 0xCB },
        { 0x0451, 0xEB } };
    auto it = map.find(cp);
    return it == map.end() ? 0 : it->second;
}

struct Glyph
{
    uint32_t cp = 0;
    int w = 0, h = 0, left = 0, top = 0;
    float advance = 0;
    std::vector<uint8_t> px;
    int x = 0, y = 0; // position in the new page
};

// Renders cp at scale; shear > 0 slants it to the right (italic Title fonts).
Glyph Render(const stbtt_fontinfo& info, float scale, float shear, uint32_t cp)
{
    Glyph g;
    g.cp = cp;
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&info, int(cp), &adv, &lsb);
    g.advance = adv * scale;
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&info, int(cp), scale, scale, &x0, &y0, &x1, &y1);
    const int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0)
        return g;
    std::vector<uint8_t> src(size_t(w) * h);
    stbtt_MakeCodepointBitmap(&info, src.data(), w, h, w, scale, scale, int(cp));
    // Row r sits at y0 + r + 0.5 below the baseline: shift right by shear * height above the baseline.
    const float lo = shear * -(y1 - 0.5f), hi = shear * -(y0 + 0.5f);
    const int extra = int(std::ceil(hi - lo)) + 1;
    g.w = w + extra;
    g.h = h;
    g.left = x0 + int(std::floor(lo));
    g.top = -y0;
    g.px.assign(size_t(g.w) * h, 0);
    for (int r = 0; r < h; r++)
    {
        const float s = shear * -(y0 + r + 0.5f) - std::floor(lo);
        const int si = int(std::floor(s));
        const float f = s - si;
        for (int c = 0; c < w; c++)
        {
            const float v = src[size_t(r) * w + c];
            if (si + c >= 0 && si + c < g.w)
                g.px[size_t(r) * g.w + si + c] = uint8_t(std::min(255.0f, g.px[size_t(r) * g.w + si + c] + v * (1 - f)));
            if (si + c + 1 >= 0 && si + c + 1 < g.w)
                g.px[size_t(r) * g.w + si + c + 1] = uint8_t(std::min(255.0f, g.px[size_t(r) * g.w + si + c + 1] + v * f));
        }
    }
    return g;
}

uint32_t GlyphIndex(uint32_t font, uint32_t cp)
{
    const uint32_t table = GuestLoad32(font + 88 + (cp >> 8) * 4);
    return table ? GuestLoad16(table + (cp & 0xFF) * 2) : GuestLoad16(font + 1112);
}

// The extra page of each font (kept to re-add it if Magma loads the pages again).
struct ExtraPage
{
    int w = 0, h = 0;
    std::vector<uint8_t> px;
};
std::map<std::string, ExtraPage> g_extra;

// Grows a guest array of count * elem bytes by one element (copy + free the old block).
uint32_t Grow(PPCContext& ctx, uint8_t* base, uint32_t old, uint32_t count, uint32_t elem)
{
    const uint32_t p = GuestAlloc(ctx, base, (count + 1) * elem);
    if (!p)
        return 0;
    if (old)
        memcpy(GuestPtr(p), GuestPtr(old), size_t(count) * elem);
    memset((uint8_t*)GuestPtr(p) + size_t(count) * elem, 0, elem);
    GuestFree(ctx, base, old);
    return p;
}

// Adds the extra page to the font's page arrays (after LoadPages filled the font's own pages).
bool AppendPage(PPCContext& ctx, uint8_t* base, uint32_t font, const ExtraPage& page)
{
    const uint32_t count = GuestLoad8(font + 1136);
    if (count >= 255 || !GuestLoad32(font + 1140))
        return false;
    const uint32_t px = GuestAlloc(ctx, base, uint32_t(page.px.size()));
    const uint32_t widths = Grow(ctx, base, GuestLoad32(font + 1128), count, 2);
    const uint32_t heights = Grow(ctx, base, GuestLoad32(font + 1132), count, 2);
    const uint32_t pages = Grow(ctx, base, GuestLoad32(font + 1140), count, 4);
    if (!px || !widths || !heights || !pages)
        return false;
    memcpy(GuestPtr(px), page.px.data(), page.px.size());
    GuestStore16(widths + count * 2, uint16_t(page.w));
    GuestStore16(heights + count * 2, uint16_t(page.h));
    GuestStore32(pages + count * 4, px);
    GuestStore32(font + 1128, widths);
    GuestStore32(font + 1132, heights);
    GuestStore32(font + 1140, pages);
    GuestStore8(font + 1136, uint8_t(count + 1));
    return true;
}

void AddCyrillic(PPCContext& ctx, uint8_t* base, uint32_t font)
{
    const std::string name = (const char*)GuestPtr(font + 8);
    const uint32_t pageIndex = GuestLoad8(font + 1136);
    if (GuestLoad32(font + 88 + 4 * 4)) // glyphs added on an earlier load: only the page again
    {
        auto it = g_extra.find(name);
        if (it != g_extra.end() && AppendPage(ctx, base, font, it->second))
            RuntimeLog("[mfont] %s: Cyrillic page re-added\n", name.c_str());
        return;
    }
    const bool title = name.rfind("Title", 0) == 0;
    stbtt_fontinfo info;
    const unsigned char* ttf = title ? g_embed_RussoOne_cyr : g_embed_RobotoCondensedMedium_cyr;
    if (!stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0)))
        return;
    // Scale: the TTF's H as tall as the font's own H bitmap.
    const uint32_t glyphs = GuestLoad32(font + 84), count = GuestLoad16(font + 80);
    const uint32_t hIndex = GlyphIndex(font, 'H');
    if (!glyphs || hIndex >= count)
        return;
    const int capPx = GuestLoad8(glyphs + hIndex * 24 + 3);
    int bx0, by0, bx1, by1;
    if (!stbtt_GetCodepointBox(&info, 'H', &bx0, &by0, &bx1, &by1) || by1 <= by0 || capPx <= 0)
        return;
    const float scale = float(capPx) / float(by1 - by0);
    const float shear = title ? 0.2f : 0.0f;

    // New glyphs: look-alikes copy their record, the rest are drawn and packed into one page.
    struct Added
    {
        uint32_t cp;
        int clone; // glyph index to copy, or -1: drawn (index into drawn)
        int drawn;
    };
    std::vector<Added> added;
    std::vector<Glyph> drawn;
    for (uint32_t cp : Codepoints())
    {
        const uint32_t like = LookAlike(cp);
        const uint32_t likeIndex = like ? GlyphIndex(font, like) : 0xFFFF;
        if (like && likeIndex < count && likeIndex != GuestLoad16(font + 1112))
        {
            added.push_back({ cp, int(likeIndex), -1 });
            continue;
        }
        if (!stbtt_FindGlyphIndex(&info, int(cp)))
            continue;
        drawn.push_back(Render(info, scale, shear, cp));
        added.push_back({ cp, -1, int(drawn.size() - 1) });
    }
    // Shelf packing, 2 px apart, into 256 x (power of two) pixels.
    ExtraPage page;
    page.w = 256;
    std::vector<size_t> order(drawn.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return drawn[a].h > drawn[b].h; });
    int x = 1, y = 1, shelf = 0;
    for (size_t i : order)
    {
        Glyph& g = drawn[i];
        if (x + g.w + 1 > page.w)
            x = 1, y += shelf + 2, shelf = 0;
        g.x = x, g.y = y;
        x += g.w + 2;
        shelf = std::max(shelf, g.h);
    }
    page.h = 16;
    while (page.h < y + shelf + 1)
        page.h *= 2;
    page.px.assign(size_t(page.w) * page.h, 0);
    for (const Glyph& g : drawn)
        for (int r = 0; r < g.h; r++)
            memcpy(&page.px[size_t(g.y + r) * page.w + g.x], &g.px[size_t(r) * g.w], g.w);

    if (!AppendPage(ctx, base, font, page))
        return;
    // Glyph records: a new array with room for the added glyphs.
    const uint32_t newCount = count + uint32_t(added.size());
    const uint32_t newGlyphs = GuestAlloc(ctx, base, newCount * 24);
    if (!newGlyphs)
        return;
    memcpy(GuestPtr(newGlyphs), GuestPtr(glyphs), size_t(count) * 24);
    for (size_t i = 0; i < added.size(); i++)
    {
        const uint32_t rec = newGlyphs + (count + uint32_t(i)) * 24;
        if (added[i].clone >= 0)
            memcpy(GuestPtr(rec), GuestPtr(glyphs + uint32_t(added[i].clone) * 24), 24);
        else
        {
            const Glyph& g = drawn[size_t(added[i].drawn)];
            GuestStore8(rec + 2, uint8_t(g.w));
            GuestStore8(rec + 3, uint8_t(g.h));
            GuestStore8(rec + 4, uint8_t(int8_t(g.left)));
            GuestStore8(rec + 5, uint8_t(int8_t(g.top)));
            GuestStore16(rec + 6, uint16_t(std::lround(g.advance * 256.0f)));
            const float p = float(pageIndex);
            GuestStoreF(rec + 8, p + (g.x - 0.5f) / page.w);
            GuestStoreF(rec + 12, p + (g.y - 0.5f) / page.h);
            GuestStoreF(rec + 16, p + (g.x + g.w + 0.5f) / page.w);
            GuestStoreF(rec + 20, p + (g.y + g.h + 0.5f) / page.h);
        }
        GuestStore16(rec, uint16_t(added[i].cp));
    }
    GuestStore32(font + 84, newGlyphs);
    GuestStore16(font + 80, uint16_t(newCount));
    GuestFree(ctx, base, glyphs);
    // Charmap entries (a new u16[256] table per high byte, filled with the default glyph).
    const uint16_t fallback = GuestLoad16(font + 1112);
    for (size_t i = 0; i < added.size(); i++)
    {
        const uint32_t cp = added[i].cp, slot = font + 88 + (cp >> 8) * 4;
        uint32_t table = GuestLoad32(slot);
        if (!table)
        {
            table = GuestAlloc(ctx, base, 512);
            if (!table)
                return;
            for (uint32_t k = 0; k < 256; k++)
                GuestStore16(table + k * 2, fallback);
            GuestStore32(slot, table);
        }
        GuestStore16(table + (cp & 0xFF) * 2, uint16_t(count + i));
    }
    g_extra[name] = page;
    RuntimeLog("[mfont] %s: %zu Cyrillic glyphs (%zu drawn, cap %d px) on page %u (%dx%d)\n", name.c_str(), added.size(), drawn.size(), capPx,
        pageIndex, page.w, page.h);
}
} // namespace

PPC_FUNC(sub_82C13A98)
{
    const uint32_t font = ctx.r3.u32, path = ctx.r4.u32, name = ctx.r5.u32;
    std::string p = path ? (const char*)GuestPtr(path) : "", n = name ? (const char*)GuestPtr(name) : "";
    __imp__sub_82C13A98(ctx, base);
    if (!Trace())
        return;
    RuntimeLog("[mfont] load %s%s -> %u obj %08X glyphs %u @%08X pages %u\n", p.c_str(), n.c_str(), ctx.r3.u32, font, GuestLoad16(font + 80),
        GuestLoad32(font + 84), GuestLoad8(font + 1136));
    const uint32_t glyphs = GuestLoad32(font + 84);
    for (uint32_t i = 0, count = GuestLoad16(font + 80); glyphs && i < count; i++)
    {
        const uint32_t g = glyphs + i * 24;
        RuntimeLog("[mglyph] %s %u: %04X %02X %02X %02X %02X %04X | %08X %08X %08X %08X\n", n.c_str(), i, GuestLoad16(g), GuestLoad8(g + 2),
            GuestLoad8(g + 3), GuestLoad8(g + 4), GuestLoad8(g + 5), GuestLoad16(g + 6), GuestLoad32(g + 8), GuestLoad32(g + 12),
            GuestLoad32(g + 16), GuestLoad32(g + 20));
    }
}

PPC_FUNC(sub_82C135A8)
{
    const uint32_t font = ctx.r3.u32;
    __imp__sub_82C135A8(ctx, base);
    const uint32_t result = ctx.r3.u32;
    if (result && Wanted())
        AddCyrillic(ctx, base, font);
    ctx.r3.u64 = result;
    if (!Trace())
        return;
    const uint32_t pages = GuestLoad32(font + 1140), count = GuestLoad8(font + 1136);
    RuntimeLog("[mfont] pages %s -> %u count %u array %08X\n", (const char*)GuestPtr(font + 8), result, count, pages);
    for (uint32_t i = 0; pages && i < count; i++)
    {
        const uint32_t t = GuestLoad32(pages + i * 4), w = GuestLoad16(GuestLoad32(font + 1128) + i * 2),
                       h = GuestLoad16(GuestLoad32(font + 1132) + i * 2);
        RuntimeLog("[mfont]   page %u %08X %ux%u\n", i, t, w, h);
        char name[96];
        snprintf(name, sizeof(name), "mfont_%s_%u.pgm", (const char*)GuestPtr(font + 8), i);
        if (FILE* f = t ? fopen(name, "wb") : nullptr)
        {
            fprintf(f, "P5 %u %u 255\n", w, h);
            fwrite(GuestPtr(t), 1, size_t(w) * h, f);
            fclose(f);
        }
    }
}
