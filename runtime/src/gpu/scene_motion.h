// What frame generation needs to know about a guest frame: the camera, the scene's depth, the picture
// before the HUD, and from those a motion vector per window pixel (camera motion only: things that move
// by themselves get the vector of a standing one).
//
// The title keeps these in every scene draw (VS constants): c6 = camera position in the world, c7 = the
// same in the mesh's space, c8-c11 = rows of mesh -> clip. Where c6 = c7 the mesh is in world space and
// c8-c11 is the camera's matrix. Depth is reversed (1 near, 0 far). The scene is drawn in screen tiles
// that share one EDRAM depth buffer, so its depth is taken at each tile's colour resolve.
#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>

struct SceneCamera
{
    std::array<float, 16> clip{}; // rows, world -> clip (z = 0 near, w far)
    std::array<float, 3> eye{};
    bool operator==(const SceneCamera&) const = default;
};

// The camera in the VS constants (c0 first) of a draw in world space; false: another kind of draw.
bool CameraFromConstants(const float* constants, SceneCamera& out);
// Rows of (this frame's clip position) -> (the last frame's). False: not invertible.
bool ClipToLastClip(const SceneCamera& now, const SceneCamera& last, std::array<float, 16>& out);

struct CameraShape // what the frame generation library asks for
{
    float right[3], up[3], forward[3];
    float nearPlane, farPlane, fovY;
};
CameraShape ShapeOf(const SceneCamera& c);
// A jump no running camera makes in a frame: the last frame says nothing about this one.
bool IsCameraCut(const SceneCamera& now, const SceneCamera& last);

class SceneMotion
{
public:
    bool Init(ID3D11Device* device);
    void BeginFrame(); // a new guest frame
    // A scene draw's constants; depthKey: its EDRAM depth buffer (host target key).
    void SeeDraw(const float* constants, uint32_t depthKey);
    bool WantsDepth(uint32_t depthKey) const { return m_cameras && depthKey == m_depthKey; }
    // The finished tile: rows [0, height) of the depth target are the screen's [y, y + height), in guest pixels.
    void SeeDepth(ID3D11DeviceContext* context, ID3D11Texture2D* depth, uint32_t samplesX, uint32_t samplesY, uint32_t scale,
                  uint32_t y, uint32_t height);
    bool WantsHudless() const { return m_depthSeen && !m_hudlessSeen; }
    void SeeHudless(ID3D11DeviceContext* context, ID3D11Texture2D* target, uint32_t scale);
    // After the HUD the title copies the whole picture with a quad that is half a (host) pixel off (a second
    // copy in the same frame reads the same source): the picture without HUD must move too, or every edge looks like HUD.
    void SeeShiftedCopy() { m_shifted |= m_hudlessSeen; }
    // With the shift done. The caller has set the full-screen vertex shader and a linear sampler in slot 0.
    ID3D11ShaderResourceView* Hudless(ID3D11DeviceContext* context);
    // Everything is there for the frame about to be shown.
    bool Ready() const { return m_cameras && m_depthSeen && m_hudlessSeen; }
    // Vectors (RG16F, pixels from here to the last frame's place) and depth (R32F, 0 near, 1 far). The caller has
    // set the full-screen vertex shader and the viewport. reset: the last shown frame does not lead to this one.
    void DrawVectors(ID3D11DeviceContext* context, ID3D11RenderTargetView* vectors, ID3D11RenderTargetView* depth, uint32_t width,
                     uint32_t height, bool& reset);
    SceneCamera Camera() const;
    void EndFrame(); // after the present

    static constexpr uint32_t kWidth = 1280, kHeight = 720;

private:
    struct Seen
    {
        SceneCamera camera;
        uint32_t draws = 0;
    };
    ID3D11Device* m_device = nullptr;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_depthCs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_vectorPs, m_copyPs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_constants;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_depthCopy, m_depth, m_hudless[2];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_depthCopySrv, m_depthSrv, m_hudlessSrv[2];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_hudlessRtv; // of m_hudless[1], the shifted one
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_depthUav;
    std::array<Seen, 4> m_seen; // the sky can have its own camera: the one most draws use is the player's
    uint32_t m_cameras = 0, m_depthKey = 0, m_depthScale = 0;
    bool m_depthSeen = false, m_hudlessSeen = false, m_shifted = false, m_haveLast = false;
    SceneCamera m_last;
};
