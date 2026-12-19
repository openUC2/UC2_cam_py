#ifndef UC2HIK_TOUPCAMDEVICE_H
#define UC2HIK_TOUPCAMDEVICE_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

/// @file ToupcamDevice.h
/// @brief Thin wrapper around ToupTek's Toupcam SDK (toupcam.h) for one camera.
///
/// The SDK's header is included by the .cpp files of hikcam_touptek only: it
/// defines HRESULT as a macro, which nothing else should see.

namespace hik {

/// Process-wide facts about the SDK. It has no global init and no shutdown.
class ToupcamSdk
{
public:
    /// The SDK's version, e.g. "60.32549.20260908".
    static std::string version();
    /// Root directory of the SDK this process loaded (it holds linux/x64 or
    /// linux/arm64/glibc), for diagnostics.
    static std::string path();
    /// Nothing to release; for WorkerVendor::shutdown.
    static void shutdown() {}
};

/// What the SDK's model table says about a type of camera (ToupcamModelV2),
/// without SDK types. The table is compiled into the SDK, so it is known
/// without a camera.
struct ToupcamModel
{
    std::string name;
    uint64_t    flags       = 0;   ///< TOUPCAM_FLAG_*
    uint32_t    maxSpeed    = 0;
    uint32_t    maxFanSpeed = 0;
    uint32_t    ioControls  = 0;
    double      pixelUmX    = 0.0;   ///< pixel pitch; 0: not known
    double      pixelUmY    = 0.0;
    /// The resolution levels of the camera; [0] is the full sensor.
    std::vector<std::pair<uint32_t, uint32_t>> resolutions;
};

/// One frame as the SDK delivers it, valid during the callback only.
struct ToupcamFrame
{
    const void* data   = nullptr;   ///< null: the SDK reports an error instead of a frame
    uint32_t    width  = 0;
    uint32_t    height = 0;
    uint32_t    seq    = 0;         ///< counts every frame of the stream, also those that got lost
    bool        still  = false;     ///< a snapshot (Toupcam_Snap), not a video frame
};

/// One camera the SDK found.
struct ToupcamFound
{
    std::string  id;            ///< for ToupcamDevice::open()
    std::string  displayName;   ///< the model name, or a user-defined name
    ToupcamModel model;
};

/// One open camera. Owns the SDK's handle.
class ToupcamDevice
{
public:
    /// Called on a thread of the SDK. Never call stopStream() or close() from them.
    using FrameHandler = std::function<void(const ToupcamFrame&)>;
    using EventHandler = std::function<void(unsigned event)>;

    ToupcamDevice() = default;
    ~ToupcamDevice();

    ToupcamDevice(const ToupcamDevice&)            = delete;
    ToupcamDevice& operator=(const ToupcamDevice&) = delete;

    /// The cameras connected now, in the SDK's order (USB only; GigE is not
    /// enabled). Without a camera an empty list.
    static std::vector<ToupcamFound> enumerate();
    /// The model table's entry for a USB vendor and product id.
    /// @return false if the SDK knows no such camera
    static bool modelOf(uint16_t vendorId, uint16_t productId, ToupcamModel& out);
    /// ToupTek USB cameras that are connected but that this user may not open
    /// (no udev rule), as a message; "" if there are none.
    static std::string usbAccessProblem();

    /// Open a camera. Fails if another process has it.
    /// @param camId the id of ToupcamFound, or "sn:<serial number>"
    /// @param error [out] why it failed
    bool open(const std::string& camId, std::string& error);
    /// Stop the stream and release the camera. Does nothing when closed.
    void close();
    bool isOpen() const { return m_handle != nullptr; }

    /// The model of the open camera (also tells USB3 from USB2).
    ToupcamModel model() const;
    /// The serial number, "" if it cannot be read.
    std::string serial() const;

    /// Push mode: frames and events arrive through the handlers.
    bool startStream(FrameHandler onFrame, EventHandler onEvent);
    /// Returns when the last call of a handler has ended.
    void stopStream();
    bool isStreaming() const { return m_streaming; }

    // --- Settings ---------------------------------------------------------
    // The put*() writers log an ERR on failure (with @p what as the name). The
    // get*() readers are silent, so optional settings can be probed.

    bool getOption(unsigned option, int& value) const;
    bool putOption(unsigned option, int value, const char* what);
    /// The same, but a camera without the option (not supported) is only logged at DEBUG.
    bool putOptionIfSupported(unsigned option, int value, const char* what);

    /// The pixel formats (TOUPCAM_PIXELFORMAT_*) the camera offers.
    std::vector<int> pixelFormats() const;
    /// Bit depth of a TOUPCAM_PIXELFORMAT_*; 0 if unknown.
    static int pixelFormatBits(int pixelFormat);
    /// Bayer arrangement (FourCC, 'YYYY' for mono) and bits per pixel of the raw data.
    bool getRawFormat(uint32_t& fourcc, uint32_t& bits) const;

    bool getResolutionIndex(uint32_t& index) const;
    bool putResolutionIndex(uint32_t index);
    /// Size of the delivered images (after resolution level and ROI).
    bool getFinalSize(int64_t& width, int64_t& height) const;
    bool getRoi(uint32_t& x, uint32_t& y, uint32_t& width, uint32_t& height) const;
    /// All zero: no ROI.
    bool putRoi(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    /// Bin (averaging) instead of skip for the lower resolution levels, where the camera can choose.
    bool putBinMode();

    bool getExposureRangeUs(uint32_t& min, uint32_t& max) const;
    bool getExposureUs(uint32_t& us) const;
    bool putExposureUs(uint32_t us);
    /// 0 off, 1 continuous.
    bool getAutoExposure(int& mode) const;
    bool putAutoExposure(int mode);

    bool getGainRangePercent(uint32_t& min, uint32_t& max) const;
    bool getGainPercent(uint32_t& percent) const;
    bool putGainPercent(uint32_t percent);

    /// Sensor temperature in 0.1 degrees Celsius.
    bool getTemperatureTenths(int& tenths) const;
    /// The rate the camera reached in the last seconds.
    bool getMeasuredFrameRate(double& fps) const;

private:
    struct Callbacks;   // the C functions the SDK calls

    void*             m_handle    = nullptr;   ///< HToupcam
    bool              m_streaming = false;
    FrameHandler      m_onFrame;
    EventHandler      m_onEvent;
};

} // namespace hik

#endif // UC2HIK_TOUPCAMDEVICE_H
