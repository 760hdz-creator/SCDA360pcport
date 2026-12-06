// Extra Settings inside the game's own OPTIONS page (docs/re_options_menu.md). The page's TV CALIBRATION
// button (B_Adjust_display) becomes EXTRA SETTINGS: its label is rewritten where the localizer hands
// it out, and a click on it opens the F1 menu instead of the calibration page (BRIGHTNESS and CONTRAST
// stay on the OPTIONS page itself). SCDA_NATIVE_CALIBRATION=1 keeps the game's own button.
#include <platform/win32_compat.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <runtime.h>
#include <localization.h>
#include <settings.h>
#include "overlay.h"

extern "C" PPC_FUNC(__imp__sub_8258C230); // Localize(section, key, package, ...) -> UTF-16BE temp buffer
extern "C" PPC_FUNC(__imp__sub_82A88E60); // options pages' click handler (this, event)
extern "C" PPC_FUNC(__imp__sub_82786B48); // menu: is the current page <name> (ASCII)
extern "C" PPC_FUNC(__imp__sub_82A80E50); // event: came from the widget <name> (ASCII), 0 = no

namespace
{
constexpr uint32_t kPageOptions = 0x8212D2C4;      // "P_Options"
constexpr uint32_t kButtonCalibration = 0x8212D34C; // "B_Adjust_display"

bool Enabled()
{
    static const bool on = getenv("SCDA_NATIVE_CALIBRATION") == nullptr;
    return on;
}

// Guest UTF-16BE string at addr equals text (ASCII).
bool WideEquals(uint8_t* base, uint32_t addr, const char* text)
{
    if (!addr)
        return false;
    for (size_t i = 0;; i++)
    {
        const uint16_t c = PPC_LOAD_U16(addr + 2 * uint32_t(i));
        if (c != uint16_t(uint8_t(text[i])))
            return false;
        if (!c)
            return true;
    }
}
} // namespace

