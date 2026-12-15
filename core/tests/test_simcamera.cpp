// End-to-end tests of the acquisition path CameraBase -> RingBuffer, driven by
// the simulated camera, plus a minimal fake device for the error paths. No
// camera needed; these also run under ASan and TSan (see Docs/Tooling.md).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "CameraBase.h"
#include "SimCamera.h"
#include "test_image_helpers.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;
using hik::CameraBase;
using hik::SimCamera;

namespace {

/// Small, fast simulated camera: 400 x 200 Mono16 at 100 fps.
std::unique_ptr<SimCamera> makeSim(uint32_t slots = 8, const std::string& storage = std::string())
{
    SimCamera::Options opt;
    opt.sensorWidth  = 400;
    opt.sensorHeight = 200;
    opt.frameRate    = 100.0;
    auto cam = std::make_unique<SimCamera>(opt);
    CameraBase::BufferConfig cfg;
    cfg.slotCount   = slots;
    cfg.storagePath = storage;
    cfg.comment     = "test";
    cam->setBufferConfig(cfg);
    return cam;
}

/// Wait until the current ring holds at least @p n committed frames.
bool waitFrames(CameraBase& cam, uint64_t n, int timeoutMs = 3000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < end)
    {
        auto r = cam.ring();
        if (r && r->framesWritten() >= n)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

/// Milliseconds since construction or the last reset().
struct Stopwatch
{
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    void reset() { t0 = std::chrono::steady_clock::now(); }
    int64_t ms() const
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    }
};

/// Unique, empty directory below the system temp dir; removed on destruction.
struct TempDir
{
    fs::path path;
    TempDir()
    {
        static int counter = 0;
        path = fs::temp_directory_path()
             / ("uc2cam_test_" + std::to_string(::getpid()) + "_" + std::to_string(++counter));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};

/// Minimal device that delivers exactly what a test pushes.
class FakeCamera : public CameraBase
{
public:
    explicit FakeCamera(int64_t pf = hik::pfnc::Mono8)
        : CameraBase("Fake", "FAKE", "F-1", "USB3", 0), m_pf(pf) {}
    ~FakeCamera() override { close(); }

    void push(const void* data, uint64_t n) { deliverFrame(data, n); }
    void push(uint64_t n, const FrameCopy& copy) { deliverFrame(n, copy); }
    void lose(const std::string& why) { reportDeviceLost(why); }
    void reject() { countRejected(); }

