// Win32 subset for the native Linux build (docs/linux_plan.md). On Windows this is <windows.h>.
//
// The guest kernel HLE (kernel.cpp, title.cpp) maps Xbox 360 events, semaphores, mutants and
// threads onto Win32 handles and waits with WaitForMultipleObjectsEx, so on Linux those keep the
// Win32 semantics exactly: auto/manual-reset events, semaphore counts, recursive mutex owners,
// wait-any / wait-all (all objects taken at once), thread handles signaled at exit, threads
// created suspended. Files use the same handles (fd-backed) with case-insensitive path lookup.
// Only what the runtime calls is here; each missing name is a compile error, not a silent stub.
#pragma once

#ifdef _WIN32
#include <windows.h>
#else

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <strings.h>

typedef uint32_t DWORD;
typedef int BOOL;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint32_t UINT;
typedef uint16_t WORD;
typedef int16_t SHORT;
typedef uint8_t BYTE;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef uint64_t DWORD64;
typedef uint64_t ULONG64;
typedef size_t SIZE_T;
typedef intptr_t LONG_PTR;
typedef uintptr_t ULONG_PTR;
typedef void* HANDLE;
typedef void* PVOID;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef char CHAR;
typedef const char* LPCSTR;
typedef char16_t WCHAR; // 2 bytes like Windows (wchar_t is 4 here)
typedef int32_t HRESULT;
typedef DWORD* LPDWORD;

#define WINAPI
#define TRUE 1
#define FALSE 0
#define MAX_PATH 260
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_ABANDONED_0 0x80u
#define WAIT_IO_COMPLETION 0xC0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED 0xFFFFFFFFu
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define CREATE_SUSPENDED 0x4u
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x10000u
#define DUPLICATE_SAME_ACCESS 0x2u
#define S_OK 0
#define SUCCEEDED(hr) ((HRESULT)(hr) >= 0)
#define FAILED(hr) ((HRESULT)(hr) < 0)

#define ERROR_SUCCESS 0u
#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_PATH_NOT_FOUND 3u
#define ERROR_ACCESS_DENIED 5u
#define ERROR_INVALID_HANDLE 6u
#define ERROR_NO_MORE_FILES 18u
#define ERROR_SHARING_VIOLATION 32u
#define ERROR_HANDLE_EOF 38u
#define ERROR_FILE_EXISTS 80u
#define ERROR_ALREADY_EXISTS 183u

typedef union _LARGE_INTEGER
{
    struct { DWORD LowPart; LONG HighPart; };
    struct { DWORD LowPart; LONG HighPart; } u;
    LONGLONG QuadPart;
} LARGE_INTEGER;

typedef struct _FILETIME
{
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME;

typedef DWORD (WINAPI* LPTHREAD_START_ROUTINE)(void*);

#define MAXIMUM_WAIT_OBJECTS 64
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _fseeki64 fseeko
#define _ftelli64 ftello
inline unsigned short _byteswap_ushort(unsigned short v) { return __builtin_bswap16(v); }
inline uint32_t _byteswap_ulong(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t _byteswap_uint64(uint64_t v) { return __builtin_bswap64(v); }
inline void YieldProcessor() { __builtin_ia32_pause(); }

// --- handles and sync ---
BOOL CloseHandle(HANDLE h);
HANDLE GetCurrentProcess();
HANDLE GetCurrentThread(); // a real handle on Linux (never closed by callers that follow Win32 rules)
BOOL DuplicateHandle(HANDLE srcProcess, HANDLE src, HANDLE dstProcess, HANDLE* dst, DWORD access, BOOL inherit, DWORD options);
HANDLE CreateEventW(void* sa, BOOL manualReset, BOOL initialState, const WCHAR* name);
BOOL SetEvent(HANDLE h);
BOOL ResetEvent(HANDLE h);
HANDLE CreateSemaphoreW(void* sa, LONG initial, LONG maximum, const WCHAR* name);
BOOL ReleaseSemaphore(HANDLE h, LONG count, LONG* previous);
HANDLE CreateMutexW(void* sa, BOOL initialOwner, const WCHAR* name);
BOOL ReleaseMutex(HANDLE h);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable);
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL waitAll, DWORD ms);
DWORD WaitForMultipleObjectsEx(DWORD count, const HANDLE* handles, BOOL waitAll, DWORD ms, BOOL alertable);
BOOL WaitOnAddress(volatile void* address, void* compare, SIZE_T size, DWORD ms);
void WakeByAddressSingle(void* address);
void WakeByAddressAll(void* address);

