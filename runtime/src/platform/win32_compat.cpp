// Linux implementation of platform/win32_compat.h (see the header for the contract).
#ifndef _WIN32
#include <platform/win32_compat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <map>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <xmmintrin.h>

namespace
{
using Clock = std::chrono::steady_clock;

thread_local DWORD t_lastError;

struct Object;

// A blocked wait. Signals satisfy it at signal time (Win32: SetEvent wakes the threads waiting
// at that moment even if the event is reset right after; an auto-reset event or a semaphore
// count goes to the first waiter in line), so the waiter only sleeps until done is set.
struct Waiter
{
    std::condition_variable cv;
    Object* const* objs = nullptr;
    DWORD count = 0;
    bool waitAll = false;
    DWORD self = 0;
    bool done = false;
    DWORD result = WAIT_TIMEOUT;
};

enum class Kind { Event, Semaphore, Mutex, Thread, Timer, File, Find, Process };

struct Object
{
    Kind kind;
    std::atomic<int> refs{ 1 };
    // Sync state, all under g_sync.
    bool manualReset = false;
    bool signaled = false;       // event, thread (exited), timer
    LONG count = 0, maximum = 0; // semaphore
    DWORD owner = 0;             // mutex owner thread id (0 = free)
    DWORD recursion = 0;
    Clock::time_point due{};     // timer
    bool armed = false;
    std::vector<Waiter*> waiters;
    // Thread.
    pthread_t thread{};
    DWORD tid = 0;
    LPTHREAD_START_ROUTINE start = nullptr;
    void* arg = nullptr;
    DWORD suspendCount = 0;      // under g_sync
    bool started = false;        // passed its start gate
    bool terminated = false;
    std::atomic<bool> inHandler{ false }; // stopped in the suspend signal handler
    sem_t resume;                // posted to leave the handler
    sem_t parked;                // posted by the handler once stopped
    // File / find.
    int fd = -1;
    std::string path;
    std::vector<std::string> names;
    size_t next = 0;
    std::string dir;
};

std::mutex g_sync;
std::condition_variable g_gate; // thread start gates

thread_local Object* t_thread; // this thread's object (created on first use for foreign threads)
std::atomic<DWORD> g_nextTid{ 1000 };

Object* Obj(HANDLE h) { return (h && h != INVALID_HANDLE_VALUE) ? (Object*)h : nullptr; }

void Unref(Object* o)
{
    if (o->refs.fetch_sub(1) == 1)
    {
        if (o->fd >= 0)
            close(o->fd);
        if (o->kind == Kind::Thread)
        {
            sem_destroy(&o->resume);
            sem_destroy(&o->parked);
        }
        delete o;
    }
}

bool TrySatisfy(Waiter* w, Clock::time_point now);

// o changed state (g_sync held): hand it to its waiters in arrival order.
void Notify(Object* o)
{
    const auto now = Clock::now();
    // TrySatisfy never changes a waiters list (the woken thread unregisters itself).
    for (Waiter* w : o->waiters)
        if (!w->done && TrySatisfy(w, now))
            w->cv.notify_one();
}

Object* NewThreadObject()
{
    auto* o = new Object{ Kind::Thread };
    sem_init(&o->resume, 0, 0);
    sem_init(&o->parked, 0, 0);
    o->manualReset = true;
    o->tid = g_nextTid++;
    return o;
}

Object* Self()
{
    if (!t_thread)
    {
        Object* o = NewThreadObject();
        o->thread = pthread_self();
        o->started = true;
        t_thread = o; // foreign thread: the object lives as long as the process
    }
    return t_thread;
}

// --- waits (g_sync held) ---
bool Ready(Object* o, DWORD self, Clock::time_point now)
{
    switch (o->kind)
    {
    case Kind::Event: case Kind::Thread: case Kind::Process: return o->signaled;
    case Kind::Semaphore: return o->count > 0;
    case Kind::Mutex: return o->owner == 0 || o->owner == self;
    case Kind::Timer: return o->signaled || (o->armed && now >= o->due);
    default: return true; // files: signaled like Windows file handles
    }
}

void Take(Object* o, DWORD self)
{
    switch (o->kind)
    {
    case Kind::Event: if (!o->manualReset) o->signaled = false; break;
    case Kind::Semaphore: o->count--; break;
    case Kind::Mutex: o->owner = self; o->recursion++; break;
    case Kind::Timer: o->armed = false; o->signaled = o->manualReset; break;
    default: break;
    }
}

// Takes the objects w waits for if it can be satisfied now (g_sync held).
bool TrySatisfy(Waiter* w, Clock::time_point now)
{
    if (w->waitAll)
    {
        for (DWORD i = 0; i < w->count; i++)
            if (!Ready(w->objs[i], w->self, now))
                return false;
        for (DWORD i = 0; i < w->count; i++)
            Take(w->objs[i], w->self);
        w->result = WAIT_OBJECT_0;
    }
    else
    {
        DWORD i = 0;
        while (i < w->count && !Ready(w->objs[i], w->self, now))
            i++;
        if (i == w->count)
            return false;
        Take(w->objs[i], w->self);
        w->result = WAIT_OBJECT_0 + i;
    }
    w->done = true;
    return true;
}

DWORD Wait(DWORD count, const HANDLE* handles, bool waitAll, DWORD ms)
{
    if (!count || count > 64)
        return WAIT_FAILED;
    Object* objs[64];
    for (DWORD i = 0; i < count; i++)
        if (!(objs[i] = Obj(handles[i])))
        {
            t_lastError = ERROR_INVALID_HANDLE;
            return WAIT_FAILED;
        }
    const DWORD self = GetCurrentThreadId();
    const auto start = Clock::now();
    const auto deadline = ms == INFINITE ? Clock::time_point::max() : start + std::chrono::milliseconds(ms);
    Waiter w;
    w.objs = objs;
    w.count = count;
    w.waitAll = waitAll;
    w.self = self;
    std::unique_lock lock(g_sync);
    bool registered = false;
    for (;;)
    {
        const auto now = Clock::now();
        if (w.done || TrySatisfy(&w, now))
            break;
        if (now >= deadline)
            break;
        if (!registered)
        {
            for (DWORD i = 0; i < count; i++)
                objs[i]->waiters.push_back(&w);
            registered = true;
        }
        auto until = deadline;
        for (DWORD i = 0; i < count; i++)
            if (objs[i]->kind == Kind::Timer && objs[i]->armed && objs[i]->due < until)
                until = objs[i]->due;
        if (until == Clock::time_point::max())
            w.cv.wait(lock);
        else
            w.cv.wait_until(lock, until);
    }
    if (registered)
        for (DWORD i = 0; i < count; i++)
        {
            auto& v = objs[i]->waiters;
            for (auto it = v.begin(); it != v.end(); ++it)
                if (*it == &w)
                {
                    v.erase(it); // keeps arrival order for the others
                    break;
                }
        }
    const DWORD result = w.done ? w.result : WAIT_TIMEOUT;
    return result;
}

// --- threads ---
int SuspendSignal() { return SIGRTMIN + 1; }

void SuspendHandler(int)
{
    const int saved = errno;
    if (Object* o = t_thread)
    {
        o->inHandler = true;
        sem_post(&o->parked);
        while (sem_wait(&o->resume) != 0) {}
        if (o->terminated)
            for (;;) pause(); // TerminateThread: never runs again
        o->inHandler = false;
    }
    errno = saved;
}

void InstallSuspendHandler()
{
    static std::once_flag once;
    std::call_once(once, []
    {
        struct sigaction sa{};
        sa.sa_handler = SuspendHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        sigaction(SuspendSignal(), &sa, nullptr);
    });
}

void* ThreadEntry(void* p)
{
    auto* o = (Object*)p;
    t_thread = o;
    {
        std::unique_lock lock(g_sync);
        g_gate.wait(lock, [o] { return o->suspendCount == 0 || o->terminated; });
        o->started = !o->terminated;
    }
    if (o->started)
    {
        _mm_setcsr(0x1F80);
        o->start(o->arg);
    }
    {
        std::lock_guard lock(g_sync);
        o->signaled = true;
        Notify(o);
    }
    Unref(o); // the thread's own reference
    return nullptr;
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

int64_t ToFileTime(const struct timespec& ts)
{
    return (int64_t(ts.tv_sec) + 11644473600ll) * 10000000ll + ts.tv_nsec / 100;
}

FILETIME Split(int64_t t) { return FILETIME{ DWORD(t), DWORD(uint64_t(t) >> 32) }; }

DWORD Errno2Win(int e)
{
    switch (e)
    {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_FILE_EXISTS;
    default: return ERROR_ACCESS_DENIED;
    }
}

struct ProtectRange { uintptr_t end; DWORD protect; };
std::mutex g_protectMutex;
std::map<uintptr_t, ProtectRange> g_protect; // start -> range, non-overlapping, non-default only

int ToProt(DWORD p)
{
    switch (p & 0xFF)
    {
    case PAGE_NOACCESS: return PROT_NONE;
    case PAGE_READONLY: return PROT_READ;
    default: return PROT_READ | PROT_WRITE;
    }
}

// errno of a failed path operation -> Win32 error; ENOENT is PATH_NOT_FOUND when the parent
// directory is missing (as Windows reports it), FILE_NOT_FOUND otherwise.
DWORD PathError(int e, const std::string& path)
{
    if (e != ENOENT)
        return Errno2Win(e);
    const size_t slash = path.find_last_of('/');
    struct stat st;
    if (slash != std::string::npos && slash > 0 && (stat(path.substr(0, slash).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)))
        return ERROR_PATH_NOT_FOUND;
    return ERROR_FILE_NOT_FOUND;
}

bool Mapped(uintptr_t a)
{
    // msync fails with ENOMEM only for unmapped pages (no /proc parsing).
    return msync((void*)a, 4096, MS_ASYNC) == 0 || errno != ENOMEM;
}

void FillInfo(const struct stat& st, BY_HANDLE_FILE_INFORMATION* info)
{
    memset(info, 0, sizeof(*info));
    info->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    info->ftCreationTime = Split(ToFileTime(st.st_mtim));
    info->ftLastAccessTime = Split(ToFileTime(st.st_atim));
    info->ftLastWriteTime = Split(ToFileTime(st.st_mtim));
    info->dwVolumeSerialNumber = DWORD(st.st_dev);
    info->nFileSizeHigh = DWORD(uint64_t(st.st_size) >> 32);
    info->nFileSizeLow = DWORD(st.st_size);
    info->nNumberOfLinks = DWORD(st.st_nlink);
    info->nFileIndexHigh = DWORD(uint64_t(st.st_ino) >> 32);
    info->nFileIndexLow = DWORD(st.st_ino);
}

bool FillFind(Object* o, WIN32_FIND_DATAA* data)
{
    while (o->next < o->names.size())
    {
        const std::string& name = o->names[o->next++];
        struct stat st;
        if (stat((o->dir + "/" + name).c_str(), &st) != 0)
            continue;
        memset(data, 0, sizeof(*data));
        BY_HANDLE_FILE_INFORMATION fi;
        FillInfo(st, &fi);
        data->dwFileAttributes = fi.dwFileAttributes;
        data->ftCreationTime = fi.ftCreationTime;
        data->ftLastAccessTime = fi.ftLastAccessTime;
        data->ftLastWriteTime = fi.ftLastWriteTime;
        data->nFileSizeHigh = fi.nFileSizeHigh;
        data->nFileSizeLow = fi.nFileSizeLow;
        snprintf(data->cFileName, sizeof(data->cFileName), "%s", name.c_str());
        return true;
    }
    t_lastError = ERROR_NO_MORE_FILES;
    return false;
}

// WaitOnAddress: one condition variable per address bucket; waiters re-check the value.
struct AddressBucket
{
    std::mutex m;
    std::condition_variable cv;
};
AddressBucket g_buckets[64];
AddressBucket& Bucket(const volatile void* a) { return g_buckets[(uintptr_t(a) >> 3) & 63]; }
} // namespace

// --- handles and sync ---
BOOL CloseHandle(HANDLE h)
{
    Object* o = Obj(h);
    if (!o)
        return FALSE;
    if (o->kind == Kind::Process)
        return TRUE;
    Unref(o);
    return TRUE;
}

HANDLE GetCurrentProcess()
{
    static Object process{ Kind::Process };
    return &process;
}

HANDLE GetCurrentThread()
{
    Object* o = Self();
    o->refs++;
    return o;
}

BOOL DuplicateHandle(HANDLE, HANDLE src, HANDLE, HANDLE* dst, DWORD, BOOL, DWORD)
{
    Object* o = Obj(src);
    if (!o || !dst)
        return FALSE;
    o->refs++;
    *dst = o;
    return TRUE;
}

HANDLE CreateEventW(void*, BOOL manualReset, BOOL initialState, const WCHAR*)
{
    auto* o = new Object{ Kind::Event };
    o->manualReset = manualReset;
    o->signaled = initialState;
    return o;
}

BOOL SetEvent(HANDLE h)
{
    Object* o = Obj(h);
    if (!o)
        return FALSE;
    std::lock_guard lock(g_sync);
    o->signaled = true;
    Notify(o);
    return TRUE;
}

BOOL ResetEvent(HANDLE h)
{
    Object* o = Obj(h);
    if (!o)
        return FALSE;
    std::lock_guard lock(g_sync);
    o->signaled = false;
    return TRUE;
}

HANDLE CreateSemaphoreW(void*, LONG initial, LONG maximum, const WCHAR*)
{
    if (maximum <= 0 || initial < 0 || initial > maximum)
        return nullptr;
    auto* o = new Object{ Kind::Semaphore };
    o->count = initial;
    o->maximum = maximum;
    return o;
}

BOOL ReleaseSemaphore(HANDLE h, LONG count, LONG* previous)
{
    Object* o = Obj(h);
    if (!o || count <= 0)
        return FALSE;
    std::lock_guard lock(g_sync);
    if (previous)
        *previous = o->count;
    if (o->count > o->maximum - count)
        return FALSE; // ERROR_TOO_MANY_POSTS
    o->count += count;
    Notify(o);
    return TRUE;
}

HANDLE CreateMutexW(void*, BOOL initialOwner, const WCHAR*)
{
    auto* o = new Object{ Kind::Mutex };
    if (initialOwner)
    {
        o->owner = GetCurrentThreadId();
        o->recursion = 1;
    }
    return o;
}

BOOL ReleaseMutex(HANDLE h)
{
    Object* o = Obj(h);
    if (!o)
        return FALSE;
    std::lock_guard lock(g_sync);
    if (o->owner != GetCurrentThreadId())
        return FALSE;
    if (--o->recursion == 0)
    {
        o->owner = 0;
        Notify(o);
    }
    return TRUE;
}

DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return Wait(1, &h, false, ms); }
DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL) { return Wait(1, &h, false, ms); }
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL waitAll, DWORD ms) { return Wait(count, handles, waitAll, ms); }
DWORD WaitForMultipleObjectsEx(DWORD count, const HANDLE* handles, BOOL waitAll, DWORD ms, BOOL) { return Wait(count, handles, waitAll, ms); }

