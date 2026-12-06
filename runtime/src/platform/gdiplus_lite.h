// Linux: the GDI+ subset prompts.cpp draws with (button prompt icons, console dialog text), so the
// same drawing code runs on both platforms. No anti-aliasing here: prompts.cpp draws at 4x and
// box-filters down. Paths fill even-odd (GDI+ FillModeAlternate); strokes are segment quads plus
// round joins/caps; linear gradients clamp at their ends (the icons only span them). Text uses the
// embedded Roboto Condensed Medium (fonts/, OFL) for every family (Arial, Bahnschrift).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <memory>
#include <vector>

namespace Gdiplus
{
using REAL = float;
using BYTE = uint8_t;
enum Status { Ok = 0, GenericError = 1 };
enum SmoothingMode { SmoothingModeAntiAlias = 4 };
enum TextRenderingHint { TextRenderingHintAntiAlias = 4 };
enum LineCap { LineCapFlat = 0, LineCapRound = 2 };
enum LineJoin { LineJoinMiter = 0, LineJoinRound = 2 };
enum FontStyle { FontStyleRegular = 0, FontStyleBold = 1 };
enum Unit { UnitPixel = 2 };
enum ImageLockMode { ImageLockModeRead = 1 };
constexpr int PixelFormat32bppARGB = 0x26200A;

struct Color
{
    uint32_t argb = 0;
    Color() = default;
    Color(BYTE a, BYTE r, BYTE g, BYTE b) : argb(uint32_t(a) << 24 | uint32_t(r) << 16 | uint32_t(g) << 8 | b) {}
};
struct PointF
{
    REAL X = 0, Y = 0;
    PointF() = default;
    PointF(REAL x, REAL y) : X(x), Y(y) {}
};
struct RectF { REAL X = 0, Y = 0, Width = 0, Height = 0; };
struct Rect
{
    int X = 0, Y = 0, Width = 0, Height = 0;
    Rect() = default;
    Rect(int x, int y, int w, int h) : X(x), Y(y), Width(w), Height(h) {}
};
struct BitmapData { unsigned Width = 0, Height = 0; int Stride = 0; int PixelFormat = 0; void* Scan0 = nullptr; };
struct StringFormat
{
    static const StringFormat* GenericTypographic() { static const StringFormat f; return &f; }
};
inline void GdiplusStartupLite() {}

class GraphicsPath
{
public:
    // Angles in degrees, clockwise from +x (y down), like GDI+; joins the current figure.
    void AddArc(REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep)
    {
        const int n = std::max(8, int(std::fabs(sweep) / 6.0f));
        const REAL cx = x + w / 2, cy = y + h / 2;
        for (int i = 0; i <= n; i++)
        {
            const REAL a = (start + sweep * REAL(i) / REAL(n)) * 3.14159265f / 180.0f;
            Current().push_back({ cx + w / 2 * std::cos(a), cy + h / 2 * std::sin(a) });
        }
    }
    void AddEllipse(REAL x, REAL y, REAL w, REAL h)
    {
        StartFigure();
        AddArc(x, y, w, h, 0, 360);
        CloseFigure();
    }
    void AddPolygon(const PointF* p, int n)
    {
        StartFigure();
        Current().assign(p, p + n);
        CloseFigure();
    }
    void AddRectangle(REAL x, REAL y, REAL w, REAL h)
    {
        const PointF p[4] = { { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h } };
        AddPolygon(p, 4);
    }
    void AddLine(REAL x1, REAL y1, REAL x2, REAL y2)
    {
        Current().push_back({ x1, y1 });
        Current().push_back({ x2, y2 });
    }
    void CloseFigure()
    {
        if (!m_figures.empty() && !m_figures.back().open)
            return;
        if (!m_figures.empty())
            m_figures.back().closed = true, m_figures.back().open = false;
    }
    void StartFigure()
    {
        if (!m_figures.empty())
            m_figures.back().open = false;
    }
    struct Figure { std::vector<PointF> pts; bool closed = false, open = true; };
    const std::vector<Figure>& Figures() const { return m_figures; }

private:
    std::vector<PointF>& Current()
    {
        if (m_figures.empty() || !m_figures.back().open)
            m_figures.push_back({});
        return m_figures.back().pts;
    }
    std::vector<Figure> m_figures;
};

class Brush
{
public:
    virtual ~Brush() = default;
    virtual uint32_t At(REAL x, REAL y) const = 0;
};
class SolidBrush : public Brush
{
public:
    explicit SolidBrush(Color c) : m_c(c.argb) {}
    uint32_t At(REAL, REAL) const override { return m_c; }
private:
    uint32_t m_c;
};
class LinearGradientBrush : public Brush
{
public:
    LinearGradientBrush(PointF a, PointF b, Color ca, Color cb) : m_a(a), m_b(b), m_ca(ca.argb), m_cb(cb.argb) {}
    uint32_t At(REAL x, REAL y) const override
    {
        const REAL dx = m_b.X - m_a.X, dy = m_b.Y - m_a.Y, len = dx * dx + dy * dy;
        const REAL t = len > 0 ? std::clamp(((x - m_a.X) * dx + (y - m_a.Y) * dy) / len, 0.0f, 1.0f) : 0.0f;
        uint32_t out = 0;
        for (int s = 0; s < 32; s += 8)
        {
            const REAL ca = REAL((m_ca >> s) & 0xFF), cb = REAL((m_cb >> s) & 0xFF);
            out |= uint32_t(ca + (cb - ca) * t + 0.5f) << s;
        }
        return out;
    }
private:
    PointF m_a, m_b;
    uint32_t m_ca, m_cb;
};

class Pen
{
public:
    Pen(Color c, REAL width) : brush(c), width(width) {}
    void SetStartCap(LineCap c) { startCap = c; }
    void SetEndCap(LineCap c) { endCap = c; }
    void SetLineJoin(LineJoin j) { join = j; }
    SolidBrush brush;
    REAL width;
    LineCap startCap = LineCapFlat, endCap = LineCapFlat;
    LineJoin join = LineJoinMiter;
};

class FontFamily
{
public:
    explicit FontFamily(const wchar_t*) {}
    bool IsAvailable() const { return true; }
    // Design units of the embedded face (gdiplus_lite.cpp).
    int GetEmHeight(int) const;
    int GetCellAscent(int) const;
};
class Font
{
public:
    Font(const FontFamily*, REAL sizePx, int, Unit) : size(sizePx) {}
    REAL size;
};

class Region
{
public:
    explicit Region(const GraphicsPath* p) : path(*p) {}
    GraphicsPath path;
};

class Bitmap
{
public:
    Bitmap(int w, int h, int) : m_w(w), m_h(h), m_px(size_t(w) * h) {}
    Status LockBits(const Rect*, int, int, BitmapData* d)
    {
        d->Width = unsigned(m_w), d->Height = unsigned(m_h), d->Stride = m_w * 4, d->PixelFormat = PixelFormat32bppARGB;
        d->Scan0 = m_px.data();
        return Ok;
    }
    Status UnlockBits(BitmapData*) { return Ok; }
    int W() const { return m_w; }
    int H() const { return m_h; }
    uint32_t* Px() { return m_px.data(); }
private:
    int m_w, m_h;
    std::vector<uint32_t> m_px; // straight-alpha ARGB
};

class Graphics
{
public:
    explicit Graphics(Bitmap* b) : m_b(b) {}
    void SetSmoothingMode(SmoothingMode) {}
    void SetTextRenderingHint(TextRenderingHint) {}
    void Flush() {}
    void Clear(Color c) { std::fill(m_b->Px(), m_b->Px() + size_t(m_b->W()) * m_b->H(), c.argb); }
    void SetClip(const Region* r) { m_clip = std::make_unique<Mask>(); FillMask(r->path, *m_clip); }
    void ResetClip() { m_clip.reset(); }