#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2u
#define TIMER_ALL_ACCESS 0x1F0003u
HANDLE CreateWaitableTimerExW(void* sa, const WCHAR* name, DWORD flags, DWORD access);
// Relative due times only (negative, 100 ns units), no period, no completion routine.
BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER* due, LONG period, void* routine, void* arg, BOOL resume);

// --- threads ---
HANDLE CreateThread(void* sa, SIZE_T stack, LPTHREAD_START_ROUTINE start, void* arg, DWORD flags, DWORD* id);
DWORD ResumeThread(HANDLE h);
// Running threads stop in a signal handler (SIGRTMIN+1) until resumed; synchronous like
// SuspendThread + GetThreadContext on Windows.
DWORD SuspendThread(HANDLE h);
// The thread never runs again (it parks in the suspend handler; its stack stays mapped). Only
// suspended or never-started threads are terminated by the runtime.
BOOL TerminateThread(HANDLE h, DWORD code);
[[noreturn]] void ExitThread(DWORD code);
[[noreturn]] void ExitProcess(UINT code);
DWORD GetCurrentThreadId();
DWORD GetThreadId(HANDLE h);
BOOL SwitchToThread();
void Sleep(DWORD ms);

#define CONTEXT_CONTROL 0x1u
typedef struct _CONTEXT { DWORD ContextFlags; } CONTEXT;
BOOL GetThreadContext(HANDLE h, CONTEXT* c); // no registers: only "the suspend has happened"

// --- time ---
BOOL QueryPerformanceCounter(LARGE_INTEGER* c);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* f);
DWORD GetTickCount();
ULONGLONG GetTickCount64();
void GetSystemTimeAsFileTime(FILETIME* ft);
inline UINT timeBeginPeriod(UINT) { return 0; }

typedef struct _SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
typedef struct _TIME_ZONE_INFORMATION
{
    LONG Bias;
    WCHAR StandardName[32];
    SYSTEMTIME StandardDate;
    LONG StandardBias;
    WCHAR DaylightName[32];
    SYSTEMTIME DaylightDate;
    LONG DaylightBias;
} TIME_ZONE_INFORMATION;
#define TIME_ZONE_ID_INVALID 0xFFFFFFFFu
#define TIME_ZONE_ID_UNKNOWN 0u
#define TIME_ZONE_ID_STANDARD 1u
#define TIME_ZONE_ID_DAYLIGHT 2u
DWORD GetTimeZoneInformation(TIME_ZONE_INFORMATION* tz);
BOOL FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* st); // UTC, Gregorian
BOOL SystemTimeToFileTime(const SYSTEMTIME* st, FILETIME* ft);

// --- keyboard (Windows virtual-key codes; the SDL3 host window maps scancodes to them) ---
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_SNAPSHOT 0x2C
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_NUMPAD0 0x60
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE
// Bit 15 set while the key is down (state kept by the platform host window).
SHORT GetAsyncKeyState(int vk);

// --- errors / process ---
// Module null only: this executable (/proc/self/exe).
DWORD GetModuleFileNameA(void* module, char* out, DWORD size);
DWORD GetLastError();
void SetLastError(DWORD e);