    bool canSetExposure() override { return false; }
    bool canSetGain() override { return false; }
    bool canSetFrameRate() override { return false; }
    bool canSetBinning() override { return false; }
    bool canSetTrigger() override { return false; }
    bool canSetRoi() override { return false; }
    hik::ValueRange exposureRangeMs() override { return {}; }
    hik::ValueRange frameRateRange() override { return {}; }
    hik::ValueRange gainRangeDb() override { return {}; }
    std::vector<uint32_t> binningValues() override { return { 1 }; }
    bool getExposureMs(double&) override { return false; }
    bool getFrameRate(double&) override { return false; }
    bool getGainDb(double&) override { return false; }
    bool getBinning(uint32_t& b) override { b = 1; return true; }
    bool getRoi(hik::SensorRoi& r) override { r = {}; r.width = 8; r.height = 4; return true; }
    bool getSensorSize(int64_t& w, int64_t& h) override { w = 8; h = 4; return true; }
    bool getImageSize(int64_t& w, int64_t& h) override { w = 8; h = 4; return true; }
    int64_t pixelFormat() override { return m_pf; }
    bool setExposureMs(double) override { return false; }
    bool setExposureAuto() override { return false; }
    bool setFrameRate(double) override { return false; }
    bool disableFrameRateLimit() override { return false; }
    bool setGainDb(double) override { return false; }
    bool setGainAuto() override { return false; }

protected:
    bool doSetBinning(uint32_t) override { return false; }
    bool doSetRoi(const hik::SensorRoi&) override { return false; }
    bool doResetRoi() override { return false; }
    bool doStartStream() override { return true; }
    void doStopStream() override {}
    void doClose() override {}

private:
    int64_t m_pf;
};

} // namespace

TEST_CASE("nothing can be read before the first start", "[camera][sim]")
{
    auto cam = makeSim();
    CameraBase::Image img;
    CHECK_FALSE(cam->readLatest(img));
    CHECK_FALSE(cam->readSlot(0, img));
    hik::UC2_SessionHeader hdr{};
    CHECK_FALSE(cam->sessionHeader(hdr));
    CHECK(cam->recordingFile().empty());
    CHECK_FALSE(cam->isRunning());
}

TEST_CASE("a SimCamera fills the ring while running and stops cleanly", "[camera][sim]")
{
    auto cam = makeSim();
    CHECK(cam->vendor() == "Simulated");
    CHECK(cam->serial() == "SIM-0001");
    CHECK(cam->connectionType() == "USB3");

    REQUIRE(cam->start());
    CHECK(cam->isRunning());
    REQUIRE(waitFrames(*cam, 5));
    cam->stop();
    CHECK_FALSE(cam->isRunning());

    const uint64_t written = cam->ring()->framesWritten();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(cam->ring()->framesWritten() == written);   // no producer after stop()
    CHECK(cam->framesRejected() == 0);

    hik::UC2_SessionHeader hdr{};
    REQUIRE(cam->sessionHeader(hdr));
    CHECK(hdr.width == 400);
    CHECK(hdr.height == 200);
    CHECK(hdr.channels == 1);
    CHECK(hdr.depth == static_cast<uint8_t>(hik::PixelDepth::UInt16));
    CHECK(hdr.slotCount == 8);
    CHECK(std::string(hdr.cameraId) == "UC2-SIM-SIM-0001");
    CHECK(std::string(hdr.comment) == "test");
}

TEST_CASE("readLatest returns the newest frame with its spot in place", "[camera][sim]")
{
    auto cam = makeSim();
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 3));
    cam->stop();   // freeze the ring so the frame cannot be recycled underneath

    CameraBase::Image img;
    REQUIRE(cam->readLatest(img));
    CHECK(img.handle.sequence() == cam->ring()->framesWritten() - 1);
    CHECK(img.handle.tsBeforeNs() > 0);
    CHECK(img.handle.tsBeforeNs() <= img.handle.tsAfterNs());
    CHECK(img.handle.nbytes() == 400u * 200u * 2u);
    CHECK(img.header.width == 400);

    double cx = 0, cy = 0;
    testimg::spotCentroid(reinterpret_cast<const uint16_t*>(img.handle.data()), 400, 200, cx, cy);
    const hik::sim::SpotPosition want = cam->spotPositionFor(img.handle.sequence());
    CHECK(cx == Catch::Approx(want.x).margin(0.5));
    CHECK(cy == Catch::Approx(want.y).margin(0.5));
    CHECK(img.handle.stillValid());
}

TEST_CASE("the simulated image has an offset with shot noise", "[camera][sim]")
{
    auto cam = makeSim();
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 2));
    cam->stop();

    CameraBase::Image img;
    REQUIRE(cam->readLatest(img));
    const hik::sim::SpotPosition c = cam->spotPositionFor(img.handle.sequence());
    double mean = 0, var = 0;
    // 50 px are three spot widths (FWHM 16.7 px on this 400 x 200 sensor).
    testimg::backgroundStats(reinterpret_cast<const uint16_t*>(img.handle.data()), 400, 200,
                             c.x, c.y, 50.0, mean, var);
    CHECK(mean == Catch::Approx(5400.0).epsilon(0.01));   // 10 % of the spot height 54 000
    CHECK(var == Catch::Approx(mean).epsilon(0.05));      // Poisson: variance = mean
}

TEST_CASE("waitForImage returns the next or a newer image, and at once when none can come", "[camera][sim]")
{
    auto cam = makeSim();
    Stopwatch sw;
    CameraBase::Image none;
    CHECK_FALSE(cam->waitForImage(none, 10000));   // never started: at once, not after 10 s
    CHECK(sw.ms() < 1000);

    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 1));
    const uint64_t before = cam->ring()->framesWritten();
    CameraBase::Image next;
    REQUIRE(cam->waitForImage(next, 2000));           // the next frame after the call
    CHECK(next.handle.sequence() >= before);
    CHECK(next.ring == cam->ring());
    CHECK(next.header.width == 400);
    CameraBase::Image newer;
    REQUIRE(cam->waitForImage(newer, 2000, &next));   // 100 fps: the one after it
    CHECK(newer.handle.sequence() > next.handle.sequence());
    CHECK_FALSE(cam->waitForImage(newer, 2000, &next));   // the output must be empty

    cam->stop();
    CameraBase::Image already;
    CHECK(cam->waitForImage(already, 0, &next));      // a newer one is there: also when stopped
    CameraBase::Image after;
    sw.reset();
    CHECK_FALSE(cam->waitForImage(after, 10000, &already));   // stopped: at once
    CHECK_FALSE(cam->waitForImage(after, 10000));
    CHECK(sw.ms() < 1000);

    cam->close();
    sw.reset();
    CHECK_FALSE(cam->waitForImage(after, 10000));     // closed: at once
    CHECK(sw.ms() < 1000);
}

