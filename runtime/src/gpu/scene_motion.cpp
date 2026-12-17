#include <gpu/scene_motion.h>
#include <gpu/xenos/translate.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <runtime.h>

namespace
{
// Rows b1: x, y = samples per screen pixel, z = first screen row, w = rows.
const char kDepthCs[] = R"(
Texture2D<float> t : register(t0);
RWTexture2D<float> o : register(u0);
cbuffer c : register(b0) { uint4 k; };
[numthreads(8, 8, 1)] void main(uint3 i : SV_DispatchThreadID)
{
    uint w, h;
    o.GetDimensions(w, h);
    if (i.x < w && i.y < k.w && i.y + k.z < h)
        o[uint2(i.x, i.y + k.z)] = t.Load(int3(i.xy * k.xy, 0));
})";
const char kCopyPs[] = R"(
Texture2D t : register(t0);
SamplerState s : register(s0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    uint w, h;
    t.GetDimensions(w, h);
    return t.Sample(s, (pos.xy - 0.5) / float2(w, h));
})";
const char kVectorPs[] = R"(
Texture2D<float> t : register(t0);
cbuffer c : register(b0) { float4 m[4]; float4 size; }; // rows; size: window pixels
void main(float4 pos : SV_Position, out float2 mv : SV_Target0, out float z : SV_Target1)
{
    uint w, h;
    t.GetDimensions(w, h);
    float2 uv = pos.xy / size.xy;
    float d = t.Load(int3(uv * float2(w, h), 0));
    float4 p = float4(uv.x * 2 - 1, 1 - uv.y * 2, 1 - d, 1);
    float4 q = float4(dot(m[0], p), dot(m[1], p), dot(m[2], p), dot(m[3], p));
    mv = q.w > 1e-6 ? (q.xy / q.w - p.xy) * float2(0.5, -0.5) * size.xy : 0;
    z = 1 - d;
})";

float Length3(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

bool Invert(const std::array<float, 16>& m, double out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            a[r][c] = m[size_t(r) * 4 + c], a[r][c + 4] = r == c;
    for (int c = 0; c < 4; c++)
    {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (std::abs(a[r][c]) > std::abs(a[p][c]))
                p = r;
        if (std::abs(a[p][c]) < 1e-9)
            return false;
        std::swap_ranges(a[c], a[c] + 8, a[p]);
        for (int r = 0; r < 4; r++)
            if (r != c)
                for (int k = 7; k >= c; k--)
                    a[r][k] -= a[c][k] * (a[r][c] / a[c][c]);
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[r * 4 + c] = a[r][c + 4] / a[r][r];
    return true;
}
} // namespace

bool CameraFromConstants(const float* k, SceneCamera& out)
{
    const float *eye = k + 6 * 4, *local = k + 7 * 4, *m = k + 8 * 4;
    if (memcmp(eye, local, 12) != 0)
        return false;
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(m[i]))
            return false;
    // A perspective camera without roll-off: w counts world units along the view, z runs beside it.
    if (std::abs(Length3(m + 12) - 1.0f) > 0.01f || Length3(m) < 0.1f || Length3(m + 4) < 0.1f)
        return false;
    for (int i = 0; i < 3; i++)
        if (std::abs(m[8 + i] - m[12 + i]) > 0.02f)
            return false;
    // The camera is where the matrix says (w = 0 there).
    if (std::abs(m[12] * eye[0] + m[13] * eye[1] + m[14] * eye[2] + m[15]) > 1.0f)
        return false;
    memcpy(out.clip.data(), m, 64);
    memcpy(out.eye.data(), eye, 12);
    return true;
}

bool ClipToLastClip(const SceneCamera& now, const SceneCamera& last, std::array<float, 16>& out)
{
    double inv[16];
    if (!Invert(now.clip, inv))
        return false;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
        {
            double v = 0;
            for (int i = 0; i < 4; i++)
                v += double(last.clip[size_t(r) * 4 + i]) * inv[i * 4 + c];
            out[size_t(r) * 4 + c] = float(v);
        }
    return true;
}

