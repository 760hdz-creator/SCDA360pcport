// Field of view override (F1 menu): the player controller's FOV properties, found through UE2
// reflection on the controller object seen by the script-event thunk (travel_trace.cpp hook of
// sub_8258E908). Layout (STATE.md): UObject +0x20 name, +0x24 class; UField +0x2C super, +0x30 next;
// UStruct +0x40 children; UProperty +0x48 offset (high 16 bits).
#include <platform/win32_compat.h>
#include <runtime.h>
#include <fov.h>
#include <input.h>
#include "gpu/draw_state.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

// GNames = TArray<FNameEntry*> at 0x82F284D4; entry +12 = name (ANSI, or UTF-16 BE when the first byte is 0).
std::string GuestFNameOf(uint32_t index)
{
    const uint32_t data = GuestLoad32(0x82F284D4);
    const uint32_t num = GuestLoad32(0x82F284D8);
    if (!data || index >= num)
        return "?";
    const uint32_t entry = GuestLoad32(data + index * 4);
    if (!entry)
        return "?";
    std::string s;
    const bool wide = *(g_base + entry + 12) == 0;
    for (uint32_t i = 0; i < 64; i++)
    {
        const uint32_t c = wide ? GuestLoad16(entry + 12 + i * 2) : *(g_base + entry + 12 + i);
        if (!c)
            break;
        s += c < 0x80 ? char(c) : '?';
    }
    return s;
}

namespace {

std::string NameOf(uint32_t obj) { return obj ? GuestFNameOf(GuestLoad32(obj + 0x20)) : ""; }
std::string ClassName(uint32_t obj) { return obj ? NameOf(GuestLoad32(obj + 0x24)) : ""; }

// Byte offset of a property by name in a class or its supers, 0 when absent.
uint32_t PropertyOffset(uint32_t cls, const char* name)
{
    for (uint32_t depth = 0; cls && depth < 16; cls = GuestLoad32(cls + 0x2C), depth++)
        for (uint32_t f = GuestLoad32(cls + 0x40), n = 0; f && n < 4000; f = GuestLoad32(f + 0x30), n++)
            if (NameOf(f) == name)
                return GuestLoad32(f + 0x48) >> 16;
    return 0;
}

uint32_t g_controller, g_controllerClass;
float g_gameDefault = 0; // the controller's DefaultFOV before any override (75)
std::atomic<float> g_userFov{ 0.0f };
std::unordered_map<uint32_t, bool> g_classIsController; // class object -> name contains PlayerController
struct Offsets
{
    uint32_t samCamera = 0, desired = 0, def = 0, angle = 0;
} g_off;

float LoadFloat(uint32_t a)
{
    const uint32_t bits = GuestLoad32(a);
    float v;
    memcpy(&v, &bits, 4);
    return v;
}
void StoreFloat(uint32_t a, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    GuestStore32(a, bits);
}

} // namespace

uint32_t FovController() { return g_controller; }

// FName index of a name (scan of GNames), 0 when absent. Cached per name.
uint32_t GuestFNameIndex(const char* name)
{
    static std::unordered_map<std::string, uint32_t> cache;
    if (auto it = cache.find(name); it != cache.end() && it->second && GuestFNameOf(it->second) == name)
        return it->second;
    for (uint32_t i = 1, n = GuestLoad32(0x82F284D8); i < n && i < 2000000; i++)
        if (GuestFNameOf(i) == name)
            return cache[name] = i;
    return 0;
}

// The controller's pawn property offset (0 when absent) and pawn object.
uint32_t FovPawn()
{
    static uint32_t cls = 0, off = 0;
    if (!g_controller)
        return 0;
    if (cls != g_controllerClass)
        cls = g_controllerClass, off = PropertyOffset(cls, "Pawn");
    return off ? GuestLoad32(g_controller + off) : 0;
}

uint32_t FovPawnPropertyOffset(const char* name)
{
    const uint32_t pawn = FovPawn();
    return pawn && GuestRangeReadable(g_base + pawn, 0x50) ? PropertyOffset(GuestLoad32(pawn + 0x24), name) : 0;
}

void SetFovOverride(float degrees) { g_userFov = degrees; }

void FovReset()
{
    g_controller = g_controllerClass = 0;
    g_gameDefault = 0;
    g_classIsController.clear();
    g_off = {};
}