BOOL WaitOnAddress(volatile void* address, void* compare, SIZE_T size, DWORD ms)
{
    AddressBucket& b = Bucket(address);
    std::unique_lock lock(b.m);
    if (memcmp((const void*)address, compare, size) != 0)
        return TRUE;
    if (ms == INFINITE)
        b.cv.wait(lock);
    else if (b.cv.wait_for(lock, std::chrono::milliseconds(ms)) == std::cv_status::timeout)
    {
        t_lastError = 1460; // ERROR_TIMEOUT
        return FALSE;
    }
    return TRUE; // spurious wakeups are allowed by the Win32 contract too
}

void WakeByAddressSingle(void* address)
{
    AddressBucket& b = Bucket(address);
    std::lock_guard lock(b.m);
    b.cv.notify_all(); // the bucket is shared by several addresses
}

void WakeByAddressAll(void* address) { WakeByAddressSingle(address); }

HANDLE CreateWaitableTimerExW(void*, const WCHAR*, DWORD, DWORD)
{
    return new Object{ Kind::Timer }; // synchronization timer (auto reset)
}

BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER* due, LONG, void*, void*, BOOL)
{
    Object* o = Obj(h);
    if (!o || !due)
        return FALSE;
    const int64_t t = due->QuadPart;
    std::lock_guard lock(g_sync);
    o->due = Clock::now() + std::chrono::nanoseconds(t < 0 ? -t * 100 : 0);
    o->armed = true;
    o->signaled = false;
    Notify(o); // due now (0)
    for (Waiter* w : o->waiters) // the rest re-arm their sleep for the new due time
        w->cv.notify_one();
    return TRUE;
}