TEST_CASE("waitForImage returns at once when the camera is stopped during the wait", "[camera][sim][mt]")
{
    auto cam = makeSim();
    REQUIRE(cam->setFrameRate(0.2));   // the next frame would come after 5 s
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 1));

    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        cam->stop();
    });
    Stopwatch sw;
    CameraBase::Image img;
    const bool got = cam->waitForImage(img, 10000);
    const int64_t ms = sw.ms();
    stopper.join();
    CHECK_FALSE(got);
    CHECK(ms < 2000);
}

TEST_CASE("waitForImage follows a restart into the new session", "[camera][sim][mt]")
{
    auto cam = makeSim();
    REQUIRE(cam->setFrameRate(0.2));   // only the restart can bring a frame within 5 s
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 1));
    CameraBase::Image first;
    REQUIRE(cam->readLatest(first));

    std::thread changer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(cam->setRoi(hik::SensorRoi{ 0, 0, 200, 100 }));
    });
    Stopwatch sw;
    CameraBase::Image img;
    const bool got = cam->waitForImage(img, 10000, &first);
    const int64_t ms = sw.ms();
    changer.join();
    REQUIRE(got);
    CHECK(ms < 2000);
    CHECK(img.ring != first.ring);   // the first frame of the new session
    CHECK(img.handle.sequence() == 0);
    CHECK(img.header.width == 200);
    CHECK(img.header.height == 100);
}

TEST_CASE("an image of an older session counts as older than every frame of the current one", "[camera][sim]")
{
    auto cam = makeSim();
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 30));
    CameraBase::Image old;
    REQUIRE(cam->readLatest(old));
    REQUIRE(old.handle.sequence() >= 29);

    REQUIRE(cam->setFrameRate(0.5));   // the new session would need a minute to pass `old`
    REQUIRE(cam->setRoi(hik::SensorRoi{ 0, 0, 200, 100 }));
    REQUIRE(cam->lastChangeRestarted());
    Stopwatch sw;
    CameraBase::Image img;
    REQUIRE(cam->waitForImage(img, 10000, &old));
    CHECK(sw.ms() < 2000);
    CHECK(img.ring != old.ring);
    CHECK(img.handle.sequence() < old.handle.sequence());   // smaller, and still newer
}

TEST_CASE("waitForImage takes a mark as its reference, also one of an older session", "[camera][sim]")
{
    auto cam = makeSim();
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 2));
    CameraBase::Image any;
    REQUIRE(cam->waitForImage(any, 2000, CameraBase::FrameMark()));   // of no image: every image is newer
    const CameraBase::FrameMark mark(any);
    const uint64_t seq = any.handle.sequence();
    any = CameraBase::Image();   // let go of the slot: the mark is enough
    CameraBase::Image newer;
    REQUIRE(cam->waitForImage(newer, 2000, mark));
    CHECK(newer.handle.sequence() > seq);

    cam->stop();
    CameraBase::Image last;
    REQUIRE(cam->readLatest(last));
    const CameraBase::FrameMark lastMark(last);
    CameraBase::Image none;
    Stopwatch sw;
    CHECK_FALSE(cam->waitForImage(none, 10000, lastMark));   // stopped: nothing newer can come
    CHECK(sw.ms() < 1000);

    last  = CameraBase::Image();
    newer = CameraBase::Image();
    REQUIRE(cam->start());       // a new ring; nothing holds the old one any more
    CHECK(lastMark.ring.expired());
    REQUIRE(cam->waitForImage(none, 2000, lastMark));
    CHECK(none.ring == cam->ring());
}

TEST_CASE("a camera waits by default when the ring is full; a mark does not hold it back", "[camera][sim][policy]")
{
    CHECK(CameraBase::BufferConfig().policy == hik::FullPolicy::Wait);
    CHECK(hik::RingBuffer::Config().policy == hik::FullPolicy::Overwrite);   // a ring of its own does not

    auto cam = makeSim(8);   // sets no policy; 8 slots at 100 fps: one round takes 80 ms
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 1));
    CameraBase::Image held;
    REQUIRE(cam->readLatest(held));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(held.handle.stillValid());
    const uint64_t blockedAt = cam->ring()->framesWritten();
    CHECK(blockedAt <= held.handle.sequence() + 8);

    const CameraBase::FrameMark mark(held);
    held = CameraBase::Image();
    CHECK(waitFrames(*cam, blockedAt + 24, 2000));   // three more rounds, past the marked slot
    CHECK(cam->ring()->waitTimeouts() == 0);
    cam->stop();
}

