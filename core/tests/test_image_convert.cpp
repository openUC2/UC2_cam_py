// Unit tests for convertToRgba() (ImageConvert.h): the conversion itself, run
// with the machine's best kernel set and with the scalar one, and the SIMD
// kernels against the scalar reference - bit for bit, all row remainders and
// unaligned starts (ImageConvertKernels.h).
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "ImageConvert.h"
#include "ImageConvertKernels.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <vector>

using hik::ColorLayout;
using hik::PixelDepth;
using hik::RgbaJob;

namespace {

RgbaJob makeJob(const void* src, PixelDepth depth, uint32_t w, uint32_t h, uint32_t c,
                uint32_t ow, uint32_t oh, bool forceScalar)
{
    RgbaJob j;
    j.src         = src;
    j.depth       = depth;
    j.width       = w;
    j.height      = h;
    j.channels    = c;
    j.outWidth    = ow;
    j.outHeight   = oh;
    j.forceScalar = forceScalar;
    return j;
}

std::vector<uint8_t> convert(const RgbaJob& job)
{
    std::vector<uint8_t> out(static_cast<size_t>(job.outWidth) * job.outHeight * 4, 0xAB);
    std::string error;
    const bool  ok = hik::convertToRgba(job, out.data(), &error);
    INFO("error: " << error);
    REQUIRE(ok);
    return out;
}

void setMap(RgbaJob& j, int r, int g, int b)
{
    j.channelMap[0] = r;
    j.channelMap[1] = g;
    j.channelMap[2] = b;
}

/// Pixel i of an RGBA image.
struct Px
{
    int r, g, b, a;
};

Px px(const std::vector<uint8_t>& img, size_t i)
{
    return { img[4 * i], img[4 * i + 1], img[4 * i + 2], img[4 * i + 3] };
}

template <typename T>
std::vector<T> randomSamples(size_t n, uint32_t maxValue, std::mt19937& rng)
{
    std::uniform_int_distribution<uint32_t> d(0, maxValue);
    std::vector<T> v(n);
    for (T& x : v)
    {
        x = static_cast<T>(d(rng));
    }
    if (n > 0) { v[0] = 0; }
    if (n > 1) { v[n - 1] = static_cast<T>(maxValue); }
    return v;
}

std::vector<float> randomFloats(size_t n, float lo, float hi, std::mt19937& rng)
{
    std::uniform_real_distribution<float> d(lo, hi);
    std::vector<float> v(n);
    for (float& x : v)
    {
        x = d(rng);
    }
    return v;
}

/// Mosaic of one colour (r, g, b) in the given Bayer pattern.
template <typename T>
std::vector<T> uniformMosaic(ColorLayout layout, uint32_t w, uint32_t h, T r, T g, T b)
{
    const uint32_t ry = (layout == ColorLayout::BayerGB || layout == ColorLayout::BayerBG) ? 1 : 0;
    const uint32_t rx = (layout == ColorLayout::BayerGR || layout == ColorLayout::BayerBG) ? 1 : 0;
    std::vector<T> m(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            // Rows with R hold R at column parity rx; the others hold B at the other parity.
            const bool redRow    = (y % 2) == ry;
            const bool colorSite = redRow ? (x % 2) == rx : (x % 2) != rx;
            m[static_cast<size_t>(y) * w + x] = colorSite ? (redRow ? r : b) : g;
        }
    }
    return m;
}

bool sameFloats(const std::vector<float>& a, const std::vector<float>& b)
{
    // memcmp must not see the null data() of empty vectors, even with size 0.
    return a.size() == b.size()
           && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

} // namespace

// ---------------------------------------------------------------------------
// The conversion
// ---------------------------------------------------------------------------

TEST_CASE("convertToRgba: 8-bit grey 1:1 gives R = G = B and alpha 255", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    std::mt19937 rng(1);
    const uint32_t w = 37, h = 3;
    const auto src = randomSamples<uint8_t>(w * h, 255, rng);
    const auto out = convert(makeJob(src.data(), PixelDepth::UInt8, w, h, 1, w, h, scalar));
    for (size_t i = 0; i < src.size(); ++i)
    {
        const Px p = px(out, i);
        REQUIRE(p.r == src[i]);
        REQUIRE(p.g == src[i]);
        REQUIRE(p.b == src[i]);
        REQUIRE(p.a == 255);
    }
}