CameraShape ShapeOf(const SceneCamera& c)
{
    CameraShape s{};
    const float* m = c.clip.data();
    const float x = Length3(m), y = Length3(m + 4);
    for (int i = 0; i < 3; i++)
        s.right[i] = m[i] / x, s.up[i] = m[4 + i] / y, s.forward[i] = m[12 + i];
    const float* f = m + 12;
    const float ratio = m[8] * f[0] + m[9] * f[1] + m[10] * f[2]; // far / (far - near)
    s.nearPlane = std::max(m[15] - m[11] / ratio, 0.01f);
    s.farPlane = ratio > 1.0f + 1e-6f ? std::min(s.nearPlane * ratio / (ratio - 1.0f), 1e6f) : 1e6f;
    s.fovY = 2.0f * std::atan(1.0f / y);
    return s;
}

bool IsCameraCut(const SceneCamera& now, const SceneCamera& last)
{
    const float d[3] = { now.eye[0] - last.eye[0], now.eye[1] - last.eye[1], now.eye[2] - last.eye[2] };
    const float *a = &now.clip[12], *b = &last.clip[12];
    const float zoom = Length3(&now.clip[4]) / Length3(&last.clip[4]);
    return Length3(d) > 200.0f || a[0] * b[0] + a[1] * b[1] + a[2] * b[2] < 0.85f || zoom > 1.3f || zoom < 1 / 1.3f;
}

bool SceneMotion::Init(ID3D11Device* device)
{
    m_device = device;
    std::string error;
    auto cs = CompileHlsl(kDepthCs, "cs_5_0", &error);
    auto ps = CompileHlsl(kVectorPs, true, &error);
    auto copy = CompileHlsl(kCopyPs, true, &error);
    D3D11_BUFFER_DESC bd{ 80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
    if (cs.empty() || ps.empty() || copy.empty() || FAILED(device->CreatePixelShader(copy.data(), copy.size(), nullptr, &m_copyPs)) || FAILED(device->CreateComputeShader(cs.data(), cs.size(), nullptr, &m_depthCs)) ||
        FAILED(device->CreatePixelShader(ps.data(), ps.size(), nullptr, &m_vectorPs)) || FAILED(device->CreateBuffer(&bd, nullptr, &m_constants)))
    {
        RuntimeLog("[motion] shaders: %s\n", error.c_str());
        return false;
    }
    return true;
}

void SceneMotion::BeginFrame()
{
    m_cameras = 0;
    m_depthSeen = m_hudlessSeen = m_shifted = false;
}

void SceneMotion::SeeDraw(const float* constants, uint32_t depthKey)
{
    SceneCamera c;
    if ((m_cameras && depthKey != m_depthKey) || !CameraFromConstants(constants, c))
        return;
    for (uint32_t i = 0; i < m_cameras; i++)
        if (m_seen[i].camera.eye == c.eye)
        {
            m_seen[i].draws++;
            return;
        }
    if (m_cameras < m_seen.size())
        m_seen[m_cameras++] = { c, 1 };
    m_depthKey = depthKey;
}

SceneCamera SceneMotion::Camera() const
{
    return std::max_element(m_seen.begin(), m_seen.begin() + std::max(m_cameras, 1u),
        [](const Seen& a, const Seen& b) { return a.draws < b.draws; })->camera;
}

void SceneMotion::SeeDepth(ID3D11DeviceContext* context, ID3D11Texture2D* depth, uint32_t samplesX, uint32_t samplesY, uint32_t scale,
                           uint32_t y, uint32_t height)
{
    if (!m_depthCs || y >= kHeight)
        return;
    D3D11_TEXTURE2D_DESC td, have{};
    depth->GetDesc(&td);
    if (m_depthCopy)
        m_depthCopy->GetDesc(&have);
    if (have.Width != td.Width || have.Height != td.Height)
    {
        // The depth targets have no shader view (it can cost them speed): a whole copy is read instead.
        td.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        m_depthCopy.Reset();
        m_depthCopySrv.Reset();
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{ DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2D };
        sd.Texture2D.MipLevels = 1;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_depthCopy)) ||
            FAILED(m_device->CreateShaderResourceView(m_depthCopy.Get(), &sd, &m_depthCopySrv)))
        {
            m_depthCopy.Reset();
            return;
        }
    }
    if (m_depthScale != scale || !m_depthUav)
    {
        m_depth.Reset(), m_depthSrv.Reset(), m_depthUav.Reset();
        D3D11_TEXTURE2D_DESC d{ kWidth * scale, kHeight * scale, 1, 1, DXGI_FORMAT_R32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
        if (FAILED(m_device->CreateTexture2D(&d, nullptr, &m_depth)) || FAILED(m_device->CreateShaderResourceView(m_depth.Get(), nullptr, &m_depthSrv)) ||
            FAILED(m_device->CreateUnorderedAccessView(m_depth.Get(), nullptr, &m_depthUav)))
            return;
        m_depthScale = scale;
    }
    context->CopyResource(m_depthCopy.Get(), depth);
    const uint32_t k[20] = { samplesX, samplesY, y * scale, height * scale };
    context->UpdateSubresource(m_constants.Get(), 0, nullptr, k, 0, 0);
    context->CSSetShader(m_depthCs.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
    context->CSSetShaderResources(0, 1, m_depthCopySrv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, m_depthUav.GetAddressOf(), nullptr);
    context->Dispatch((kWidth * scale + 7) / 8, (height * scale + 7) / 8, 1);
    ID3D11UnorderedAccessView* noUav = nullptr;
    ID3D11ShaderResourceView* noSrv = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context->CSSetShaderResources(0, 1, &noSrv);
    m_depthSeen = true;
}

void SceneMotion::SeeHudless(ID3D11DeviceContext* context, ID3D11Texture2D* target, uint32_t scale)
{
    D3D11_TEXTURE2D_DESC td, have{};
    target->GetDesc(&td);
    const D3D11_BOX box{ 0, 0, 0, std::min(td.Width, kWidth * scale), std::min(td.Height, kHeight * scale), 1 };
    if (m_hudless[0])
        m_hudless[0]->GetDesc(&have);
    if (have.Width != box.right || have.Height != box.bottom || have.Format != td.Format)
    {
        td.Width = box.right;
        td.Height = box.bottom;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        for (int i = 0; i < 2; i++)
            if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_hudless[i])) ||
                FAILED(m_device->CreateShaderResourceView(m_hudless[i].Get(), nullptr, &m_hudlessSrv[i])) ||
                (i == 1 && FAILED(m_device->CreateRenderTargetView(m_hudless[i].Get(), nullptr, &m_hudlessRtv))))
            {
                m_hudless[0].Reset();
                return;
            }
    }
    context->CopySubresourceRegion(m_hudless[0].Get(), 0, 0, 0, 0, target, 0, &box);
    m_hudlessSeen = true;
}

