#ifndef UC2HIK_SIMCAMERA_H
#define UC2HIK_SIMCAMERA_H

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "CameraBase.h"
#include "SimPattern.h"

namespace hik {

/// Simulated camera ("Simulated" vendor) for tests and development without
/// hardware. It produces the walking Gaussian spot of SimPattern.h through the
/// very same CameraBase -> RingBuffer path a real camera uses, on its own
/// delivery thread at the configured frame rate.
///
/// Image: spot height 54 000 (Mono16) or 180 (Mono8) on a constant offset of
/// 10 % of that height, with shot noise (variance = mean) from
/// sim::renderNoisySpot(). The noise is seeded with the frame number of the
/// session, so the images are reproducible.
///
/// Simulated capabilities: exposure, gain, frame rate, binning {1, 2, 4} and
/// ROI are settable, the trigger is not. Exposure and gain are bookkeeping
/// only - they do not change the image, so the spot position stays exactly
/// predictable (spotPositionFor()).
///
/// Polarization: with the format PolarMono8 or PolarMono12 it simulates a
/// polarization camera. The spot is then linearly polarized light (kPolarAoLPDeg,
/// kPolarDoLP); the sensor's mosaic is rendered and sorted into four channels
/// by splitPolarMosaic() on delivery, as with a real camera. An image pixel is
/// a block of 2 x 2 sensor pixels, and binning is fixed to 1, because it would
/// mix the four directions.
///
/// Simulated cooling (TEC): the sensor starts at kAmbientC and approaches its
/// target - the setpoint, or kAmbientC with cooling off - exponentially with
/// the time constant kCoolingTauS. The temperature is computed from the time
/// whenever it is read; no thread runs for it. The setpoint counts as reached
/// within kReachedTolC. The time constant is short on purpose, so that tests
/// do not wait long.
class SimCamera : public CameraBase
{
public:
    struct Options
    {
        std::string serial         = "SIM-0001";
        std::string connectionType = "USB3";            ///< mirrored, "USB3" or "GigE"
        int64_t     pixelFormat    = pfnc::Mono16;      ///< Mono8, Mono16, PolarMono8 or PolarMono12
        uint32_t    sensorWidth    = 1920;
        uint32_t    sensorHeight   = 1200;
        double      frameRate      = 10.0;              ///< initial frame rate
    };

    static const char* const kModel;   ///< "UC2-SIM"

    static constexpr double kAmbientC      = 25.0;   ///< sensor temperature without cooling
    static constexpr double kMinSetpointC  = -20.0;  ///< setpoint range of the simulated TEC
    static constexpr double kMaxSetpointC  = 30.0;
    static constexpr double kCoolingTauS   = 0.3;    ///< time constant of the approach, in s
    static constexpr double kReachedTolC   = 0.5;    ///< |T - setpoint| that counts as reached

    static constexpr double kPolarAoLPDeg  = 30.0;   ///< angle of the simulated linear polarization
    static constexpr double kPolarDoLP     = 0.5;    ///< its degree: 0 = unpolarized, 1 = fully

    /// The formats pixelFormatByName() knows, for error messages.
    static const char* const kPixelFormats;

    /// Code of the pixel format called @p name ("Mono8", "Mono16", "PolarMono8"
    /// or "PolarMono12"). @return false for any other name.
    static bool pixelFormatByName(const std::string& name, int64_t& pfncCode);

    /// Share of the light that passes a polarizer at @p angleDeg (Malus' law),
    /// relative to the best angle: 1 at kPolarAoLPDeg, the least at 90 degrees to it.
    static double polarTransmission(double angleDeg);

    explicit SimCamera(const Options& opt);
    ~SimCamera() override;

    /// Spot centre (unbinned sensor pixels) of the frame with ring sequence
    /// @p sequence of the current session.
    sim::SpotPosition spotPositionFor(uint64_t sequence) const;

    bool canSetExposure() override  { return true; }
    bool canSetGain() override      { return true; }
    bool canSetFrameRate() override { return true; }
    bool canSetBinning() override   { return !polar(); }
    bool canSetTrigger() override   { return false; }
    bool canSetRoi() override       { return true; }

    ValueRange exposureRangeMs() override;
    ValueRange frameRateRange() override;
    ValueRange gainRangeDb() override;
    std::vector<uint32_t> binningValues() override;

    bool getExposureMs(double& ms) override;
    bool getFrameRate(double& fps) override;
    bool getGainDb(double& db) override;
    bool getBinning(uint32_t& factor) override;
    bool getRoi(SensorRoi& roi) override;
    bool getSensorSize(int64_t& width, int64_t& height) override;
    bool getImageSize(int64_t& width, int64_t& height) override;
    int64_t pixelFormat() override { return m_opt.pixelFormat; }

    bool setExposureMs(double ms) override;
    bool setExposureAuto() override;
    bool setFrameRate(double fps) override;
    bool disableFrameRateLimit() override;
    bool setGainDb(double db) override;
    bool setGainAuto() override;

    bool canSetTemperature() override { return true; }
    ValueRange temperatureSetpointRangeC() override;
    bool getTemperatureC(double& celsius) override;
    bool getTemperatureSetpointC(double& celsius) override;
    bool setTemperatureSetpointC(double celsius) override;
    bool disableCooling() override;
    bool getTemperatureReached(bool& reached) override;

    /// @return true while exposure / gain are in (simulated) auto mode.
    bool exposureAuto() const;
    bool gainAuto() const;

protected:
    bool doSetBinning(uint32_t factor) override;
    bool doSetRoi(const SensorRoi& roi) override;
    bool doResetRoi() override;
    bool doStartStream() override;
    void doStopStream() override;
    void doClose() override;

private:
    // ROI grid of the simulated firmware, in binned pixels.
    static const int64_t kWidthInc  = 8;
    static const int64_t kHeightInc = 2;
    static const int64_t kOffsetInc = 2;
    static const int64_t kMinWidth  = 16;
    static const int64_t kMinHeight = 8;

    /// A polarization camera: an image pixel is a block of 2 x 2 sensor pixels.
    bool polar() const { return pixelLayout(m_opt.pixelFormat).channels == 4; }
    void run();
    double periodSeconds() const;
    /// Sensor temperature now; m_stateMtx must be held.
    double temperatureNowLocked(std::chrono::steady_clock::time_point now) const;
    /// Start a new approach towards the current target from the temperature now.
    void retargetLocked(bool coolingOn, double setpointC);

    Options                 m_opt;
    mutable std::mutex      m_stateMtx;   ///< guards the settings below
    double                  m_exposureMs  = 10.0;
    double                  m_gainDb      = 0.0;
    double                  m_frameRate   = 10.0;
    bool                    m_rateLimit   = true;
    bool                    m_exposureAuto = false;
    bool                    m_gainAuto    = false;
    uint32_t                m_binning     = 1;
    SensorRoi               m_roi;        ///< unbinned sensor pixels
    bool                    m_coolingOn   = false;
    double                  m_setpointC   = kAmbientC;
    double                  m_tempStartC  = kAmbientC;   ///< temperature at m_tempStart
    std::chrono::steady_clock::time_point m_tempStart = std::chrono::steady_clock::now();

    // Delivery thread.
    std::thread             m_thread;
    std::mutex              m_runMtx;
    std::condition_variable m_runCv;
    bool                    m_stopRequested = false;
};

} // namespace hik

#endif // UC2HIK_SIMCAMERA_H
