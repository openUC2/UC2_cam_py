// Hardware integration tests: open a connected Daheng camera and grab. Only
// compiled when HIK_ENABLE_HARDWARE_TESTS=ON, and SKIPs at runtime when no
// camera is reachable.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "DahengCamera.h"
#include "GxDevice.h"
#include "PolarMosaic.h"
#include "test_galaxy_sdk.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using hik::DahengCamera;

namespace {

/// Starts the SDK (SKIPs where it cannot), and ends it when the test is over, after its cameras.
struct Sdk
{
    Sdk() { testgx::startSdkOrSkip(); }
    ~Sdk() { hik::GxSdk::shutdown(); }
};

std::unique_ptr<DahengCamera> openFirst(DahengCamera::Options options = {})
{
    if (DahengCamera::find().empty())
    {
        SKIP("no Daheng camera connected");
    }
    return std::make_unique<DahengCamera>("", "", -1, options);
}

bool waitFrames(hik::CameraBase& cam, uint64_t n, int timeoutMs = 5000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < end)
    {
        auto r = cam.ring();
        if (r && r->framesWritten() >= n)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

/// One frame straight from the SDK, with the camera's static test pattern on.
std::vector<uint8_t> testPattern(uint32_t& width, uint32_t& height)
{
    std::vector<uint8_t> image;
    hik::GxDevice        dev;
    std::string          error;
    REQUIRE(dev.open(0, [] {}, error));
    if (!dev.isWritable("TestPattern"))
    {
        return image;
    }
    REQUIRE(dev.setEnum("PixelFormat", "Mono8"));
    REQUIRE(dev.setEnum("TestPattern", "SlantLine"));
    std::mutex              mtx;
    std::condition_variable cv;
    REQUIRE(dev.startStream([&](const hik::GxFrame& f) {
        std::lock_guard<std::mutex> lk(mtx);
        if (image.empty() && f.complete)
        {
            const uint8_t* p = static_cast<const uint8_t*>(f.data);
            image.assign(p, p + f.bytes);
            width  = f.width;
            height = f.height;
            cv.notify_all();
        }
    }));
    {
        std::unique_lock<std::mutex> lk(mtx);
        cv.wait_for(lk, std::chrono::seconds(5), [&] { return !image.empty(); });
    }
    dev.stopStream();
    return image;
}

void testPatternOff()
{
    hik::GxDevice dev;
    std::string   error;
    if (dev.open(0, [] {}, error))
    {
        dev.setEnum("TestPattern", "Off");
    }
}

} // namespace

TEST_CASE("DahengCamera fills the ring buffer without gaps", "[hardware][daheng]")
{
    Sdk  sdk;
    auto cam = openFirst();
    REQUIRE(cam->resetRoi());
    REQUIRE(cam->setExposureMs(5.0));
    REQUIRE(cam->disableFrameRateLimit());
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 30));

    int64_t w = 0, h = 0;
    REQUIRE(cam->getImageSize(w, h));
    const hik::PixelLayout layout = hik::pixelLayout(cam->pixelFormat());
    hik::CameraBase::Image img;
    REQUIRE(cam->readLatest(img));
    CHECK(img.handle.nbytes() == static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * layout.channels
                                     * hik::itemSize(layout.depth));
    cam->stop();
    CHECK(cam->framesLostAtDevice() == 0);
    CHECK(cam->framesRejected() == 0);
}

TEST_CASE("a Daheng camera answers a register read", "[hardware][daheng]")
{
    // StallWatch asks this when no frame comes; a camera that cannot answer it
    // would count as lost after one quiet second.
    Sdk sdk;
    if (DahengCamera::find().empty())
    {
        SKIP("no Daheng camera connected");
    }
    hik::GxDevice dev;
    std::string   error;
    REQUIRE(dev.open(0, [] {}, error));
    CHECK(dev.isAnswering());
    REQUIRE(dev.startStream([](const hik::GxFrame&) {}));
    CHECK(dev.isAnswering());   // also while it streams
    dev.stopStream();
}

TEST_CASE("DahengCamera keeps going when images come slower than once a second", "[hardware][daheng]")
{
    Sdk  sdk;
    auto cam = openFirst();
    const hik::ValueRange rate = cam->frameRateRange();
    if (!cam->canSetFrameRate() || !rate.valid || rate.min > 0.5)
    {
        SKIP("the frame rate cannot be set below 0.5 images/s");
    }
    struct RateBack   // the camera keeps its settings: free-run again, also after a failure
    {
        DahengCamera& cam;
        ~RateBack() { cam.disableFrameRateLimit(); }
    } back{ *cam };
    REQUIRE(cam->resetRoi());
    REQUIRE(cam->setExposureMs(5.0));
    REQUIRE(cam->setFrameRate(std::max(rate.min, 0.4)));   // an image every 2.5 s
    REQUIRE(cam->start());
    std::this_thread::sleep_for(std::chrono::seconds(6));   // StallWatch asks after each quiet second
    CHECK(cam->isRunning());
    auto r = cam->ring();
    REQUIRE(r);
    CHECK(r->framesWritten() >= 2);
    cam->stop();
}