// --- threads ---
HANDLE CreateThread(void*, SIZE_T stack, LPTHREAD_START_ROUTINE start, void* arg, DWORD flags, DWORD* id)
{
    InstallSuspendHandler();
    Object* o = NewThreadObject();
    o->start = start;
    o->arg = arg;
    o->suspendCount = (flags & CREATE_SUSPENDED) ? 1 : 0;
    o->refs = 2; // caller's handle + the thread itself
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack ? (stack + 0xFFFF) & ~SIZE_T(0xFFFF) : 1024 * 1024);
    const int err = pthread_create(&o->thread, &attr, ThreadEntry, o);
    pthread_attr_destroy(&attr);
    if (err)
    {
        sem_destroy(&o->resume);
        sem_destroy(&o->parked);
        delete o;
        t_lastError = 8; // ERROR_NOT_ENOUGH_MEMORY
        return nullptr;
    }
    pthread_detach(o->thread);
    if (id)
        *id = o->tid;
    return o;
}

DWORD ResumeThread(HANDLE h)
{
    Object* o = Obj(h);
    if (!o || o->kind != Kind::Thread)
        return DWORD(-1);
    std::lock_guard lock(g_sync);
    const DWORD prev = o->suspendCount;
    if (prev == 0)
        return 0;
    if (--o->suspendCount == 0)
    {
        if (!o->started)
            g_gate.notify_all();
        else
            sem_post(&o->resume); // SuspendThread waited for the handler, so it is there
    }
    return prev;
}

