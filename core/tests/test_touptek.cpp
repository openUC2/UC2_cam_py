// ToupTek cameras without a camera: the conversions, what the SDK's model table
// says about the test camera MTR3CMOS09000KMA, the search, and the errors of
// opening through the camera process (uc2_cam_worker_touptek). Needs the
// Toupcam SDK's library; no camera, and no stand-in for the SDK.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "RemoteCamera.h"
#include "ToupTekCamera.h"
#include "ToupcamDevice.h"
#include "ToupcamError.h"

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using hik::RemoteCamera;
using hik::ToupTekCamera;
namespace tc = hik::toupcam;

namespace {

const char* const kWorker = UC2_CAM_WORKER_TOUPTEK_PATH;

/// The flags of the MTR3CMOS09000KMA in SDK 60.32549.20260908.
const uint64_t kMtr3Flags = 0x00000580874b44d9ull;
const std::vector<std::pair<uint32_t, uint32_t>> kMtr3Levels = { { 2992, 3000 }, { 1488, 1500 }, { 992, 998 } };

uint32_t fourcc(const char (&s)[5])
{
    return static_cast<uint32_t>(static_cast<unsigned char>(s[0])) | (static_cast<uint32_t>(static_cast<unsigned char>(s[1])) << 8)
           | (static_cast<uint32_t>(static_cast<unsigned char>(s[2])) << 16)
           | (static_cast<uint32_t>(static_cast<unsigned char>(s[3])) << 24);
}

} // namespace

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

TEST_CASE("ToupTek units: exposure in us, gain in percent, temperatures in 0.1 degC", "[touptek]")
{
    CHECK(tc::exposureUs(1.5, 10, 1000000) == 1500);
    CHECK(tc::exposureUs(0.0004, 10, 1000000) == 10);                 // clamped up
    CHECK(tc::exposureUs(3600000.0, 10, 3600000000u) == 3600000000u);   // an hour fits
    CHECK(tc::exposureUs(5000.0, 10, 1000000) == 1000000);            // clamped down

    CHECK(tc::gainDb(100) == Catch::Approx(0.0));
    CHECK(tc::gainDb(200) == Catch::Approx(6.0206).epsilon(1e-4));
    CHECK(tc::gainDb(1000) == Catch::Approx(20.0));
    CHECK(tc::gainPercent(6.0206, 100, 5000) == 200);
    CHECK(tc::gainPercent(-3.0, 100, 5000) == 100);                   // below 1x: the minimum
    CHECK(tc::gainPercent(80.0, 100, 5000) == 5000);

    CHECK(tc::celsius(-35) == Catch::Approx(-3.5));
    CHECK(tc::celsius(125) == Catch::Approx(12.5));
    CHECK(tc::tenths(-3.5) == -35);
    CHECK(tc::tenths(12.54) == 125);

    // TECTARGET_RANGE: min in the low, max in the high 16 bits, both signed.
    const auto packed = [](int lo, int hi) {
        return static_cast<int>((static_cast<uint32_t>(static_cast<uint16_t>(hi)) << 16)
                                | static_cast<uint16_t>(lo));
    };
    const hik::ValueRange r = tc::tecTargetRangeC(packed(-500, 400));
    REQUIRE(r.valid);
    CHECK(r.min == Catch::Approx(-50.0));
    CHECK(r.max == Catch::Approx(40.0));
    CHECK_FALSE(tc::tecTargetRangeC(packed(100, -100)).valid);
}

TEST_CASE("ToupTek raw formats map to PFNC, unpacked only", "[touptek]")
{
    CHECK(tc::pfncOf(fourcc("YYYY"), 8) == hik::pfnc::Mono8);
    CHECK(tc::pfncOf(fourcc("YYYY"), 10) == hik::pfnc::Mono10);
    CHECK(tc::pfncOf(fourcc("YYYY"), 12) == hik::pfnc::Mono12);
    CHECK(tc::pfncOf(fourcc("YYYY"), 14) == hik::pfnc::Mono14);
    CHECK(tc::pfncOf(fourcc("YYYY"), 16) == hik::pfnc::Mono16);
    CHECK(tc::pfncOf(fourcc("YYYY"), 11) == 0);
    CHECK(std::string(hik::pixelLayout(tc::pfncOf(fourcc("RGGB"), 8)).name) == "BayerRG8");
    CHECK(std::string(hik::pixelLayout(tc::pfncOf(fourcc("GRBG"), 10)).name) == "BayerGR10");
    CHECK(std::string(hik::pixelLayout(tc::pfncOf(fourcc("GBRG"), 12)).name) == "BayerGB12");
    CHECK(std::string(hik::pixelLayout(tc::pfncOf(fourcc("BGGR"), 16)).name) == "BayerBG16");
    CHECK(tc::pfncOf(fourcc("RGGB"), 14) == 0);   // no Bayer*14 in PFNC
    CHECK(tc::pfncOf(fourcc("UYVY"), 8) == 0);

    CHECK(tc::rawPixelFormat(8) == 0);
    CHECK(tc::rawPixelFormat(14) == 3);
    CHECK(tc::rawPixelFormat(16) == 4);
    CHECK(tc::rawPixelFormat(11) == -1);
}

