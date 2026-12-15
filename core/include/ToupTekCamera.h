#ifndef UC2HIK_TOUPTEKCAMERA_H
#define UC2HIK_TOUPTEKCAMERA_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "CameraBase.h"
#include "DeviceSummary.h"
#include "FrameGapLog.h"
#include "ToupcamDevice.h"

namespace hik {

// ---------------------------------------------------------------------------
// Pure helpers: no SDK call, so they are tested without a camera.
// ---------------------------------------------------------------------------
namespace toupcam {

/// @p ms in microseconds, rounded and clamped to [@p minUs, @p maxUs].
uint32_t exposureUs(double ms, uint32_t minUs, uint32_t maxUs);
/// Gain in percent (100 = 1x) as dB, 20 log10(percent / 100).
double gainDb(uint32_t percent);
/// @p db in percent, rounded and clamped to [@p minPercent, @p maxPercent].
uint32_t gainPercent(double db, uint32_t minPercent, uint32_t maxPercent);
/// 0.1 degrees Celsius -> degrees Celsius and back (rounded).
double celsius(int tenths);
int tenths(double celsius);
/// TOUPCAM_OPTION_TECTARGET_RANGE: min in the low, max in the high 16 bits,
/// each a signed number in 0.1 degrees Celsius. Invalid if min > max.
ValueRange tecTargetRangeC(int packed);

/// PFNC code of raw data with Bayer arrangement @p fourcc ('YYYY': mono) and
/// @p bits per pixel; 0 if it cannot be stored (e.g. Bayer with 14 bits).
int64_t pfncOf(uint32_t fourcc, uint32_t bits);
/// TOUPCAM_PIXELFORMAT_RAW8 ... RAW16 for a bit depth; -1 for any other.
int rawPixelFormat(uint32_t bits);
/// Unpacked raw bit depths of a model's flags, ascending (e.g. {8, 14}).
std::vector<uint32_t> rawBitDepths(uint64_t flags);
/// The default: the highest of rawBitDepths(), 8 if there is none.
uint32_t defaultBitDepth(uint64_t flags);
/// "USB3", or "USB2" for a USB2 model and a USB3 camera at a USB2 port.
std::string transportOf(uint64_t flags);
/// A temperature setpoint can be set: TEC that can be switched (TEC_ONOFF).
bool canCool(uint64_t flags);
/// The sensor temperature can be read.
bool canReadTemperature(uint64_t flags);
/// A precise frame rate (OPTION_PRECISE_FRAMERATE, 0.1 fps).
bool hasPreciseFrameRate(uint64_t flags);

/// Binning factors from the resolution levels: a level that is the full sensor
/// divided by 2 or 4 (rounded, both sides alike) is binning by that factor.
/// Others, like 3 x 3, are left out (the interface offers 1, 2, 4).
/// @return pairs (factor, level index), starting with (1, 0)
std::vector<std::pair<uint32_t, uint32_t>> binningLevels(const std::vector<std::pair<uint32_t, uint32_t>>& resolutions);
/// The factor of resolution level @p level (rounded width ratio), 1 if unknown.
uint32_t binningOfLevel(const std::vector<std::pair<uint32_t, uint32_t>>& resolutions, uint32_t level);

/// What an event of the SDK means for the acquisition.
enum class EventAction
{
    Ignore,     ///< nothing to do
    Lost,       ///< the camera is gone or the stream cannot go on
    Warn,       ///< worth a warning, the stream goes on
    Overflow    ///< a buffer overflowed: frames were lost
};
EventAction eventAction(unsigned event);
/// Name of an event for log messages, e.g. "DISCONNECTED".
const char* eventName(unsigned event);

} // namespace toupcam

// ---------------------------------------------------------------------------
// ToupTekCamera
// ---------------------------------------------------------------------------

/// ToupTek (Toupcam SDK) implementation of CameraBase.
///
/// Always in RAW mode: the images are the sensor's own data, unpacked, the
/// highest bit depth by default (Mono14 on the MTR3CMOS09000KMA). Defect pixel
/// correction is on, the camera runs in video mode (no trigger). Cooling and
/// fan are left as the SDK starts them. Frames arrive in the SDK's push
/// callback, which copies them into the ring.
///
/// Units: exposure in us (ms here), gain in percent (dB here), temperatures in
/// 0.1 degrees Celsius. Binning are the camera's resolution levels: the ROI is
/// in binned pixels then, the interface works in unbinned sensor pixels.
class ToupTekCamera : public CameraBase
{
public:
    struct Options
    {
        /// Pixel format by name, e.g. "Mono8" or "Mono14"; empty: the highest bit depth.
        std::string pixelFormat;
    };

    /// Read the options as a camera process receives them ("pixel_format").
    /// @throws std::invalid_argument for an unknown name or value
    static Options parseOptions(const std::vector<std::pair<std::string, std::string>>& options);