DWORD SuspendThread(HANDLE h)
{
    Object* o = Obj(h);
    if (!o || o->kind != Kind::Thread)
        return DWORD(-1);
    std::unique_lock lock(g_sync);
    if (o->signaled)
        return DWORD(-1); // exited
    const DWORD prev = o->suspendCount++;
    if (prev == 0 && o->started)
    {
        if (o == t_thread)
        {
            // Self-suspend (the loading-screen thread parks itself until the main thread resumes
            // it, sub_821E2208): block until ResumeThread brings the count back to 0.
            o->inHandler = true;
            lock.unlock();
            while (sem_wait(&o->resume) != 0) {}
            if (o->terminated)
                for (;;) pause(); // TerminateThread while parked: never runs again
            o->inHandler = false;
            return prev;
        }
        // Signal and wait under g_sync: the target cannot exit (its exit takes g_sync) and
        // the handler takes no lock.
        if (pthread_kill(o->thread, SuspendSignal()) != 0)
        {
            o->suspendCount--;
            return DWORD(-1);
        }
        while (sem_wait(&o->parked) != 0) {}
    }
    return prev;
}

BOOL TerminateThread(HANDLE h, DWORD)
{
    Object* o = Obj(h);
    if (!o || o->kind != Kind::Thread)
        return FALSE;
    std::lock_guard lock(g_sync);
    if (o->signaled)
        return TRUE;
    if (o->started && !o->inHandler)
        return FALSE; // only suspended threads (see header)
    o->terminated = true;
    if (o->started)
    {
        sem_post(&o->resume); // the handler parks for good
        o->signaled = true;
        Notify(o);
        // The thread's own reference is never released (its stack and object stay).
    }
    else
        g_gate.notify_all(); // ThreadEntry skips start and exits normally
    return TRUE;
}

