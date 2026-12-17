#include "check.h"
#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <ppc_context.h>

// Guest vector lanes x y z w are host lanes 3 2 1 0 in recompiled code.
static simde__m128 Guest(float x, float y, float z, float w) { return simde_mm_setr_ps(w, z, y, x); }
static uint32_t Bits(simde__m128 v) { return uint32_t(simde_mm_cvtsi128_si32(simde_mm_castps_si128(v))); }
static float Lane0(simde__m128 v) { return std::bit_cast<float>(Bits(v)); }

// The recompiler turns flush-to-zero on before every VMX float instruction.
struct FlushScope
{
    uint32_t saved = simde_mm_getcsr();
    FlushScope() { simde_mm_setcsr(saved | 0x8040); }
    ~FlushScope() { simde_mm_setcsr(saved); }
};

// vmsum3fp128/vmsum4fp128 in integers only (finite, normal or zero operands): exact products, each
// magnitude cut to a 30-bit window below the largest exponent sum, the minority sign added as ~T.
static uint32_t ModelVmsum(const float* a, const float* b, int n)
{
    uint64_t mag[4] = {};
    int sum[4] = {}, top = 0, negatives = 0;
    bool neg[4];
    for (int i = 0; i < n; i++)
    {
        const uint32_t x = std::bit_cast<uint32_t>(a[i]), y = std::bit_cast<uint32_t>(b[i]);
        const int ex = (x >> 23) & 255, ey = (y >> 23) & 255;
        neg[i] = (x ^ y) >> 31;
        negatives += neg[i];
        if (ex && ey)
        {
            mag[i] = uint64_t(0x800000 | (x & 0x7FFFFF)) * (0x800000 | (y & 0x7FFFFF));
            sum[i] = ex + ey;
            top = std::max(top, sum[i]);
        }
    }
    if (!top)
        return negatives == n ? 0x80000000 : 0;
    const bool major = negatives * 2 > n;
    int64_t total = 0;
    for (int i = 0; i < n; i++)
    {
        const int shift = 18 + top - sum[i];
        const int64_t t = mag[i] && shift < 64 ? int64_t(mag[i] >> shift) : 0;
        total += neg[i] == major ? t : ~t;
    }
    bool sign = major;
    if (total < 0)
        total = ~total, sign = !sign;
    if (!total)
        return 0;
    // total * 2^(top - 254 - 28), truncated to 24 bits
    const int high = 63 - std::countl_zero(uint64_t(total));
    const uint64_t m = high > 23 ? uint64_t(total) >> (high - 23) : uint64_t(total) << (23 - high);
    const int e = high + top - 282 + 127;
    if (e <= 0)
        return uint32_t(sign) << 31;
    return (uint32_t(sign) << 31) | uint32_t(e) << 23 | (uint32_t(m) & 0x7FFFFF);
}

// GitLab #42 (aircraft cabin monitor): the screen's w - z must stay 2. Level coordinates near 100000
// rounded per product moved it by 1/128 steps, so the screen lost the depth test now and then.
TEST(vmsum_keeps_small_result_of_large_products)
{
    FlushScope flush;
    const simde__m128 row = Guest(-0.930473f, -0.360051f, -0.067731f, 1.0f);
    const simde__m128 pos = Guest(100003.71f, -40007.23f, 9001.37f, 79451.5f);
    const double exact = double(-0.930473f) * 100003.71f + double(-0.360051f) * -40007.23f + double(-0.067731f) * 9001.37f + 79451.5;
    CHECK(std::abs(Lane0(PpcVmsum4(row, pos)) - exact) < 0.0025);
}