TEST_CASE("convertToRgba: the value range maps lo -> 0 and hi -> 255, clamped", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    SECTION("Mono12 in uint16: 0..4095")
    {
        const std::vector<uint16_t> src = { 0, 2048, 4095, 5000 };
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt16, 4, 1, 1, 4, 1, scalar);
        j.lo = 0;
        j.hi = 4095;
        const auto out = convert(j);
        CHECK(px(out, 0).r == 0);
        CHECK(px(out, 1).r == 128);   // 2048 * 255 / 4095 = 127.53
        CHECK(px(out, 2).r == 255);
        CHECK(px(out, 3).r == 255);   // above hi: clamped
    }
    SECTION("own range 200..300")
    {
        const std::vector<uint16_t> src = { 100, 200, 240, 300, 400 };
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt16, 5, 1, 1, 5, 1, scalar);
        j.lo = 200;
        j.hi = 300;
        const auto out = convert(j);
        CHECK(px(out, 0).r == 0);     // below lo: clamped
        CHECK(px(out, 1).r == 0);
        CHECK(px(out, 2).r == 102);   // 40 * 2.55
        CHECK(px(out, 3).r == 255);
        CHECK(px(out, 4).r == 255);
    }
}

TEST_CASE("convertToRgba: the channel map picks, swaps and blanks channels", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    const uint32_t w = 21, h = 2;   // 21: a SIMD block plus a remainder
    SECTION("BGR -> RGB")
    {
        std::vector<uint8_t> src;
        for (uint32_t i = 0; i < w * h; ++i) { src.insert(src.end(), { 10, 20, 30 }); }
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, h, 3, w, h, scalar);
        setMap(j, 2, 1, 0);
        const auto out = convert(j);
        for (size_t i = 0; i < w * h; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 30 && p.g == 20 && p.b == 10 && p.a == 255));
        }
    }
    SECTION("two channels: grey from channel 0, or channel 0 / 1 / black")
    {
        std::vector<uint8_t> src;
        for (uint32_t i = 0; i < w * h; ++i) { src.insert(src.end(), { 50, 200 }); }
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, h, 2, w, h, scalar);
        setMap(j, 0, 0, 0);
        auto out = convert(j);
        for (size_t i = 0; i < w * h; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 50 && p.g == 50 && p.b == 50));
        }
        setMap(j, 0, 1, -1);
        out = convert(j);
        for (size_t i = 0; i < w * h; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 50 && p.g == 200 && p.b == 0 && p.a == 255));
        }
    }
    SECTION("five channels, 16 bit")
    {
        std::vector<uint16_t> src;
        for (uint32_t i = 0; i < w * h; ++i) { src.insert(src.end(), { 10, 20, 30, 40, 50 }); }
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt16, w, h, 5, w, h, scalar);
        setMap(j, 4, 2, 0);
        const auto out = convert(j);
        for (size_t i = 0; i < w * h; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 50 && p.g == 30 && p.b == 10));
        }
    }
    SECTION("all black")
    {
        std::vector<uint8_t> src(w * h, 99);
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, h, 1, w, h, scalar);
        setMap(j, -1, -1, -1);
        const auto out = convert(j);
        for (size_t i = 0; i < w * h; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 0 && p.g == 0 && p.b == 0 && p.a == 255));
        }
    }
}

TEST_CASE("convertToRgba: the mean layout shows the mean of all channels as grey", "[convert][polar]")
{
    const bool scalar = GENERATE(false, true);
    const uint8_t px8[2 * 4] = { 0, 100, 200, 100,   255, 255, 255, 255 };
    RgbaJob j = makeJob(px8, PixelDepth::UInt8, 2, 1, 4, 2, 1, scalar);
    j.layout  = ColorLayout::Mean;
    setMap(j, -1, 7, 99);   // not used
    auto out = convert(j);
    CHECK(px(out, 0).r == 100);
    CHECK(px(out, 0).g == 100);
    CHECK(px(out, 0).b == 100);
    CHECK(px(out, 0).a == 255);
    CHECK(px(out, 1).r == 255);

    const uint16_t px16[2 * 4] = { 0, 1023, 1023, 2046,   4095, 4095, 4095, 4095 };
    j         = makeJob(px16, PixelDepth::UInt16, 2, 1, 4, 2, 1, scalar);
    j.layout  = ColorLayout::Mean;
    j.lo      = 0.0;
    j.hi      = 4095.0;
    out = convert(j);
    CHECK(px(out, 0).r == 64);    // 1023 / 4095 * 255 = 63.7
    CHECK(px(out, 1).r == 255);

    const uint8_t px3[3] = { 30, 60, 90 };   // any channel count
    j        = makeJob(px3, PixelDepth::UInt8, 1, 1, 3, 1, 1, scalar);
    j.layout = ColorLayout::Mean;
    CHECK(px(convert(j), 0).g == 60);
}

