#ifdef _WIN32
#include <windows.h>
#include <xinput.h>
#else
#include <platform/win32_compat.h>
#include <SDL3/SDL.h>
#include <time.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <settings.h>
#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#ifdef _WIN32
#include <backends/imgui_impl_win32.h>
#else
#include <backends/imgui_impl_sdl3.h>
#endif
#include <gpu/d3d11_renderer.h>
#include <gpu/frame_queue.h>
#include <input.h>
#include <keybinds.h>
#include <pad.h>
#include <prompts.h>
#include <fov.h>
#include <interrupts.h>
#include <runtime.h>
#include <achievements.h>
#include <map>
#include "overlay.h"
#include "updater.h"
#include "steam_shortcut.h"

#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
#endif

namespace {

#ifdef _WIN32
struct Message
{
    HWND hwnd;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
};
#else
using Message = SDL_Event; // Linux: the SDL window thread's events
#endif

std::atomic<bool> g_open;
std::mutex g_queueMutex;
std::vector<Message> g_queue; // window thread -> render thread (ImGui is single-threaded)

D3D11Renderer* g_renderer;
HWND g_hwnd;
DisplaySettings g_settings; // as shown in the menu and saved to settings.ini
ID3D11Device* g_device;      // the ImGui DX11 backend's (a lost device makes a new one)
bool g_imgui;
int g_openTab = -1; // SCDA_MENU=<0-5>: the menu starts open on that tab (unattended checks)
constexpr int kTabs = 6;
int g_tabStep = 0;  // L1/R1 (LB/RB) pressed in the menu: -1 previous tab, +1 next

// Update notification: shown once, when the check has answered and the player has signed in at the
// main menu (ProfileSignedIn), for kToastSeconds (an available update 3x longer).
constexpr double kToastSeconds = 8.0;
bool g_toastStarted;
std::chrono::steady_clock::time_point g_toastSince;
bool g_padCombo;   // L3+R3 held at the last poll

// To the window thread (it owns the toggle): a window message, on Linux an SDL user event.
void PostOverlayMessage(UINT msg)
{
#ifdef _WIN32
    PostMessageW(g_hwnd, msg, 0, 0);
#else
    SDL_Event e{};
    e.type = SDL_EVENT_USER;
    e.user.code = int32_t(msg);
    SDL_PushEvent(&e);
#endif
}
WORD g_padButtons;  // pad 0 buttons at the last poll
bool g_padConnected;        // pad 0 present at the last poll
XINPUT_GAMEPAD g_padState;  // pad 0 at the last poll: the menu's gamepad navigation
bool g_padArmed;    // the menu may read the pad: every button was released since it opened
bool g_wasOpen;     // the menu was open at the last poll (render thread)

const char* const kModeNames[] = { "Windowed", "Borderless", "Fullscreen" };
const char* const kModeIni[] = { "windowed", "borderless", "fullscreen" };
const char* const kOverlayNames[] = { "Off", "FPS", "Detailed" };
const char* const kUpscalingLabels[] = { "Off (use Internal resolution)", "Native", "Quality (1.5x)", "Balanced (1.7x)", "Performance (2x)",
                                         "Ultra Performance (3x)" };

uint32_t EffectiveScale(const DisplaySettings& s) { return UpscalingScale(s.upscaling, g_renderer->Height(), s.scale); }

// Pushes the menu's settings to the renderer (every frame: the window height can change the scale).
void Apply(const DisplaySettings& s)
{
    D3D11Renderer::PostFx fx;
    fx.fxaa = s.antiAliasing == DisplaySettings::AaFxaa;
    fx.upscale = s.upscaling != DisplaySettings::UpOff;
    fx.sharpness = float(s.sharpening) / 100.0f;
    fx.gamma = s.gamma;
    fx.brightness = s.brightness;
    g_renderer->SetPostFx(fx);
    if (const uint32_t scale = EffectiveScale(s); scale != g_renderer->Scale())
        g_renderer->SetScale(scale);
    g_renderer->SetVsync(s.vsync);
    // The title flips every 2nd vblank: 30 = the console (60 Hz, no host limit). Above 30 the vblank
    // runs at 4x the cap and VdSwap holds swaps to the cap, so a frame that misses 16.7 ms shows at
    // ~20 ms instead of the next 33 ms slot (Jail 43 -> 59 fps, Okhotsk 2 44 -> 50).
    InterruptsSetVblankRate(s.frameRate > 30 ? s.frameRate * 4 : 60);
    VideoSetFrameLimit(s.frameRate > 30 ? s.frameRate : 0);
    g_renderer->SetAnisotropy(s.anisotropy);
    g_renderer->SetCleanGoggles(s.cleanGoggles);
    g_renderer->SetDrawBackFaces(s.drawBackFaces);
    g_renderer->SetDynamicShadows(s.dynamicShadows);
    g_renderer->SetPresentPath(s.frameGeneration ? 2 : 0);
    g_ringRelease = s.parallelFrames;
    g_renderer->SetFakeOcclusionSamples(s.queryOcclusionFakeSampleCount);
    SetFovOverride(float(s.fov));
}

// Writes the keys that changed.
void Save(const DisplaySettings& before, const DisplaySettings& after)
{
    const auto path = SettingsPath();
    auto save = [&](const char* key, const std::string& value) { SaveSetting(path, "Display", key, value); };
    if (before.scale != after.scale)
        save("Scale", std::to_string(after.scale));
    if (before.mode != after.mode)
        save("Mode", kModeIni[after.mode]);
    if (before.vsync != after.vsync)
        save("VSync", after.vsync ? "1" : "0");
    if (before.frameRate != after.frameRate)
        save("FrameRate", std::to_string(after.frameRate));
    if (before.anisotropy != after.anisotropy)
        save("Anisotropy", std::to_string(after.anisotropy));
    if (before.cleanGoggles != after.cleanGoggles)
        save("CleanGoggles", after.cleanGoggles ? "1" : "0");
    if (before.fov != after.fov)
        save("FOV", std::to_string(after.fov));
    if (before.drawBackFaces != after.drawBackFaces)
        save("DrawBackFaces", after.drawBackFaces ? "1" : "0");
    if (before.dynamicShadows != after.dynamicShadows)
        save("DynamicShadows", after.dynamicShadows ? "1" : "0");
    if (before.frameGeneration != after.frameGeneration)
        save("FrameGeneration", after.frameGeneration ? "1" : "0");
    if (before.parallelFrames != after.parallelFrames)
        save("ParallelFrames", after.parallelFrames ? "1" : "0");
    if (before.antiAliasing != after.antiAliasing)
        save("AntiAliasing", AntiAliasingName(after.antiAliasing));
    if (before.sharpening != after.sharpening)
        save("Sharpening", std::to_string(after.sharpening));
    if (before.upscaling != after.upscaling)
        save("Upscaling", UpscalingName(after.upscaling));
    char buf[16];
    if (before.gamma != after.gamma)
        snprintf(buf, sizeof(buf), "%.2f", after.gamma), save("Gamma", buf);
    if (before.brightness != after.brightness)
        snprintf(buf, sizeof(buf), "%.2f", after.brightness), save("Brightness", buf);
    if (before.performanceOverlay != after.performanceOverlay)
        save("PerformanceOverlay", kOverlayNames[after.performanceOverlay]);
    if (before.monitor != after.monitor)
        save("Monitor", std::to_string(after.monitor));
    if (before.gpu != after.gpu)
        save("GPU", after.gpu.empty() ? "Default" : after.gpu);
}

std::string Resolution(uint32_t scale) { return std::to_string(1280 * scale) + "x" + std::to_string(720 * scale); }

void Hint(const char* text)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// Displays connected (SDL's list on Linux).
int MonitorCount()
{
#ifdef _WIN32
    return GetSystemMetrics(SM_CMONITORS);
#else
    int count = 0;
    SDL_free(SDL_GetDisplays(&count));
    return count;
#endif
}

std::string LowerAscii(std::string v)
{
    for (char& c : v)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return v;
}

// [Display] GPU: Default (the system's choice, the default) or one adapter by name.
void GpuCombo(DisplaySettings& s)
{
    static const std::vector<std::string> gpus = D3D11Renderer::GpuNames(); // listed once
#ifdef _WIN32
    const char* const kDefault = "Default (Windows chooses)";
#else
    const char* const kDefault = "Default";
#endif
    bool found = s.gpu.empty();
    std::string current = kDefault;
    for (const std::string& name : gpus)
        if (!s.gpu.empty() && LowerAscii(name) == LowerAscii(s.gpu))
            current = name, found = true;
    if (!found)
        current = s.gpu + " (not found: default used)";
    if (ImGui::BeginCombo("Graphics card", current.c_str()))
    {
        if (ImGui::Selectable(kDefault, s.gpu.empty()))
            s.gpu.clear();
        for (const std::string& name : gpus)
            if (ImGui::Selectable(name.c_str(), !s.gpu.empty() && LowerAscii(name) == LowerAscii(s.gpu)))
                s.gpu = name;
        ImGui::EndCombo();
    }
    Hint("The GPU the game renders on. Default lets the system pick (Windows: Settings > System > Display > Graphics). "
         "Applies the next time the game starts.");
}

void DisplayTab(DisplaySettings& s)
{
    int mode = s.mode;
    if (ImGui::Combo("Window mode", &mode, kModeNames, 3))
        s.mode = DisplaySettings::Mode(mode);
    Hint("Applies the next time the game starts.");
    const int monitors = std::clamp(MonitorCount(), 1, 8);
    int monitor = std::min(int(s.monitor), monitors - 1);
    if (monitors > 1 && ImGui::SliderInt("Display", &monitor, 0, monitors - 1, monitor == 0 ? "%d (primary)" : "%d"))
        s.monitor = uint32_t(monitor);
    if (monitors > 1)
        Hint("Which monitor the game opens on. Applies the next time the game starts.");
    GpuCombo(s);
    ImGui::Checkbox("VSync", &s.vsync);
    bool fps60 = s.frameRate == 60;
    if (ImGui::Checkbox("60 FPS", &fps60))
        s.frameRate = fps60 ? 60 : 30;
    Hint("Off = 30 fps, as on the console. Game speed stays the same; the busiest scenes may not reach 60.");
    ImGui::Checkbox("Parallel frames (experimental)", &s.parallelFrames);
    Hint("The game prepares the next frame while the current one is still drawn: up to 25% faster on heavy maps. "
         "Turn it off if you get freezes, crashes or flicker, and please report it.");
#ifdef _WIN32
    ImGui::Checkbox("Frame generation, FSR 3 (experimental)", &s.frameGeneration);
    Hint(s.frameGeneration && !g_renderer->FrameGenerationOn()
            ? "Not available on this PC (scda.log says why). The game runs without it."
            : "Shows one made-up frame between every two real ones: 60 fps looks like 120. Adds a little input delay. Snow, rain "
              "and fast characters can smear. Best with 60 FPS on and a monitor above 60 Hz: with VSync on a 60 Hz monitor the "
              "game itself drops to 30. The FPS readout counts real frames only.");
#endif
    ImGui::BeginDisabled(s.upscaling != DisplaySettings::UpOff);
    int scale = int(s.scale);
    const std::string label = Resolution(s.scale);
    if (ImGui::SliderInt("Internal resolution", &scale, 1, 4, ("x%d  " + label).c_str()))
        s.scale = uint32_t(scale);
    ImGui::EndDisabled();
    Hint("Renders at 1280x720 times this and filters down to the window (supersampling). "
         "Scale 2 holds 30 fps on the heaviest map. Graphics > Upscaling picks it from the window size instead.");
    int perf = s.performanceOverlay;
    if (ImGui::Combo("Performance overlay", &perf, kOverlayNames, 3))
        s.performanceOverlay = DisplaySettings::Overlay(perf);
    Hint("Corner readout: FPS, or FPS + frame time, CPU use of the game and resolution.");
}

void GameTab(DisplaySettings& s)
{
    ImGui::SliderFloat("Brightness", &s.brightness, 0.5f, 2.0f, s.brightness == 1.0f ? "%.2f (default)" : "%.2f");
    Hint("Scales the final image before gamma. 1.00 = as on the console. Double-click to type a value.");
    ImGui::SliderFloat("Gamma", &s.gamma, 0.5f, 2.0f, s.gamma == 1.0f ? "%.2f (default)" : "%.2f");
    Hint("Above 1 lifts dark areas (shadows stay readable on bright monitors), below 1 deepens them. 1.00 = as on the console.");
    if (ImGui::Button("Reset brightness and gamma"))
        s.gamma = s.brightness = 1.0f;
    ImGui::Separator();
    int fov = int(s.fov);
    if (ImGui::SliderInt("Field of view", &fov, 60, 110, fov == 75 ? "%d (default)" : "%d"))
        s.fov = uint32_t(fov);
    Hint("Camera field of view in degrees; 75 is the game's own. Zoom (binoculars, sniper, cameras) keeps its own value.");
    ImGui::Checkbox("Clean goggles", &s.cleanGoggles);
    Hint("Night, thermal and EMF vision without the scanlines and noise.");
    // [General] Language (X_LANGUAGE id), saved at once, read at startup (GameLanguage).
    // Russian (#43): not an X_LANGUAGE id; fan text (game\Localization\RUS) and voices (game\Sounds\Rus).
    static const uint32_t ids[] = { 1, 4, 3, 6, 5 };
    const char* const languages[] = { "English", "French", "German", "Italian", "Spanish", "Russian" };
    static int language =
        RussianLanguage() ? 5 : int(std::find(std::begin(ids), std::end(ids), GameLanguage()) - std::begin(ids)) % 5;
    if (ImGui::Combo("Language", &language, languages, 6))
        SaveSetting(SettingsPath(), "General", "Language", languages[language]);
    Hint("Menu, subtitle and voice language. Applies the next time the game starts. "
         "Your disc must include the language (US/European discs: English, French, German, Spanish, Italian). "
         "Russian: text from game\\Localization\\RUS, voices from game\\Sounds\\Rus (both added by you).");
}

void Preset(DisplaySettings& s, int level)
{
    // Low..High pick the internal resolution from the window; Ultra supersamples one step above Native.
    static const DisplaySettings::Upscaling up[] = { DisplaySettings::UpPerformance, DisplaySettings::UpQuality, DisplaySettings::UpNative,
                                                     DisplaySettings::UpOff };
    static const uint32_t aniso[] = { 1, 4, 16, 16 }, sharpen[] = { 0, 20, 20, 30 };
    s.upscaling = up[level];
    s.antiAliasing = level == 0 ? DisplaySettings::AaOff : DisplaySettings::AaFxaa;
    s.anisotropy = aniso[level];
    s.sharpening = sharpen[level];
    s.dynamicShadows = level > 0;
    if (level == 3)
        s.scale = std::min<uint32_t>(4, UpscalingScale(DisplaySettings::UpNative, g_renderer->Height(), 1) + 1);
}

void GraphicsTab(DisplaySettings& s)
{
    ImGui::TextUnformatted("Presets");
    const char* const presets[] = { "Low", "Medium", "High", "Ultra" };
    for (int i = 0; i < 4; i++)
    {
        if (i)
            ImGui::SameLine();
        if (ImGui::Button(presets[i], ImVec2(ImGui::GetFontSize() * 6.0f, 0)))
            Preset(s, i);
    }
    Hint("Ultra supersamples above the window resolution: the heaviest setting, not measured on every map.");
    ImGui::Separator();
    int aa = s.antiAliasing;
    const char* const aaNames[] = { "Off", "FXAA" };
    if (ImGui::Combo("Anti-aliasing", &aa, aaNames, 2))
        s.antiAliasing = DisplaySettings::AntiAliasing(aa);
    Hint("FXAA smooths edges after the frame is drawn, at the internal resolution. The game's own 4x MSAA "
         "is always on; higher internal resolutions add supersampling.");
    ImGui::TextDisabled("MSAA: 4x (the game's own, always on)");
    static const int levels[] = { 1, 2, 4, 8, 16 };
    int level = 0;
    while (level < 4 && levels[level] < int(s.anisotropy))
        level++;
    const char* const names[] = { "Off", "2x", "4x", "8x", "16x" };
    if (ImGui::Combo("Anisotropic filtering", &level, names, 5))
        s.anisotropy = uint32_t(levels[level]);
    int sharpen = int(s.sharpening);
    if (ImGui::SliderInt("Image sharpening", &sharpen, 0, 100, "%d%%"))
        s.sharpening = uint32_t(sharpen);
    Hint("Contrast-adaptive sharpening (AMD CAS) on the final image.");
    int up = s.upscaling;
    if (ImGui::Combo("Upscaling", &up, kUpscalingLabels, 6))
        s.upscaling = DisplaySettings::Upscaling(up);
    Hint("FSR 1-style: picks the internal resolution from the window height divided by the mode's ratio "
         "(in 720-row steps), then upscales with a Lanczos filter, or filters down when it is larger. The menu stays sharp.");
    ImGui::Checkbox("Dynamic shadows", &s.dynamicShadows);
    Hint("Shadows cast by characters and objects from lamps and the sun. Off keeps the lights but drops their "
         "shadows, which saves some GPU time. Baked level shadows stay.");
    ImGui::Checkbox("Solid walls from inside", &s.drawBackFaces);
    Hint("Draws opaque surfaces from both sides, so one-sided walls stay solid when the camera is inside a building "
         "(Iceland). Off = the console's culling.");
    const uint32_t scale = EffectiveScale(s);
    const uint32_t w = g_renderer->Width(), h = g_renderer->Height();
    const char* how = 720 * scale > h ? "filtered down" : 720 * scale < h ? (s.upscaling != DisplaySettings::UpOff ? "Lanczos upscale" : "bilinear") : "1:1";
    ImGui::Text("Internal %s  ->  Output %ux%u  (%s)", Resolution(scale).c_str(), w, h, how);
}

// Update install (F1 > Update, or [Update] AutoInstall=1): download in the background, then exit so
// the installer (waiting on this process) can swap scda.exe and start the game again.
std::atomic<bool> g_installing{ false };
std::mutex g_installMutex;
std::string g_installError; // under g_installMutex (install thread writes, render thread reads)

void StartInstall()
{
    if (g_installing.exchange(true))
        return;
    {
        std::lock_guard lock(g_installMutex);
        g_installError.clear();
    }
    std::thread([]
    {
        std::string error;
        if (updater::InstallUpdate(error))
            ExitProcess(0);
        {
            std::lock_guard lock(g_installMutex);
            g_installError = error;
        }
        g_installing = false;
    }).detach();
}

// [Display] PerformanceOverlay: fps (frames presented to the window), frame time, and in Detailed
// the process CPU use (all cores = 100%, sampled each second) and the resolutions.
void PerformanceOverlay()
{
    if (g_settings.performanceOverlay == DisplaySettings::OverlayOff)
        return;
    static double cpu = 0.0;
    static ULONGLONG lastTick, lastCpu;
    if (const ULONGLONG now = GetTickCount64(); now - lastTick >= 1000)
    {
#ifdef _WIN32
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        const ULONGLONG used = (ULONGLONG(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (ULONGLONG(u.dwHighDateTime) << 32 | u.dwLowDateTime);
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        const double cpus = si.dwNumberOfProcessors;
#else
        timespec t{};
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
        const ULONGLONG used = ULONGLONG(t.tv_sec) * 10000000ull + ULONGLONG(t.tv_nsec) / 100; // 100 ns units
        const double cpus = double(std::max(1L, sysconf(_SC_NPROCESSORS_ONLN)));
#endif
        if (lastTick)
            cpu = 100.0 * double(used - lastCpu) / (double(now - lastTick) * 10000.0 * cpus);
        lastTick = now;
        lastCpu = used;
    }
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetFontSize() * 0.5f, ImGui::GetFontSize() * 0.5f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.45f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##perf", nullptr, flags))
    {
        ImGui::Text("%.0f FPS", io.Framerate);
        if (g_settings.performanceOverlay == DisplaySettings::OverlayDetailed)
        {
            ImGui::Text("%.1f ms/frame", io.Framerate > 0.0f ? 1000.0f / io.Framerate : 0.0f);
            ImGui::Text("CPU %.0f%%", cpu);
            ImGui::Text("%s -> %ux%u", Resolution(EffectiveScale(g_settings)).c_str(), g_renderer->Width(), g_renderer->Height());
        }
    }
    ImGui::End();
}

void UpdateTab()
{
    const updater::Status st = updater::Get();
    ImGui::Text("Installed version: %s", updater::CurrentVersion());
    using S = updater::State;
    switch (st.state)
    {
    case S::Idle: ImGui::TextUnformatted("Latest release: not checked"); break;
    case S::Checking: ImGui::TextUnformatted("Latest release: checking..."); break;
    case S::UpToDate: ImGui::Text("Latest release: %s. You are up to date.", st.latest.c_str()); break;
    case S::Available:
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Update available: %s%s%s", st.latest.c_str(), st.title.empty() ? "" : " - ",
                           st.title.c_str());
        break;
    case S::NoReleases: ImGui::TextUnformatted("Latest release: none published yet."); break;
    case S::Failed: ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "Check failed: %s", st.error.c_str()); break;
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(st.state == S::Checking);
    if (ImGui::Button("Check for updates"))
        updater::Check();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Open the releases page"))
        updater::OpenReleasePage();
    if (st.state == S::Available && !st.installerUrl.empty())
    {
        ImGui::Spacing();
        ImGui::BeginDisabled(g_installing.load());
        if (ImGui::Button(g_installing ? "Downloading..." : "Install update now (restarts the game, unsaved progress is lost)"))
            StartInstall();
        ImGui::EndDisabled();
    }
    std::string installError;
    {
        std::lock_guard lock(g_installMutex);
        installError = g_installError;
    }
    if (!installError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "Install failed: %s", installError.c_str());
    ImGui::Spacing();
    bool autoInstall = LoadUpdateSettings(SettingsPath()).autoInstall;
    if (ImGui::Checkbox("Install updates automatically at startup", &autoInstall))
        SaveSetting(SettingsPath(), "Update", "AutoInstall", autoInstall ? "1" : "0");
    if (!st.source.empty())
        ImGui::TextDisabled("Latest release found on %s", st.source.c_str());
    ImGui::TextDisabled("Checks gitlab.com/%s and git.8gramlabs.com/%s", updater::Repo().c_str(), updater::ForgeRepo().c_str());

    // Issue #9: non-Steam game shortcut (Steam overlay, Steam Input).
    ImGui::Separator();
    static std::string steamMessage;
    static bool steamOk = false;
    if (ImGui::Button("Add to Steam"))
        steamOk = steam::AddShortcut(steamMessage);
    ImGui::SameLine();
    if (steamMessage.empty())
        ImGui::TextDisabled("Adds this game to your Steam library as a non-Steam game.");
    else if (steamOk)
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%s", steamMessage.c_str());
    else
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", steamMessage.c_str());
}

// ---- Controls tab (GitHub #1): keyboard/mouse bindings, saved to [Keys] at once ------------------
// A key button (or +) waits for every key and mouse button to be released, then takes the next one
// pressed (Esc cancels). Right-click a key removes it. A key given to one action leaves the others.
struct KeyCapture
{
    int action = -1; // KeyAction being set, -1 = none
    size_t slot = 0; // replaces that key; past the end = adds one
    bool released = false;
} g_capture;
std::atomic<bool> g_capturing; // window thread: Esc cancels the capture instead of closing the menu
std::string g_keyNotice;        // "Mouse1 removed from Fire / Knife kill": a key taken from another action

bool AnyKeyDown()
{
    for (int vk = 1; vk < 0xFF; vk++)
        if (GetAsyncKeyState(vk) & 0x8000)
            return true;
    return false;
}

// The key just pressed: the plain Shift/Ctrl/Alt codes rather than left/right ones; never F1 (the menu key).
int PressedBindableKey()
{
    for (int vk : { VK_SHIFT, VK_CONTROL, VK_MENU })
        if (GetAsyncKeyState(vk) & 0x8000)
            return vk;
    for (int vk = 1; vk < 0xFF; vk++)
    {
        if (vk == VK_F1 || vk == VK_ESCAPE || vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_LCONTROL || vk == VK_RCONTROL ||
            vk == VK_LMENU || vk == VK_RMENU)
            continue;
        if ((GetAsyncKeyState(vk) & 0x8000) && !KeyNameFromCode(vk).empty())
            return vk;
    }
    return 0;
}

void SaveKeys(KeyAction a, const std::vector<int>& keys)
{
    const auto path = SettingsPath();
    RemoveSettings(path, "Keys", { KeyActionPadName(a), KeyActionName(a) });
    SaveSetting(path, "Keys", KeyActionName(a), KeyListValue(keys));
}

void Bind(KeyBindings kb, KeyAction a, size_t slot, int vk)
{
    g_keyNotice.clear();
    for (int o = 0; o < int(KeyAction::Count); o++)
    {
        auto& list = kb.keys[o];
        if (o == int(a) || std::find(list.begin(), list.end(), vk) == list.end())
            continue;
        list.erase(std::remove(list.begin(), list.end(), vk), list.end());
        SaveKeys(KeyAction(o), list);
        g_keyNotice += (g_keyNotice.empty() ? "" : ", ") + KeyNameFromCode(vk) + " removed from " + KeyActionLabel(KeyAction(o));
    }
    auto& list = kb.keys[int(a)];
    if (slot < list.size())
        list[slot] = vk;
    else
        list.push_back(vk);
    std::vector<int> unique;
    for (int k : list)
        if (std::find(unique.begin(), unique.end(), k) == unique.end())
            unique.push_back(k);
    SaveKeys(a, unique);
    LoadKeyBindings();
    RuntimeLog("[keys] %s=%s\n", KeyActionName(a), KeyListValue(unique).c_str());
}

void ResetKeys(int only) // -1: every action
{
    // One action: its default keys come back off the actions that took them (else the file keeps them).
    if (only >= 0)
    {
        const std::vector<int> defaults = DefaultKeyBindings().keys[only];
        const KeyBindings kb = CurrentKeyBindings();
        for (int o = 0; o < int(KeyAction::Count); o++)
        {
            if (o == only)
                continue;
            std::vector<int> list = kb.keys[o];
            const size_t before = list.size();
            list.erase(std::remove_if(list.begin(), list.end(), [&](int vk)
                { return std::find(defaults.begin(), defaults.end(), vk) != defaults.end(); }), list.end());
            if (list.size() != before)
                SaveKeys(KeyAction(o), list);
        }
    }
    std::vector<std::string> names;
    for (int a = 0; a < int(KeyAction::Count); a++)
        if (only < 0 || only == a)
            names.push_back(KeyActionPadName(KeyAction(a))), names.push_back(KeyActionName(KeyAction(a)));
    RemoveSettings(SettingsPath(), "Keys", names);
    LoadKeyBindings();
}

void PollKeyCapture()
{
    if (g_capture.action < 0)
    {
        if (g_capturing && !AnyKeyDown())
            g_capturing = false; // the key that ended it is up: Esc closes the menu again
        return;
    }
    if (!g_capture.released)
    {
        g_capture.released = !AnyKeyDown();
        return;
    }
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000)
    {
        g_capture.action = -1;
        return;
    }
    if (const int vk = PressedBindableKey())
    {
        Bind(CurrentKeyBindings(), KeyAction(g_capture.action), g_capture.slot, vk);
        g_capture.action = -1; // g_capturing drops once the key is up
    }
}

void ControlsTab()
{
    PollKeyCapture();
    const KeyBindings kb = CurrentKeyBindings();
    const float em = ImGui::GetFontSize();
    if (g_capture.action >= 0)
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Press a key or mouse button for \"%s\" (Esc cancels).",
            KeyActionLabel(KeyAction(g_capture.action)));
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("Click a key to change it, + to add one, right-click a key to remove it.");
        ImGui::PopStyleColor();
    }
    if (!g_keyNotice.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "%s", g_keyNotice.c_str());
    if (ImGui::Button("Reset all to defaults"))
        ResetKeys(-1), g_keyNotice.clear();
    Hint("Defaults follow the PC version: WASD move, Space jump, F action, C crouch, E equip, R reload, "
         "Q switch shoulder, Z zoom, Tab/O OPSAT, Shift/M quick OPSAT, Ctrl inventory, X whistle, 2/3/4 goggles, "
         "left/right mouse fire/knock out, Caps Lock walk, F5/F8 quick save/load. Saved in settings.ini [Keys].");
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, em * 12.5f);
        ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, em * 3.5f);
        for (int a = 0; a < int(KeyAction::Count); a++)
        {
            ImGui::PushID(a);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(KeyActionLabel(KeyAction(a)));
            ImGui::TableNextColumn();
            const auto& keys = kb.keys[a];
            for (size_t k = 0; k <= keys.size(); k++)
            {
                const bool waiting = g_capture.action == a && g_capture.slot == k;
                std::string label = waiting ? "..." : k < keys.size() ? KeyNameFromCode(keys[k]) : "+";
                const float width = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                label += "##" + std::to_string(k);
                if (k)
                {
                    ImGui::SameLine();
                    if (ImGui::GetContentRegionAvail().x < width) // wrap a long key list
                        ImGui::NewLine();
                }
                if (ImGui::Button(label.c_str()) && g_capture.action < 0)
                {
                    g_capture = { a, k, false };
                    g_capturing = true;
                }
                if (k < keys.size() && g_capture.action < 0 && ImGui::IsItemClicked(ImGuiMouseButton_Right))
                {
                    std::vector<int> rest = keys;
                    rest.erase(rest.begin() + k);
                    SaveKeys(KeyAction(a), rest);
                    LoadKeyBindings();
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Reset"))
                ResetKeys(a);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// Achievement icons (XDBF PNGs) as ImGui textures, per device (a new device drops them).
std::map<uint32_t, ID3D11ShaderResourceView*> g_icons;

void DropIcons()
{
    for (auto& [id, srv] : g_icons)
        if (srv)
            srv->Release();
    g_icons.clear();
}

ImTextureID Icon(uint32_t imageId)
{
    auto [it, added] = g_icons.try_emplace(imageId, nullptr);
    if (added && g_device)
    {
        uint32_t w = 0, h = 0;
        const std::vector<uint32_t> rgba = DecodePngRgba(AchievementImage(imageId), w, h);
        if (!rgba.empty())
        {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = w, desc.Height = h, desc.MipLevels = 1, desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{ rgba.data(), w * 4, 0 };
            ID3D11Texture2D* tex = nullptr;
            if (SUCCEEDED(g_device->CreateTexture2D(&desc, &init, &tex)))
            {
                g_device->CreateShaderResourceView(tex, nullptr, &it->second);
                tex->Release();
            }
        }
    }
    return (ImTextureID)it->second;
}

// Unlock toast: top centre (the game draws its prompts along the bottom), one at a time, kAchievementSeconds each.
constexpr double kAchievementSeconds = 6.0;
Achievement g_achToast;
bool g_achShowing;
std::chrono::steady_clock::time_point g_achSince;

bool AchievementToastActive()
{
    if (g_achShowing &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - g_achSince).count() > kAchievementSeconds)
        g_achShowing = false;
    if (!g_achShowing && AchievementsPopToast(g_achToast))
    {
        g_achShowing = true;
        g_achSince = std::chrono::steady_clock::now();
    }
    return g_achShowing;
}

void AchievementToast()
{
    if (!AchievementToastActive())
        return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + em * 1.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.85f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##achievement toast", nullptr, flags))
    {
        if (ImTextureID icon = Icon(g_achToast.imageId))
        {
            ImGui::Image(icon, ImVec2(em * 2.6f, em * 2.6f));
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.55f, 1.0f), "Achievement unlocked");
        ImGui::Text("%uG - %s", g_achToast.gamerscore, g_achToast.name.c_str());
        ImGui::EndGroup();
    }
    ImGui::End();
}

void AchievementsTab()
{
    std::vector<Achievement> list = AchievementsList();
    std::stable_partition(list.begin(), list.end(), [](const Achievement& a) { return a.unlockedAt != 0; }); // unlocked first
    if (list.empty())
    {
        ImGui::TextDisabled("No achievement data (the game has not started yet).");
        return;
    }
    // Multiplayer-only ones last (never reachable here).
    std::stable_partition(list.begin(), list.end(), [](const Achievement& a) { return !a.multiplayer; });
    uint32_t got = 0, count = 0, score = 0, total = 0;
    for (const Achievement& a : list)
    {
        if (a.multiplayer)
            continue;
        count++, total += a.gamerscore;
        if (a.unlockedAt)
            got++, score += a.gamerscore;
    }
    ImGui::Text("%u / %u unlocked, %u / %u G", got, count, score, total);
    ImGui::TextDisabled("Kept on this PC only.");
    const float em = ImGui::GetFontSize();
    if (ImGui::BeginChild("achievements", ImVec2(0.0f, 0.0f), ImGuiChildFlags_NavFlattened))
    {
        bool mpHeader = false;
        for (const Achievement& a : list)
        {
            if (a.multiplayer && !mpHeader)
            {
                mpHeader = true;
                ImGui::Separator();
                ImGui::TextDisabled("Multiplayer (not in this recomp)");
            }
            ImGui::PushID(a.id);
            const ImVec4 tint = a.unlockedAt ? ImVec4(1, 1, 1, 1) : ImVec4(0.35f, 0.35f, 0.35f, 1);
            if (ImTextureID icon = Icon(a.imageId))
                ImGui::ImageWithBg(icon, ImVec2(em * 2.2f, em * 2.2f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(0, 0, 0, 0), tint);
            else
                ImGui::Dummy(ImVec2(em * 2.2f, em * 2.2f));
            ImGui::SameLine();
            ImGui::BeginGroup();
            // Secret ones (no "how to" text) stay hidden until unlocked.
            const bool secret = a.howTo.empty() && !a.unlockedAt;
            if (a.unlockedAt)
                ImGui::Text("%s  (%uG)", a.name.c_str(), a.gamerscore);
            else
                ImGui::TextDisabled("%s  (%uG)", secret ? "Secret achievement" : a.name.c_str(), a.gamerscore);
            ImGui::TextDisabled("%s", a.unlockedAt ? a.description.c_str() : secret ? "Keep playing to unlock." : a.howTo.c_str());
            ImGui::EndGroup();
            // A focusable row so the pad can scroll the list.
            ImGui::Selectable("##row", false, ImGuiSelectableFlags_None, ImVec2(0.0f, 1.0f));
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void Menu()
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 40.0f, vp->WorkSize.x * 0.95f), std::min(em * 30.0f, vp->WorkSize.y * 0.9f)), ImGuiCond_Always);
    if (ImGui::Begin("Extra Settings - Splinter Cell: Double Agent Recomp", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse))
    {
        const DisplaySettings before = g_settings;
        // Previous/next tab: L1/R1 (LB/RB) on a pad, Q/E on the keyboard.
        static int current = 0;
        if (g_capture.action < 0 && ImGui::IsKeyPressed(ImGuiKey_Q, false))
            g_tabStep = -1;
        if (g_capture.action < 0 && ImGui::IsKeyPressed(ImGuiKey_E, false))
            g_tabStep = 1;
        if (g_capture.action >= 0) // the key being bound must not also act in the menu
            g_tabStep = 0;
        if (g_tabStep && g_openTab < 0)
            g_openTab = (current + g_tabStep + kTabs) % kTabs;
        g_tabStep = 0;
        // Widgets leave room for the longest label and its (?) on the right.
        ImGui::PushItemWidth(-em * 15.0f);
        // Footer height: separator + two text lines. Tab content scrolls above it, never under it.
        const float footer = ImGui::GetTextLineHeightWithSpacing() * 2.0f + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        if (ImGui::BeginTabBar("tabs"))
        {
            auto tab = [](int i) { return g_openTab == i ? ImGuiTabItemFlags_SetSelected : 0; };
            static void (*const bodies[kTabs])() = {
                [] { DisplayTab(g_settings); }, [] { GraphicsTab(g_settings); }, [] { GameTab(g_settings); }, UpdateTab, AchievementsTab,
                ControlsTab
            };
            static const char* const names[kTabs] = { "Display", "Graphics", "Game", "Update", "Achievements", "Controls" };
            for (int i = 0; i < kTabs; i++)
                if (ImGui::BeginTabItem(names[i], nullptr, tab(i)))
                {
                    current = i;
                    if (ImGui::BeginChild("content", ImVec2(0.0f, -footer), ImGuiChildFlags_NavFlattened))
                        bodies[i]();
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            ImGui::EndTabBar();
            g_openTab = -1;
        }
        ImGui::PopItemWidth();
        Save(before, g_settings);
        // Footer: the controls of the device in use (prompts.h), two short lines.
        const PromptStyle style = CurrentPromptStyle();
        const bool ps = style == PromptStyle::PS4 || style == PromptStyle::PS5;
        const char* tabs = style == PromptStyle::Keyboard ? "Q / E" : ps ? "L1 / R1" : "LB / RB";
        const char* close = style == PromptStyle::Keyboard ? "F1 / Esc" : ps ? "OPTIONS / L3+R3" : "Start / L3+R3";
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - footer));
        ImGui::Separator();
        ImGui::TextDisabled("Switch tabs: %s    Close: %s", tabs, close);
        ImGui::TextDisabled("Changes save at once.");
    }
    ImGui::End();
}

