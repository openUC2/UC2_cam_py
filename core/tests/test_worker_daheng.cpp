// Daheng cameras without a camera: the options, the search, and the errors of
// opening through the camera process (uc2_cam_worker_daheng). Needs the Galaxy
// SDK's runtime library.
#include <catch2/catch_test_macros.hpp>

#include "DahengCamera.h"
#include "GxDevice.h"
#include "RemoteCamera.h"
#include "test_galaxy_sdk.h"

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

using hik::DahengCamera;
using hik::RemoteCamera;

namespace {

const char* const kWorker = UC2_CAM_WORKER_DAHENG_PATH;

} // namespace

TEST_CASE("the options of a Daheng camera are read from text", "[daheng]")
{
    const DahengCamera::Options none = DahengCamera::parseOptions({});
    CHECK(none.polarization == DahengCamera::Polarization::Default);
    CHECK(none.pixelFormat.empty());
    CHECK(none.linkThroughputMBps == 0);

    const DahengCamera::Options all = DahengCamera::parseOptions(
        { { "polarization", "mosaic" }, { "pixel_format", "Mono10" }, { "link_throughput_mb_per_s", "400" } });
    CHECK(all.polarization == DahengCamera::Polarization::Mosaic);
    CHECK(all.pixelFormat == "Mono10");
    CHECK(all.linkThroughputMBps == 400);
    CHECK(DahengCamera::parseOptions({ { "polarization", "channels" } }).polarization
          == DahengCamera::Polarization::Channels);

    CHECK_THROWS_AS(DahengCamera::parseOptions({ { "polarization", "Mosaic" } }), std::invalid_argument);
    CHECK_THROWS_AS(DahengCamera::parseOptions({ { "pixel_format", "" } }), std::invalid_argument);
    CHECK_THROWS_AS(DahengCamera::parseOptions({ { "colour", "red" } }), std::invalid_argument);
    for (const char* bad : { "", "0", "-5", "4oo", "400.5", "99999999999999999999" })
    {
        CAPTURE(bad);
        CHECK_THROWS_AS(DahengCamera::parseOptions({ { "link_throughput_mb_per_s", bad } }), std::invalid_argument);
    }
}

TEST_CASE("the Galaxy SDK initialises and ends any number of times", "[daheng][sdk]")
{
    testgx::startSdkOrSkip();
    hik::GxSdk::shutdown();
    for (int i = 0; i < 2; ++i)
    {
        REQUIRE(hik::GxSdk::init());
        CHECK(hik::GxSdk::init());   // again: nothing to do
        hik::GxSdk::shutdown();
        hik::GxSdk::shutdown();
    }
    CHECK(std::filesystem::is_directory(hik::GxSdk::path()));
}

TEST_CASE("the camera process finds the same Daheng cameras as the SDK in this process", "[worker][daheng][sdk]")
{
    testgx::startSdkOrSkip();
    const std::vector<hik::DeviceSummary> found = RemoteCamera::listDevices(kWorker, "Daheng");
    const std::vector<hik::DeviceSummary> here  = DahengCamera::find();
    hik::GxSdk::shutdown();
    REQUIRE(found.size() == here.size());
    for (size_t i = 0; i < found.size(); ++i)
    {
        CHECK(found[i].transport == here[i].transport);
        CHECK(found[i].modelName == here[i].modelName);
        CHECK(found[i].serial    == here[i].serial);
        CHECK(found[i].userName  == here[i].userName);
        CHECK(found[i].ip        == here[i].ip);
    }
}

TEST_CASE("the camera process for Daheng serves no other vendor", "[worker][daheng][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "HikRobot", "", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Simulated", "", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera::listDevices(kWorker, "HikRobot"), std::invalid_argument);
}

TEST_CASE("opening errors of a Daheng camera arrive with their type", "[worker][daheng][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Daheng", "CameraLink", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Daheng", "", "", -1, { { "frame_rate", "10" } }), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Daheng", "", "no-such-serial", -1, {}), std::runtime_error);
}
