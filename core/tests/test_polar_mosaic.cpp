// Unit tests for splitPolarMosaic() (PolarMosaic.h): the sorting of a
// polarization camera's raw image into four channels. No camera needed.
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include "CameraBase.h"
#include "PolarMosaic.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

using hik::PixelDepth;

namespace {

template <typename T>
constexpr PixelDepth depthOf()
{
    return sizeof(T) == 1 ? PixelDepth::UInt8 : PixelDepth::UInt16;
}

/// Reference: for every channel, look up where its angle sits in the block.
template <typename T>
std::vector<T> reference(const std::vector<T>& src, uint32_t w, uint32_t h)
{
    std::vector<T> out(src.size());
    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            const int    angle   = hik::kPolarPatternDeg[y % 2][x % 2];
            const auto   it      = std::find(hik::kPolarAnglesDeg.begin(), hik::kPolarAnglesDeg.end(), angle);
            const size_t channel = static_cast<size_t>(it - hik::kPolarAnglesDeg.begin());
            out[(static_cast<size_t>(y / 2) * (w / 2) + x / 2) * 4 + channel] = src[static_cast<size_t>(y) * w + x];
        }
    }
    return out;
}

} // namespace

TEST_CASE("the polarization pattern holds each of the four angles once", "[polar]")
{
    const std::set<int> channels(hik::kPolarAnglesDeg.begin(), hik::kPolarAnglesDeg.end());
    std::set<int>       pattern;
    for (const auto& row : hik::kPolarPatternDeg)
    {
        pattern.insert(row[0]);
        pattern.insert(row[1]);
    }
    CHECK(channels == std::set<int>{ 0, 45, 90, 135 });
    CHECK(pattern == channels);
    // Pixels that share only a corner are crossed on every sensor of this kind.
    CHECK((hik::kPolarPatternDeg[0][0] + 90) % 180 == hik::kPolarPatternDeg[1][1]);
    CHECK((hik::kPolarPatternDeg[0][1] + 90) % 180 == hik::kPolarPatternDeg[1][0]);
}

TEST_CASE("one 2 x 2 block becomes one pixel with four channels", "[polar]")
{
    const uint8_t block[4] = { 90, 45, 135, 0 };   // each sample holds its own angle
    uint8_t       out[4]   = {};
    REQUIRE(hik::splitPolarMosaic(block, 2, 2, PixelDepth::UInt8, out));
    for (int c = 0; c < 4; ++c)
    {
        CHECK(out[c] == hik::kPolarAnglesDeg[static_cast<size_t>(c)]);
    }
}

TEMPLATE_TEST_CASE("every sample goes to its block and channel", "[polar]", uint8_t, uint16_t)
{
    // Widths around the vector lengths a compiler may use, plus the remainders.
    for (const uint32_t w : { 2u, 6u, 16u, 30u, 32u, 34u, 62u, 64u, 66u, 130u, 2448u })
    {
        for (const uint32_t h : { 2u, 4u, 10u })
        {
            const size_t           n = static_cast<size_t>(w) * h;
            std::vector<TestType>  src(n);
            for (size_t i = 0; i < n; ++i)
            {
                src[i] = static_cast<TestType>(i * 2654435761u >> 13);
            }
            // Guard values behind the image: nothing may be written there.
            std::vector<TestType> out(n + 8, TestType{ 0xA5 });
            REQUIRE(hik::splitPolarMosaic(src.data(), w, h, depthOf<TestType>(), out.data()));
            CHECK(std::all_of(out.begin() + static_cast<std::ptrdiff_t>(n), out.end(),
                              [](TestType v) { return v == TestType{ 0xA5 }; }));
            out.resize(n);
            CAPTURE(w, h);
            CHECK(out == reference(src, w, h));
        }
    }
}

TEST_CASE("an odd size or another depth is refused and writes nothing", "[polar]")
{
    const std::vector<uint8_t> src(64, 1);
    std::vector<uint8_t>       out(64, 7);
    CHECK_FALSE(hik::splitPolarMosaic(src.data(), 3, 4, PixelDepth::UInt8, out.data()));
    CHECK_FALSE(hik::splitPolarMosaic(src.data(), 4, 3, PixelDepth::UInt8, out.data()));
    CHECK_FALSE(hik::splitPolarMosaic(src.data(), 2, 2, PixelDepth::Float64, out.data()));
    CHECK(std::all_of(out.begin(), out.end(), [](uint8_t v) { return v == 7; }));
}

TEST_CASE("the polarization formats have four channels", "[polar][pixel]")
{
    const hik::PixelLayout p8 = hik::pixelLayout(hik::polarPixelFormat(hik::pfnc::Mono8));
    CHECK(p8.supported);
    CHECK(p8.channels == 4);
    CHECK(p8.depth == PixelDepth::UInt8);
    CHECK(std::string(p8.name) == "PolarMono8");

    const hik::PixelLayout p10 = hik::pixelLayout(hik::polarPixelFormat(hik::pfnc::Mono10));
    CHECK(p10.supported);
    CHECK(p10.channels == 4);
    CHECK(p10.depth == PixelDepth::UInt16);
    CHECK(std::string(p10.name) == "PolarMono10");
    CHECK(std::string(hik::pixelLayout(hik::polarPixelFormat(hik::pfnc::Mono12)).name) == "PolarMono12");

    CHECK(hik::polarPixelFormat(hik::pfnc::RGB8) == 0);
    CHECK(hik::polarPixelFormat(hik::pfnc::Mono12Packed) == 0);
    CHECK(hik::polarPixelFormat(hik::pfnc::PolarMono8) == 0);
}