TEST_CASE("ToupTek model flags tell bit depths, cooling and connection", "[touptek]")
{
    CHECK(tc::rawBitDepths(kMtr3Flags) == std::vector<uint32_t>{ 8, 14 });
    CHECK(tc::defaultBitDepth(kMtr3Flags) == 14);   // decision D: the highest unpacked depth
    CHECK(tc::defaultBitDepth(0) == 8);
    CHECK(tc::canCool(kMtr3Flags));
    CHECK(tc::canReadTemperature(kMtr3Flags));
    CHECK_FALSE(tc::hasPreciseFrameRate(kMtr3Flags));
    CHECK(tc::transportOf(kMtr3Flags) == "USB3");
    CHECK(tc::transportOf(kMtr3Flags | 0x100) == "USB2");   // a USB3 camera at a USB2 port
    CHECK(tc::transportOf(0) == "USB2");
    CHECK_FALSE(tc::canCool(0x80));                          // a TEC that cannot be switched
}

TEST_CASE("ToupTek resolution levels give the binning factors 1, 2 and 4", "[touptek]")
{
    using Levels = std::vector<std::pair<uint32_t, uint32_t>>;
    CHECK(tc::binningLevels(kMtr3Levels) == Levels{ { 1, 0 }, { 2, 1 } });   // 3 x 3 is left out
    CHECK(tc::binningLevels({ { 4000, 3000 }, { 1000, 750 }, { 2000, 1500 } }) == Levels{ { 1, 0 }, { 2, 2 }, { 4, 1 } });
    CHECK(tc::binningLevels({ { 4000, 3000 }, { 2000, 1000 } }) == Levels{ { 1, 0 } });   // not alike on both sides
    CHECK(tc::binningLevels({ { 4000, 3000 } }) == Levels{ { 1, 0 } });
    CHECK(tc::binningLevels({}).empty());
    CHECK(tc::binningOfLevel(kMtr3Levels, 0) == 1);
    CHECK(tc::binningOfLevel(kMtr3Levels, 1) == 2);
    CHECK(tc::binningOfLevel(kMtr3Levels, 2) == 3);
    CHECK(tc::binningOfLevel(kMtr3Levels, 7) == 1);
}

TEST_CASE("ToupTek events: lost, a warning, an overflow or nothing", "[touptek]")
{
    CHECK(tc::eventAction(0x81) == tc::EventAction::Lost);       // DISCONNECTED
    CHECK(tc::eventAction(0x80) == tc::EventAction::Lost);       // ERROR
    CHECK(tc::eventAction(0x82) == tc::EventAction::Warn);       // NOFRAMETIMEOUT
    CHECK(tc::eventAction(0x85) == tc::EventAction::Warn);       // NOPACKETTIMEOUT
    CHECK(tc::eventAction(0x10) == tc::EventAction::Overflow);   // FRONT_OVERFLOW
    CHECK(tc::eventAction(0x11) == tc::EventAction::Overflow);   // BACK_OVERFLOW
    CHECK(tc::eventAction(0x01) == tc::EventAction::Ignore);     // EXPOSURE
    CHECK(tc::eventAction(0x04) == tc::EventAction::Ignore);     // IMAGE
    CHECK(tc::eventAction(0x4000) == tc::EventAction::Ignore);   // EXPO_START
    CHECK(std::string(tc::eventName(0x81)) == "DISCONNECTED");
}

TEST_CASE("Toupcam return codes read as text", "[touptek]")
{
    CHECK(hik::toupcamErrorLabel(static_cast<int>(0x80070005u)) == "access denied (0x80070005)");
    CHECK(hik::toupcamErrorString(static_cast<int>(0x8000ffffu)).find("while the camera is running") != std::string::npos);
    CHECK(hik::toupcamErrorString(static_cast<int>(0x80001234u)) == "unmapped error");
    CHECK(hik::toupcamErrorString(1) == "success, nothing to change");
}

