# Native Linux build: plan (2026-11-28)

Goal: `scda` built and run natively on Linux x86-64 (no Wine/Proton). The Windows build and its code paths stay
the same. Edits happen in `C:\SCDA-Recomp` (branch `phase2-gpu`, Windows build + `scda_tests` kept passing);
`tools/linux/build.sh` (run in WSL Ubuntu-24.04, user `dev`) rsyncs `runtime/` into the WSL clone `~/SCDA-Recomp`
and builds `build-linux/` there (clang 18, deps in `~/deps/prefix`: SDL3, DXVK native, vkd3d-shader).
Nothing is pushed until 60 fps and Linux are both finished (user, 2026-11-28).

## What is already portable
- `generated/` (XenonRecomp output): uses SIMDe (`x86/sse.h`, `x86/avx.h`), `__builtin_bswap*`, `__rdtsc`.
  Clang on Linux compiles it as is (UnleashedRecomp ships Linux from the same generator).
- Xenos ucode -> HLSL translator (`gpu/xenos/translate.cpp`) is plain C++ up to `CompileHlsl`.
- PM4 / command processor / draw state / frame queue: mostly portable C++ (a few Win32 events).
- ImGui core, settings parser, launch data, STFS, XMA decode (ffmpeg).

## Platform layer (new `runtime/src/platform/`)
| Win32 today | Linux | Files |
|---|---|---|
| VirtualAlloc/VirtualProtect/VirtualQuery (4 GiB guest) | mmap/mprotect, /proc/self/maps or own table | memory.cpp, audio_trace.cpp |
| CreateThread, TLS, SuspendThread, thread affinity | pthreads, pthread_setaffinity_np | kernel.cpp, title.cpp, thread_context.cpp |
| Events, semaphores, mutants, WaitForMultipleObjects, WaitOnAddress | own `PlatformEvent` (futex/condvar) | kernel.cpp, command_processor.cpp, interrupts.cpp |
| QueryPerformanceCounter, GetTickCount, timeBeginPeriod, Sleep | clock_gettime(CLOCK_MONOTONIC), nanosleep | guest_time.cpp, interrupts.cpp, many |
| Wide paths, CreateFileW, FindFirstFile, %LOCALAPPDATA% | std::filesystem, $XDG_DATA_HOME/SCDARecomp, case-insensitive lookup | fs.cpp, content.cpp, settings.cpp |
| SEH / vectored exception handler, dbghelp | sigaction(SIGSEGV), backtrace | main.cpp, watchdog.cpp |
| Win32 window, raw input, XInput | SDL3 window + events + gamepad (SDL3 already vendored) | host_window.cpp, input.cpp, pad.cpp |
| XAudio2 | SDL3 audio stream (or FAudio) | audio.cpp, xma_xaudio.cpp |
| D3D11 + DXGI | DXVK-native (d3d11 on Vulkan, SDL3 WSI) | gpu/d3d11_renderer.cpp unchanged as far as possible |
| D3DCompile (fxc) | vkd3d-shader HLSL -> DXBC (`CompileHlsl` only) | gpu/xenos/translate.cpp |
| ImGui win32 backend | ImGui SDL3 backend (dx11 backend stays, through DXVK) | overlay.cpp |
| GDI+ button-prompt icons | stb_image / own PNG blit, or ship pre-made DDS | prompts.cpp |
| WinHTTP updater, Steam shortcut, bcrypt | libcurl (or updater off at first), Steam shortcuts.vdf at ~/.steam, getrandom | updater.cpp, steam_shortcut.cpp |

## Order (each step builds and runs before the next)
1. Branch + worktree; CMake: `if(WIN32)` keeps today's link list, Linux target with clang, SDL3, DXVK-native,
   vkd3d-shader, ffmpeg. Build `scda_ppc` (generated) alone on Linux first.
2. Platform layer for memory/threads/sync/time/files; loader + kernel boot to the first guest frame headless
   (no window: renderer stub) with `scda_tests` passing on Linux.
3. SDL3 window + DXVK-native device; CompileHlsl via vkd3d-shader. Shader diff test (`test_shader_diff`) against
   fxc DXBC output on Windows for the shader cache set; the menu renders.
4. Audio (SDL3), input (SDL3 keyboard/mouse/gamepad), overlay (ImGui SDL3).
5. Census of all maps on Linux (same scripts), saves, relaunch between missions.
6. Packaging: AppImage or tar.gz with a launcher script; README "Linux" section; release notes.

## Risks
- vkd3d-shader HLSL coverage for the translator's SM5 output (fallback: precompiled DXBC shipped from Windows for
  known shaders + vkd3d for new ones).
- Guest code that relies on Win32 memory semantics (guard pages, 64 KiB allocation granularity).
- Testing: WSL has no real GPU display for Vulkan with presentation by default; WSLg + Mesa dozen/llvmpipe for
  boot tests, real-hardware test needs the user (or a Linux machine).

## Progress
- 2026-11-28: deps built (SDL3 3.4.18 shared+static, DXVK v2.7.1 native SDL3 WSI, vkd3d 1.19). `scda_ppc` builds.
  Headless `scda` links and boots: `src/platform/win32_compat.*` (Win32 subset: handles/events/semaphores/
  mutexes/threads with suspend via SIGRTMIN+1, waits, timers, files with case-insensitive lookup, time),
  memfd-mirrored physical views, SIGSEGV handler, `CompileHlsl` via vkd3d-shader, stubs for window/pad/prompts in
  `src/platform/linux_stubs.cpp`. `SCDA_HEADLESS` now consumes frames (fences, query ends) in main.cpp.
  Headless boot (Linux and Windows alike) reaches _xstart, thread 3, 419 CP packets, then waits for something only
  the renderer provides; not chased: next step is the real SDL3 window + DXVK renderer.
