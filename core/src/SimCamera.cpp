#include "SimCamera.h"

#include "PolarMosaic.h"
#include "SimPattern.h"
#include "hikLog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace hik {

namespace {

const double kMaxFwhmPx  = 100.0;   ///< spot width (unbinned sensor pixels) on large sensors
const double kOffsetRatio = 0.1;    ///< constant background, as a fraction of the spot height
const double kMaxRate    = 200.0;   ///< "no frame-rate limit" runs at this rate
const double kMinExpMs   = 0.01;
const double kMaxExpMs   = 1000.0;
const double kMinRate    = 0.1;
const double kMaxGainDb  = 24.0;

/// What one frame shows; the same for every frame except spot and seed.
struct Scene
{
    PixelDepth depth;
    SensorRoi  roi;
    uint32_t   binning;
    double     fwhm;
    double     peak;
    double     offset;
};

/// The mosaic a polarization sensor would deliver: every direction is an image
/// of the spot of its own (one sample per 2 x 2 block, dimmed by its polarizer),
/// written to its place in the blocks.
template <typename T>
void renderPolarMosaic(const Scene& s, const sim::SpotPosition& spot, uint64_t seed, std::vector<T>& plane,
                       T* mosaic)
{
    const size_t width  = static_cast<size_t>(s.roi.width);
    const size_t height = static_cast<size_t>(s.roi.height);
    plane.resize((width / 2) * (height / 2));
    for (size_t block = 0; block < 4; ++block)
    {
        const size_t row   = block / 2;
        const size_t col   = block % 2;
        const double share = SimCamera::polarTransmission(kPolarPatternDeg[row][col]);
        sim::renderNoisySpot(plane.data(), s.depth, s.roi, 2, spot, s.fwhm, s.peak * share, s.offset * share,
                             4 * seed + block);
        for (size_t y = 0; y < height / 2; ++y)
        {
            for (size_t x = 0; x < width / 2; ++x)
            {
                mosaic[(2 * y + row) * width + 2 * x + col] = plane[y * (width / 2) + x];
            }
        }
    }
}

} // namespace

const char* const SimCamera::kModel = "UC2-SIM";
const char* const SimCamera::kPixelFormats = "'Mono8', 'Mono16', 'PolarMono8' or 'PolarMono12'";

bool SimCamera::pixelFormatByName(const std::string& name, int64_t& pfncCode)
{
    if (name == "Mono8")  { pfncCode = pfnc::Mono8;  return true; }
    if (name == "Mono16") { pfncCode = pfnc::Mono16; return true; }
    if (name == "PolarMono8")  { pfncCode = pfnc::PolarMono8;  return true; }
    if (name == "PolarMono12") { pfncCode = pfnc::PolarMono12; return true; }
    return false;
}

double SimCamera::polarTransmission(double angleDeg)
{
    const double pi = std::acos(-1.0);
    const double c  = std::cos(2.0 * (angleDeg - kPolarAoLPDeg) * pi / 180.0);
    return (1.0 + kPolarDoLP * c) / (1.0 + kPolarDoLP);
}

SimCamera::SimCamera(const Options& opt)
    : CameraBase("Simulated", kModel, opt.serial, opt.connectionType, 0)
    , m_opt(opt)
{
    if (opt.pixelFormat != pfnc::Mono8 && opt.pixelFormat != pfnc::Mono16
        && opt.pixelFormat != pfnc::PolarMono8 && opt.pixelFormat != pfnc::PolarMono12)
    {
        throw std::invalid_argument(std::string("SimCamera: pixel format must be ") + kPixelFormats);
    }
    if (opt.sensorWidth < kMinWidth || opt.sensorHeight < kMinHeight)
    {
        throw std::invalid_argument("SimCamera: sensor too small");
    }
    if (polar() && (opt.sensorWidth % 2 != 0 || opt.sensorHeight % 2 != 0))
    {
        throw std::invalid_argument("SimCamera: a polarization sensor needs an even width and height");
    }
    m_frameRate  = clampValue(opt.frameRate, kMinRate, kMaxRate);
    m_roi.width  = opt.sensorWidth;
    m_roi.height = opt.sensorHeight;
    INFO("SimCamera: simulated " + std::to_string(opt.sensorWidth) + "x"
         + std::to_string(opt.sensorHeight) + " sensor, serial " + opt.serial);
}

SimCamera::~SimCamera()
{
    close();
}

sim::SpotPosition SimCamera::spotPositionFor(uint64_t sequence) const
{
    return sim::spotPosition(sequence, m_opt.sensorWidth, m_opt.sensorHeight);
}

// --- Ranges and values ------------------------------------------------------

ValueRange SimCamera::exposureRangeMs() { return ValueRange{ true, kMinExpMs, kMaxExpMs }; }
ValueRange SimCamera::frameRateRange()  { return ValueRange{ true, kMinRate, kMaxRate }; }
ValueRange SimCamera::gainRangeDb()     { return ValueRange{ true, 0.0, kMaxGainDb }; }