TEST_CASE("the options of a ToupTek camera are read from text", "[touptek]")
{
    CHECK(ToupTekCamera::parseOptions({}).pixelFormat.empty());
    CHECK(ToupTekCamera::parseOptions({ { "pixel_format", "Mono8" } }).pixelFormat == "Mono8");
    CHECK_THROWS_AS(ToupTekCamera::parseOptions({ { "pixel_format", "" } }), std::invalid_argument);
    CHECK_THROWS_AS(ToupTekCamera::parseOptions({ { "polarization", "mosaic" } }), std::invalid_argument);
}

// ---------------------------------------------------------------------------
// The real SDK, without a camera
// ---------------------------------------------------------------------------

TEST_CASE("the Toupcam SDK tells its version and where it was loaded from", "[touptek][sdk]")
{
    const std::string v = hik::ToupcamSdk::version();
    CHECK(v.find('.') != std::string::npos);
    const std::filesystem::path root = hik::ToupcamSdk::path();
    CHECK(std::filesystem::is_directory(root / "linux"));
    hik::ToupcamSdk::shutdown();   // nothing to do, any number of times
    hik::ToupcamSdk::shutdown();
}

TEST_CASE("the SDK's model table knows the MTR3CMOS09000KMA", "[touptek][sdk]")
{
    hik::ToupcamModel m;
    REQUIRE(hik::ToupcamDevice::modelOf(0x0547, 0x141e, m));
    CHECK(m.name.find("MTR3CMOS09000KMA") != std::string::npos);
    CHECK((m.flags & 0x10) != 0);   // mono
    CHECK(tc::canCool(m.flags));
    CHECK(tc::rawBitDepths(m.flags) == std::vector<uint32_t>{ 8, 14 });
    CHECK(tc::transportOf(m.flags) == "USB3");
    CHECK(m.maxFanSpeed == 1);
    CHECK(m.pixelUmX == Catch::Approx(3.76));
    CHECK(m.pixelUmY == Catch::Approx(3.76));
    CHECK(m.resolutions == kMtr3Levels);
    CHECK(tc::binningLevels(m.resolutions).size() == 2);

    hik::ToupcamModel none;
    CHECK_FALSE(hik::ToupcamDevice::modelOf(0x0547, 0x0001, none));
}

TEST_CASE("without a ToupTek camera the search is empty and quiet", "[touptek][sdk]")
{
    if (!hik::ToupcamDevice::enumerate().empty())
    {
        SKIP("a ToupTek camera is connected");
    }
    CHECK(ToupTekCamera::find().empty());
    CHECK(ToupTekCamera::find("USB3").empty());
    CHECK(ToupTekCamera::find("GigE").empty());   // GigE is not enabled
    CHECK_THROWS_AS(ToupTekCamera::find("CameraLink"), std::invalid_argument);
}

// ---------------------------------------------------------------------------
// The camera process
// ---------------------------------------------------------------------------

TEST_CASE("the camera process finds the same ToupTek cameras as the SDK in this process", "[worker][touptek][sdk]")
{
    const std::vector<hik::DeviceSummary> found = RemoteCamera::listDevices(kWorker, "ToupTek");
    const std::vector<hik::DeviceSummary> here  = ToupTekCamera::find();
    REQUIRE(found.size() == here.size());
    for (size_t i = 0; i < found.size(); ++i)
    {
        CHECK(found[i].transport == here[i].transport);
        CHECK(found[i].modelName == here[i].modelName);
    }
}

TEST_CASE("the camera process for ToupTek serves no other vendor", "[worker][touptek][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Daheng", "", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Simulated", "", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera::listDevices(kWorker, "HikRobot"), std::invalid_argument);
}

TEST_CASE("opening errors of a ToupTek camera arrive with their type", "[worker][touptek][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "ToupTek", "GigE", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "ToupTek", "", "", -1, { { "frame_rate", "10" } }), std::invalid_argument);
    if (!hik::ToupcamDevice::enumerate().empty())
    {
        SKIP("a ToupTek camera is connected");
    }
    try
    {
        RemoteCamera cam(kWorker, "ToupTek", "", "", -1, {});
        FAIL("opened a camera that is not there");
    }
    catch (const std::runtime_error& e)
    {
        CHECK(std::string(e.what()).find("no ToupTek camera found") != std::string::npos);
    }
    CHECK_THROWS_AS(RemoteCamera(kWorker, "ToupTek", "", "no-such-serial", -1, {}), std::runtime_error);
}