bool ToastVisible()
{
    const updater::State st = updater::Get().state;
    if (st == updater::State::Idle || st == updater::State::Checking || !ProfileSignedIn())
        return false;
    if (!g_toastStarted)
    {
        g_toastStarted = true;
        g_toastSince = std::chrono::steady_clock::now();
    }
    const double age = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_toastSince).count();
    return age <= kToastSeconds * (st == updater::State::Available ? 3.0 : 1.0);
}

void Toast()
{
    if (!ToastVisible())
        return;
    const updater::Status st = updater::Get();
    using S = updater::State;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float pad = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + pad), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.8f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##update toast", nullptr, flags))
    {
        ImGui::Text("SCDA Recomp %s", updater::CurrentVersion());
        switch (st.state)
        {
        case S::UpToDate: ImGui::TextUnformatted("You are on the latest release."); break;
        case S::Available: ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Update available: %s", st.latest.c_str()); break;
        case S::NoReleases: ImGui::TextUnformatted("No release published yet."); break;
        case S::Failed: ImGui::TextUnformatted("Could not check for updates."); break;
        default: break;
        }
        ImGui::TextDisabled("F1 or L3+R3: Extra Settings%s", st.state == S::Available ? " > Update" : "");
    }
    ImGui::End();
}

// L3+R3 on pad 0 (pressed together, on the press) asks the window thread to toggle the menu, like F1.
// While open, Start or Back closes it. The buttons that opened it (A on the game's OPTIONS page,
// L3+R3) must be released before the menu reads the pad (g_padArmed), so they do not act in it.
void PollPadCombo()
{
    static const bool scripted = getenv("SCDA_AUTOPRESS") != nullptr;
    const bool open = g_open;
    if (open && !g_wasOpen)
        g_padArmed = false;
    g_wasOpen = open;
    XINPUT_GAMEPAD pad{};
    g_padConnected = !scripted && PadGetState(pad);
    g_padState = pad;
    if (!g_padConnected)
    {
        g_padCombo = false;
        g_padButtons = 0;
        g_padArmed = true;
        return;
    }
    const WORD buttons = pad.wButtons, pressed = buttons & ~g_padButtons;
    g_padButtons = buttons;
    constexpr WORD combo = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
    const bool held = (buttons & combo) == combo;
    if (held && !g_padCombo)
        PostOverlayMessage(kOverlayToggleMessage);
    else if (open && g_padArmed && (pressed & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK)))
        PostOverlayMessage(kOverlayToggleMessage);
    else if (open && g_padArmed && (pressed & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER)))
        g_tabStep = (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER) ? -1 : 1;
    g_padCombo = held;
    if (!buttons)
        g_padArmed = true;
}