void FovSeeObject(uint32_t obj)
{
    if (!obj)
        return;
    const uint32_t cls = GuestLoad32(obj + 0x24);
    if (!cls)
        return;
    if (cls == g_controllerClass)
    {
        g_controller = obj;
        return;
    }
    auto it = g_classIsController.find(cls);
    if (it == g_classIsController.end())
        it = g_classIsController.emplace(cls, NameOf(cls).find("PlayerController") != std::string::npos).first;
    if (!it->second)
        return;
    g_controller = obj;
    g_controllerClass = cls;
    g_off.samCamera = PropertyOffset(cls, "m_samCameraFOV");
    g_off.desired = PropertyOffset(cls, "DesiredFOV");
    g_off.def = PropertyOffset(cls, "DefaultFOV");
    g_off.angle = PropertyOffset(cls, "FovAngle");
    if (g_off.def && !g_gameDefault)
        g_gameDefault = LoadFloat(obj + g_off.def);
    RuntimeLog("[fov] controller %08X %s: m_samCameraFOV +%X %g, DesiredFOV +%X %g, DefaultFOV +%X %g, FovAngle +%X %g\n", obj,
        NameOf(cls).c_str(), g_off.samCamera, LoadFloat(obj + g_off.samCamera), g_off.desired, LoadFloat(obj + g_off.desired), g_off.def,
        LoadFloat(obj + g_off.def), g_off.angle, LoadFloat(obj + g_off.angle));
}

// Engine tick (travel_trace.cpp sub_825C6C68 hook). The view follows FovAngle, which the scripts ease
// toward DesiredFOV; zooms set DesiredFOV and ResetFOV restores DefaultFOV. So: DefaultFOV = the
// user's value, and DesiredFOV too while it sits at a default (not zoomed). The game's own value
// (75) writes nothing.
// SCDA_FOV_TEST=<sam|desired|angle>:<degrees>: write that property every tick instead (diagnostic).

