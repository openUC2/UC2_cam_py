#ifndef UC2HIK_V4L2CAMERA_H
#define UC2HIK_V4L2CAMERA_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "CameraBase.h"
#include "V4l2Device.h"

namespace hik {

/// V4L2 implementation of CameraBase ("V4L2" vendor): a USB webcam (uvcvideo)
/// or any other single-planar V4L2 capture node, on x86-64 and on a Raspberry Pi.
///
/// Images are stored raw, as the camera delivers them: YUYV as 2 x uint8 per
/// pixel (PFNC YUV422_8), GREY as Mono8, and so on (v4l2::pfncFromFourcc()).
/// Compressed formats (MJPG, H264) are not offered. Pixel format, size and
/// frame rate are chosen when the camera is opened.
///
/// A delivery thread waits for the driver's frames (mmap, 4 buffers) and
/// hands each to deliverFrame(), the one copy into the ring; time_before_ns
/// is therefore the moment the frame reached the host. Frames the driver marks
/// as broken (V4L2_BUF_FLAG_ERROR - typically the first after the start) count
/// in framesRejected(). Gaps in the driver's sequence counter are frames the
/// device dropped because the host did not take them in time (e.g. under the
/// wait policy); they are logged and counted in framesLostAtDevice().
///
/// Interface mapping:
///  - exposure: V4L2_CID_EXPOSURE_ABSOLUTE (100 us units) <-> ms; auto via
///    V4L2_CID_EXPOSURE_AUTO (aperture priority, else auto);
///  - frame rate: the rates the driver offers for the size (settable only if
///    there are two or more); a request takes
///    the nearest. UVC accepts a new rate only while not streaming, so a
///    running stream is restarted for it (same session, a short gap);
///  - gain in dB, binning, ROI and trigger: not available (a UVC gain has no
///    unit). Sensor and image size are the size chosen when opening;
///  - temperature: not available (UVC has no standard control for it), so the
///    CameraBase defaults apply.
/// A camera that is unplugged ends the acquisition (reportDeviceLost()).
class V4l2Camera : public CameraBase
{
public:
    struct Options
    {
        /// Node or stable name (/dev/v4l/by-id/...-video-index0). Empty: select
        /// among v4l2::listDevices() by serial, index or the first one.
        std::string device;
        std::string connectionType;   ///< "USB3", "USB2" or "" (any): filter for serial / index
        std::string serial;           ///< USB serial number, or ""
        int         index = -1;       ///< index into the (filtered) v4l2::listDevices(), or < 0
        std::string pixelFormat;      ///< FourCC, e.g. "YUYV"; "" = the first storable format offered
        uint32_t    width  = 0;       ///< 0 (with height 0): the largest size of that format
        uint32_t    height = 0;
        double      frameRate = 0.0;  ///< 0: the fastest rate of that size; else the nearest offered
    };

    static const char* const kVendor;   ///< "V4L2"

    /// Open a camera and set its format.
    /// @throws std::invalid_argument for options that cannot work (a format or
    ///         size the camera does not offer, a serial number that is not
    ///         unique, device together with serial/index),
    ///         std::out_of_range for an index past the cameras found,
    ///         std::runtime_error if no matching camera can be opened.
    explicit V4l2Camera(const Options& opt);
    ~V4l2Camera() override;

    /// The path the camera was opened by (by-id name if there is one).
    const std::string& devicePath() const { return m_path; }
    /// Frames the device dropped since the last start (gaps in its sequence counter).
    uint64_t framesLostAtDevice() const { return m_lost.load(); }

    bool canSetExposure() override;
    bool canSetGain() override      { return false; }
    bool canSetFrameRate() override;
    bool canSetBinning() override   { return false; }
    bool canSetTrigger() override   { return false; }
    bool canSetRoi() override       { return false; }

    ValueRange exposureRangeMs() override;
    ValueRange frameRateRange() override;
    ValueRange gainRangeDb() override { return ValueRange(); }
    std::vector<uint32_t> binningValues() override { return { 1 }; }

    bool getExposureMs(double& ms) override;
    bool getFrameRate(double& fps) override;
    bool getGainDb(double& /*db*/) override { return false; }
    bool getBinning(uint32_t& factor) override { factor = 1; return true; }
    bool getRoi(SensorRoi& roi) override;
    bool getSensorSize(int64_t& width, int64_t& height) override;
    bool getImageSize(int64_t& width, int64_t& height) override;
    int64_t pixelFormat() override { return m_pfnc; }

    bool setExposureMs(double ms) override;
    bool setExposureAuto() override;
    bool setFrameRate(double fps) override;
    bool disableFrameRateLimit() override;
    bool setGainDb(double /*db*/) override { return false; }
    bool setGainAuto() override { return false; }

protected:
    bool doSetBinning(uint32_t factor) override;
    bool doSetRoi(const SensorRoi& roi) override;
    bool doResetRoi() override { return true; }
    bool doStartStream() override;
    void doStopStream() override;
    void doClose() override;

private:
    struct Opened
    {
        std::unique_ptr<v4l2::Device> dev;
        v4l2::DeviceInfo              info;
        int                           index = -1;
        int64_t                       pfnc  = 0;
        uint64_t                      frameBytes = 0;
        std::vector<double>           rates;
        double                        rate = 0.0;
    };
    static Opened openDevice(const Options& opt);
    explicit V4l2Camera(Opened&& o);

    void run();
    void startThreadLocked();
    void stopThreadLocked();
    bool applyFrameRateLocked(double fps);
    void noteSequence(uint32_t sequence);
    void logLostSummary();

    std::unique_ptr<v4l2::Device> m_dev;
    const std::string             m_path;
    const int64_t                 m_pfnc;
    const uint64_t                m_frameBytes;
    const uint32_t                m_width;
    const uint32_t                m_height;
    const std::vector<double>     m_rates;   ///< offered for the size, fastest first
    int                           m_stopFd = -1;   ///< eventfd that ends waitFrame()

    std::mutex  m_devMtx;   ///< serialises device calls, stream start/stop and the thread
    std::thread m_thread;

    // Sequence gaps: written by the delivery thread, read after it was joined.
    bool                  m_haveSeq = false;
    uint32_t              m_lastSeq = 0;
    std::atomic<uint64_t> m_lost{ 0 };
    uint64_t              m_lostUnlogged = 0;
    bool                  m_lostLogged = false;
    int64_t               m_lastLostLogNs = 0;
};

} // namespace hik

#endif // UC2HIK_V4L2CAMERA_H
