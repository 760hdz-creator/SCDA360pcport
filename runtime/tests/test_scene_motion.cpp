#include "check.h"
#include <gpu/scene_motion.h>
#include <cmath>

// Constants of two frames traced on an Okhotsk save while the camera turned (frames 720 and 721).
static const float kEye0[3] = { -15806.732f, -11614.511f, 2160.677f };

// A camera at eye looking along +x turned by yaw, as the title builds it: rows right, up, z, w.
static void MakeConstants(float* c, const float* eye, float yaw, bool world)
{
    for (int i = 0; i < 256 * 4; i++)
        c[i] = 0;
    const float f[3] = { std::cos(yaw), std::sin(yaw), 0 }, rt[3] = { -std::sin(yaw), std::cos(yaw), 0 }, up[3] = { 0, 0, 1 };
    float* m = c + 32;
    auto row = [&](int r, const float* d, float s, float w) {
        for (int i = 0; i < 3; i++)
            m[r * 4 + i] = d[i] * s;
        m[r * 4 + 3] = -(d[0] * eye[0] + d[1] * eye[1] + d[2] * eye[2]) * s + w;
    };
    row(0, rt, 1.3032f, 0);
    row(1, up, 2.3168f, 0);
    row(2, f, 1, -2.0f);
    row(3, f, 1, 0);
    for (int i = 0; i < 3; i++)
        c[24 + i] = eye[i], c[28 + i] = world ? eye[i] : 0;
}

TEST(scene_motion_takes_only_world_space_perspective_draws)
{
    float c[1024];
    SceneCamera cam;
    MakeConstants(c, kEye0, 0.3f, true);
    CHECK(CameraFromConstants(c, cam));
    const CameraShape s = ShapeOf(cam);
    CHECK(std::abs(s.nearPlane - 2.0f) < 0.01f);
    CHECK(std::abs(s.fovY - 2 * std::atan(1 / 2.3168f)) < 1e-4f);
    CHECK(std::abs(s.forward[0] - std::cos(0.3f)) < 1e-5f);
    MakeConstants(c, kEye0, 0.3f, false); // a mesh with its own space
    CHECK(!CameraFromConstants(c, cam));
    MakeConstants(c, kEye0, 0.3f, true);
    for (int i = 0; i < 16; i++) // screen-space quad: identity
        c[32 + i] = i % 5 == 0;
    CHECK(!CameraFromConstants(c, cam));
}

TEST(scene_motion_maps_a_point_to_its_last_place)
{
    float a[1024], b[1024];
    const float eye1[3] = { kEye0[0] + 6, kEye0[1] - 3, kEye0[2] + 1 };
    MakeConstants(a, kEye0, 0.30f, true);
    MakeConstants(b, eye1, 0.33f, true);
    SceneCamera last, now;
    CHECK(CameraFromConstants(a, last));
    CHECK(CameraFromConstants(b, now));
    std::array<float, 16> m;
    CHECK(ClipToLastClip(now, last, m));
    auto project = [](const SceneCamera& c, const float* p, double* o) {
        for (int r = 0; r < 4; r++)
            o[r] = double(c.clip[r * 4]) * p[0] + double(c.clip[r * 4 + 1]) * p[1] + double(c.clip[r * 4 + 2]) * p[2] + c.clip[r * 4 + 3];
        for (int r = 0; r < 3; r++)
            o[r] /= o[3];
    };
    for (float distance : { 60.0f, 800.0f, 20000.0f })
    {
        const float p[3] = { eye1[0] + distance, eye1[1] + distance * 0.2f, eye1[2] - distance * 0.1f };
        double n[4], l[4], q[4];
        project(now, p, n);
        project(last, p, l);
        for (int r = 0; r < 4; r++)
            q[r] = m[r * 4] * n[0] + m[r * 4 + 1] * n[1] + m[r * 4 + 2] * n[2] + m[r * 4 + 3];
        CHECK(std::abs(q[0] / q[3] - l[0]) * 640 < 0.1); // a tenth of a pixel at 1280 x 720
        CHECK(std::abs(q[1] / q[3] - l[1]) * 360 < 0.1);
    }
    CHECK(!IsCameraCut(now, last));
    const float far1[3] = { kEye0[0] + 900, kEye0[1], kEye0[2] };
    MakeConstants(b, far1, 0.30f, true);
    CHECK(CameraFromConstants(b, now));
    CHECK(IsCameraCut(now, last));
}
