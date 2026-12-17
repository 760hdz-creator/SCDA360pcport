#pragma once
// Log line of the C files in this folder, into the runtime log (d3d11_renderer.cpp).
#ifdef __cplusplus
extern "C"
#endif
void FgLog(const char* format, ...);
#define LOG(...) FgLog(__VA_ARGS__)