// Pad 0 -> ImGui gamepad keys (the Win32 backend's XInput-only feed is compiled out:
// IMGUI_IMPL_WIN32_DISABLE_GAMEPAD), so PlayStation pads navigate the menu too.
void FeedImGuiGamepad(ImGuiIO& io)
{
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    if (!g_padConnected)
        return;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    const XINPUT_GAMEPAD& g = g_padState;
    static const struct { ImGuiKey key; WORD button; } kButtons[] = {
        { ImGuiKey_GamepadStart, XINPUT_GAMEPAD_START }, { ImGuiKey_GamepadBack, XINPUT_GAMEPAD_BACK },
        { ImGuiKey_GamepadFaceLeft, XINPUT_GAMEPAD_X }, { ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B },
        { ImGuiKey_GamepadFaceUp, XINPUT_GAMEPAD_Y }, { ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A },
        { ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT }, { ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT },
        { ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP }, { ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN },
        { ImGuiKey_GamepadL1, XINPUT_GAMEPAD_LEFT_SHOULDER }, { ImGuiKey_GamepadR1, XINPUT_GAMEPAD_RIGHT_SHOULDER },
        { ImGuiKey_GamepadL3, XINPUT_GAMEPAD_LEFT_THUMB }, { ImGuiKey_GamepadR3, XINPUT_GAMEPAD_RIGHT_THUMB },
    };
    for (auto& b : kButtons)
        io.AddKeyEvent(b.key, (g.wButtons & b.button) != 0);
    // As the backend: analog value past the deadzone/threshold, scaled to 0..1, pressed above 0.1.
    auto analog = [&](ImGuiKey key, float v, float v0, float v1)
    {
        const float n = std::clamp((v - v0) / (v1 - v0), 0.0f, 1.0f);
        io.AddKeyAnalogEvent(key, n > 0.10f, n);
    };
    const float dz = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, th = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    analog(ImGuiKey_GamepadL2, g.bLeftTrigger, th, 255);
    analog(ImGuiKey_GamepadR2, g.bRightTrigger, th, 255);
    analog(ImGuiKey_GamepadLStickLeft, g.sThumbLX, -dz, -32768);
    analog(ImGuiKey_GamepadLStickRight, g.sThumbLX, dz, 32767);
    analog(ImGuiKey_GamepadLStickUp, g.sThumbLY, dz, 32767);
    analog(ImGuiKey_GamepadLStickDown, g.sThumbLY, -dz, -32768);
    analog(ImGuiKey_GamepadRStickLeft, g.sThumbRX, -dz, -32768);
    analog(ImGuiKey_GamepadRStickRight, g.sThumbRX, dz, 32767);
    analog(ImGuiKey_GamepadRStickUp, g.sThumbRY, dz, 32767);
    analog(ImGuiKey_GamepadRStickDown, g.sThumbRY, -dz, -32768);
}