TEST_CASE("convertToRgba: the mean layout gives the same image with SIMD and scalar kernels", "[convert][polar][simd]")
{
    std::mt19937 rng(7);
    const uint32_t w = 131, h = 37;
    const auto src8  = randomSamples<uint8_t>(static_cast<size_t>(w) * h * 4, 255, rng);
    const auto src16 = randomSamples<uint16_t>(static_cast<size_t>(w) * h * 4, 65535, rng);
    for (const uint32_t ow : { 131u, 50u, 300u })
    {
        for (const bool wide : { false, true })
        {
            CAPTURE(ow, wide);
            const void*      src   = wide ? static_cast<const void*>(src16.data()) : src8.data();
            const PixelDepth depth = wide ? PixelDepth::UInt16 : PixelDepth::UInt8;
            RgbaJob a = makeJob(src, depth, w, h, 4, ow, 20, false);
            a.layout  = ColorLayout::Mean;
            a.hi      = wide ? 65535.0 : 255.0;
            RgbaJob b     = a;
            b.forceScalar = true;
            CHECK(convert(a) == convert(b));
        }
    }
}

TEST_CASE("convertToRgba: shrinking by 2 and 4 gives the block means", "[convert]")
{
    const bool     scalar = GENERATE(false, true);
    const uint32_t factor = GENERATE(2u, 4u);
    const uint32_t c      = GENERATE(1u, 3u, 5u);
    std::mt19937 rng(7);
    const uint32_t w = 72, h = 8;   // 72 / 4 = 18 target pixels: SIMD blocks plus a remainder
    const uint32_t ow = w / factor, oh = h / factor;
    const auto src = randomSamples<uint8_t>(static_cast<size_t>(w) * h * c, 255, rng);
    RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, h, c, ow, oh, scalar);
    const int ch[3] = { 0, static_cast<int>(c > 1 ? 1 : 0), static_cast<int>(c - 1) };
    setMap(j, ch[0], ch[1], ch[2]);
    INFO("factor " << factor << ", channels " << c);
    const auto out = convert(j);
    for (uint32_t ty = 0; ty < oh; ++ty)
    {
        for (uint32_t tx = 0; tx < ow; ++tx)
        {
            const Px p = px(out, static_cast<size_t>(ty) * ow + tx);
            const int got[3] = { p.r, p.g, p.b };
            for (int k = 0; k < 3; ++k)
            {
                // The means are multiples of 1/16, exact in float.
                double sum = 0;
                for (uint32_t y = ty * factor; y < (ty + 1) * factor; ++y)
                {
                    for (uint32_t x = tx * factor; x < (tx + 1) * factor; ++x)
                    {
                        sum += src[(static_cast<size_t>(y) * w + x) * c + static_cast<uint32_t>(ch[k])];
                    }
                }
                const int expected = static_cast<int>(sum / (factor * factor) + 0.5);
                REQUIRE(got[k] == expected);
            }
        }
    }
}

TEST_CASE("convertToRgba: a fractional factor weighs partly covered pixels", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    const std::vector<uint8_t> src = { 0, 90, 180 };
    const auto out = convert(makeJob(src.data(), PixelDepth::UInt8, 3, 1, 1, 2, 1, scalar));
    CHECK(px(out, 0).r == 30);    // (2/3 * 0 + 1/3 * 90)
    CHECK(px(out, 1).r == 150);   // (1/3 * 90 + 2/3 * 180)
}

