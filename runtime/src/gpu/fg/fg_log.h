#pragma once
// Log line of the C files in this folder, into the runtime log (d3d11_renderer.cpp).
#ifdef __cplusplus
extern "C"
#endif
void FgLog(const char* format, ...);
#ifdef __cplusplus
extern "C"
#endif
int FgLibraryPath(wchar_t* path, int count); // full path of amd_fidelityfx_vk.dll; 0 = there is none
#define LOG(...) FgLog(__VA_ARGS__)