void InitImGui()
{
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    // The game's own menu look: square black panels, a thin grey-green border, green highlights, green nav cursor.
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = style.FrameRounding = style.TabRounding = style.GrabRounding = style.PopupRounding = 0.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.ItemSpacing = ImVec2(10.0f, 7.0f);
    const ImVec4 black(0.01f, 0.02f, 0.02f, 0.93f), panel(0.05f, 0.07f, 0.06f, 1.0f), green(0.53f, 0.78f, 0.60f, 1.0f),
        greenDim(0.28f, 0.42f, 0.32f, 1.0f), title(0.55f, 0.95f, 0.55f, 1.0f), text(0.86f, 0.90f, 0.86f, 1.0f);
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.58f, 0.52f, 1.0f);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_PopupBg] = black;
    c[ImGuiCol_Border] = ImVec4(0.32f, 0.40f, 0.35f, 1.0f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = black;
    c[ImGuiCol_FrameBg] = panel;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = ImVec4(0.12f, 0.18f, 0.14f, 1.0f);
    c[ImGuiCol_Button] = panel;
    c[ImGuiCol_ButtonHovered] = c[ImGuiCol_Header] = c[ImGuiCol_HeaderHovered] = greenDim;
    c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] = ImVec4(0.36f, 0.56f, 0.42f, 1.0f);
    c[ImGuiCol_Tab] = panel;
    c[ImGuiCol_TabHovered] = greenDim;
    c[ImGuiCol_TabSelected] = ImVec4(0.36f, 0.56f, 0.42f, 1.0f);
    c[ImGuiCol_TabSelectedOverline] = green;
    c[ImGuiCol_TabDimmedSelected] = greenDim;
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = c[ImGuiCol_CheckMark] = green;
    c[ImGuiCol_Separator] = c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = ImVec4(0.32f, 0.45f, 0.36f, 1.0f);
    c[ImGuiCol_NavCursor] = title;
    // The default font is 13 px: scale with the window (720 rows = 1.25x).
    const float scale = std::clamp(float(g_renderer->Height()) / 576.0f, 1.0f, 3.5f);
    style.ScaleAllSizes(scale);
    io.FontGlobalScale = scale;