void ExitThread(DWORD)
{
    Object* o = t_thread;
    if (o && o->start)
    {
        {
            std::lock_guard lock(g_sync);
            o->signaled = true;
            Notify(o);
        }
        Unref(o);
    }
    pthread_exit(nullptr);
}

void ExitProcess(UINT code)
{
    fflush(nullptr);
    _exit(int(code));
}

DWORD GetCurrentThreadId() { return Self()->tid; }

DWORD GetThreadId(HANDLE h)
{
    Object* o = Obj(h);
    return o && o->kind == Kind::Thread ? o->tid : 0;
}

BOOL SwitchToThread() { return sched_yield() == 0; }

void Sleep(DWORD ms)
{
    if (ms == 0)
    {
        sched_yield();
        return;
    }
    struct timespec ts{ time_t(ms / 1000), long(ms % 1000) * 1000000l };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

BOOL GetThreadContext(HANDLE h, CONTEXT*) { return Obj(h) != nullptr; }

// --- time ---
BOOL QueryPerformanceCounter(LARGE_INTEGER* c)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    c->QuadPart = int64_t(ts.tv_sec) * 1000000000ll + ts.tv_nsec;
    return TRUE;
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER* f)
{
    f->QuadPart = 1000000000ll;
    return TRUE;
}

ULONGLONG GetTickCount64()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ULONGLONG(ts.tv_sec) * 1000 + ULONGLONG(ts.tv_nsec) / 1000000;
}

DWORD GetTickCount() { return DWORD(GetTickCount64()); }

void GetSystemTimeAsFileTime(FILETIME* ft)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *ft = Split(ToFileTime(ts));
}

DWORD GetTimeZoneInformation(TIME_ZONE_INFORMATION* tz)
{
    memset(tz, 0, sizeof(*tz));
    time_t now = time(nullptr);
    struct tm local;
    localtime_r(&now, &local);
    // Bias = UTC - local in minutes (current offset, DST included, reported as standard time).
    tz->Bias = LONG(-local.tm_gmtoff / 60);
    return TIME_ZONE_ID_UNKNOWN;
}