TEST_CASE("readSlot returns frames by slot and rejects bad indices", "[camera][sim]")
{
    auto cam = makeSim(4);
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 6));
    cam->stop();

    for (uint32_t s = 0; s < 4; ++s)
    {
        CameraBase::Image img;
        REQUIRE(cam->readSlot(s, img));
        CHECK(img.handle.slot() == s);
        CHECK(img.handle.sequence() % 4 == s);
    }
    CameraBase::Image bad;
    CHECK_FALSE(cam->readSlot(4, bad));
    CHECK_FALSE(cam->readSlot(1000, bad));
}

TEST_CASE("settings are clamped to the simulated ranges", "[camera][sim]")
{
    auto cam = makeSim();
    double v = 0.0;

    REQUIRE(cam->setExposureMs(1e9));
    REQUIRE(cam->getExposureMs(v));
    CHECK(v == Catch::Approx(cam->exposureRangeMs().max));
    REQUIRE(cam->setExposureAuto());
    CHECK(cam->exposureAuto());
    REQUIRE(cam->setExposureMs(5.0));
    CHECK_FALSE(cam->exposureAuto());   // a manual value switches auto off

    REQUIRE(cam->setFrameRate(0.0));
    REQUIRE(cam->getFrameRate(v));
    CHECK(v == Catch::Approx(cam->frameRateRange().min));

    REQUIRE(cam->setGainDb(-5.0));
    REQUIRE(cam->getGainDb(v));
    CHECK(v == Catch::Approx(0.0));

    REQUIRE(cam->setBinning(3));
    uint32_t b = 0;
    REQUIRE(cam->getBinning(b));
    CHECK(b == 2);
}

TEST_CASE("ROI and binning change the image geometry while stopped", "[camera][sim]")
{
    auto cam = makeSim();
    REQUIRE(cam->setBinning(2));
    int64_t w = 0, h = 0;
    REQUIRE(cam->getImageSize(w, h));
    CHECK(w == 200);
    CHECK(h == 100);
    CHECK_FALSE(cam->lastChangeRestarted());

    hik::SensorRoi roi;
    roi.x = 33; roi.y = 21; roi.width = 203; roi.height = 99;
    REQUIRE(cam->setRoi(roi));
    hik::SensorRoi got;
    REQUIRE(cam->getRoi(got));
    // Snapped to the simulated grid (binned: width step 8, height step 2,
    // offsets step 2) and expressed again in sensor pixels.
    CHECK(got.width % 16 == 0);
    CHECK(got.height % 4 == 0);
    CHECK(got.x % 4 == 0);
    CHECK(got.width == Catch::Approx(203).margin(16));

    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 1));
    hik::UC2_SessionHeader hdr{};
    REQUIRE(cam->sessionHeader(hdr));
    CHECK(hdr.width == got.width / 2);
    CHECK(hdr.height == got.height / 2);

    REQUIRE(cam->resetRoi());   // while running -> restart
    CHECK(cam->lastChangeRestarted());
    REQUIRE(cam->getRoi(got));
    CHECK(got.width == 400);
    CHECK(got.height == 200);
    cam->stop();
}

