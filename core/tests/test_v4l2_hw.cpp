// Tests with a connected V4L2 camera (USB webcam). Built with
// HIK_ENABLE_HARDWARE_TESTS; each test SKIPs without a camera. The camera is
// the one in UC2_V4L2_DEVICE, else the first one v4l2::listDevices() finds.
#include <catch2/catch_test_macros.hpp>

#include "V4l2Camera.h"
#include "V4l2Device.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

/// The camera to test, or "" if there is none.
std::string testDevice()
{
    if (const char* env = std::getenv("UC2_V4L2_DEVICE"))
    {
        return env;
    }
    const auto devices = hik::v4l2::listDevices();
    return devices.empty() ? std::string() : devices.front().path;
}

/// Wait until the ring holds @p count frames; false after @p timeoutMs.
bool waitForFrames(hik::CameraBase& cam, uint64_t count, int timeoutMs)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < end)
    {
        auto ring = cam.ring();
        if (ring && ring->framesWritten() >= count)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace

TEST_CASE("V4l2Camera delivers raw frames of the size it opened with", "[hardware][v4l2]")
{
    const std::string device = testDevice();
    if (device.empty())
    {
        SKIP("no V4L2 camera (USB webcam) connected");
    }
    hik::V4l2Camera::Options o;
    o.device = device;
    hik::V4l2Camera cam(o);
    CHECK(cam.vendor() == "V4L2");
    const hik::PixelLayout lay = hik::pixelLayout(cam.pixelFormat());
    REQUIRE(lay.supported);
    int64_t w = 0, h = 0;
    REQUIRE(cam.getImageSize(w, h));
    CHECK_FALSE(cam.canSetRoi());
    CHECK_FALSE(cam.canSetGain());

    hik::CameraBase::BufferConfig cfg;
    cfg.slotCount = 8;
    cam.setBufferConfig(cfg);
    REQUIRE(cam.start());
    REQUIRE(waitForFrames(cam, 10, 5000));
    hik::UC2_SessionHeader hdr;
    REQUIRE(cam.sessionHeader(hdr));
    CHECK(hdr.width == static_cast<uint32_t>(w));
    CHECK(hdr.height == static_cast<uint32_t>(h));
    CHECK(hdr.channels == lay.channels);
    CHECK(hdr.frameBytes == static_cast<uint64_t>(w) * h * lay.channels * hik::itemSize(lay.depth));
    cam.stop();
    CHECK_FALSE(cam.isRunning());
    CHECK(cam.framesRejected() <= 2);   // the first frame after the start is often marked broken
}

TEST_CASE("V4l2Camera sets the exposure and changes the frame rate while running", "[hardware][v4l2]")
{
    const std::string device = testDevice();
    if (device.empty())
    {
        SKIP("no V4L2 camera (USB webcam) connected");
    }
    hik::V4l2Camera::Options o;
    o.device = device;
    hik::V4l2Camera cam(o);
    if (cam.canSetExposure())
    {
        const hik::ValueRange r = cam.exposureRangeMs();
        REQUIRE(r.valid);
        const double want = std::max(r.min, std::min(r.max, 10.0));
        REQUIRE(cam.setExposureMs(want));
        double got = 0;
        REQUIRE(cam.getExposureMs(got));
        CHECK(std::abs(got - want) <= 0.5);
        CHECK(cam.setExposureAuto());
    }
    const hik::ValueRange rates = cam.frameRateRange();
    if (!rates.valid || rates.min == rates.max)
    {
        SKIP("the camera offers one frame rate only");
    }
    REQUIRE(cam.start());
    REQUIRE(waitForFrames(cam, 3, 5000));
    REQUIRE(cam.setFrameRate(rates.min));   // UVC: the stream restarts around it
    double fps = 0;
    REQUIRE(cam.getFrameRate(fps));
    CHECK(std::abs(fps - rates.min) < 0.01);
    CHECK(cam.isRunning());
    const uint64_t before = cam.ring()->framesWritten();
    REQUIRE(waitForFrames(cam, before + 3, 5000));   // frames keep coming in the same session
    cam.stop();
}