    /// Search for ToupTek cameras. The serial numbers stay empty: the SDK tells
    /// them only once a camera is open, and opening one would disturb it.
    /// @param connectionType "USB3", "USB2", "GigE" (none: GigE is not enabled) or "" (all)
    /// @throws std::invalid_argument for an unknown connection type
    static std::vector<DeviceSummary> find(const std::string& connectionType = std::string());

    /// Open a camera.
    /// @param connectionType "USB3", "USB2" or "" (any)
    /// @param serial         serial number to open, or "" for none
    /// @param index          index into find(connectionType), or < 0 for none.
    ///                       Without serial and index the first camera is opened.
    /// @throws std::invalid_argument for an unknown connection type or option,
    ///         std::out_of_range for the index, std::runtime_error if no
    ///         matching camera can be opened.
    ToupTekCamera(const std::string& connectionType, const std::string& serial, int index, const Options& options);
    ~ToupTekCamera() override;

    bool canSetExposure() override;
    bool canSetGain() override;
    /// Only for models with a precise frame rate. The MTR3CMOS09000KMA has a
    /// limit in whole frames per second instead, of a range the SDK does not
    /// tell; it is offered once checked at the camera.
    bool canSetFrameRate() override;
    bool canSetBinning() override;
    bool canSetTrigger() override;
    bool canSetRoi() override;

    ValueRange exposureRangeMs() override;
    ValueRange frameRateRange() override;
    ValueRange gainRangeDb() override;
    std::vector<uint32_t> binningValues() override;

    bool getExposureMs(double& ms) override;
    /// While running the rate measured over the last seconds, else the set one.
    bool getFrameRate(double& fps) override;
    bool getGainDb(double& db) override;
    bool getBinning(uint32_t& factor) override;
    bool getRoi(SensorRoi& roi) override;
    bool getSensorSize(int64_t& width, int64_t& height) override;
    bool getImageSize(int64_t& width, int64_t& height) override;
    int64_t pixelFormat() override;

    bool setExposureMs(double ms) override;
    /// Automatic exposure regulates the exposure time only (policy "exposure
    /// only"), so the gain stays what was set.
    bool setExposureAuto() override;
    bool setFrameRate(double fps) override;
    bool disableFrameRateLimit() override;
    bool setGainDb(double db) override;
    /// Not offered: ToupTek's automatic exposure would also change the gain.
    bool setGainAuto() override;

    bool canSetTemperature() override;
    ValueRange temperatureSetpointRangeC() override;
    bool getTemperatureC(double& celsius) override;
    bool getTemperatureSetpointC(double& celsius) override;
    bool setTemperatureSetpointC(double celsius) override;
    bool disableCooling() override;
    /// Within kTemperatureToleranceC of the setpoint: the SDK has no status for it.
    bool getTemperatureReached(bool& reached) override;
    static constexpr double kTemperatureToleranceC = 0.5;

    /// From the SDK's model table.
    bool getPixelPitchUm(double& x, double& y) override;

    /// Frames the camera or the SDK dropped since the last start.
    uint64_t framesLostAtDevice() const { return m_gaps.lost(); }

protected:
    bool doSetBinning(uint32_t factor) override;
    bool doSetRoi(const SensorRoi& roi) override;
    bool doResetRoi() override;
    bool doStartStream() override;
    void doStopStream() override;
    void doClose() override;

private:
    struct Found
    {
        std::unique_ptr<ToupcamDevice> device;   ///< already open
        DeviceSummary                  summary;
        int                            index = -1;
    };
    static Found select(const std::string& connectionType, const std::string& serial, int index);
    ToupTekCamera(Found found, const Options& options);

    void setup(const Options& options);
    void setPixelFormat(const std::string& name);
    /// Size of the present resolution level, in its own (binned) pixels.
    bool levelSize(int64_t& width, int64_t& height);
    bool applyRoi(const SensorRoi& roi);

    void onFrame(const ToupcamFrame& frame);
    void onEvent(unsigned event);

    ToupcamModel m_model;
    std::vector<std::pair<uint32_t, uint32_t>> m_levels;   ///< (binning factor, resolution level)
    int64_t      m_pfnc       = 0;
    uint32_t     m_bytesPerPixel = 1;
    bool         m_fullRoi    = true;   ///< no ROI was requested
    SensorRoi    m_wantedRoi;           ///< the last requested one; a new binning applies it again

    // Set by doStartStream(), read by the SDK's threads.
    uint32_t     m_width      = 0;
    uint32_t     m_height     = 0;

    std::mutex   m_streamMtx;           ///< guards the two flags below
    bool         m_streaming  = false;
    bool         m_offline    = false;  ///< the camera is gone; only close() helps
    std::atomic<uint64_t> m_overflows{ 0 };
    std::atomic<bool>     m_warnedNoFrame{ false };
    FrameGapLog  m_gaps{ "ToupTekCamera" };

    std::unique_ptr<ToupcamDevice> m_dev;   ///< last, so destroyed first: its callbacks use the members above
};

} // namespace hik

#endif // UC2HIK_TOUPTEKCAMERA_H