TEST(vmsum_matches_the_console_adder)
{
    FlushScope flush;
    std::mt19937 rng(42);
    int bad = 0;
    for (int i = 0; i < 400000; i++)
    {
        float a[4], b[4];
        for (int k = 0; k < 4; k++)
        {
            auto value = [&]
            {
                const uint32_t r = rng();
                if (r % 16 == 0)
                    return std::bit_cast<float>(r & 0x80000000); // +-0
                return std::bit_cast<float>((r & 0x807FFFFF) | (uint32_t(127 - 12 + rng() % 24) << 23));
            };
            a[k] = value(), b[k] = value();
        }
        if (i % 4 == 0) // near cancellation
            a[1] = -a[0], b[1] = std::bit_cast<float>(std::bit_cast<uint32_t>(b[0]) ^ (rng() & 3));
        const simde__m128 va = Guest(a[0], a[1], a[2], a[3]), vb = Guest(b[0], b[1], b[2], b[3]);
        bad += Bits(PpcVmsum4(va, vb)) != ModelVmsum(a, b, 4);
        bad += Bits(PpcVmsum3(va, vb)) != ModelVmsum(a, b, 3);
    }
    CHECK(bad == 0);
}

TEST(vmsum_special_values)
{
    FlushScope flush;
    const float inf = INFINITY, big = 3.0e38f;
    const simde__m128 one = simde_mm_set1_ps(1.0f);
    CHECK(Lane0(PpcVmsum4(Guest(1, 2, 3, 4), Guest(5, 6, 7, 8))) == 70.0f);
    CHECK(Lane0(PpcVmsum3(Guest(1, 2, 3, 4), Guest(5, 6, 7, 8))) == 38.0f);
    CHECK(Lane0(PpcVmsum3(Guest(1, 2, 3, NAN), Guest(5, 6, 7, inf))) == 38.0f); // w is not read
    const simde__m128 all = PpcVmsum4(Guest(1, 2, 3, 4), one);
    CHECK(simde_mm_movemask_ps(simde_mm_cmpeq_ps(all, simde_mm_set1_ps(10.0f))) == 15); // in every lane
    CHECK(Lane0(PpcVmsum4(Guest(inf, 1, 1, 1), one)) == inf);
    CHECK(Lane0(PpcVmsum4(Guest(-inf, 1, 1, 1), one)) == -inf);
    CHECK(Bits(PpcVmsum4(Guest(inf, -inf, 1, 1), one)) == 0x7FC00000);
    CHECK(Bits(PpcVmsum4(Guest(NAN, 1, 1, 1), one)) == 0x7FC00000);
    CHECK(Bits(PpcVmsum4(Guest(inf, 0, 0, 0), Guest(0, 0, 0, 0))) == 0x7FC00000);
    CHECK(std::isnan(Lane0(PpcVmsum4(Guest(big, big, 0, 0), one)))); // overflow is a QNaN, not infinity
    CHECK(Bits(PpcVmsum4(Guest(-0.0f, -0.0f, -0.0f, -0.0f), one)) == 0x80000000);
    CHECK(Bits(PpcVmsum4(Guest(5, -5, 0, 0), one)) == 0);
}

// vmaddfp and vnmsubfp round once.
TEST(vmadd_is_fused)
{
    FlushScope flush;
    const float a = 1.0f + 0x1p-23f, c = 1.0f + 0x1p-22f; // a * a = c + 2^-46
    const simde__m128 va = simde_mm_set1_ps(a), vc = simde_mm_set1_ps(c);
    CHECK(Lane0(PpcVmadd(va, va, simde_mm_set1_ps(-c))) == 0x1p-46f);
    CHECK(Lane0(PpcVnmsub(va, va, vc)) == -0x1p-46f);
    CHECK(Lane0(PpcVmadd(simde_mm_set1_ps(2), simde_mm_set1_ps(3), simde_mm_set1_ps(4))) == 10.0f);
    CHECK(Lane0(PpcVnmsub(simde_mm_set1_ps(2), simde_mm_set1_ps(3), simde_mm_set1_ps(4))) == -2.0f);
    const simde__m128 lanes = PpcVmadd(Guest(1, 2, 3, 4), Guest(5, 6, 7, 8), Guest(1, 1, 1, 1));
    CHECK(simde_mm_movemask_ps(simde_mm_cmpeq_ps(lanes, Guest(6, 13, 22, 33))) == 15);
    CHECK(Bits(PpcVmadd(simde_mm_set1_ps(0x1p-100f), simde_mm_set1_ps(0x1p-40f), simde_mm_setzero_ps())) == 0); // flushed
}
