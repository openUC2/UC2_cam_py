#ifndef UC2HIK_DAHENGCAMERA_H
#define UC2HIK_DAHENGCAMERA_H

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "CameraBase.h"
#include "FrameGapLog.h"
#include "GxDevice.h"
#include "StallWatch.h"

namespace hik {

/// Daheng (Galaxy SDK) implementation of CameraBase.
///
/// Opens the selected device in free-run mode and makes sure its pixel format
/// can be stored. Frames arrive in a callback on a thread of the SDK, which
/// copies them into the ring.
///
/// Polarization cameras (a model name with "POL") have a polarizer on every
/// pixel, in blocks of 2 x 2 with four directions. By default they are sorted
/// into four channels on the way into the ring (PolarMosaic.h): pixelFormat()
/// is then PolarMono*, and an image pixel covers 2 x 2 sensor pixels. Binning
/// is not offered in this mode, because the camera adds up neighbouring pixels
/// and so mixes the directions.
///
/// Firmware units: ExposureTime in us (converted to ms here), Gain in dB. ROI
/// nodes count BINNED pixels; the interface works in unbinned sensor pixels.
class DahengCamera : public CameraBase
{
public:
    /// What a polarization camera delivers.
    enum class Polarization
    {
        Default,    ///< Channels for a polarization camera; the only choice for any other
        Channels,   ///< four channels, 0/45/90/135 degrees
        Mosaic      ///< the raw image, one channel
    };

    struct Options
    {
        Polarization polarization = Polarization::Default;
        /// Pixel format by the camera's own name, e.g. "Mono8" or "Mono10"; empty: leave it.
        std::string  pixelFormat;
        /// Limit of the data rate in MB/s (DeviceLinkThroughputLimit); 0: leave it.
        /// It caps the frame rate: the factory setting of a 5 MP USB3 camera is 300.
        /// Above what the connection really carries (USB3: about 396) the camera drops
        /// a frame now and then.
        uint32_t     linkThroughputMBps = 0;
    };

    /// Read the options as a camera process receives them ("polarization",
    /// "pixel_format", "link_throughput_mb_per_s").
    /// @throws std::invalid_argument for an unknown name or value
    static Options parseOptions(const std::vector<std::pair<std::string, std::string>>& options);

    /// Search for Daheng cameras. Initialises the SDK if needed.
    /// @param connectionType "USB3", "GigE" or "" (both)
    /// @throws std::invalid_argument for an unknown connection type,
    ///         std::runtime_error if the SDK or the search fails
    static std::vector<DeviceSummary> find(const std::string& connectionType = std::string());

    /// Open a camera.
    /// @param connectionType "USB3", "GigE" or "" (any)
    /// @param serial         serial number to open, or "" for none
    /// @param index          index into find(connectionType), or < 0 for none.
    ///                       Without serial and index the first camera is opened.
    /// @throws std::invalid_argument for an unknown connection type or an option
    ///         the camera does not support, std::out_of_range for the index,
    ///         std::runtime_error if no matching camera can be opened.
    DahengCamera(const std::string& connectionType, const std::string& serial, int index, const Options& options);
    ~DahengCamera() override;

    bool canSetExposure() override;
    bool canSetGain() override;
    bool canSetFrameRate() override;
    bool canSetBinning() override;
    bool canSetTrigger() override;
    bool canSetRoi() override;

    ValueRange exposureRangeMs() override;
    /// The maximum is what the camera reaches with the present settings, not the
    /// 10 000 fps its node claims.
    ValueRange frameRateRange() override;
    ValueRange gainRangeDb() override;
    std::vector<uint32_t> binningValues() override;

    bool getExposureMs(double& ms) override;
    /// The rate the camera really reaches, not the limit that was set.
    bool getFrameRate(double& fps) override;
    bool getGainDb(double& db) override;
    bool getBinning(uint32_t& factor) override;
    bool getRoi(SensorRoi& roi) override;
    bool getSensorSize(int64_t& width, int64_t& height) override;
    bool getImageSize(int64_t& width, int64_t& height) override;
    int64_t pixelFormat() override;

    bool setExposureMs(double ms) override;
    bool setExposureAuto() override;
    /// A rate above what the camera reaches now is kept as the limit, so it
    /// takes effect once e.g. a shorter exposure allows it.
    bool setFrameRate(double fps) override;
    bool disableFrameRateLimit() override;
    bool setGainDb(double db) override;
    bool setGainAuto() override;

    /// Temperature of the sensor. There is no cooling: the setpoint calls keep
    /// the CameraBase defaults.
    bool getTemperatureC(double& celsius) override;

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
        DeviceSummary summary;
        int           index = -1;
    };
    static Found select(const std::string& connectionType, const std::string& serial, int index);
    DahengCamera(const Found& found, const Options& options);

    void setup(const Options& options);
    void setPixelFormat(const std::string& name);
    void setLinkThroughput(uint32_t megabytesPerSecond);
    /// The four directions lie on the 2 x 2 grid of the full sensor only.
    void makeMosaicRegular();
    bool applyRoi(const SensorRoi& roi);

    void onFrame(const GxFrame& frame);
    /// The SDK reports the broken connection (not the ARM SDK 2.4).
    void onOffline();
    /// m_watch: no frames, and the camera does not answer.
    void onStalled();
    /// End the acquisition once, whoever notices the loss first.
    void markLost(const std::string& reason);

    bool        m_isPolar    = false;   ///< the sensor has polarizers
    bool        m_split      = false;   ///< images are sorted into four channels
    bool        m_canBinning = false;   ///< evaluated while stopped (the nodes are read-only while streaming)
    bool        m_canRoi     = false;
    bool        m_fullRoi    = true;    ///< no ROI was requested
    SensorRoi   m_wantedRoi;            ///< the last requested one; a new binning applies it again
    double      m_freeRate   = 0.0;     ///< frame rate without a limit; 0: not known for the present settings

    // Set by doStartStream(), read by the SDK's thread.
    uint32_t    m_rawWidth   = 0;       ///< image size at the camera, before sorting
    uint32_t    m_rawHeight  = 0;
    PixelDepth  m_depth      = PixelDepth::UInt8;

    std::mutex  m_streamMtx;            ///< guards the two flags below
    bool        m_streaming  = false;
    bool        m_offline    = false;   ///< the connection broke; only close() helps
    FrameGapLog m_gaps{ "DahengCamera" };

    GxDevice    m_dev;   ///< destroyed before the members above: its callbacks use them

    /// Asks the camera when no frame comes, as the ARM SDK 2.4 does not report
    /// an unplugged camera. Last, so destroyed first: its thread uses m_dev.
    StallWatch  m_watch;
};

} // namespace hik

#endif // UC2HIK_DAHENGCAMERA_H