#ifdef _WIN32
    ImGui_ImplWin32_Init(g_hwnd);
#else
    ImGui_ImplSDL3_InitForD3D(reinterpret_cast<SDL_Window*>(g_hwnd)); // DX11 through DXVK
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0); // FeedImGuiGamepad feeds pad 0
#endif
    g_imgui = true;
}

void Draw()
{
    if (g_renderer->Device() != g_device)
    {
        if (g_device)
            ImGui_ImplDX11_Shutdown();
        DropIcons();
        g_device = g_renderer->Device();
        ImGui_ImplDX11_Init(g_device, g_renderer->Context());
    }
    std::vector<Message> queue;
    {
        std::lock_guard lock(g_queueMutex);
        queue.swap(g_queue);
    }
    for (const Message& m : queue)
#ifdef _WIN32
        ImGui_ImplWin32_WndProcHandler(m.hwnd, m.msg, m.wp, m.lp);
#else
        ImGui_ImplSDL3_ProcessEvent(&m);
#endif
    const bool open = g_open;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = open ? io.ConfigFlags & ~ImGuiConfigFlags_NoMouse : io.ConfigFlags | ImGuiConfigFlags_NoMouse;
    io.ConfigFlags = open && g_padArmed ? io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad : io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad;
    if (!open)
        g_capture.action = -1, g_capturing = false;
    // While a key is being bound, Enter/Space/arrows must not also press menu buttons.
    io.ConfigFlags = g_capture.action >= 0 ? io.ConfigFlags & ~ImGuiConfigFlags_NavEnableKeyboard : io.ConfigFlags | ImGuiConfigFlags_NavEnableKeyboard;
    ImGui_ImplDX11_NewFrame();
#ifdef _WIN32
    ImGui_ImplWin32_NewFrame();
#else
    ImGui_ImplSDL3_NewFrame();
#endif
    FeedImGuiGamepad(io);
    ImGui::NewFrame();
    // [Update] AutoInstall=1: the startup check found a newer release with an installer.
    static bool autoTried = false;
    if (!autoTried && updater::Get().state == updater::State::Available)
    {
        autoTried = true;
        if (LoadUpdateSettings(SettingsPath()).autoInstall && !updater::Get().installerUrl.empty())
            StartInstall();
    }
    if (open)
        Menu();
    else
        Toast();
    AchievementToast();
    PerformanceOverlay();
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

} // namespace

