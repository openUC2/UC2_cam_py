// The camera process of HikRobot cameras (uc2_cam_worker_mvs): searching and the
// errors of opening. Needs the MVS runtime library, but no camera.
#include <catch2/catch_test_macros.hpp>

#include "MvsCamera.h"
#include "RemoteCamera.h"

#include <stdexcept>
#include <string>
#include <vector>

using hik::RemoteCamera;

namespace {

const char* const kWorker = UC2_CAM_WORKER_MVS_PATH;

} // namespace

TEST_CASE("the camera process finds the same cameras as the SDK in this process", "[worker][sdk]")
{
    const std::vector<hik::DeviceSummary> found = RemoteCamera::listDevices(kWorker, "HikRobot");

    REQUIRE(hik::MvsCamera::initSdk());
    {
        hik::MvsCamera here;
        REQUIRE(here.enumerateDevices() >= 0);
        REQUIRE(found.size() == here.devices().size());
        for (size_t i = 0; i < found.size(); ++i)
        {
            CHECK(found[i].transport == here.devices()[i].transport);
            CHECK(found[i].modelName == here.devices()[i].modelName);
            CHECK(found[i].serial    == here.devices()[i].serial);
            CHECK(found[i].userName  == here.devices()[i].userName);
            CHECK(found[i].ip        == here.devices()[i].ip);
        }
    }
    hik::MvsCamera::finalizeSdk();
}

TEST_CASE("the camera process for HikRobot serves no other vendor", "[worker][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "Simulated", "", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera::listDevices(kWorker, "Simulated"), std::invalid_argument);
}

TEST_CASE("opening errors of a HikRobot camera arrive with their type", "[worker][sdk]")
{
    CHECK_THROWS_AS(RemoteCamera(kWorker, "HikRobot", "CameraLink", "", -1, {}), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "HikRobot", "", "", -1, { { "frame_rate", "10" } }), std::invalid_argument);
    CHECK_THROWS_AS(RemoteCamera(kWorker, "HikRobot", "", "no-such-serial", -1, {}), std::runtime_error);
}