    void FillPath(const Brush* b, const GraphicsPath* p) { Mask m; FillMask(*p, m); Paint(m, *b); }
    void DrawPath(const Pen* pen, const GraphicsPath* p) { Mask m; StrokeMask(*p, *pen, m); Paint(m, pen->brush); }
    void FillPolygon(const Brush* b, const PointF* pts, int n) { GraphicsPath p; p.AddPolygon(pts, n); FillPath(b, &p); }
    void DrawPolygon(const Pen* pen, const PointF* pts, int n) { GraphicsPath p; p.AddPolygon(pts, n); DrawPath(pen, &p); }
    void FillEllipse(const Brush* b, REAL x, REAL y, REAL w, REAL h) { GraphicsPath p; p.AddEllipse(x, y, w, h); FillPath(b, &p); }
    void DrawEllipse(const Pen* pen, REAL x, REAL y, REAL w, REAL h) { GraphicsPath p; p.AddEllipse(x, y, w, h); DrawPath(pen, &p); }
    void FillRectangle(const Brush* b, REAL x, REAL y, REAL w, REAL h) { GraphicsPath p; p.AddRectangle(x, y, w, h); FillPath(b, &p); }
    void DrawRectangle(const Pen* pen, REAL x, REAL y, REAL w, REAL h) { GraphicsPath p; p.AddRectangle(x, y, w, h); DrawPath(pen, &p); }
    void DrawLine(const Pen* pen, REAL x1, REAL y1, REAL x2, REAL y2) { GraphicsPath p; p.AddLine(x1, y1, x2, y2); DrawPath(pen, &p); }
    // Typographic: advance widths, height = ascent + descent; (x, y) is the top of the line box.
    Status MeasureString(const wchar_t* s, int len, const Font* f, PointF at, const StringFormat*, RectF* box);
    Status DrawString(const wchar_t* s, int len, const Font* f, PointF at, const StringFormat*, const Brush* b);

private:
    struct Mask
    {
        std::vector<uint8_t> a; // coverage 0..255
    };
    void Init(Mask& m) const { m.a.assign(size_t(m_b->W()) * m_b->H(), 0); }
    // Even-odd scanline fill of every figure, sampled at pixel centres.
    void FillPolys(const std::vector<std::vector<PointF>>& polys, Mask& m) const
    {
        if (m.a.empty())
            Init(m);
        const int w = m_b->W(), h = m_b->H();
        std::vector<REAL> xs;
        for (int y = 0; y < h; y++)
        {
            const REAL sy = REAL(y) + 0.5f;
            xs.clear();
            for (auto& poly : polys)
                for (size_t i = 0, n = poly.size(); i < n; i++)
                {
                    const PointF a = poly[i], b = poly[(i + 1) % n];
                    if ((a.Y <= sy) != (b.Y <= sy))
                        xs.push_back(a.X + (sy - a.Y) * (b.X - a.X) / (b.Y - a.Y));
                }
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2)
            {
                const int x0 = std::max(0, int(std::ceil(xs[i] - 0.5f))), x1 = std::min(w - 1, int(std::floor(xs[i + 1] - 0.5f)));
                for (int x = x0; x <= x1; x++)
                    m.a[size_t(y) * w + x] = 255;
            }
        }
    }
    void FillMask(const GraphicsPath& p, Mask& m) const
    {
        std::vector<std::vector<PointF>> polys;
        for (auto& f : p.Figures())
            if (f.pts.size() >= 3)
                polys.push_back(f.pts);
        FillPolys(polys, m);
    }
    static std::vector<PointF> Disc(PointF c, REAL r)
    {
        std::vector<PointF> d;
        for (int i = 0; i < 24; i++)
        {
            const REAL a = REAL(i) * 3.14159265f * 2 / 24;
            d.push_back({ c.X + r * std::cos(a), c.Y + r * std::sin(a) });
        }
        return d;
    }
    // Each piece filled on its own (union by OR), so overlaps never cancel out.
    void StrokeMask(const GraphicsPath& p, const Pen& pen, Mask& m) const
    {
        const REAL r = pen.width / 2;
        for (auto& f : p.Figures())
        {
            const size_t n = f.pts.size();
            if (n < 2)
                continue;
            const size_t segs = f.closed ? n : n - 1;
            for (size_t i = 0; i < segs; i++)
            {
                const PointF a = f.pts[i], b = f.pts[(i + 1) % n];
                REAL dx = b.X - a.X, dy = b.Y - a.Y;
                const REAL len = std::sqrt(dx * dx + dy * dy);
                if (len < 1e-4f)
                    continue;
                dx = dx / len * r, dy = dy / len * r;
                FillPolys({ { { a.X - dy, a.Y + dx }, { b.X - dy, b.Y + dx }, { b.X + dy, b.Y - dx }, { a.X + dy, a.Y - dx } } }, m);
            }
            // Joins (round: also stands in for short miters on curves and box corners) and caps.
            for (size_t i = 0; i < n; i++)
            {
                const bool end = !f.closed && (i == 0 || i == n - 1);
                if (end && !((i == 0 && pen.startCap == LineCapRound) || (i == n - 1 && pen.endCap == LineCapRound)))
                    continue;
                FillPolys({ Disc(f.pts[i], r) }, m);
            }
        }
    }
    // Source-over, straight alpha.
    void Paint(const Mask& m, const Brush& b)
    {
        const int w = m_b->W(), h = m_b->H();
        uint32_t* px = m_b->Px();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                const size_t i = size_t(y) * w + x;
                uint32_t cov = m.a.empty() ? 0 : m.a[i];
                if (m_clip)
                    cov = cov * m_clip->a[i] / 255;
                if (!cov)
                    continue;
                Blend(px[i], b.At(REAL(x) + 0.5f, REAL(y) + 0.5f), cov);
            }
    }
    static void Blend(uint32_t& d, uint32_t s, uint32_t cov)
    {
        const REAL sa = REAL(s >> 24) / 255 * REAL(cov) / 255, da = REAL(d >> 24) / 255;
        const REAL oa = sa + da * (1 - sa);
        if (oa <= 0)
            return;
        uint32_t out = uint32_t(oa * 255 + 0.5f) << 24;
        for (int sh = 0; sh < 24; sh += 8)
        {
            const REAL sc = REAL((s >> sh) & 0xFF), dc = REAL((d >> sh) & 0xFF);
            out |= uint32_t(std::clamp((sc * sa + dc * da * (1 - sa)) / oa + 0.5f, 0.0f, 255.0f)) << sh;
        }
        d = out;
    }
    Bitmap* m_b;
    std::unique_ptr<Mask> m_clip;
};
} // namespace Gdiplus
