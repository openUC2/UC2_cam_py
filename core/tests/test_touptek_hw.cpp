// Hardware integration tests: open a connected ToupTek camera and grab. Only
// compiled when HIK_ENABLE_HARDWARE_TESTS=ON, and SKIPs at runtime when no
// camera is connected. Written for the MTR3CMOS09000KMA, not yet run on it.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "ToupTekCamera.h"
#include "ToupcamDevice.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>

using hik::CameraBase;
using hik::ToupTekCamera;

namespace {

std::unique_ptr<ToupTekCamera> openFirst(ToupTekCamera::Options options = {})
{
    if (ToupTekCamera::find().empty())
    {
        SKIP("no ToupTek camera connected");
    }
    return std::make_unique<ToupTekCamera>("", "", -1, options);
}

} // namespace

TEST_CASE("a ToupTek camera opens with its serial number and the highest bit depth", "[hardware][touptek]")
{
    auto cam = openFirst();
    CHECK_FALSE(cam->serial().empty());
    CHECK(hik::pixelLayout(cam->pixelFormat()).supported);
    int64_t w = 0, h = 0;
    REQUIRE(cam->getSensorSize(w, h));
    CHECK(w > 0);
    CHECK(h > 0);
    double x = 0.0, y = 0.0;
    CHECK(cam->getPixelPitchUm(x, y));
    cam->close();
}

TEST_CASE("a ToupTek camera fills the ring", "[hardware][touptek]")
{
    auto cam = openFirst();
    REQUIRE(cam->setExposureMs(5.0));
    CameraBase::BufferConfig cfg;
    cfg.slotCount = 8;
    cam->setBufferConfig(cfg);
    REQUIRE(cam->start());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (cam->ring()->framesWritten() < 5 && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(cam->ring()->framesWritten() >= 5);
    CHECK(cam->framesRejected() == 0);
    cam->stop();
    cam->close();
}

TEST_CASE("a ToupTek camera with cooling reports temperature and setpoint", "[hardware][touptek][temperature]")
{
    auto cam = openFirst();
    if (!cam->canSetTemperature())
    {
        SKIP("this ToupTek camera has no cooling");
    }
    double t = 0.0;
    CHECK(cam->getTemperatureC(t));
    const hik::ValueRange r = cam->temperatureSetpointRangeC();
    REQUIRE(r.valid);
    REQUIRE(cam->setTemperatureSetpointC(r.max));
    double sp = 0.0;
    REQUIRE(cam->getTemperatureSetpointC(sp));
    CHECK(sp == Catch::Approx(r.max).margin(0.1));
    cam->close();   // switches the cooling off: keep_cooling_on_close is false
}