BOOL FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* st)
{
    const int64_t t = int64_t(uint64_t(ft->dwHighDateTime) << 32 | ft->dwLowDateTime);
    if (t < 0)
        return FALSE;
    const time_t secs = time_t(t / 10000000 - 11644473600ll);
    struct tm tm;
    if (!gmtime_r(&secs, &tm))
        return FALSE;
    st->wYear = WORD(tm.tm_year + 1900);
    st->wMonth = WORD(tm.tm_mon + 1);
    st->wDayOfWeek = WORD(tm.tm_wday);
    st->wDay = WORD(tm.tm_mday);
    st->wHour = WORD(tm.tm_hour);
    st->wMinute = WORD(tm.tm_min);
    st->wSecond = WORD(tm.tm_sec);
    st->wMilliseconds = WORD((t / 10000) % 1000);
    return TRUE;
}

BOOL SystemTimeToFileTime(const SYSTEMTIME* st, FILETIME* ft)
{
    if (st->wMonth < 1 || st->wMonth > 12 || st->wDay < 1 || st->wDay > 31 || st->wHour > 23 ||
        st->wMinute > 59 || st->wSecond > 59 || st->wMilliseconds > 999 || st->wYear < 1601)
        return FALSE;
    struct tm tm{};
    tm.tm_year = st->wYear - 1900;
    tm.tm_mon = st->wMonth - 1;
    tm.tm_mday = st->wDay;
    tm.tm_hour = st->wHour;
    tm.tm_min = st->wMinute;
    tm.tm_sec = st->wSecond;
    const time_t secs = timegm(&tm);
    *ft = Split((int64_t(secs) + 11644473600ll) * 10000000ll + int64_t(st->wMilliseconds) * 10000);
    return TRUE;
}

DWORD GetModuleFileNameA(void*, char* out, DWORD size)
{
    if (!size)
        return 0;
    const ssize_t n = readlink("/proc/self/exe", out, size - 1);
    out[n > 0 ? n : 0] = 0;
    return n > 0 ? DWORD(n) : 0;
}

DWORD GetLastError() { return t_lastError; }
void SetLastError(DWORD e) { t_lastError = e; }

// --- virtual memory ---
BOOL VirtualProtect(void* address, SIZE_T size, DWORD protect, DWORD* old)
{
    const uintptr_t start = uintptr_t(address) & ~uintptr_t(4095);
    const uintptr_t end = (uintptr_t(address) + size + 4095) & ~uintptr_t(4095);
    if (old)
    {
        MEMORY_BASIC_INFORMATION mbi;
        *old = VirtualQuery((void*)start, &mbi, sizeof(mbi)) ? mbi.Protect : PAGE_READWRITE;
    }
    if (mprotect((void*)start, end - start, ToProt(protect)) != 0)
        return FALSE;
    std::lock_guard lock(g_protectMutex);
    // Cut [start, end) out of the table, then insert it unless it is the default (read/write).
    auto it = g_protect.lower_bound(start);
    if (it != g_protect.begin())
        --it;
    std::vector<std::pair<uintptr_t, ProtectRange>> keep;
    while (it != g_protect.end() && it->first < end)
    {
        const uintptr_t s = it->first, e = it->second.end;
        const DWORD p = it->second.protect;
        if (e <= start)
        {
            ++it;
            continue;
        }
        it = g_protect.erase(it);
        if (s < start)
            keep.push_back({ s, { start, p } });
        if (e > end)
            keep.push_back({ end, { e, p } });
    }
    for (auto& k : keep)
        g_protect.insert(k);
    if ((protect & 0xFF) != PAGE_READWRITE)
        g_protect[start] = { end, protect };
    return TRUE;
}

SIZE_T VirtualQuery(const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T size)
{
    if (size < sizeof(*info))
        return 0;
    const uintptr_t a = uintptr_t(address) & ~uintptr_t(4095);
    memset(info, 0, sizeof(*info));
    info->BaseAddress = (void*)a;
    info->RegionSize = 4096;
    {
        std::lock_guard lock(g_protectMutex);
        auto it = g_protect.upper_bound(a);
        if (it != g_protect.begin())
        {
            --it;
            if (a < it->second.end)
            {
                info->BaseAddress = (void*)it->first;
                info->RegionSize = it->second.end - it->first;
                info->State = MEM_COMMIT;
                info->Protect = it->second.protect;
                return sizeof(*info);
            }
        }
    }
    if (!Mapped(a))
    {
        info->State = MEM_FREE;
        info->Protect = PAGE_NOACCESS;
        return sizeof(*info);
    }
    info->State = MEM_COMMIT;
    info->Protect = PAGE_READWRITE;
    return sizeof(*info);
}