TEST_CASE("a polarization camera stores four channels with the known angle", "[camera][sim][polar]")
{
    SimCamera::Options opt;
    opt.sensorWidth  = 400;
    opt.sensorHeight = 200;
    opt.frameRate    = 100.0;
    opt.pixelFormat  = hik::pfnc::PolarMono12;
    SimCamera cam(opt);
    CHECK_FALSE(cam.canSetBinning());
    CHECK(cam.binningValues() == std::vector<uint32_t>{ 1 });
    int64_t w = 0, h = 0;
    REQUIRE(cam.getImageSize(w, h));
    CHECK(w == 200);
    CHECK(h == 100);

    REQUIRE(cam.start());
    REQUIRE(waitFrames(cam, 2));
    hik::UC2_SessionHeader hdr{};
    REQUIRE(cam.sessionHeader(hdr));
    CHECK(hdr.width == 200);
    CHECK(hdr.height == 100);
    CHECK(hdr.channels == 4);

    CameraBase::Image img;
    REQUIRE(cam.readLatest(img));
    const size_t n = 200 * 100;
    REQUIRE(img.handle.nbytes() == n * 4 * sizeof(uint16_t));
    const uint16_t* px = reinterpret_cast<const uint16_t*>(img.handle.data());
    double mean[4] = {};
    for (size_t i = 0; i < n; ++i)
    {
        for (size_t c = 0; c < 4; ++c)
        {
            mean[c] += px[4 * i + c] / static_cast<double>(n);
        }
    }
    // Stokes parameters from the four channels, as a user would compute them.
    const double s0    = (mean[0] + mean[1] + mean[2] + mean[3]) / 2.0;
    const double s1    = mean[0] - mean[2];
    const double s2    = mean[1] - mean[3];
    const double angle = 0.5 * std::atan2(s2, s1) * 180.0 / std::acos(-1.0);
    CHECK(angle == Catch::Approx(SimCamera::kPolarAoLPDeg).margin(1.0));
    CHECK(std::hypot(s1, s2) / s0 == Catch::Approx(SimCamera::kPolarDoLP).margin(0.02));
    // Crossed pairs see the same light in total.
    CHECK(mean[0] + mean[2] == Catch::Approx(mean[1] + mean[3]).epsilon(0.01));
    // The spot sits where it would in a grey image, at half the coordinates.
    std::vector<uint16_t> first(n);
    for (size_t i = 0; i < n; ++i) { first[i] = px[4 * i]; }
    double cx = 0, cy = 0;
    testimg::spotCentroid(first.data(), 200, 100, cx, cy);
    const auto pos = cam.spotPositionFor(img.handle.sequence());
    CHECK(cx == Catch::Approx(pos.x / 2.0).margin(1.0));
    CHECK(cy == Catch::Approx(pos.y / 2.0).margin(1.0));
    cam.stop();

    // The ROI stays in sensor pixels and keeps the 2 x 2 blocks whole.
    hik::SensorRoi roi;
    roi.x = 33; roi.y = 21; roi.width = 203; roi.height = 99;
    REQUIRE(cam.setRoi(roi));
    hik::SensorRoi got;
    REQUIRE(cam.getRoi(got));
    CHECK(got.x % 2 == 0);
    CHECK(got.y % 2 == 0);
    REQUIRE(cam.getImageSize(w, h));
    CHECK(w == got.width / 2);
    CHECK(h == got.height / 2);

    opt.sensorWidth = 401;
    CHECK_THROWS_AS(SimCamera(opt), std::invalid_argument);
}

TEST_CASE("a device can write into the ring slot itself", "[camera]")
{
    FakeCamera cam;
    REQUIRE(cam.start());
    int calls = 0;
    const auto fill = [&calls](void* slot) { ++calls; std::memset(slot, 9, 32); };
    cam.push(32, fill);
    cam.push(31, fill);   // wrong size: counted, and nothing is copied
    CHECK(calls == 1);
    CHECK(cam.framesRejected() == 1);
    CameraBase::Image img;
    REQUIRE(cam.readLatest(img));
    CHECK(img.handle.data()[0] == 9);
    CHECK(img.handle.data()[31] == 9);
    cam.stop();
    cam.push(32, fill);   // after stop() as well
    CHECK(calls == 1);
}

TEST_CASE("changing the ROI while recording starts a new session file", "[camera][sim][stream]")
{
    TempDir dir;
    auto cam = makeSim(8, dir.path.string());
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 3));
    const std::string first = cam->recordingFile();
    CHECK_FALSE(first.empty());

    hik::SensorRoi roi;
    roi.width = 200; roi.height = 100;
    REQUIRE(cam->setRoi(roi));
    CHECK(cam->lastChangeRestarted());
    CHECK(cam->isRunning());
    const std::string second = cam->recordingFile();
    CHECK(second != first);
    REQUIRE(waitFrames(*cam, 2));
    cam->stop();

    CHECK(fs::exists(first));
    CHECK(fs::exists(second));
}

TEST_CASE("recording writes the header plus every saved frame", "[camera][sim][stream]")
{
    TempDir dir;
    auto cam = makeSim(8, dir.path.string());
    REQUIRE(cam->start());
    REQUIRE(waitFrames(*cam, 10));
    cam->stop();

    const auto ring = cam->ring();
    const std::string path = cam->recordingFile();
    REQUIRE(fs::exists(path));
    CHECK(ring->streamFramesSaved() > 0);
    CHECK_FALSE(ring->streamHasError());
    CHECK(fs::file_size(path)
          == sizeof(hik::UC2_SessionHeader)
             + ring->streamFramesSaved() * (sizeof(hik::UC2_FrameHeader) + ring->frameBytes()));
    CHECK(fs::exists(fs::path(path).replace_extension(".json")));
}

