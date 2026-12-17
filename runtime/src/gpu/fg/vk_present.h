#pragma once
/* The final picture through a Vulkan swap chain (vk_present.c). D3D11 draws into vkp_backbuffer(); vkp_present() shows it.
 * The window must have no DXGI swap chain while this one is open. Windows only. */
#ifdef _WIN32
#include <d3d11.h>
#ifdef __cplusplus
extern "C" {
#endif
/* vsync: FIFO; gen: FSR 3 frame generation (falls back to none: vkp_fg_targets says) */
int vkp_open(ID3D11Device *dev, ID3D11DeviceContext *ctx, HWND wnd, UINT w, UINT h, int vsync, int gen);   /* 0 = cannot: use DXGI */
void vkp_close(void);
void vkd_close(void);                       /* after vkp_close: the Vulkan device goes too (the D3D11 device is about to) */
int vkp_resize(UINT w, UINT h);
void vkp_vsync(int on);
ID3D11Texture2D *vkp_backbuffer(void);      /* owned by vk_present.c, valid until resize / close */
/* Frame generation (vk_fg.c): draw the scene without HUD, the motion vectors (RG16F) and the depth (R32F) into these
 * textures of the back buffer's size before every vkp_present, and say what they hold. */
typedef struct { int ok, reset; float R[9], eye[3], znear, zfar, fov; } VkpScene;
int vkp_fg_targets(ID3D11Texture2D *t[3]);  /* 0 = no frame generation now */
void vkp_fg_scene(const VkpScene *s);       /* for the next vkp_present only */
int vkp_fg_mid(void);                       /* test: the next frame is held back, the one after it moves from the one before it */
int vkp_present(void);                      /* 0 = broken: close it and go back to DXGI */
#ifdef __cplusplus
}
#endif
#endif