TEST_CASE("convertToRgba: enlarging repeats pixels and mixes at the borders", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    const std::vector<uint8_t> src = { 10, 50 };
    SECTION("2 -> 4")
    {
        const auto out = convert(makeJob(src.data(), PixelDepth::UInt8, 2, 1, 1, 4, 1, scalar));
        CHECK(px(out, 0).r == 10);
        CHECK(px(out, 1).r == 10);
        CHECK(px(out, 2).r == 50);
        CHECK(px(out, 3).r == 50);
    }
    SECTION("2 -> 3")
    {
        const auto out = convert(makeJob(src.data(), PixelDepth::UInt8, 2, 1, 1, 3, 1, scalar));
        CHECK(px(out, 0).r == 10);
        CHECK(px(out, 1).r == 30);
        CHECK(px(out, 2).r == 50);
    }
    SECTION("vertically, 1 x 2 -> 1 x 3")
    {
        const auto out = convert(makeJob(src.data(), PixelDepth::UInt8, 1, 2, 1, 1, 3, scalar));
        CHECK(px(out, 0).r == 10);
        CHECK(px(out, 1).r == 30);
        CHECK(px(out, 2).r == 50);
    }
}

TEST_CASE("convertToRgba: every Bayer pattern turns a one-coloured mosaic into that colour",
          "[convert]")
{
    const bool        scalar = GENERATE(false, true);
    const ColorLayout layout = GENERATE(ColorLayout::BayerRG, ColorLayout::BayerGR,
                                        ColorLayout::BayerGB, ColorLayout::BayerBG);
    const uint32_t    w      = GENERATE(2u, 3u, 13u, 40u);   // 40: the SIMD loop runs
    const uint32_t    h      = GENERATE(2u, 5u);
    INFO("layout " << static_cast<int>(layout) << ", " << w << " x " << h);

    SECTION("8 bit")
    {
        const auto src = uniformMosaic<uint8_t>(layout, w, h, 200, 100, 50);
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, h, 1, w, h, scalar);
        j.layout = layout;
        const auto out = convert(j);
        for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i)
        {
            const Px p = px(out, i);
            INFO("pixel " << i);
            REQUIRE((p.r == 200 && p.g == 100 && p.b == 50 && p.a == 255));
        }
    }
    SECTION("12 bit, shrunk to half")
    {
        if (w % 2 != 0 || h % 2 != 0)
        {
            SUCCEED("only even sizes");
            return;
        }
        const auto src = uniformMosaic<uint16_t>(layout, w, h, 4000, 2100, 1000);
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt16, w, h, 1, w / 2, h / 2, scalar);
        j.layout = layout;
        j.lo     = 0;
        j.hi     = 4000;
        const auto out = convert(j);
        for (size_t i = 0; i < static_cast<size_t>(w / 2) * (h / 2); ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 255 && p.g == 134 && p.b == 64));   // 2100 -> 133.9, 1000 -> 63.75
        }
    }
}

TEST_CASE("convertToRgba: auto range stretches min..max, a flat image is black", "[convert]")
{
    const bool scalar = GENERATE(false, true);
    SECTION("ramp")
    {
        std::vector<uint16_t> src;
        for (uint16_t v = 1000; v <= 1100; ++v) { src.push_back(v); }
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt16, 101, 1, 1, 101, 1, scalar);
        j.autoRange = true;
        const auto out = convert(j);
        CHECK(px(out, 0).r == 0);
        CHECK(px(out, 40).r == 102);   // 40 * 2.55
        CHECK(px(out, 100).r == 255);
    }
    SECTION("flat, also after weights that do not sum to exactly 1")
    {
        const std::vector<uint8_t> src(30 * 9, 77);
        RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, 30, 9, 1, 7, 2, scalar);
        j.autoRange = true;
        const auto out = convert(j);
        for (size_t i = 0; i < 7 * 2; ++i)
        {
            const Px p = px(out, i);
            REQUIRE((p.r == 0 && p.g == 0 && p.b == 0 && p.a == 255));
        }
    }
}