TEST_CASE("storing can be switched during a run without a restart", "[camera][sim][stream]")
{
    TempDir dir;
    auto cam = makeSim();                     // starts without a storage path
    REQUIRE(cam->start());
    const auto ring = cam->ring();
    REQUIRE(waitFrames(*cam, 3));
    CHECK(cam->recordingFile().empty());

    REQUIRE(cam->setStoragePath(dir.path.string()));
    const std::string path = cam->recordingFile();
    CHECK_FALSE(path.empty());
    REQUIRE(waitFrames(*cam, ring->framesWritten() + 5));
    REQUIRE(cam->setStoragePath(""));

    CHECK(cam->ring() == ring);               // the same session went on
    CHECK(cam->isRunning());
    CHECK(cam->bufferConfig().storagePath.empty());
    CHECK(ring->streamFramesSaved() >= 5);
    CHECK(fs::file_size(path)
          == sizeof(hik::UC2_SessionHeader)
             + ring->streamFramesSaved() * (sizeof(hik::UC2_FrameHeader) + ring->frameBytes()));

    const uint64_t size = fs::file_size(path);
    REQUIRE(waitFrames(*cam, ring->framesWritten() + 3));
    CHECK(fs::file_size(path) == size);       // switched off: the file stays as it was
    cam->stop();
}

TEST_CASE("a storage path that cannot be created switches storing off", "[camera][sim][stream]")
{
    auto cam = makeSim();
    REQUIRE(cam->start());
    CHECK_FALSE(cam->setStoragePath("/dev/null/this-cannot-be-a-directory"));
    CHECK(cam->bufferConfig().storagePath.empty());
    CHECK(cam->isRunning());                  // the acquisition is not affected
    CHECK_FALSE(cam->ring()->isStreaming());
    cam->stop();
}

TEST_CASE("an image keeps its ring alive after the camera is gone", "[camera][sim]")
{
    CameraBase::Image img;
    {
        auto cam = makeSim();
        REQUIRE(cam->start());
        REQUIRE(waitFrames(*cam, 2));
        REQUIRE(cam->readLatest(img));
        cam->close();
        CHECK_FALSE(cam->start());   // closed for good
    }   // camera destroyed here
    REQUIRE(img.ring);
    const uint16_t* px = reinterpret_cast<const uint16_t*>(img.handle.data());
    uint64_t sum = 0;
    for (uint64_t i = 0; i < img.handle.nbytes() / 2; ++i)
    {
        sum += px[i];   // under ASan: no use-after-free
    }
    CHECK(sum > 0);
}

TEST_CASE("frames of the wrong size are rejected and counted", "[camera]")
{
    FakeCamera cam;
    REQUIRE(cam.start());
    uint8_t good[32] = {};
    uint8_t bad[10]  = {};
    cam.push(good, sizeof(good));
    cam.push(bad, sizeof(bad));
    cam.push(good, sizeof(good));
    CHECK(cam.ring()->framesWritten() == 2);
    CHECK(cam.framesRejected() == 1);
    cam.stop();

    // After stop() pushed frames are ignored, not stored.
    cam.push(good, sizeof(good));
    CHECK(cam.ring()->framesWritten() == 2);
}

TEST_CASE("start fails cleanly for a pixel format that cannot be stored", "[camera]")
{
    FakeCamera cam(hik::pfnc::Mono12Packed);
    CHECK_FALSE(cam.start());
    CHECK_FALSE(cam.isRunning());
    CHECK(cam.ring() == nullptr);
}

TEST_CASE("start fails cleanly for an invalid slot count", "[camera]")
{
    FakeCamera cam;
    CameraBase::BufferConfig cfg;
    cfg.slotCount = 1;   // the ring needs at least 2
    cam.setBufferConfig(cfg);
    CHECK_FALSE(cam.start());
    CHECK_FALSE(cam.isRunning());
}

