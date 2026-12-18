// Engine-level checks, under the shipped OPT flags: today, the metal noise generator by itself — its
// silence, its mask arithmetic and that a restart gives the same frames again. The sound it makes inside a
// kick is covered through the CLAP API in host.cpp and to the bit in fingerprint.cpp.
#include "../src/engine.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
int failures = 0, checks = 0;
#define CHECK(c) do { ++checks; if (! (c)) { ++failures; std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace moonbass;

void testMetalNoise()
{
    MetalNoise m;
    m.prepare (48000.0f);
    // Both generators off: exactly nothing, frame after frame.
    for (int i = 0; i < 1000; ++i)
        CHECK (m.next (0, 0) == 0.0f);
    // The counter bits Noise 2 reads: a number with no bit inside the mask selects nothing (silent), the
    // mask cuts a nine-bit number up to M09, and from M10 the number moves into the mask's top bits.
    CHECK (MetalNoise::selection (256, 8) == 0u);
    CHECK (MetalNoise::selection (499, 8) == (499u & 0xffu));
    CHECK (MetalNoise::selection (1, 16) == (1u << 7));
    CHECK (MetalNoise::selection (499, 16) == (499u << 7));
    // A restart replays the same frames, to the bit, and every frame is a finite, bounded number.
    auto run = [&] (int n1, uint32_t sel) {
        m.restart();
        std::vector<float> x;
        for (int i = 0; i < 8192; ++i)
            x.push_back (m.next (n1, sel));
        return x;
    };
    for (auto [n1, sel] : { std::pair { 1, 0u }, std::pair { 2, 0u }, std::pair { 337, MetalNoise::selection (77, 12) }, std::pair { 499, MetalNoise::selection (499, 16) } })
    {
        const auto a = run (n1, sel), b = run (n1, sel);
        CHECK (a == b);
        bool varied = false;
        for (float v : a)
        {
            CHECK (std::isfinite (v) && std::fabs (v) <= 4.0f);
            varied |= v != a[0];
        }
        CHECK (varied);
    }
}

#if defined(__arm__) && defined(MOONBASS_SP16)
void testVfpMathParity()
{
    uint32_t saved;
    asm volatile ("vmrs %0, fpscr" : "=r"(saved));
    const float samples[] = {
        0.0f, -0.0f, 0.25f, -0.25f, 0.5f, -0.5f, 0.75f, -0.75f,
        1.0f, -1.0f, 1.5f, -1.5f, 2.5f, -2.5f, 3.5f, -3.5f,
        12.3f, -12.3f, 29.9f, -29.9f, 125.5f, -125.5f, 126.0f, -126.0f,
        499.0f, 498.5f, 499.5f, 8388607.5f, -8388607.5f, 8388608.0f, -8388608.0f,
        2147483520.0f, -2147483648.0f, 1e-6f, -1e-6f
    };
    auto refExp2 = [] (float x) {
        const float xi = std::rint (x), f = x - xi;
        const float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
        const int32_t bits = ((int32_t) xi + 127) << 23;
        float scale;
        std::memcpy (&scale, &bits, sizeof (scale));
        return p * scale;
    };
    for (uint32_t fz : { 0u, 1u << 24 })
    {
        for (uint32_t rmode = 0; rmode < 4; ++rmode)
        {
            const uint32_t fpscr = (saved & ~((3u << 22) | (1u << 24))) | (rmode << 22) | fz;
            asm volatile ("vmsr fpscr, %0" ::"r"(fpscr) : "memory");
            for (float xs : samples)
            {
                volatile float vx = xs;
                const float x = vx;
                const float r1 = rintVfp (x);
                const float r2 = rmode == 0 ? std::rint (x) : (rmode == 1 ? std::ceil (x) : (rmode == 2 ? std::floor (x) : std::trunc (x)));
                uint32_t b1, b2;
                std::memcpy (&b1, &r1, 4);
                std::memcpy (&b2, &r2, 4);
                CHECK (b1 == b2);
                if (std::fabs (x) < 2147483648.0f)
                {
                    const long l2 = rmode == 0 ? std::lrint (x) : (long) r2;
                    CHECK (lrintVfp (x) == l2);
                }
                if (rmode == 0 && std::fabs (x) <= 30.0f)
                {
                    const float e1 = exp2Fast (x), e2 = refExp2 (x);
                    std::memcpy (&b1, &e1, 4);
                    std::memcpy (&b2, &e2, 4);
                    CHECK (b1 == b2);
                }
            }
        }
    }
    asm volatile ("vmsr fpscr, %0" ::"r"(saved) : "memory");
}
#endif
} // namespace

int main()
{
    testMetalNoise();
#if defined(__arm__) && defined(MOONBASS_SP16)
    testVfpMathParity();
#endif
    std::printf ("%d unit checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
