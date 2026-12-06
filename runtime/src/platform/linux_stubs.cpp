// Linux build, step 2 (headless boot, docs/linux_plan.md): entry points of the parts not ported
// yet. Each one is replaced by the real Linux implementation as that part lands:
//   window + keyboard   -> SDL3 host window (HostWindowStart, HostWindowFocused, GetAsyncKeyState)
//   button prompts      -> prompts.cpp without GDI+ (Prompt*)
//   updater, Steam shortcut -> off (stubs); D3DCompile for ImGui -> vkd3d-shader
//   profiler / watch    -> profiler.cpp (Windows thread sampling; may stay Windows-only)
#ifndef _WIN32
#include <cstdint>
#include <atomic>
#include <string>
#include <vector>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <gpu/xenos/translate.h>
#include <steam_shortcut.h>
#include <updater.h>
#include <pad.h>
#include <prompts.h>
#include <runtime.h>

void PromptNoteInput(PadKind, bool, bool) {}
PromptStyle CurrentPromptStyle() { return PromptStyle::Xbox; }
bool PromptPatchContinueBmp(std::vector<uint8_t>&, PromptStyle) { return false; }
bool PromptPatchConsoleDialog(std::vector<uint8_t>&, const char*, const char*) { return false; }
int PromptIconIndex(uint64_t, uint32_t, uint32_t) { return -1; }
const char* PromptIconName(int) { return ""; }
bool PromptRedraw(int, PromptStyle, std::vector<uint32_t>&, uint32_t, uint32_t) { return false; }

void ProfilerStart() {}
// Updater: off on Linux for now (shortcut: no libcurl client yet; the F1 Update tab shows Idle).
namespace updater
{
const char* CurrentVersion() { return SCDA_VERSION; }
const std::string& Repo() { static const std::string r = SCDA_UPDATE_REPO; return r; }
const std::string& ForgeRepo() { static const std::string r = SCDA_UPDATE_FORGE_REPO; return r; }
Status Get() { return {}; }
void Check() {}
void OpenReleasePage() {}
bool InstallUpdate(std::string& error)
{
    error = "Updates are not installed automatically on Linux yet.";
    return false;
}
} // namespace updater

namespace steam
{
bool AddShortcut(std::string& message)
{
    message = "Not available on Linux yet: add the scda launcher in Steam (Games > Add a Non-Steam Game).";
    return false;
}
} // namespace steam

// d3dcompiler for ImGui's DX11 backend (its two small shaders): vkd3d-shader through CompileHlsl
// (entry point "main", like the backend's).
namespace
{
struct Blob final : ID3DBlob
{
    std::vector<uint8_t> data;
    std::atomic<ULONG> refs{ 1 };
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --refs;
        if (!n)
            delete this;
        return n;
    }
    void* STDMETHODCALLTYPE GetBufferPointer() override { return data.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return data.size(); }
};
} // namespace

HRESULT WINAPI D3DCompile(const void* data, SIZE_T size, const char*, const D3D_SHADER_MACRO*, ID3DInclude*, const char*,
    const char* target, UINT, UINT, ID3DBlob** shader, ID3DBlob** errors)
{
    std::string error;
    std::vector<uint8_t> code = CompileHlsl(std::string(static_cast<const char*>(data), size), target, &error);
    if (shader)
        *shader = nullptr;
    if (errors)
    {
        *errors = nullptr;
        if (!error.empty())
        {
            auto* b = new Blob;
            b->data.assign(error.begin(), error.end());
            b->data.push_back(0);
            *errors = b;
        }
    }
    if (code.empty())
        return E_FAIL;
    if (shader)
    {
        auto* b = new Blob;
        b->data = std::move(code);
        *shader = b;
    }
    return S_OK;
}

void WatchStart() {}
#endif