void FovTick()
{
    // SCDA_DUMP_OBJECTS=<class>[,<class>..] (#43 font RE): at tick SCDA_DUMP_OBJECTS_AT (default 600),
    // logs every live object of those classes (address, name, outer) and its first 0x100 bytes.
    if (static const char* dumpObjects = getenv("SCDA_DUMP_OBJECTS"); dumpObjects)
    {
        static int ticks = 0;
        static const int at = getenv("SCDA_DUMP_OBJECTS_AT") ? atoi(getenv("SCDA_DUMP_OBJECTS_AT")) : 600;
        if (++ticks == at)
        {
            // SCDA_DUMP_MEM=<hex addr>:<hex len>[,..] at the same tick.
            for (const char* m = getenv("SCDA_DUMP_MEM"); m && *m;)
            {
                char* end;
                const uint32_t addr = uint32_t(strtoul(m, &end, 16));
                const uint32_t len = *end == ':' ? uint32_t(strtoul(end + 1, &end, 16)) : 0x100;
                if (len >= 0x1000 && GuestRangeReadable(g_base + addr, len)) // big: raw file mem_<addr>.bin
                {
                    char name[32];
                    snprintf(name, sizeof(name), "mem_%08X.bin", addr);
                    if (FILE* f = fopen(name, "wb"))
                        fwrite(g_base + addr, 1, len, f), fclose(f);
                    m = *end == ',' ? end + 1 : end;
                    continue;
                }
                for (uint32_t off = 0; off < len && GuestRangeReadable(g_base + addr + off, 16); off += 16)
                    RuntimeLog("[mem] %08X %08X %08X %08X %08X\n", addr + off, GuestLoad32(addr + off), GuestLoad32(addr + off + 4),
                        GuestLoad32(addr + off + 8), GuestLoad32(addr + off + 12));
                m = *end == ',' ? end + 1 : end;
            }
            // SCDA_FIND_BYTES=<hex>: every guest address (readable 64 KB pages) holding that byte string.
            // SCDA_FIND_U32=<hex value>:<hex mask>: aligned big-endian dwords with (v & mask) == value.
            if (const char* fu = getenv("SCDA_FIND_U32"))
            {
                char* end;
                const uint32_t value = uint32_t(strtoul(fu, &end, 16)), mask = *end == ':' ? uint32_t(strtoul(end + 1, nullptr, 16)) : ~0u;
                int hits = 0;
                const int maxHits = getenv("SCDA_FIND_MAX") ? atoi(getenv("SCDA_FIND_MAX")) : 64;
                for (uint64_t page = 0x40000000; page < 0x100000000ull && hits < maxHits; page += 0x10000)
                    if (GuestRangeReadable(g_base + page, 0x10000))
                        for (uint32_t i = 0; i < 0x10000 && hits < maxHits; i += 4)
                            if ((GuestLoad32(uint32_t(page + i)) & mask) == value)
                                RuntimeLog("[find32] %08llX = %08X\n", (unsigned long long)(page + i), GuestLoad32(uint32_t(page + i))), hits++;
            }
            if (const char* hex = getenv("SCDA_FIND_BYTES"))
            {
                std::string pat;
                for (const char* h = hex; h[0] && h[1]; h += 2)
                    pat += char(strtoul(std::string(h, 2).c_str(), nullptr, 16));
                int hits = 0;
                for (uint64_t page = 0x40000000; page < 0x100000000ull && hits < 64; page += 0x10000)
                {
                    if (!GuestRangeReadable(g_base + page, 0x10000))
                        continue;
                    const char* p = (const char*)(g_base + page);
                    for (size_t i = 0; i + pat.size() <= 0x10000; i++)
                        if (p[i] == pat[0] && !memcmp(p + i, pat.data(), pat.size()))
                        {
                            RuntimeLog("[find] %08llX\n", (unsigned long long)(page + i));
                            if (++hits >= 64)
                                break;
                        }
                }
            }
            const std::string list = std::string(",") + dumpObjects + ",";
            const uint32_t data = GuestLoad32(0x82E1F994), num = GuestLoad32(0x82E1F998);
            if (data && num < 4000000 && GuestRangeReadable(g_base + data, size_t(num) * 4))
                for (uint32_t i = 0; i < num; i++)
                {
                    const uint32_t o = GuestLoad32(data + i * 4);
                    if (!o || !GuestRangeReadable(g_base + o, 0x100))
                        continue;
                    const std::string cls = ClassName(o);
                    if (list.find("," + cls + ",") == std::string::npos)
                        continue;
                    RuntimeLog("[objects] %s %s @%08X\n", cls.c_str(), NameOf(o).c_str(), o);
                    for (uint32_t off = 0; off < 0x100; off += 16)
                    {
                        char line[80];
                        int n = snprintf(line, sizeof(line), "  +%02X", off);
                        for (uint32_t k = 0; k < 16; k += 4)
                            n += snprintf(line + n, sizeof(line) - n, " %08X", GuestLoad32(o + off + k));
                        RuntimeLog("%s\n", line);
                    }
                    if (cls != "Font")
                        continue;
                    // UFont: +0x2C CharactersPerPage, +0x30 TArray<FFontPage{UTexture*, TArray<FFontCharacter{U,V,USize,VSize}>}>
                    const uint32_t pages = GuestLoad32(o + 0x30), npages = GuestLoad32(o + 0x34);
                    for (uint32_t p = 0; p < npages && p < 16; p++)
                    {
                        const uint32_t tex = GuestLoad32(pages + p * 16), chars = GuestLoad32(pages + p * 16 + 4), nchars = GuestLoad32(pages + p * 16 + 8);
                        RuntimeLog("[font] %s page %u texture %s %s @%08X chars %u @%08X\n", NameOf(o).c_str(), p, ClassName(tex).c_str(),
                            NameOf(tex).c_str(), tex, nchars, chars);
                        for (uint32_t c = 0; c < nchars; c++)
                            RuntimeLog("[glyph] %s %u %d %d %d %d\n", NameOf(o).c_str(), p * GuestLoad32(o + 0x2C) + c, int(GuestLoad32(chars + c * 16)),
                                int(GuestLoad32(chars + c * 16 + 4)), int(GuestLoad32(chars + c * 16 + 8)), int(GuestLoad32(chars + c * 16 + 12)));
                        if (tex && GuestRangeReadable(g_base + tex, 0x200))
                            for (uint32_t off = 0; off < 0x200; off += 16)
                                RuntimeLog("  tex+%03X %08X %08X %08X %08X\n", off, GuestLoad32(tex + off), GuestLoad32(tex + off + 4),
                                    GuestLoad32(tex + off + 8), GuestLoad32(tex + off + 12));
                    }
                }
        }
    }
    // Reflection dumps, once a controller exists (finding script properties without the packages):
    // SCDA_DUMP_NAMES=<sub>[,<sub>..] logs every GNames entry containing a substring (case-insensitive);
    // SCDA_DUMP_PROPS=<class>[,<class>..] logs each class's own properties + byte offsets, found
    // through GObjects (TArray<UObject*> at 0x82E1F994).
    static const char* dumpNames = getenv("SCDA_DUMP_NAMES");
    static const char* dumpProps = getenv("SCDA_DUMP_PROPS");
    static bool dumped = false;
    if ((dumpNames || dumpProps || getenv("SCDA_FIND_PROP")) && !dumped && g_controller)
    {
        dumped = true;
        auto lower = [](std::string s) {
            for (char& c : s)
                c = char(tolower(uint8_t(c)));
            return s;
        };
        auto matches = [](const std::string& list, const std::string& s, bool substring) {
            for (size_t p = 0; p < list.size();)
            {
                const size_t e = list.find(',', p);
                const std::string item = list.substr(p, e == std::string::npos ? std::string::npos : e - p);
                if (!item.empty() && (substring ? s.find(item) != std::string::npos : s == item))
                    return true;
                p = e == std::string::npos ? list.size() : e + 1;
            }
            return false;
        };
        if (dumpNames)
            for (uint32_t i = 0, n = GuestLoad32(0x82F284D8); i < n; i++)
                if (const std::string name = GuestFNameOf(i); matches(lower(dumpNames), lower(name), true))
                    RuntimeLog("[names] %u %s\n", i, name.c_str());
        const uint32_t data = GuestLoad32(0x82E1F994), num = GuestLoad32(0x82E1F998);
        // SCDA_FIND_PROP=<name>[,<name>..]: every class that declares a field with that name, and its offset.
        static const char* findProp = getenv("SCDA_FIND_PROP");
        if (findProp && data && num < 4000000 && GuestRangeReadable(g_base + data, size_t(num) * 4))
            for (uint32_t i = 0; i < num; i++)
            {
                const uint32_t o = GuestLoad32(data + i * 4);
                if (!o || !GuestRangeReadable(g_base + o, 0x50) || ClassName(o) != "Class")
                    continue;
                for (uint32_t f = GuestLoad32(o + 0x40), n = 0; f && n < 4000; f = GuestLoad32(f + 0x30), n++)
                    if (matches(findProp, NameOf(f), false))
                        RuntimeLog("[findprop] %s.%s %s +%X\n", NameOf(o).c_str(), NameOf(f).c_str(), ClassName(f).c_str(), GuestLoad32(f + 0x48) >> 16);
            }
        if (dumpProps && data && num < 4000000 && GuestRangeReadable(g_base + data, size_t(num) * 4))
            for (uint32_t i = 0; i < num; i++)
            {
                const uint32_t o = GuestLoad32(data + i * 4);
                if (!o || !GuestRangeReadable(g_base + o, 0x50) || ClassName(o) != "Class" || !matches(dumpProps, NameOf(o), false))
                    continue;
                for (uint32_t f = GuestLoad32(o + 0x40), n = 0; f && n < 4000; f = GuestLoad32(f + 0x30), n++)
                    RuntimeLog("[props] %s.%s %s +%X\n", NameOf(o).c_str(), NameOf(f).c_str(), ClassName(f).c_str(), GuestLoad32(f + 0x48) >> 16);
            }
    }
    if (!g_controller)
    {
        MouseLookSetLive(false);
        SetWheelMode(WheelMode::None);
        return;
    }
    // Wheel mode (input.h WheelModeForState, issues #35/#38/#39): the player controller's script state
    // is the UState at StateFrame (UObject +0xC) +4; the pause menu sets Level.Pauser. Keypads, locks,
    // computers, menus and every other non-walking state get full keyboard deflection.
    // SCDA_TRACE_STATE=1 logs each change.
    {
        static uint32_t cls = 0, levelOff = 0, pauserOff = 0, lastState = 0;
        static std::string stateName;
        static const bool traceState = getenv("SCDA_TRACE_STATE") != nullptr;
        if (cls != g_controllerClass)
            cls = g_controllerClass, levelOff = PropertyOffset(cls, "Level"), pauserOff = 0, lastState = 0;
        const uint32_t level = levelOff ? GuestLoad32(g_controller + levelOff) : 0;
        if (level && !pauserOff && GuestRangeReadable(g_base + level, 0x50))
            pauserOff = PropertyOffset(GuestLoad32(level + 0x24), "Pauser");
        const bool paused = level && pauserOff && GuestLoad32(level + pauserOff);
        const uint32_t frame = GuestLoad32(g_controller + 0xC);
        uint32_t state = 0;
        if (frame && GuestRangeReadable(g_base + frame, 8))
            state = GuestLoad32(frame + 4);
        if (state != lastState)
        {
            lastState = state;
            stateName = state && GuestRangeReadable(g_base + state, 0x50) && ClassName(state) == "State" ? NameOf(state) : "";
        }
        const WheelMode mode = paused ? WheelMode::None : WheelModeForState(stateName.c_str());
        static bool lastPaused = false;
        static std::string lastName;
        if (traceState && (stateName != lastName || paused != lastPaused))
            RuntimeLog("[state] %s%s wheel mode %d\n", stateName.empty() ? "?" : stateName.c_str(), paused ? " (paused)" : "", int(mode));
        lastName = stateName, lastPaused = paused;
        SetWheelMode(mode);
    }
    // Weapon out (input.h SetWeaponOut): the pawn's WeaponStance (0 = holstered, 2 = drawn, seen in
    // Kinshasa 1 when X draws the pistol). The offset is looked up once per pawn class.
    {
        static uint32_t pawnClass = 0, stanceOff = 0;
        const uint32_t pawn = FovPawn();
        const uint32_t cls = pawn && GuestRangeReadable(g_base + pawn, 0x50) ? GuestLoad32(pawn + 0x24) : 0;
        if (cls != pawnClass)
            pawnClass = cls, stanceOff = cls ? PropertyOffset(cls, "WeaponStance") : 0;
        SetWeaponOut(stanceOff && GuestLoad32(pawn + stanceOff) != 0);
    }
    // SCDA_TRACE_PAWN=<prop>[,<prop>..]: log the pawn's 32-bit value at each property's offset on change.
    if (static const char* tracePawn = getenv("SCDA_TRACE_PAWN"); tracePawn)
    {
        static std::unordered_map<std::string, uint32_t> last;
        const uint32_t pawn = FovPawn();
        std::string list = tracePawn;
        for (size_t p = 0; pawn && p < list.size();)
        {
            const size_t e = std::min(list.find(',', p), list.size());
            const std::string prop = list.substr(p, e - p);
            p = e + 1;
            if (const uint32_t off = FovPawnPropertyOffset(prop.c_str()))
            {
                const uint32_t v = GuestLoad32(pawn + off);
                if (auto it = last.find(prop); it == last.end() || it->second != v)
                {
                    last[prop] = v;
                    RuntimeLog("[pawn] %s +%X = %08X\n", prop.c_str(), off, v);
                }
            }
        }
    }
    // Mouse look (input.h MouseToLook): every tick, this tick's mouse total into aMouseX/aMouseY (0 when
    // idle, so a value never lingers). Only while the controller object still has its class (not stale
    // across a level change).
    {
        static uint32_t cls = 0, offX = 0, offY = 0;
        static const bool testMouse = getenv("SCDA_TEST_MOUSEX") != nullptr;
        // States that do not turn the view from aMouseX (briefings, menus, and any right-stick minigame
        // such as a lock) fall back to the stick mapping: 6 ticks of yaw writes with no yaw change switch
        // to the stick, any yaw change (stick, pad, script) switches back. A gap of over 100 ms since the
        // last tick (load hitch) drops the pending total instead of turning it all at once.
        static uint32_t rotOff = 0, lastYaw = 0;
        static int stuck = 0;
        static bool fallback = false;
        static uint64_t lastMs = 0;
        static float lastX = 0;
        if (cls != g_controllerClass)
            cls = g_controllerClass, offX = PropertyOffset(cls, "aMouseX"), offY = PropertyOffset(cls, "aMouseY"),
            rotOff = PropertyOffset(cls, "Rotation"), stuck = 0, fallback = false;
        const bool valid = offX && offY && rotOff && GuestLoad32(g_controller + 0x24) == g_controllerClass && !testMouse;
        const uint32_t yaw = valid ? GuestLoad32(g_controller + rotOff + 4) : 0;
        const bool yawMoved = yaw != lastYaw;
        lastYaw = yaw;
        if (fallback && yawMoved)
        {
            fallback = false, stuck = 0;
            RuntimeLog("[mouse] view turns again: direct mouse look\n");
        }
        const uint64_t now = GetTickCount64();
        const bool gap = now - lastMs > 100;
        lastMs = now;
        MouseLookSetLive(valid && !fallback);
        if (valid)
        {
            float x = 0, y = 0;
            MouseLookTake(x, y);
            if (gap || fallback)
                x = y = 0;
            stuck = lastX != 0 && !yawMoved ? stuck + 1 : 0; // last tick's write had its chance to turn
            lastX = x;
            if (stuck >= 6)
            {
                fallback = true, x = y = 0, lastX = 0;
                RuntimeLog("[mouse] view not turning: mouse drives the right stick\n");
            }
            StoreFloat(g_controller + offX, x);
            StoreFloat(g_controller + offY, y);
        }
    }
    // SCDA_TRACE_ROT=1: per tick, the controller's Rotation (yaw/pitch, 65536 = 360 deg) and its input
    // axes (issue #29: how the game turns stick deflection into view rotation).
    static const bool traceRot = getenv("SCDA_TRACE_ROT") != nullptr;
    if (traceRot)
    {
        static uint32_t cls = 0, rot = 0, turn = 0, baseX = 0, mouseX = 0, mouseY = 0, lookUp = 0;
        if (cls != g_controllerClass)
        {
            cls = g_controllerClass;
            rot = PropertyOffset(cls, "Rotation"), turn = PropertyOffset(cls, "aTurn"), baseX = PropertyOffset(cls, "aBaseX");
            mouseX = PropertyOffset(cls, "aMouseX"), mouseY = PropertyOffset(cls, "aMouseY"), lookUp = PropertyOffset(cls, "aLookUp");
            RuntimeLog("[rot] offsets Rotation +%X aTurn +%X aBaseX +%X aMouseX +%X aLookUp +%X\n", rot, turn, baseX, mouseX, lookUp);
        }
        auto f = [&](uint32_t o) { return o ? LoadFloat(g_controller + o) : 0.0f; };
        // SCDA_TEST_MOUSEX=<v> / SCDA_TEST_YAW=<units>: write aMouseX / add to yaw every tick (does it stick?).
        static const char* tmx = getenv("SCDA_TEST_MOUSEX");
        static const char* tyaw = getenv("SCDA_TEST_YAW");
        static int tick = 0;
        tick++;
        // SCDA_TEST_STALL=<every>:<ms>: sleep in the tick every N ticks (is the mouse scaled by DeltaTime?).
        static int stallEvery = 0, stallMs = 0;
        static const bool stallParsed = getenv("SCDA_TEST_STALL") && sscanf(getenv("SCDA_TEST_STALL"), "%d:%d", &stallEvery, &stallMs) == 2;
        if (stallParsed && stallEvery > 0 && tick % stallEvery == 0)
            Sleep(DWORD(stallMs));
        if (tmx && mouseX && mouseY)
        {
            // <x>,<y>[,<on ticks>,<off ticks>]
            float x = 0, y = 0;
            int on = 1, off = 0;
            sscanf(tmx, "%f,%f,%d,%d", &x, &y, &on, &off);
            const bool active = off <= 0 || tick % (on + off) < on;
            StoreFloat(g_controller + mouseX, active ? x : 0.0f);
            StoreFloat(g_controller + mouseY, active ? y : 0.0f);
        }
        if (tyaw && rot)
            GuestStore32(g_controller + rot + 4, GuestLoad32(g_controller + rot + 4) + uint32_t(atoi(tyaw)));
        if (rot)
            RuntimeLog("[rot] pitch %d yaw %d aTurn %g aBaseX %g aMouseX %g aMouseY %g aLookUp %g\n", int32_t(GuestLoad32(g_controller + rot)),
                int32_t(GuestLoad32(g_controller + rot + 4)), f(turn), f(baseX), f(mouseX), f(mouseY), f(lookUp));
    }
    static const char* test = getenv("SCDA_FOV_TEST");
    if (!test)
    {
        const float user = g_userFov;
        if (!g_off.def || !g_off.desired || !g_gameDefault || user < 1.0f)
            return;
        const float def = LoadFloat(g_controller + g_off.def), desired = LoadFloat(g_controller + g_off.desired);
        if (user == g_gameDefault && def == g_gameDefault)
            return;
        if (desired == def || desired == g_gameDefault)
            StoreFloat(g_controller + g_off.desired, user);
        StoreFloat(g_controller + g_off.def, user);
        return;
    }
    const char* colon = strchr(test, ':');
    const float v = colon ? float(atof(colon + 1)) : 90.0f;
    const std::string which(test, colon ? size_t(colon - test) : strlen(test));
    if (which == "sam" && g_off.samCamera)
        StoreFloat(g_controller + g_off.samCamera, v);
    else if (which == "desired" && g_off.desired && g_off.def)
    {
        StoreFloat(g_controller + g_off.desired, v);
        StoreFloat(g_controller + g_off.def, v);
    }
    else if (which == "angle" && g_off.angle)
        StoreFloat(g_controller + g_off.angle, v);
}
