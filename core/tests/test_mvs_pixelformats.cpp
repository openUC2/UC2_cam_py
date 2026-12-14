// The pixel format codes of CameraBase.h against those of the MVS SDK
// (PixelType.h). Constants only, no camera.
#include <catch2/catch_test_macros.hpp>

#include "CameraBase.h"
#include "PixelType.h"
#include "test_image_helpers.h"

using hik::PixelDepth;

TEST_CASE("PFNC constants match the MVS SDK pixel types", "[camera][pixel]")
{
    CHECK(hik::pfnc::Mono8 == PixelType_Gvsp_Mono8);
    CHECK(hik::pfnc::Mono10 == PixelType_Gvsp_Mono10);
    CHECK(hik::pfnc::Mono10Packed == PixelType_Gvsp_Mono10_Packed);
    CHECK(hik::pfnc::Mono12 == PixelType_Gvsp_Mono12);
    CHECK(hik::pfnc::Mono12Packed == PixelType_Gvsp_Mono12_Packed);
    CHECK(hik::pfnc::Mono16 == PixelType_Gvsp_Mono16);
    CHECK(hik::pfnc::BayerGR8 == PixelType_Gvsp_BayerGR8);
    CHECK(hik::pfnc::BayerBG8 == PixelType_Gvsp_BayerBG8);
    CHECK(hik::pfnc::BayerGR10 == PixelType_Gvsp_BayerGR10);
    CHECK(hik::pfnc::BayerBG10 == PixelType_Gvsp_BayerBG10);
    CHECK(hik::pfnc::BayerGR12 == PixelType_Gvsp_BayerGR12);
    CHECK(hik::pfnc::BayerBG12 == PixelType_Gvsp_BayerBG12);
    CHECK(hik::pfnc::BayerGR10Packed == PixelType_Gvsp_BayerGR10_Packed);
    CHECK(hik::pfnc::BayerBG12Packed == PixelType_Gvsp_BayerBG12_Packed);
    CHECK(hik::pfnc::BayerGR16 == PixelType_Gvsp_BayerGR16);
    CHECK(hik::pfnc::BayerBG16 == PixelType_Gvsp_BayerBG16);
    CHECK(hik::pfnc::RGB8 == PixelType_Gvsp_RGB8_Packed);
    CHECK(hik::pfnc::BGR8 == PixelType_Gvsp_BGR8_Packed);
    CHECK(hik::pfnc::YUV422_8_UYVY == PixelType_Gvsp_YUV422_Packed);
    CHECK(hik::pfnc::YUV422_8 == PixelType_Gvsp_YUV422_YUYV_Packed);
}

TEST_CASE("pixelLayout maps the storable formats", "[camera][pixel]")
{
    struct Case { int64_t pf; uint32_t channels; PixelDepth depth; const char* name; };
    const std::vector<Case> cases = {
        { PixelType_Gvsp_Mono8,       1, PixelDepth::UInt8,  "Mono8" },
        { PixelType_Gvsp_Mono10,      1, PixelDepth::UInt16, "Mono10" },
        { PixelType_Gvsp_Mono12,      1, PixelDepth::UInt16, "Mono12" },
        { PixelType_Gvsp_Mono16,      1, PixelDepth::UInt16, "Mono16" },
        { PixelType_Gvsp_BayerRG8,    1, PixelDepth::UInt8,  "BayerRG8" },
        { PixelType_Gvsp_BayerGB10,   1, PixelDepth::UInt16, "BayerGB10" },
        { PixelType_Gvsp_BayerRG12,   1, PixelDepth::UInt16, "BayerRG12" },
        { PixelType_Gvsp_BayerGB16,   1, PixelDepth::UInt16, "BayerGB16" },
        { PixelType_Gvsp_RGB8_Packed, 3, PixelDepth::UInt8,  "RGB8" },
        { PixelType_Gvsp_BGR8_Packed, 3, PixelDepth::UInt8,  "BGR8" },
    };
    for (const Case& c : cases)
    {
        INFO("format " << c.name);
        const hik::PixelLayout l = hik::pixelLayout(c.pf);
        CHECK(l.supported);
        CHECK(l.channels == c.channels);
        CHECK(l.depth == c.depth);
        CHECK(std::string(l.name) == c.name);
    }
}

TEST_CASE("pixelLayout rejects packed and unknown formats", "[camera][pixel]")
{
    CHECK_FALSE(hik::pixelLayout(PixelType_Gvsp_Mono12_Packed).supported);
    CHECK_FALSE(hik::pixelLayout(PixelType_Gvsp_Mono10_Packed).supported);
    CHECK_FALSE(hik::pixelLayout(PixelType_Gvsp_BayerRG12_Packed).supported);
    CHECK_FALSE(hik::pixelLayout(0x0BADF00D).supported);
}

TEST_CASE("unpackedAlternatives offers the matching unpacked format", "[camera][pixel]")
{
    using V = std::vector<int64_t>;
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_Mono10_Packed) == V{ PixelType_Gvsp_Mono10 });
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_Mono12_Packed) == V{ PixelType_Gvsp_Mono12 });
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_BayerGB10_Packed) == V{ PixelType_Gvsp_BayerGB10 });
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_BayerRG12_Packed) == V{ PixelType_Gvsp_BayerRG12 });
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_YUV422_Packed)
          == V{ PixelType_Gvsp_RGB8_Packed, PixelType_Gvsp_BGR8_Packed });
    CHECK(hik::unpackedAlternatives(PixelType_Gvsp_Mono8).empty());
    for (int64_t alt : hik::unpackedAlternatives(PixelType_Gvsp_BayerBG12_Packed))
    {
        CHECK(hik::pixelLayout(alt).supported);
    }
}