std::filesystem::path LinuxDataDir()
{
    if (const char* p = getenv("LOCALAPPDATA"); p && *p)
        return HostPath(p);
    if (const char* p = getenv("XDG_DATA_HOME"); p && *p)
        return p;
    const char* home = getenv("HOME");
    return std::filesystem::path(home ? home : ".") / ".local" / "share";
}

// --- files ---
std::string HostPath(const char* path)
{
    std::string q;
    for (const char* s = path; *s; s++)
    {
        const char c = *s == '\\' ? '/' : *s;
        if (!(c == '/' && !q.empty() && q.back() == '/')) // callers may join "dir/" + "/name"
            q += c;
    }
    struct stat st;
    if (q.empty() || stat(q.c_str(), &st) == 0)
        return q;
    // Walk the components, fixing case where the exact name is missing.
    const bool absolute = q[0] == '/';
    std::string out = absolute ? "/" : "";
    size_t i = absolute ? 1 : 0;
    while (i < q.size())
    {
        size_t j = q.find('/', i);
        if (j == std::string::npos)
            j = q.size();
        const std::string part = q.substr(i, j - i);
        i = j + 1;
        if (part.empty())
            continue;
        const std::string prefix = out.empty() || out.back() == '/' ? out : out + "/";
        std::string cand = prefix + part;
        if (stat(cand.c_str(), &st) != 0)
            if (DIR* d = opendir(out.empty() ? "." : out.c_str()))
            {
                while (dirent* e = readdir(d))
                    if (strcasecmp(e->d_name, part.c_str()) == 0)
                    {
                        cand = prefix + e->d_name;
                        break;
                    }
                closedir(d);
            }
        out = cand;
    }
    return out;
}

HANDLE CreateFileA(const char* path, DWORD access, DWORD, void*, DWORD disposition, DWORD, HANDLE)
{
    const std::string host = HostPath(path);
    int flags = O_CLOEXEC;
    if ((access & GENERIC_READ) && (access & GENERIC_WRITE))
        flags |= O_RDWR;
    else if (access & GENERIC_WRITE)
        flags |= O_WRONLY;
    else
        flags |= O_RDONLY;
    struct stat st;
    const bool exists = stat(host.c_str(), &st) == 0;
    switch (disposition)
    {
    case CREATE_NEW: flags |= O_CREAT | O_EXCL; break;
    case CREATE_ALWAYS: flags |= O_CREAT | O_TRUNC; break;
    case OPEN_ALWAYS: flags |= O_CREAT; break;
    case TRUNCATE_EXISTING: flags |= O_TRUNC; break;
    default: break;
    }
    if (exists && S_ISDIR(st.st_mode))
        flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC; // FILE_FLAG_BACKUP_SEMANTICS directory handle
    const int fd = open(host.c_str(), flags, 0644);
    if (fd < 0)
    {
        t_lastError = PathError(errno, host);
        return INVALID_HANDLE_VALUE;
    }
    auto* o = new Object{ Kind::File };
    o->fd = fd;
    o->path = host;
    t_lastError = (exists && (disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS)) ? ERROR_ALREADY_EXISTS : 0;
    return o;
}

BOOL ReadFile(HANDLE h, void* buffer, DWORD size, DWORD* read, void*)
{
    Object* o = Obj(h);
    if (read)
        *read = 0;
    if (!o || o->fd < 0)
        return FALSE;
    size_t got = 0;
    while (got < size)
    {
        const ssize_t n = ::read(o->fd, (char*)buffer + got, size - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
        {
            t_lastError = Errno2Win(errno);
            if (read)
                *read = DWORD(got);
            return FALSE;
        }
        if (n == 0)
            break;
        got += size_t(n);
    }
    if (read)
        *read = DWORD(got);
    return TRUE;
}

BOOL WriteFile(HANDLE h, const void* buffer, DWORD size, DWORD* written, void*)
{
    Object* o = Obj(h);
    if (written)
        *written = 0;
    if (!o || o->fd < 0)
        return FALSE;
    size_t put = 0;
    while (put < size)
    {
        const ssize_t n = ::write(o->fd, (const char*)buffer + put, size - put);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            t_lastError = Errno2Win(errno);
            break;
        }
        put += size_t(n);
    }
    if (written)
        *written = DWORD(put);
    return put == size;
}

BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER distance, LARGE_INTEGER* newPos, DWORD method)
{
    Object* o = Obj(h);
    if (!o || o->fd < 0)
        return FALSE;
    const int whence = method == FILE_BEGIN ? SEEK_SET : method == FILE_CURRENT ? SEEK_CUR : SEEK_END;
    const off_t r = lseek(o->fd, off_t(distance.QuadPart), whence);
    if (r < 0)
        return FALSE;
    if (newPos)
        newPos->QuadPart = r;
    return TRUE;
}

BOOL SetEndOfFile(HANDLE h)
{
    Object* o = Obj(h);
    if (!o || o->fd < 0)
        return FALSE;
    const off_t pos = lseek(o->fd, 0, SEEK_CUR);
    return pos >= 0 && ftruncate(o->fd, pos) == 0;
}

BOOL FlushFileBuffers(HANDLE h)
{
    Object* o = Obj(h);
    return o && o->fd >= 0 && fsync(o->fd) == 0;
}

BOOL GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION* info)
{
    Object* o = Obj(h);
    struct stat st;
    if (!o || o->fd < 0 || fstat(o->fd, &st) != 0)
        return FALSE;
    FillInfo(st, info);
    return TRUE;
}

BOOL SetFileInformationByHandle(HANDLE h, FILE_INFO_BY_HANDLE_CLASS cls, void* info, DWORD)
{
    Object* o = Obj(h);
    if (!o || o->fd < 0 || cls != FileBasicInfo)
        return FALSE;
    auto* bi = (const FILE_BASIC_INFO*)info;
    auto conv = [](const LARGE_INTEGER& t)
    {
        struct timespec ts{};
        if (t.QuadPart == 0 || t.QuadPart == -1)
        {
            ts.tv_nsec = UTIME_OMIT; // 0 / -1 = leave unchanged
            return ts;
        }
        const int64_t unix100 = t.QuadPart - 116444736000000000ll;
        ts.tv_sec = time_t(unix100 / 10000000);
        ts.tv_nsec = long(unix100 % 10000000) * 100;
        return ts;
    };
    struct timespec times[2] = { conv(bi->LastAccessTime), conv(bi->LastWriteTime) };
    return futimens(o->fd, times) == 0;
}

DWORD GetFileAttributesA(const char* path)
{
    struct stat st;
    const std::string host = HostPath(path);
    if (stat(host.c_str(), &st) != 0)
    {
        t_lastError = PathError(errno, host);
        return INVALID_FILE_ATTRIBUTES;
    }
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL CreateDirectoryA(const char* path, void*)
{
    if (mkdir(HostPath(path).c_str(), 0755) != 0)
    {
        t_lastError = errno == EEXIST ? ERROR_ALREADY_EXISTS : Errno2Win(errno);
        return FALSE;
    }
    return TRUE;
}

HANDLE FindFirstFileA(const char* pattern, WIN32_FIND_DATAA* data)
{
    std::string p = pattern;
    for (char& c : p)
        if (c == '\\')
            c = '/';
    const size_t slash = p.find_last_of('/');
    const std::string dir = HostPath(slash == std::string::npos ? "." : p.substr(0, slash).c_str());
    const std::string mask = Lower(slash == std::string::npos ? p : p.substr(slash + 1));
    DIR* d = opendir(dir.c_str());
    if (!d)
    {
        t_lastError = ERROR_PATH_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    auto* o = new Object{ Kind::Find };
    o->dir = dir;
    while (dirent* e = readdir(d))
        if (mask == "*.*" || fnmatch(mask.c_str(), Lower(e->d_name).c_str(), 0) == 0)
            o->names.push_back(e->d_name); // "." and ".." included like Windows
    closedir(d);
    std::sort(o->names.begin(), o->names.end(), [](const std::string& a, const std::string& b)
    {
        const bool da = a == "." || a == "..", db = b == "." || b == "..";
        if (da != db)
            return da;
        return strcasecmp(a.c_str(), b.c_str()) < 0;
    });
    if (!FillFind(o, data))
    {
        delete o;
        t_lastError = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    return o;
}

BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA* data)
{
    Object* o = Obj(h);
    return o && o->kind == Kind::Find && FillFind(o, data);
}

BOOL FindClose(HANDLE h)
{
    Object* o = Obj(h);
    if (!o)
        return FALSE;
    Unref(o);
    return TRUE;
}
#endif // !_WIN32