std::vector<uint32_t> SimCamera::binningValues()
{
    return polar() ? std::vector<uint32_t>{ 1 } : std::vector<uint32_t>{ 1, 2, 4 };
}

bool SimCamera::getExposureMs(double& ms)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    ms = m_exposureMs;
    return true;
}

bool SimCamera::getFrameRate(double& fps)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    fps = m_rateLimit ? m_frameRate : kMaxRate;
    return true;
}

bool SimCamera::getGainDb(double& db)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    db = m_gainDb;
    return true;
}

bool SimCamera::getBinning(uint32_t& factor)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    factor = m_binning;
    return true;
}

bool SimCamera::getRoi(SensorRoi& roi)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    roi = m_roi;
    return true;
}

bool SimCamera::getSensorSize(int64_t& width, int64_t& height)
{
    width  = m_opt.sensorWidth;
    height = m_opt.sensorHeight;
    return true;
}

bool SimCamera::getImageSize(int64_t& width, int64_t& height)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    const int64_t pixel = polar() ? 2 : m_binning;   // sensor pixels per image pixel, along one axis
    width  = m_roi.width / pixel;
    height = m_roi.height / pixel;
    return true;
}

bool SimCamera::exposureAuto() const
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    return m_exposureAuto;
}

bool SimCamera::gainAuto() const
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    return m_gainAuto;
}

// --- Setters ----------------------------------------------------------------

bool SimCamera::setExposureMs(double ms)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_exposureAuto = false;
    m_exposureMs   = clampValue(ms, kMinExpMs, kMaxExpMs);
    return true;
}

bool SimCamera::setExposureAuto()
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_exposureAuto = true;
    return true;
}

bool SimCamera::setFrameRate(double fps)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_rateLimit = true;
    m_frameRate = clampValue(fps, kMinRate, kMaxRate);
    return true;
}

bool SimCamera::disableFrameRateLimit()
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_rateLimit = false;
    return true;
}

bool SimCamera::setGainDb(double db)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_gainAuto = false;
    m_gainDb   = clampValue(db, 0.0, kMaxGainDb);
    return true;
}

bool SimCamera::setGainAuto()
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    m_gainAuto = true;
    return true;
}

// --- Temperature (simulated TEC) ---------------------------------------------

double SimCamera::temperatureNowLocked(std::chrono::steady_clock::time_point now) const
{
    const double target = m_coolingOn ? m_setpointC : kAmbientC;
    const double dt     = std::chrono::duration<double>(now - m_tempStart).count();
    return target + (m_tempStartC - target) * std::exp(-std::max(dt, 0.0) / kCoolingTauS);
}

void SimCamera::retargetLocked(bool coolingOn, double setpointC)
{
    const auto now = std::chrono::steady_clock::now();
    m_tempStartC = temperatureNowLocked(now);
    m_tempStart  = now;
    m_coolingOn  = coolingOn;
    m_setpointC  = setpointC;
}

ValueRange SimCamera::temperatureSetpointRangeC()
{
    return ValueRange{ true, kMinSetpointC, kMaxSetpointC };
}

bool SimCamera::getTemperatureC(double& celsius)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    celsius = temperatureNowLocked(std::chrono::steady_clock::now());
    return true;
}

bool SimCamera::getTemperatureSetpointC(double& celsius)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    if (!m_coolingOn)
    {
        return false;
    }
    celsius = m_setpointC;
    return true;
}

bool SimCamera::setTemperatureSetpointC(double celsius)
{
    if (!std::isfinite(celsius))
    {
        return false;   // clampValue() would let NaN through
    }
    std::lock_guard<std::mutex> lk(m_stateMtx);
    retargetLocked(true, clampValue(celsius, kMinSetpointC, kMaxSetpointC));
    return true;
}

bool SimCamera::disableCooling()
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    retargetLocked(false, m_setpointC);
    return true;
}

bool SimCamera::getTemperatureReached(bool& reached)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    if (!m_coolingOn)
    {
        return false;
    }
    reached = std::fabs(temperatureNowLocked(std::chrono::steady_clock::now()) - m_setpointC) <= kReachedTolC;
    return true;
}

// --- Geometry ----------------------------------------------------------------

bool SimCamera::doSetBinning(uint32_t factor)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    const uint32_t b = nearestBinning(factor, binningValues());
    // Keep the ROI on the grid of the new binning (like real firmware does).
    SensorRoi d = toBinned(m_roi, b);
    const int64_t maxW = m_opt.sensorWidth / b;
    const int64_t maxH = m_opt.sensorHeight / b;
    d.width  = nearestOnGrid(d.width, kMinWidth, maxW, kWidthInc);
    d.height = nearestOnGrid(d.height, kMinHeight, maxH, kHeightInc);
    d.x      = nearestOnGrid(d.x, 0, maxW - d.width, kOffsetInc);
    d.y      = nearestOnGrid(d.y, 0, maxH - d.height, kOffsetInc);
    m_binning = b;
    m_roi     = toSensor(d, b);
    return true;
}