TEST_CASE("DahengCamera applies its settings while it streams", "[hardware][daheng]")
{
    Sdk  sdk;
    auto cam = openFirst();
    REQUIRE(cam->resetRoi());
    REQUIRE(cam->start());

    double v = 0.0;
    REQUIRE(cam->setExposureAuto());
    REQUIRE(cam->setExposureMs(2.0));   // switches the automatic off
    REQUIRE(cam->getExposureMs(v));
    CHECK(v == Catch::Approx(2.0).margin(0.05));
    REQUIRE(cam->setGainDb(6.0));
    REQUIRE(cam->getGainDb(v));
    CHECK(v == Catch::Approx(6.0).margin(0.2));
    REQUIRE(cam->setGainDb(0.0));

    const hik::ValueRange rate = cam->frameRateRange();
    REQUIRE(rate.valid);
    CHECK(rate.max < 1000.0);           // what the camera reaches, not the node's 10000
    REQUIRE(cam->setFrameRate(10.0));
    REQUIRE(cam->getFrameRate(v));
    CHECK(v == Catch::Approx(10.0).margin(0.1));
    CHECK(cam->frameRateRange().max == Catch::Approx(rate.max).margin(0.5));   // not capped by the limit
    REQUIRE(cam->disableFrameRateLimit());
    REQUIRE(cam->getFrameRate(v));
    CHECK(v == Catch::Approx(rate.max).margin(0.5));

    if (cam->getTemperatureC(v))        // not every model has a sensor, e.g. the MER2-1220-32U3M
    {
        CHECK(v > 0.0);
        CHECK(v < 100.0);
    }
}

TEST_CASE("the four channels hold exactly the samples of the raw mosaic", "[hardware][daheng][polar]")
{
    Sdk sdk;
    if (DahengCamera::find().empty())
    {
        SKIP("no Daheng camera connected");
    }
    DahengCamera::Options raw;
    raw.polarization = DahengCamera::Polarization::Mosaic;
    raw.pixelFormat  = "Mono8";
    try
    {
        DahengCamera cam("", "", -1, raw);   // full image, regular mosaic
        REQUIRE(cam.setBinning(1));
        REQUIRE(cam.resetRoi());
    }
    catch (const std::invalid_argument&)
    {
        SKIP("not a polarization camera");
    }

    uint32_t                   w = 0, h = 0;
    const std::vector<uint8_t> mosaic = testPattern(w, h);
    struct PatternOff
    {
        ~PatternOff() { testPatternOff(); }
    } off;
    if (mosaic.empty())
    {
        SKIP("the camera has no test pattern");
    }
    REQUIRE(*std::max_element(mosaic.begin(), mosaic.end()) > *std::min_element(mosaic.begin(), mosaic.end()));
    std::vector<uint8_t> expected(mosaic.size());
    REQUIRE(hik::splitPolarMosaic(mosaic.data(), w, h, hik::PixelDepth::UInt8, expected.data()));

    DahengCamera::Options split;
    split.polarization = DahengCamera::Polarization::Channels;
    for (const bool channels : { true, false })
    {
        CAPTURE(channels);
        DahengCamera cam("", "", -1, channels ? split : raw);
        CHECK(cam.canSetBinning() == !channels);
        REQUIRE(cam.start());
        REQUIRE(waitFrames(cam, 3));
        hik::CameraBase::Image img;
        REQUIRE(cam.readLatest(img));
        const std::vector<uint8_t>& want = channels ? expected : mosaic;
        REQUIRE(img.handle.nbytes() == want.size());
        CHECK(std::memcmp(img.handle.data(), want.data(), want.size()) == 0);
    }
}

TEST_CASE("a wrong selection of a Daheng camera throws", "[hardware][daheng]")
{
    Sdk sdk;
    if (DahengCamera::find().empty())
    {
        SKIP("no Daheng camera connected");
    }
    CHECK_THROWS_AS(DahengCamera("", "no-such-serial", -1, {}), std::runtime_error);
    CHECK_THROWS_AS(DahengCamera("", "", 99, {}), std::out_of_range);
    DahengCamera::Options bad;
    bad.pixelFormat = "Mono11";
    CHECK_THROWS_AS(DahengCamera("", "", -1, bad), std::invalid_argument);
    bad = {};
    bad.linkThroughputMBps = 99999;
    CHECK_THROWS_AS(DahengCamera("", "", -1, bad), std::invalid_argument);
}