PPC_FUNC(sub_8258C230)
{
    const uint32_t section = ctx.r3.u32, key = ctx.r4.u32, package = ctx.r5.u32;
    __imp__sub_8258C230(ctx, base);
    // SCDA_TRACE_LOC=1: each distinct package/section/key once, with the text.
    if (static const bool trace = getenv("SCDA_TRACE_LOC") != nullptr; trace)
    {
        auto narrow = [&](uint32_t a) {
            std::string s;
            for (uint32_t i = 0; a && i < 200; i++)
            {
                const uint16_t c = PPC_LOAD_U16(a + 2 * i);
                if (!c)
                    break;
                char hex[8];
                snprintf(hex, sizeof(hex), "\\x%02X", c);
                s += c < 0x20 ? std::string(hex) : c < 0x80 ? std::string(1, char(c)) : std::string("?");
            }
            return s;
        };
        // SCDA_TRACE_LOC=2: every call, with the caller.
        static const bool all = !strcmp(getenv("SCDA_TRACE_LOC"), "2");
        static std::set<std::string> seen;
        const std::string id = narrow(package) + "|" + narrow(section) + "|" + narrow(key);
        if (all || seen.insert(id).second)
            RuntimeLog("[loc] %s = %s (lr %08X)\n", id.c_str(), narrow(ctx.r3.u32).c_str(), uint32_t(ctx.lr));
    }
    // Same length (14), written over the localizer's temporary buffer: other languages keep their text
    // (the button still opens Extra Settings).
    const uint32_t text = ctx.r3.u32;
    // SCDA_LOC_PROBE=1 (#43 diag): every localized string with Latin letters swapped for Cyrillic, to see
    // which fonts carry Cyrillic glyphs. 2026-12-05: menu title/body/button fonts draw none (blank).
    if (getenv("SCDA_LOC_PROBE") && text)
    {
        for (uint32_t i = 0;; i++)
        {
            const uint16_t c = PPC_LOAD_U16(text + 2 * i);
            if (!c)
                break;
            if (c >= 'A' && c <= 'Z')
                PPC_STORE_U16(text + 2 * i, uint16_t(0x0410 + (c - 'A') + (c >= 'N' ? 6 : 0)));
            else if (c >= 'a' && c <= 'z')
                PPC_STORE_U16(text + 2 * i, uint16_t(0x0430 + (c - 'a') + (c >= 'n' ? 6 : 0)));
        }
        return;
    }
    const bool calibrate = Enabled() && WideEquals(base, key, "Calibrate") && WideEquals(base, text, "TV CALIBRATION");
    // Russian (#43): the string from game\Localization\RUS, written into the localizer's buffer (at least
    // 1024 characters, sub_8258A900). SCDA_LOC_MISSING=1 logs each non-empty English string without one.
    if (RussianLanguage() && text)
    {
        auto wide = [&](uint32_t a) {
            std::u16string s;
            for (uint32_t i = 0; a && i < 1024; i++)
            {
                const uint16_t c = PPC_LOAD_U16(a + 2 * i);
                if (!c)
                    break;
                s += char16_t(c);
            }
            return s;
        };
        std::u16string russian;
        if (calibrate)
            russian = u"ДОП. НАСТРОЙКИ";
        if (calibrate || RussianText(wide(package), wide(section), wide(key), russian))
        {
            const size_t n = std::min<size_t>(russian.size(), 1023);
            for (size_t i = 0; i < n; i++)
                PPC_STORE_U16(text + 2 * uint32_t(i), uint16_t(russian[i]));
            PPC_STORE_U16(text + 2 * uint32_t(n), 0);
            if (getenv("SCDA_TRACE_LOC"))
            {
                std::string s;
                for (char16_t c : russian)
                    s += c == '\n' ? std::string("\\x0A") : c < 0x80 ? std::string(1, char(c)) : std::string("?");
                RuntimeLog("[loc] russian %zu: %s\n", russian.size(), s.c_str());
            }
            return;
        }
        if (static const bool missing = getenv("SCDA_LOC_MISSING") != nullptr; missing && PPC_LOAD_U16(text))
        {
            auto narrow = [](const std::u16string& s) {
                std::string out;
                for (char16_t c : s)
                    out += c < 0x80 ? char(c) : '?';
                return out;
            };
            static std::set<std::u16string> seen;
            const std::u16string id = wide(package) + u"|" + wide(section) + u"|" + wide(key);
            if (seen.insert(id).second)
                RuntimeLog("[loc] missing %s = %s\n", narrow(id).c_str(), narrow(wide(text)).c_str());
        }
    }
    if (calibrate)
    {
        const char* label = "EXTRA SETTINGS";
        for (uint32_t i = 0; label[i]; i++)
            PPC_STORE_U16(text + 2 * i, uint16_t(label[i]));
    }
}

PPC_FUNC(sub_82A88E60)
{
    if (Enabled())
    {
        const uint32_t self = ctx.r3.u32, event = ctx.r4.u32;
        PPCContext saved = ctx;
        ctx.r3.u64 = PPC_LOAD_U32(self + 16);
        ctx.r4.u64 = kPageOptions;
        __imp__sub_82786B48(ctx, base);
        bool calibration = (ctx.r3.u32 & 0xFF) != 0;
        if (calibration)
        {
            ctx = saved;
            ctx.r3.u64 = event;
            ctx.r4.u64 = kButtonCalibration;
            __imp__sub_82A80E50(ctx, base);
            calibration = ctx.r3.s32 != 0;
        }
        ctx = saved;
        if (calibration)
        {
            RuntimeLog("[menu] OPTIONS > EXTRA SETTINGS\n");
            OverlayRequestOpen();
            PPC_STORE_U8(PPC_LOAD_U32(self + 16) + 24, 0); // as the handler's own exits
            ctx.r3.u64 = 0;
            return;
        }
    }
    __imp__sub_82A88E60(ctx, base);
}

