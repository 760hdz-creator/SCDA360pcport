#include <platform/win32_compat.h>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <runtime.h>
#include <watchdog.h>
#include <gpu/frame_queue.h>

struct WatchedThread
{
    PPCContext* ctx;
    DWORD hostThread;
    std::atomic<const char*> blocking{ nullptr };
};

static std::mutex g_watchMutex;
static std::map<uint32_t, WatchedThread*> g_watched;
static thread_local WatchedThread* t_self;

void WatchdogRegisterThread(uint32_t guestThreadId, PPCContext* ctx)
{
    auto* w = new WatchedThread{ ctx, GetCurrentThreadId() };
    std::lock_guard lock(g_watchMutex);
    g_watched[guestThreadId] = w;
    t_self = w;
}

void WatchdogUnregisterThread(uint32_t guestThreadId)
{
    std::lock_guard lock(g_watchMutex);
    auto it = g_watched.find(guestThreadId);
    if (it == g_watched.end())
        return;
    if (t_self == it->second)
        t_self = nullptr;
    delete it->second;
    g_watched.erase(it);
}

WatchdogBlockScope::WatchdogBlockScope(const char* importName)
    : previous(t_self ? t_self->blocking.exchange(importName) : nullptr)
{
}

WatchdogBlockScope::~WatchdogBlockScope()
{
    if (t_self)
        t_self->blocking = previous;
}

PPCContext* WatchdogCurrentContext() { return t_self ? t_self->ctx : nullptr; }

static uint32_t Load32(const uint8_t* base, uint32_t addr) { return _byteswap_ulong(*(const uint32_t*)(base + addr)); }

// The walk also runs from the crash handler: never fault on a guard page or unmapped memory.
static bool Readable(const uint8_t* p)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
        return false;
    return !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (uint8_t*)mbi.BaseAddress + mbi.RegionSize >= p + 4;
}

std::vector<uint32_t> WalkGuestStack(const uint8_t* guestBase, uint32_t r1, uint32_t lr, int maxFrames)
{
    std::vector<uint32_t> frames{ lr };
    uint32_t sp = r1;
    while ((int)frames.size() < maxFrames && sp >= 8 && (sp & 3) == 0)
    {
        if (!Readable(guestBase + sp))
            break;
        uint32_t back = Load32(guestBase, sp);
        if (back == 0 || back <= sp || back < 8)
            break;
        if (!Readable(guestBase + back - 8))
            break;
        frames.push_back(Load32(guestBase, back - 8));
        sp = back;
    }
    return frames;
}

std::string WatchdogReport(const uint8_t* guestBase)
{
    std::lock_guard lock(g_watchMutex);
    std::string out;
    char buf[64];
    for (auto& [id, w] : g_watched)
    {
        const char* in = w->blocking.load();
        // [current] = the thread producing this report (the faulting one, from the crash handler).
        snprintf(buf, sizeof(buf), "[watchdog] thread %u%s in %s stack:", id,
            w->hostThread == GetCurrentThreadId() ? " [current]" : "", in ? in : "(guest code)");
        out += buf;
        for (uint32_t a : WalkGuestStack(guestBase, w->ctx->r1.u32, uint32_t(w->ctx->lr), 16))
        {
            snprintf(buf, sizeof(buf), " 0x%08X", a);
            out += buf;
        }
        // Callee-saved registers as last stored (frames above the stack walk keep their state here).
        snprintf(buf, sizeof(buf), " r28-r31 %08X %08X %08X %08X", w->ctx->r28.u32, w->ctx->r29.u32, w->ctx->r30.u32, w->ctx->r31.u32);
        out += buf;
        out += "\n";
    }
    // SCDA_PEEK=<addr>[,<addr>...]: guest dwords to show with each dump (and the dword each points at).
    for (const char* p = getenv("SCDA_PEEK"); p && *p;)
    {
        char* end;
        uint32_t addr = uint32_t(strtoul(p, &end, 0));
        if (end == p)
            break;
        uint32_t v = GuestLoad32(addr), deref = (v >= 0x10000 && v < 0xE0000000u) ? GuestLoad32(v & ~3u) : 0;
        snprintf(buf, sizeof(buf), "[watchdog] peek 0x%08X = 0x%08X (-> 0x%08X)\n", addr, v, deref);
        out += buf;
        p = *end == ',' ? end + 1 : end;
    }
    // SCDA_WATCHDOG_QUERY=1: the title's pending occlusion-query slots (sub_82848348 drains them with
    // GetData sub_82201948 before a save: table *0x832810A4, 2048 slots of 32 bytes, +8 query, +16
    // pending). Query: +0 device, +4 type, +20 fence; device +10768 -> completed fence, +10780 issued.
    static const bool queries = getenv("SCDA_WATCHDOG_QUERY") != nullptr;
    const uint32_t table = queries ? GuestLoad32(0x832810A4) : 0;
    for (uint32_t off = 0, shown = 0; table && off < 0x10000 && shown < 8; off += 32)
    {
        if (!GuestLoad32(table + off + 16))
            continue;
        shown++;
        const uint32_t q = GuestLoad32(table + off + 8), dev = q ? GuestLoad32(q) : 0;
        const uint32_t done = dev ? GuestLoad32(dev + 10768) : 0;
        char line[256];
        snprintf(line, sizeof(line),
            "[watchdog] query slot 0x%04X q %08X dev %08X type %u fence %08X | dev completed %08X issued %08X flags %02X | q+144 %08X +148 %08X\n",
            off, q, dev, q ? GuestLoad32(q + 4) : 0, q ? GuestLoad32(q + 20) : 0, done ? GuestLoad32(done) : 0,
            dev ? GuestLoad32(dev + 10780) : 0, dev ? *(guestBase + dev + 10809) : 0, q ? GuestLoad32(q + 144) : 0, q ? GuestLoad32(q + 148) : 0);
        out += line;
        // First result block (+24; GetData reads it through the 0xC0000000 view, +0x1000 above 0x1FE00000)
        // and the words GetData tests for the marker 0xFFFFFEED.
        const uint32_t v = q ? GuestLoad32(q + 24) : 0, phys = v & 0x1FFFFFFF;
        const uint32_t view = (((v >> 20) & 0xFFF) + 512 & 0x1000) + phys + 0xC0000000u;
        snprintf(line, sizeof(line), "[watchdog]   block %08X (phys %08X): %08X %08X %08X %08X | +16 %08X %08X\n", v, phys,
            GuestLoad32(view), GuestLoad32(view + 4), GuestLoad32(view + 8), GuestLoad32(view + 12), GuestLoad32(view + 16), GuestLoad32(view + 20));
        out += line;
        // Host history of the 32-byte blocks around the block (-0x40..+0x40).
        for (int d = -0x40; d <= 0x40; d += 0x20)
        {
            snprintf(line, sizeof(line), "[watchdog]   history %+d:", d);
            out += line + QueryHistoryText(v + d) + "\n";
        }
    }
    return out;
}

void WatchdogStart(unsigned seconds)
{
    std::thread([seconds]
    {
        for (int i = 0; i < 3; i++)
        {
            Sleep(seconds * 1000);
            RuntimeLog("%s", WatchdogReport(g_base).c_str());
        }
    }).detach();
}