void OverlayAttach(D3D11Renderer& renderer, HWND hwnd, const DisplaySettings& settings)
{
    g_renderer = &renderer;
    g_hwnd = hwnd;
    g_settings = settings;
    Apply(g_settings);
    if (const char* menu = getenv("SCDA_MENU"))
    {
        g_openTab = std::clamp(atoi(menu), 0, kTabs - 1);
        g_open = true;
        SetInputBlocked(true);
    }
    // Scripted runs skip the check (no update calls from soak tests) unless SCDA_UPDATE_CHECK is set.
    if ((LoadUpdateSettings(SettingsPath()).checkOnStart && !getenv("SCDA_AUTOPRESS") && !getenv("SCDA_NO_UPDATE_CHECK")) || getenv("SCDA_UPDATE_CHECK"))
        updater::Check();
    renderer.SetOverlay([]
    {
        // SCDA_TEST_SCALE=<frame>:<scale>: the internal resolution changes there, as from the menu.
        static const char* testScale = getenv("SCDA_TEST_SCALE");
        static uint64_t testFrame = testScale ? strtoull(testScale, nullptr, 10) : 0;
        if (testScale && testFrame && Frames().FramesEnded() >= testFrame)
        {
            g_settings.scale = uint32_t(std::clamp(atoi(strchr(testScale, ':') ? strchr(testScale, ':') + 1 : "1"), 1, 4));
            testFrame = 0;
        }
        Apply(g_settings);
        PollPadCombo();
        // Nothing to draw: no ImGui frame at all (the plain game image, no cost).
        if (!g_open && !ToastVisible() && !AchievementToastActive() && g_settings.performanceOverlay == DisplaySettings::OverlayOff)
            return;
        if (!g_imgui)
            InitImGui();
        Draw();
    });
}