TEST_CASE("convertToRgba: invalid jobs are rejected and leave the target untouched", "[convert]")
{
    const std::vector<uint8_t> src(16, 1);
    std::vector<uint8_t>       out(64, 0xAB);
    const RgbaJob ok = makeJob(src.data(), PixelDepth::UInt8, 4, 4, 1, 4, 4, false);
    REQUIRE(hik::convertToRgba(ok, out.data()));

    struct Case { const char* what; RgbaJob job; };
    std::vector<Case> cases;
    RgbaJob j = ok; j.src = nullptr;                    cases.push_back({ "null source", j });
    j = ok; j.depth = PixelDepth::Float64;              cases.push_back({ "float64", j });
    j = ok; j.width = 0;                                cases.push_back({ "empty source", j });
    j = ok; j.channels = 0;                             cases.push_back({ "no channels", j });
    j = ok; j.outHeight = 0;                            cases.push_back({ "empty target", j });
    j = ok; setMap(j, 0, 1, 0);                         cases.push_back({ "channel >= channels", j });
    j = ok; setMap(j, -2, 0, 0);                        cases.push_back({ "channel < -1", j });
    j = ok; j.lo = 10; j.hi = 10;                       cases.push_back({ "lo == hi", j });
    j = ok; j.hi = std::numeric_limits<double>::infinity(); cases.push_back({ "infinite hi", j });
    j = ok; j.layout = static_cast<ColorLayout>(9);     cases.push_back({ "unknown layout", j });
    j = ok; j.layout = ColorLayout::BayerRG; j.channels = 3; cases.push_back({ "Bayer with 3 channels", j });
    j = ok; j.layout = ColorLayout::BayerRG; j.width = 1; j.outWidth = 1; cases.push_back({ "Bayer 1 wide", j });
    // The checks come before any read, so the too small source is never touched.
    j = ok; j.layout = ColorLayout::Yuv422Yuyv;         cases.push_back({ "YUV with 1 channel", j });
    j = ok; j.layout = ColorLayout::Yuv422Uyvy; j.channels = 2; j.width = 3; j.outWidth = 3;
                                                        cases.push_back({ "YUV with an odd width", j });
    j = ok; j.layout = ColorLayout::Yuv422Yuyv; j.channels = 2; j.width = 2; j.depth = PixelDepth::UInt16;
                                                        cases.push_back({ "YUV with uint16", j });

    for (const Case& c : cases)
    {
        INFO(c.what);
        std::vector<uint8_t> target(64, 0xCD);
        std::string error;
        CHECK_FALSE(hik::convertToRgba(c.job, target.data(), &error));
        CHECK_FALSE(error.empty());
        CHECK(target == std::vector<uint8_t>(64, 0xCD));
    }
    CHECK_FALSE(hik::convertToRgba(ok, nullptr));
}

TEST_CASE("convertToRgba: the kernel set in use is named", "[convert]")
{
    const std::string name = hik::convertKernelName();
    CHECK((name == "sse4.1" || name == "neon" || name == "scalar"));
    const hik::convert::Kernels* simd = hik::convert::simdKernels();
    CHECK(name == (simd != nullptr ? simd->name : "scalar"));
#if defined(__x86_64__) || defined(__aarch64__)
    CHECK(simd != nullptr);   // every x86-64-v2 or aarch64 machine has one
#endif
}

// ---------------------------------------------------------------------------
// SIMD kernels against the scalar reference: bit-identical
// ---------------------------------------------------------------------------

namespace {

using hik::convert::Kernels;

/// Call @p check(n, off) for every row length n = 0..70 (all remainders of the
/// 4-, 8- and 16-element blocks) and start offset off = 0..3 (unaligned).
template <typename F>
void forEachLength(F check)
{
    for (size_t n = 0; n <= 70; ++n)
    {
        for (size_t off = 0; off < 4; ++off)
        {
            INFO("n = " << n << ", offset = " << off);
            check(n, off);
        }
    }
}

} // namespace