// --- virtual memory (protection of already-mapped memory only) ---
#define PAGE_NOACCESS 0x01u
#define PAGE_READONLY 0x02u
#define PAGE_READWRITE 0x04u
#define PAGE_GUARD 0x100u
#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_FREE 0x10000u
typedef struct _MEMORY_BASIC_INFORMATION
{
    PVOID BaseAddress;
    PVOID AllocationBase;
    DWORD AllocationProtect;
    SIZE_T RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
} MEMORY_BASIC_INFORMATION;
BOOL VirtualProtect(void* address, SIZE_T size, DWORD protect, DWORD* old);
// Pages VirtualProtect changed report that protection; any other mapped page is committed
// read/write (/proc/self/maps decides "mapped").
SIZE_T VirtualQuery(const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T size);

// --- files (paths: '\\' or '/', looked up case-insensitively when the exact name is missing) ---
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 0x1u
#define FILE_SHARE_WRITE 0x2u
#define FILE_SHARE_DELETE 0x4u
#define CREATE_NEW 1u
#define CREATE_ALWAYS 2u
#define OPEN_EXISTING 3u
#define OPEN_ALWAYS 4u
#define TRUNCATE_EXISTING 5u
#define FILE_ATTRIBUTE_READONLY 0x1u
#define FILE_ATTRIBUTE_HIDDEN 0x2u
#define FILE_ATTRIBUTE_SYSTEM 0x4u
#define FILE_ATTRIBUTE_ARCHIVE 0x20u
#define FILE_WRITE_ATTRIBUTES 0x100u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000u
#define FILE_BEGIN 0u
#define FILE_CURRENT 1u
#define FILE_END 2u
#define MOVEFILE_REPLACE_EXISTING 0x1u

typedef struct _BY_HANDLE_FILE_INFORMATION
{
    DWORD dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD dwVolumeSerialNumber;
    DWORD nFileSizeHigh;
    DWORD nFileSizeLow;
    DWORD nNumberOfLinks;
    DWORD nFileIndexHigh;
    DWORD nFileIndexLow;
} BY_HANDLE_FILE_INFORMATION;

typedef struct _WIN32_FIND_DATAA
{
    DWORD dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD nFileSizeHigh;
    DWORD nFileSizeLow;
    DWORD dwReserved0;
    DWORD dwReserved1;
    CHAR cFileName[MAX_PATH];
    CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA;

typedef enum _FILE_INFO_BY_HANDLE_CLASS { FileBasicInfo = 0 } FILE_INFO_BY_HANDLE_CLASS;
typedef struct _FILE_BASIC_INFO
{
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    DWORD FileAttributes;
} FILE_BASIC_INFO;

HANDLE CreateFileA(const char* path, DWORD access, DWORD share, void* sa, DWORD disposition, DWORD flags, HANDLE templ);
BOOL ReadFile(HANDLE h, void* buffer, DWORD size, DWORD* read, void* overlapped);
BOOL WriteFile(HANDLE h, const void* buffer, DWORD size, DWORD* written, void* overlapped);
BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER distance, LARGE_INTEGER* newPos, DWORD method);
BOOL SetEndOfFile(HANDLE h);
BOOL FlushFileBuffers(HANDLE h);
BOOL GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION* info);
BOOL SetFileInformationByHandle(HANDLE h, FILE_INFO_BY_HANDLE_CLASS cls, void* info, DWORD size);
DWORD GetFileAttributesA(const char* path);
BOOL CreateDirectoryA(const char* path, void* sa);
HANDLE FindFirstFileA(const char* pattern, WIN32_FIND_DATAA* data);
BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA* data);
BOOL FindClose(HANDLE h);

// %LOCALAPPDATA% equivalent: $LOCALAPPDATA when set (test scripts), else $XDG_DATA_HOME, else
// ~/.local/share. Not Win32; here so callers need one include.
#include <filesystem>
std::filesystem::path LinuxDataDir();

// Host path for a Windows-style path: separators to '/', then each missing component matched
// case-insensitively against the directory (first match). Unchanged when nothing matches.
std::string HostPath(const char* path);

#endif // _WIN32