// SCDA_TRACE_RUMBLE=1: the title's vibration setter sub_821DFFD8(pad, f1 low, f2 high) and its
// per-pad enable test sub_821C6660(manager, pad) (0 = the profile turned vibration off).
extern "C" PPC_FUNC(__imp__sub_821DFFD8);
extern "C" PPC_FUNC(__imp__sub_821C6660);
static bool TraceRumble()
{
    static const bool on = getenv("SCDA_TRACE_RUMBLE") != nullptr;
    return on;
}

PPC_FUNC(sub_821DFFD8)
{
    if (TraceRumble())
        RuntimeLog("[rumble] set %.3f %.3f\n", ctx.f1.f64, ctx.f2.f64);
    __imp__sub_821DFFD8(ctx, base);
}

PPC_FUNC(sub_821C6660)
{
    const uint32_t pad = ctx.r4.u32;
    __imp__sub_821C6660(ctx, base);
    if (TraceRumble())
        RuntimeLog("[rumble] enabled(pad %u) = %u\n", pad, ctx.r3.u32);
}

// Script rumble request sub_8299AA28(pawn, f1 left, f2 right, f3 time): plays only if the CanRumble
// event returns true, then sub_8266EC98 drives the pad.
extern "C" PPC_FUNC(__imp__sub_8299AA28);
extern "C" PPC_FUNC(__imp__sub_8266EC98);
PPC_FUNC(sub_8299AA28)
{
    if (TraceRumble())
    {
        const uint32_t prefs = PPC_LOAD_U32(ctx.r3.u32 + 1888); // +44 bit 2 (0x20000000) = vibration on
        RuntimeLog("[rumble] request %.3f %.3f %.3f prefs %08X flags %08X\n", ctx.f1.f64, ctx.f2.f64, ctx.f3.f64,
            prefs, prefs ? PPC_LOAD_U32(prefs + 44) : 0);
    }
    __imp__sub_8299AA28(ctx, base);
}

PPC_FUNC(sub_8266EC98)
{
    if (TraceRumble())
        RuntimeLog("[rumble] play %.3f %.3f %.3f\n", ctx.f1.f64, ctx.f2.f64, ctx.f3.f64);
    __imp__sub_8266EC98(ctx, base);
}

// Rumble tick sub_8266EE18(state, f1 dt, r5 float* shake, r6 float* vibrate).
extern "C" PPC_FUNC(__imp__sub_8266EE18);
PPC_FUNC(sub_8266EE18)
{
    const uint32_t shake = ctx.r5.u32, vibrate = ctx.r6.u32;
    __imp__sub_8266EE18(ctx, base);
    if (TraceRumble())
    {
        const uint32_t s = PPC_LOAD_U32(shake), v = PPC_LOAD_U32(vibrate);
        float fs, fv;
        memcpy(&fs, &s, 4);
        memcpy(&fv, &v, 4);
        static uint32_t calls;
        if (fs != 0 || fv != 0 || (++calls & 1023) == 1)
            RuntimeLog("[rumble] tick #%u shake %.3f vibrate %.3f\n", calls, fs, fv);
    }
}

// Rumble tick gates: sub_82615478(obj) = event CheckMissionStatus, sub_82615410(obj) = CanRumble.
extern "C" PPC_FUNC(__imp__sub_82615478);
extern "C" PPC_FUNC(__imp__sub_82615410);
PPC_FUNC(sub_82615478)
{
    __imp__sub_82615478(ctx, base);
    static uint32_t last = ~0u;
    if (TraceRumble() && ctx.r3.u32 != last)
        RuntimeLog("[rumble] gate A = %u\n", last = ctx.r3.u32);
}

PPC_FUNC(sub_82615410)
{
    __imp__sub_82615410(ctx, base);
    static uint32_t last = ~0u;
    if (TraceRumble() && ctx.r3.u32 != last)
        RuntimeLog("[rumble] gate CanRumble = %u\n", last = ctx.r3.u32);
}