TEST_CASE("a lost device ends the session at once and wakes a waiting reader", "[camera][lost]")
{
    FakeCamera cam;
    REQUIRE(cam.start());
    const std::vector<uint8_t> frame(32, 7);   // 8 x 4 Mono8
    cam.push(frame.data(), frame.size());
    REQUIRE(cam.ring()->framesWritten() == 1);

    // A reader waits for the next frame; the device's thread reports the loss meanwhile.
    bool    got      = true;
    int64_t waitedMs = -1;
    std::thread reader([&] {
        Stopwatch sw;
        CameraBase::Image img;
        got      = cam.waitForImage(img, 5000);
        waitedMs = sw.ms();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::thread device([&] { cam.lose("unplugged (test)"); });
    device.join();
    reader.join();
    CHECK_FALSE(got);
    CHECK(waitedMs < 1000);                       // woken, not timed out
    CHECK_FALSE(cam.isRunning());
    CHECK_FALSE(cam.ring()->isRecording());
    cam.push(frame.data(), frame.size());         // nothing enters the ring any more
    CHECK(cam.ring()->framesWritten() == 1);

    cam.stop();                                   // a no-op now
    cam.lose("again");                            // nothing to end: no session
    REQUIRE(cam.start());                         // a new session works
    CHECK(cam.isRunning());
    cam.push(frame.data(), frame.size());
    CHECK(cam.ring()->framesWritten() == 1);
    cam.stop();
}

TEST_CASE("a frame the device marks as broken counts as rejected", "[camera]")
{
    FakeCamera cam;
    REQUIRE(cam.start());
    cam.reject();
    cam.reject();
    CHECK(cam.framesRejected() == 2);
    cam.stop();
    REQUIRE(cam.start());
    CHECK(cam.framesRejected() == 0);             // per start, like the size mismatches
    cam.stop();
}

// ---------------------------------------------------------------------------
// Temperature
// ---------------------------------------------------------------------------

TEST_CASE("the simulated TEC starts at ambient and clamps its setpoint", "[camera][sim][temperature]")
{
    auto cam = makeSim();
    double t = 0.0;
    bool reached = true;
    CHECK(cam->canSetTemperature());
    REQUIRE(cam->getTemperatureC(t));
    CHECK(t == Catch::Approx(SimCamera::kAmbientC));
    CHECK_FALSE(cam->getTemperatureSetpointC(t));       // cooling is off at first
    CHECK_FALSE(cam->getTemperatureReached(reached));   // so there is nothing to reach

    const hik::ValueRange r = cam->temperatureSetpointRangeC();
    REQUIRE(r.valid);
    CHECK(r.min == Catch::Approx(SimCamera::kMinSetpointC));
    CHECK(r.max == Catch::Approx(SimCamera::kMaxSetpointC));
    CHECK(r.min < 0.0);

    REQUIRE(cam->setTemperatureSetpointC(-100.0));
    REQUIRE(cam->getTemperatureSetpointC(t));
    CHECK(t == Catch::Approx(SimCamera::kMinSetpointC));
    REQUIRE(cam->setTemperatureSetpointC(100.0));
    REQUIRE(cam->getTemperatureSetpointC(t));
    CHECK(t == Catch::Approx(SimCamera::kMaxSetpointC));

    CHECK_FALSE(cam->setTemperatureSetpointC(std::numeric_limits<double>::quiet_NaN()));
    REQUIRE(cam->getTemperatureSetpointC(t));
    CHECK(t == Catch::Approx(SimCamera::kMaxSetpointC));   // unchanged
}

TEST_CASE("the simulated TEC approaches its setpoint and reports when it is reached", "[camera][sim][temperature]")
{
    auto cam = makeSim();
    REQUIRE(cam->setTemperatureSetpointC(-10.0));
    bool reached = true;
    REQUIRE(cam->getTemperatureReached(reached));
    CHECK_FALSE(reached);   // it has only just started

    double t = 0.0;
    double previous = SimCamera::kAmbientC;
    bool   falling  = true;
    Stopwatch sw;
    while (sw.ms() < 3000)
    {
        REQUIRE(cam->getTemperatureC(t));
        falling = falling && t <= previous;
        previous = t;
        REQUIRE(cam->getTemperatureReached(reached));
        if (reached)
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(falling);
    REQUIRE(reached);
    REQUIRE(cam->getTemperatureC(t));
    CHECK(std::fabs(t - (-10.0)) <= SimCamera::kReachedTolC);

    // Off: no setpoint, nothing to reach, and the sensor warms up again.
    REQUIRE(cam->disableCooling());
    CHECK_FALSE(cam->getTemperatureSetpointC(t));
    CHECK_FALSE(cam->getTemperatureReached(reached));
    double cold = 0.0;
    REQUIRE(cam->getTemperatureC(cold));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    REQUIRE(cam->getTemperatureC(t));
    CHECK(t > cold);
    CHECK(t < SimCamera::kAmbientC);
}

TEST_CASE("a device without temperature support keeps the CameraBase defaults", "[camera][temperature]")
{
    FakeCamera cam;
    double t = 1.0;
    bool reached = true;
    CHECK_FALSE(cam.canSetTemperature());
    CHECK_FALSE(cam.temperatureSetpointRangeC().valid);
    CHECK_FALSE(cam.getTemperatureC(t));
    CHECK_FALSE(cam.getTemperatureSetpointC(t));
    CHECK_FALSE(cam.setTemperatureSetpointC(-5.0));
    CHECK_FALSE(cam.disableCooling());
    CHECK_FALSE(cam.getTemperatureReached(reached));
    CHECK(t == 1.0);    // the out parameters are left alone
    CHECK(reached);
}

namespace {

/// A simulated camera that counts how often its cooling is switched off.
class CountingSim : public SimCamera
{
public:
    using SimCamera::SimCamera;
    ~CountingSim() override { close(); }

    bool disableCooling() override
    {
        ++offCalls;
        return SimCamera::disableCooling();
    }
    void lose() { reportDeviceLost("unplugged (test)"); }

    int offCalls = 0;
};

} // namespace

TEST_CASE("close switches a running cooling off unless keep_cooling_on_close is set", "[camera][sim][temperature]")
{
    SimCamera::Options opt;
    opt.sensorWidth  = 64;
    opt.sensorHeight = 32;

    SECTION("by default")
    {
        CountingSim cam(opt);
        CHECK_FALSE(cam.keepCoolingOnClose());
        REQUIRE(cam.setTemperatureSetpointC(-5.0));
        cam.close();
        CHECK(cam.offCalls == 1);
        cam.close();   // once only
        CHECK(cam.offCalls == 1);
    }
    SECTION("kept on request")
    {
        CountingSim cam(opt);
        cam.setKeepCoolingOnClose(true);
        CHECK(cam.keepCoolingOnClose());
        REQUIRE(cam.setTemperatureSetpointC(-5.0));
        cam.close();
        CHECK(cam.offCalls == 0);
    }
    SECTION("nothing to switch off: cooling is off")
    {
        CountingSim cam(opt);
        cam.close();
        CHECK(cam.offCalls == 0);
    }
    SECTION("not after the camera was lost: there is nothing to talk to")
    {
        CountingSim cam(opt);
        REQUIRE(cam.setTemperatureSetpointC(-5.0));
        cam.lose();
        cam.close();
        CHECK(cam.offCalls == 0);
    }
}

TEST_CASE("a device without cooling keeps the flag, and close does not touch the cooling", "[camera][temperature]")
{
    FakeCamera cam;
    CHECK_FALSE(cam.keepCoolingOnClose());
    cam.setKeepCoolingOnClose(true);
    CHECK(cam.keepCoolingOnClose());
    double x = 1.0, y = 2.0;
    CHECK_FALSE(cam.getPixelPitchUm(x, y));   // no pitch from the device: the Python table decides
    CHECK(x == 1.0);
    CHECK(y == 2.0);
    cam.close();
}

TEST_CASE("Mono14 is stored as one 16-bit channel", "[camera][pixel]")
{
    const hik::PixelLayout l = hik::pixelLayout(hik::pfnc::Mono14);
    CHECK(l.supported);
    CHECK(l.channels == 1);
    CHECK(l.depth == hik::PixelDepth::UInt16);
    CHECK(std::string(l.name) == "Mono14");
    CHECK(hik::pfnc::Mono14 == 0x01100025);   // GenICam PFNC

    FakeCamera cam(hik::pfnc::Mono14);
    REQUIRE(cam.start());
    const std::vector<uint16_t> frame(32, 16383);   // 8 x 4, the largest 14-bit value
    cam.push(frame.data(), frame.size() * sizeof(uint16_t));
    CameraBase::Image img;
    REQUIRE(cam.readLatest(img));
    CHECK(img.header.depth == static_cast<uint8_t>(hik::PixelDepth::UInt16));
    CHECK(img.header.frameBytes == 64);
    uint16_t first = 0;
    std::memcpy(&first, img.handle.data(), sizeof(first));
    CHECK(first == 16383);   // as delivered: right-aligned, not rescaled
    cam.stop();
}
