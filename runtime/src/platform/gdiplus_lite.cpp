// Linux: text for gdiplus_lite.h (stb_truetype on the embedded Roboto Condensed Medium).
#ifndef _WIN32
#include <platform/gdiplus_lite.h>
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../thirdparty/imgui/imstb_truetype.h"

extern "C" const unsigned char g_embed_RobotoCondensedMedium_cyr[];

namespace Gdiplus
{
namespace
{
struct Face
{
    stbtt_fontinfo info{};
    int ascent = 0, descent = 0, gap = 0;
    float unitsPerEm = 2048;
    bool ok = false;
};

const Face& GetFace()
{
    static const Face face = []
    {
        Face f;
        const unsigned char* data = g_embed_RobotoCondensedMedium_cyr;
        if (stbtt_InitFont(&f.info, data, stbtt_GetFontOffsetForIndex(data, 0)))
        {
            stbtt_GetFontVMetrics(&f.info, &f.ascent, &f.descent, &f.gap);
            f.unitsPerEm = 1.0f / stbtt_ScaleForMappingEmToPixels(&f.info, 1.0f);
            f.ok = true;
        }
        return f;
    }();
    return face;
}

int Length(const wchar_t* s, int len) { return len < 0 ? int(wcslen(s)) : len; }
} // namespace

int FontFamily::GetEmHeight(int) const { return int(GetFace().unitsPerEm + 0.5f); }
int FontFamily::GetCellAscent(int) const { return GetFace().ascent; }

Status Graphics::MeasureString(const wchar_t* s, int len, const Font* f, PointF at, const StringFormat*, RectF* box)
{
    const Face& face = GetFace();
    *box = RectF{ at.X, at.Y, 0, 0 };
    if (!face.ok)
        return GenericError;
    const float scale = stbtt_ScaleForMappingEmToPixels(&face.info, f->size);
    float x = 0;
    const int n = Length(s, len);
    for (int i = 0; i < n; i++)
    {
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&face.info, int(s[i]), &adv, &lsb);
        x += adv * scale;
        if (i + 1 < n)
            x += stbtt_GetCodepointKernAdvance(&face.info, int(s[i]), int(s[i + 1])) * scale;
    }
    box->Width = x;
    box->Height = (face.ascent - face.descent) * scale;
    return Ok;
}

Status Graphics::DrawString(const wchar_t* s, int len, const Font* f, PointF at, const StringFormat*, const Brush* b)
{
    const Face& face = GetFace();
    if (!face.ok)
        return GenericError;
    const float scale = stbtt_ScaleForMappingEmToPixels(&face.info, f->size);
    const float baseline = at.Y + face.ascent * scale;
    Mask m;
    Init(m);
    const int w = m_b->W(), h = m_b->H();
    float x = at.X;
    const int n = Length(s, len);
    for (int i = 0; i < n; i++)
    {
        const int cp = int(s[i]);
        const float fx = x - std::floor(x), fy = baseline - std::floor(baseline);
        int gw = 0, gh = 0, ox = 0, oy = 0;
        unsigned char* g = stbtt_GetCodepointBitmapSubpixel(&face.info, scale, scale, fx, fy, cp, &gw, &gh, &ox, &oy);
        const int bx = int(std::floor(x)) + ox, by = int(std::floor(baseline)) + oy;
        for (int yy = 0; yy < gh; yy++)
            for (int xx = 0; xx < gw; xx++)
            {
                const int px = bx + xx, py = by + yy;
                if (px < 0 || py < 0 || px >= w || py >= h)
                    continue;
                uint8_t& d = m.a[size_t(py) * w + px];
                d = uint8_t(std::max<int>(d, g[yy * gw + xx]));
            }
        stbtt_FreeBitmap(g, nullptr);
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&face.info, cp, &adv, &lsb);
        x += adv * scale;
        if (i + 1 < n)
            x += stbtt_GetCodepointKernAdvance(&face.info, cp, int(s[i + 1])) * scale;
    }
    Paint(m, *b);
    return Ok;
}
} // namespace Gdiplus
#endif