TEST_CASE("SIMD kernels equal the scalar kernels bit for bit", "[convert][simd]")
{
    const Kernels* simd = hik::convert::simdKernels();
    if (simd == nullptr)
    {
        SKIP("no SIMD kernel set on this machine");
    }
    const Kernels& ref = hik::convert::scalarKernels();
    INFO("kernel set " << simd->name);
    std::mt19937 rng(42);

    SECTION("load1 and load3")
    {
        forEachLength([&](size_t n, size_t off) {
                const size_t len = n + off;
                const auto u8  = randomSamples<uint8_t>(3 * len + 3, 255, rng);
                const auto u16 = randomSamples<uint16_t>(3 * len + 3, 65535, rng);
                std::vector<float> a(n), b(n), a1(n), b1(n), a2(n), b2(n);
                ref.load1U8(u8.data() + off, n, a.data());
                simd->load1U8(u8.data() + off, n, b.data());
                REQUIRE(sameFloats(a, b));
                ref.load1U16(u16.data() + off, n, a.data());
                simd->load1U16(u16.data() + off, n, b.data());
                REQUIRE(sameFloats(a, b));
                ref.load3U8(u8.data() + off, n, a.data(), a1.data(), a2.data());
                simd->load3U8(u8.data() + off, n, b.data(), b1.data(), b2.data());
                REQUIRE((sameFloats(a, b) && sameFloats(a1, b1) && sameFloats(a2, b2)));
                ref.load3U16(u16.data() + off, n, a.data(), a1.data(), a2.data());
                simd->load3U16(u16.data() + off, n, b.data(), b1.data(), b2.data());
                REQUIRE((sameFloats(a, b) && sameFloats(a1, b1) && sameFloats(a2, b2)));
        });
    }
    SECTION("scaleRow and axpy")
    {
        forEachLength([&](size_t n, size_t off) {
                const size_t len = n + off;
                const auto src = randomFloats(len, 0.0f, 65535.0f, rng);
                const auto acc = randomFloats(n, 0.0f, 65535.0f, rng);
                const float w = 0.3183099f;
                std::vector<float> a(n), b(n);
                ref.scaleRow(src.data() + off, n, w, a.data());
                simd->scaleRow(src.data() + off, n, w, b.data());
                REQUIRE(sameFloats(a, b));
                a = acc;
                b = acc;
                ref.axpy(src.data() + off, n, w, a.data());
                simd->axpy(src.data() + off, n, w, b.data());
                REQUIRE(sameFloats(a, b));
        });
    }
    SECTION("hsum2 and hsum4")
    {
        forEachLength([&](size_t n, size_t off) {
                const auto src = randomFloats(4 * n + off, 0.0f, 65535.0f, rng);
                const float w[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
                std::vector<float> a(n), b(n);
                ref.hsum2(src.data() + off, n, w[0], w[3], a.data());
                simd->hsum2(src.data() + off, n, w[0], w[3], b.data());
                REQUIRE(sameFloats(a, b));
                ref.hsum4(src.data() + off, n, w, a.data());
                simd->hsum4(src.data() + off, n, w, b.data());
                REQUIRE(sameFloats(a, b));
        });
    }
    SECTION("minMax")
    {
        forEachLength([&](size_t n, size_t off) {
                const size_t len = n + off;
                const auto src = randomFloats(len, -5.0f, 70000.0f, rng);
                float la = 1e30f, ha = -1e30f, lb = 1e30f, hb = -1e30f;
                ref.minMax(src.data() + off, n, &la, &ha);
                simd->minMax(src.data() + off, n, &lb, &hb);
                REQUIRE(std::memcmp(&la, &lb, sizeof la) == 0);
                REQUIRE(std::memcmp(&ha, &hb, sizeof ha) == 0);
        });
    }
    SECTION("storeGray and storeRgb, with values outside the range")
    {
        forEachLength([&](size_t n, size_t off) {
                const size_t len = n + off;
                const auto r = randomFloats(len, -500.0f, 70000.0f, rng);
                const auto g = randomFloats(len, -500.0f, 70000.0f, rng);
                const auto b = randomFloats(len, -500.0f, 70000.0f, rng);
                const hik::convert::Mapping m = { 1000.0f, 255.0f / 50000.0f };
                std::vector<uint8_t> x(4 * n + 1, 0x11), y(4 * n + 1, 0x11);
                ref.storeGray(r.data() + off, n, m, x.data());
                simd->storeGray(r.data() + off, n, m, y.data());
                REQUIRE(x == y);   // includes the guard byte after the row
                ref.storeRgb(r.data() + off, g.data() + off, b.data() + off, n, m, x.data());
                simd->storeRgb(r.data() + off, g.data() + off, b.data() + off, n, m, y.data());
                REQUIRE(x == y);
        });
    }
    SECTION("demosaicRow, all four row kinds")
    {
        forEachLength([&](size_t n, size_t off) {
                if (n < 2)
                {
                    return;   // a mosaic row has at least 2 pixels
                }
                const size_t len  = n + off;
                const auto   up   = randomFloats(len, 0.0f, 4095.0f, rng);
                const auto   mid  = randomFloats(len, 0.0f, 4095.0f, rng);
                const auto   down = randomFloats(len, 0.0f, 4095.0f, rng);
                for (int redRow = 0; redRow < 2; ++redRow)
                {
                    for (int colorOdd = 0; colorOdd < 2; ++colorOdd)
                    {
                        std::vector<float> ra(n), ga(n), ba(n), rb(n), gb(n), bb(n);
                        ref.demosaicRow(up.data() + off, mid.data() + off, down.data() + off, n,
                                        redRow, colorOdd, ra.data(), ga.data(), ba.data());
                        simd->demosaicRow(up.data() + off, mid.data() + off, down.data() + off, n,
                                          redRow, colorOdd, rb.data(), gb.data(), bb.data());
                        INFO("redRow " << redRow << ", colorOdd " << colorOdd);
                        REQUIRE((sameFloats(ra, rb) && sameFloats(ga, gb) && sameFloats(ba, bb)));
                    }
                }
        });
    }
}

TEST_CASE("convertToRgba gives the same image with SIMD and scalar kernels", "[convert][simd]")
{
    if (hik::convert::simdKernels() == nullptr)
    {
        SKIP("no SIMD kernel set on this machine");
    }
    std::mt19937 rng(2026);
    struct Layout { ColorLayout layout; uint32_t channels; int map[3]; };
    const std::vector<Layout> layouts = {
        { ColorLayout::Channels, 1, { 0, 0, 0 } },
        { ColorLayout::Channels, 3, { 0, 1, 2 } },
        { ColorLayout::Channels, 3, { 2, 1, 0 } },
        { ColorLayout::Channels, 5, { 4, 2, 0 } },
        { ColorLayout::BayerRG,  1, { 0, 0, 0 } },
        { ColorLayout::BayerGR,  1, { 0, 0, 0 } },
        { ColorLayout::BayerGB,  1, { 0, 0, 0 } },
        { ColorLayout::BayerBG,  1, { 0, 0, 0 } },
    };
    for (uint32_t w = 1; w <= 33; ++w)
    {
        for (const uint32_t h : { 2u, 5u, 8u })
        {
            for (const Layout& l : layouts)
            {
                if (l.layout != ColorLayout::Channels && w < 2)
                {
                    continue;
                }
                const size_t samples = static_cast<size_t>(w) * h * l.channels;
                const auto u8  = randomSamples<uint8_t>(samples, 255, rng);
                const auto u16 = randomSamples<uint16_t>(samples, 4095, rng);
                // Target sizes: 1:1, half, quarter, fractional, enlarged.
                std::vector<std::pair<uint32_t, uint32_t>> sizes = { { w, h } };
                if (w % 2 == 0) { sizes.push_back({ w / 2, h }); }
                if (w % 4 == 0 && h % 4 == 0) { sizes.push_back({ w / 4, h / 4 }); }
                sizes.push_back({ w * 2 / 3 + 1, h * 2 / 3 + 1 });
                sizes.push_back({ w * 2 + 1, h * 3 });
                for (const auto& s : sizes)
                {
                    for (const bool autoRange : { false, true })
                    {
                        for (const bool sixteen : { false, true })
                        {
                            RgbaJob j = makeJob(sixteen ? static_cast<const void*>(u16.data()) : u8.data(),
                                                sixteen ? PixelDepth::UInt16 : PixelDepth::UInt8,
                                                w, h, l.channels, s.first, s.second, false);
                            j.layout = l.layout;
                            setMap(j, l.map[0], l.map[1], l.map[2]);
                            j.lo        = 3;
                            j.hi        = sixteen ? 4000 : 250;
                            j.autoRange = autoRange;
                            INFO(w << " x " << h << " -> " << s.first << " x " << s.second << ", layout "
                                 << static_cast<int>(l.layout) << ", channels " << l.channels << ", auto "
                                 << autoRange << ", 16 bit " << sixteen);
                            const auto simdOut = convert(j);
                            j.forceScalar = true;
                            const auto scalarOut = convert(j);
                            REQUIRE(simdOut == scalarOut);
                        }
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// YUV 4:2:2 (V4L2 webcams): BT.601, limited range; the same row code for every
// kernel set (yuv422Row() in ImageConvertKernels.h).
// ---------------------------------------------------------------------------

namespace {

/// One pixel pair per entry: both pixels get u/v, the first y0, the second y1.
struct YuvPair
{
    uint8_t y0, y1, u, v;
};

std::vector<uint8_t> packYuv(const std::vector<YuvPair>& pairs, bool uyvy)
{
    std::vector<uint8_t> s;
    for (const YuvPair& p : pairs)
    {
        if (uyvy)
        {
            s.insert(s.end(), { p.u, p.y0, p.v, p.y1 });
        }
        else
        {
            s.insert(s.end(), { p.y0, p.u, p.y1, p.v });
        }
    }
    return s;
}

bool near(int a, int b, int tolerance = 2)
{
    return a - b <= tolerance && b - a <= tolerance;
}

} // namespace

TEST_CASE("convertToRgba: YUV 4:2:2 gives black, white and the primary colours (BT.601)", "[convert][yuv]")
{
    // The values BT.601 (limited range) gives for these colours, rounded.
    struct Colour { uint8_t y, u, v; int r, g, b; const char* name; };
    const std::vector<Colour> colours = {
        { 16, 128, 128, 0, 0, 0, "black" },
        { 235, 128, 128, 255, 255, 255, "white" },
        { 126, 128, 128, 128, 128, 128, "grey" },
        { 81, 90, 240, 255, 0, 0, "red" },
        { 145, 54, 34, 0, 255, 0, "green" },
        { 41, 240, 110, 0, 0, 255, "blue" },
    };
    std::vector<YuvPair> pairs;
    for (const Colour& c : colours)
    {
        pairs.push_back({ c.y, c.y, c.u, c.v });
    }
    const uint32_t w = static_cast<uint32_t>(2 * pairs.size());
    for (const bool uyvy : { false, true })
    {
        for (const bool scalar : { false, true })
        {
            const std::vector<uint8_t> src = packYuv(pairs, uyvy);
            RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, w, 1, 2, w, 1, scalar);
            j.layout  = uyvy ? ColorLayout::Yuv422Uyvy : ColorLayout::Yuv422Yuyv;
            const auto img = convert(j);
            for (size_t i = 0; i < colours.size(); ++i)
            {
                for (size_t k = 0; k < 2; ++k)
                {
                    const Px p = px(img, 2 * i + k);
                    INFO(colours[i].name << (uyvy ? " UYVY" : " YUYV") << " pixel " << k << ": " << p.r << " "
                         << p.g << " " << p.b);
                    CHECK(near(p.r, colours[i].r));
                    CHECK(near(p.g, colours[i].g));
                    CHECK(near(p.b, colours[i].b));
                    CHECK(p.a == 255);
                }
            }
        }
    }
}

TEST_CASE("convertToRgba: both pixels of a YUV pair share U and V, each keeps its Y", "[convert][yuv]")
{
    const std::vector<uint8_t> src = packYuv({ { 16, 235, 128, 128 } }, false);
    RgbaJob j = makeJob(src.data(), PixelDepth::UInt8, 2, 1, 2, 2, 1, false);
    j.layout  = ColorLayout::Yuv422Yuyv;
    const auto img = convert(j);
    CHECK(px(img, 0).r == 0);
    CHECK(px(img, 0).g == 0);
    CHECK(px(img, 1).r == 255);
    CHECK(px(img, 1).b == 255);
}

TEST_CASE("convertToRgba: YUV gives the same image with SIMD and scalar kernels", "[convert][yuv][simd]")
{
    std::mt19937 rng(4711);
    const uint32_t w = 64, h = 48;
    const std::vector<uint8_t> src = randomSamples<uint8_t>(static_cast<size_t>(w) * h * 2, 255, rng);
    const std::vector<std::pair<uint32_t, uint32_t>> sizes = { { w, h }, { w / 2, h / 2 }, { w / 4, h / 4 },
                                                               { 37, 29 }, { 2 * w + 1, 3 * h } };
    for (const ColorLayout layout : { ColorLayout::Yuv422Yuyv, ColorLayout::Yuv422Uyvy })
    {
        for (const auto& s : sizes)
        {
            for (const bool autoRange : { false, true })
            {
                RgbaJob j   = makeJob(src.data(), PixelDepth::UInt8, w, h, 2, s.first, s.second, false);
                j.layout    = layout;
                j.autoRange = autoRange;
                INFO(s.first << " x " << s.second << ", layout " << static_cast<int>(layout) << ", auto " << autoRange);
                const auto simdOut = convert(j);
                j.forceScalar = true;
                REQUIRE(simdOut == convert(j));
            }
        }
    }
}