bool OverlayToggle()
{
    const bool open = !g_open;
    g_open = open;
    SetInputBlocked(open);
    RuntimeLog("[menu] %s\n", open ? "open" : "closed");
    return open;
}

bool OverlayOpen() { return g_open; }

bool OverlayCapturingKey() { return g_capturing; }

void OverlayRequestOpen()
{
    if (g_hwnd && !g_open)
        PostOverlayMessage(kOverlayOpenMessage);
}

#ifdef _WIN32
bool OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!g_open)
        return false;
    switch (msg)
    {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_MOUSELEAVE:
    {
        std::lock_guard lock(g_queueMutex);
        g_queue.push_back({ hwnd, msg, wp, lp });
        // Alt+F4 still closes the window.
        return !(msg == WM_SYSKEYDOWN && wp == VK_F4);
    }
    case WM_INPUT: // raw mouse motion: not for the game while the menu is open
        DefWindowProcW(hwnd, msg, wp, lp);
        return true;
    }
    return false;
}
#else
bool OverlaySdlEvent(const void* sdlEvent)
{
    if (!g_open)
        return false;
    const SDL_Event& e = *static_cast<const SDL_Event*>(sdlEvent);
    switch (e.type)
    {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    {
        std::lock_guard lock(g_queueMutex);
        g_queue.push_back(e);
        // Focus changes still reach the window code (key state reset, mouse mode).
        return e.type != SDL_EVENT_WINDOW_FOCUS_GAINED && e.type != SDL_EVENT_WINDOW_FOCUS_LOST;
    }
    default:
        return false;
    }
}
#endif