ID3D11ShaderResourceView* SceneMotion::Hudless(ID3D11DeviceContext* context)
{
    if (!m_shifted)
        return m_hudlessSrv[0].Get();
    D3D11_TEXTURE2D_DESC td;
    m_hudless[0]->GetDesc(&td);
    const D3D11_VIEWPORT vp{ 0, 0, float(td.Width), float(td.Height), 0, 1 };
    context->OMSetRenderTargets(1, m_hudlessRtv.GetAddressOf(), nullptr);
    context->RSSetViewports(1, &vp);
    context->PSSetShader(m_copyPs.Get(), nullptr, 0);
    context->PSSetShaderResources(0, 1, m_hudlessSrv[0].GetAddressOf());
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    return m_hudlessSrv[1].Get();
}

void SceneMotion::DrawVectors(ID3D11DeviceContext* context, ID3D11RenderTargetView* vectors, ID3D11RenderTargetView* depth, uint32_t width,
                              uint32_t height, bool& reset)
{
    const SceneCamera now = Camera();
    struct { std::array<float, 16> m; float size[4]; } k{};
    reset = !m_haveLast || IsCameraCut(now, m_last);
    if (reset || !ClipToLastClip(now, m_last, k.m))
        k.m = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    k.size[0] = float(width);
    k.size[1] = float(height);
    context->UpdateSubresource(m_constants.Get(), 0, nullptr, &k, 0, 0);
    ID3D11RenderTargetView* targets[2] = { vectors, depth };
    context->OMSetRenderTargets(2, targets, nullptr);
    context->PSSetShader(m_vectorPs.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
    context->PSSetShaderResources(0, 1, m_depthSrv.GetAddressOf());
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
    context->OMSetRenderTargets(0, nullptr, nullptr);
}

void SceneMotion::EndFrame()
{
    m_haveLast = Ready();
    if (m_haveLast)
        m_last = Camera();
}