bool SimCamera::doSetRoi(const SensorRoi& roi)
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    const uint32_t b = m_binning;
    SensorRoi d = toBinned(roi, b);
    const int64_t maxW = m_opt.sensorWidth / b;
    const int64_t maxH = m_opt.sensorHeight / b;
    // Same order as GenICam firmware: size first, then the offsets whose
    // maximum depends on it.
    d.width  = nearestOnGrid(d.width, kMinWidth, maxW, kWidthInc);
    d.height = nearestOnGrid(d.height, kMinHeight, maxH, kHeightInc);
    d.x      = nearestOnGrid(d.x, 0, maxW - d.width, kOffsetInc);
    d.y      = nearestOnGrid(d.y, 0, maxH - d.height, kOffsetInc);
    m_roi = toSensor(d, b);
    return true;
}

bool SimCamera::doResetRoi()
{
    SensorRoi full;
    full.width  = m_opt.sensorWidth;
    full.height = m_opt.sensorHeight;
    return doSetRoi(full);
}

// --- Streaming ---------------------------------------------------------------

double SimCamera::periodSeconds() const
{
    std::lock_guard<std::mutex> lk(m_stateMtx);
    return 1.0 / (m_rateLimit ? m_frameRate : kMaxRate);
}

bool SimCamera::doStartStream()
{
    {
        std::lock_guard<std::mutex> lk(m_runMtx);
        m_stopRequested = false;
    }
    m_thread = std::thread(&SimCamera::run, this);
    return true;
}

void SimCamera::doStopStream()
{
    {
        std::lock_guard<std::mutex> lk(m_runMtx);
        m_stopRequested = true;
    }
    m_runCv.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

void SimCamera::doClose()
{
    // Nothing to release: the stream thread is already joined.
}

void SimCamera::run()
{
    Scene scene{};
    {
        std::lock_guard<std::mutex> lk(m_stateMtx);
        scene.roi     = m_roi;
        scene.binning = m_binning;
    }
    scene.depth = pixelLayout(m_opt.pixelFormat).depth;
    const uint64_t bytes = static_cast<uint64_t>(scene.roi.width / scene.binning)
                           * (scene.roi.height / scene.binning) * itemSize(scene.depth);
    // Spot plus offset reach 59 400 (Mono16), 3 712 (PolarMono12) or 198 (8 bit).
    // The noise there (sigma 244, 61 or 14) stays 25, 6 or 4 sigma below the top
    // of the range, so clipping is negligible.
    scene.peak   = (scene.depth == PixelDepth::UInt8) ? 180.0 : polar() ? 54000.0 / 16 : 54000.0;
    scene.offset = kOffsetRatio * scene.peak;
    // One third of a grid cell keeps the spot clear of the sensor edges, so its
    // centroid is exact; on the default 1920 x 1200 sensor that is 100 px.
    scene.fwhm = std::min(kMaxFwhmPx, std::min(m_opt.sensorWidth / 5.0, m_opt.sensorHeight / 4.0) / 3.0);
    std::vector<uint8_t> frame(static_cast<size_t>(bytes));
    std::vector<uint8_t>  plane8;    // one direction of a polarization mosaic
    std::vector<uint16_t> plane16;

    auto next = std::chrono::steady_clock::now();
    for (uint64_t k = 0;; ++k)
    {
        // Seeded with the frame number: a session always produces the same images.
        const sim::SpotPosition spot = spotPositionFor(k);
        if (polar())
        {
            if (scene.depth == PixelDepth::UInt8)
            {
                renderPolarMosaic(scene, spot, k, plane8, frame.data());
            }
            else
            {
                renderPolarMosaic(scene, spot, k, plane16, reinterpret_cast<uint16_t*>(frame.data()));
            }
            deliverFrame(bytes, [&scene, &frame](void* slot) {
                splitPolarMosaic(frame.data(), static_cast<uint32_t>(scene.roi.width),
                                 static_cast<uint32_t>(scene.roi.height), scene.depth, slot);
            });
        }
        else
        {
            sim::renderNoisySpot(frame.data(), scene.depth, scene.roi, scene.binning, spot, scene.fwhm,
                                 scene.peak, scene.offset, k);
            deliverFrame(frame.data(), bytes);
        }

        next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(periodSeconds()));
        std::unique_lock<std::mutex> lk(m_runMtx);
        if (m_runCv.wait_until(lk, next, [this] { return m_stopRequested; }))
        {
            return;
        }
    }
}

} // namespace hik
