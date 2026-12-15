#ifndef UC2HIK_HIKCAMERA_H
#define UC2HIK_HIKCAMERA_H

#include <memory>
#include <mutex>

#include "CameraBase.h"
#include "FrameGapLog.h"
#include "MvsCamera.h"

namespace hik {

/// HikRobot (MVS SDK) implementation of CameraBase.
///
/// Opens the selected device in free-run mode (TriggerMode = Off) and makes
/// sure its pixel format can be stored (packed formats are switched to their
/// unpacked equivalent). Frames arrive through the SDK image callback
/// (bAutoFree = true): the callback copies them into the ring and the SDK gets
/// its buffer back immediately.
///
/// A camera whose connection breaks (e.g. it is unplugged) ends the acquisition
/// (reportDeviceLost()): the SDK tells through its exception callback.
///
/// Firmware units: ExposureTime in us (converted to ms here), Gain in dB,
/// AcquisitionFrameRate in fps. ROI nodes count BINNED pixels; the interface
/// works in unbinned sensor pixels and converts.
class HikCamera : public CameraBase
{
public:
    /// Open a camera.
    /// @param connectionType "USB3", "GigE" or "" (any)
    /// @param serial         serial number to open, or "" for none
    /// @param index          index into the devices of @p connectionType,
    ///                       or < 0 for none. Without serial and index the
    ///                       first camera is opened.
    /// @throws std::invalid_argument for an unknown connection type,
    ///         std::runtime_error if no matching camera can be opened.
    HikCamera(const std::string& connectionType, const std::string& serial, int index);
    ~HikCamera() override;

    bool canSetExposure() override;
    bool canSetGain() override;
    bool canSetFrameRate() override;
    bool canSetBinning() override;
    bool canSetTrigger() override;
    bool canSetRoi() override;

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
    int64_t pixelFormat() override;

    bool setExposureMs(double ms) override;
    bool setExposureAuto() override;
    bool setFrameRate(double fps) override;
    bool disableFrameRateLimit() override;
    bool setGainDb(double db) override;
    bool setGainAuto() override;

    /// Sensor temperature from the SFNC node DeviceTemperature (degrees Celsius).
    /// With a DeviceTemperatureSelector the constructor selects "Sensor" once;
    /// a camera without that entry reports what it selects by default.
    /// Cooling is not supported: the node names of HikRobot's cooled models are
    /// not documented in the SDK, so canSetTemperature() and the setpoint calls
    /// keep the CameraBase defaults (see openPoints.md, "HikRobot-TEC").
    bool getTemperatureC(double& celsius) override;

    /// Frames the camera or the SDK dropped since the last start: gaps in the
    /// SDK's frame number (nFrameNum). They are logged as well.
    uint64_t framesLostAtDevice() const { return m_gaps.lost(); }

protected:
    bool doSetBinning(uint32_t factor) override;
    bool doSetRoi(const SensorRoi& roi) override;
    bool doResetRoi() override;
    bool doStartStream() override;
    void doStopStream() override;
    void doClose() override;

private:
    struct Opened
    {
        std::unique_ptr<MvsCamera> camera;
        int                        index = -1;
    };
    static Opened openDevice(const std::string& connectionType, const std::string& serial, int index);
    explicit HikCamera(Opened&& opened);

    static void __stdcall onImage(MV_FRAME_OUT* frame, void* user, bool autoFree);
    static void __stdcall onException(unsigned int type, void* user);
    void onOffline();
    bool startGrabbing();   ///< the SDK's part of doStartStream()

    void ensureStorablePixelFormat();
    bool writeBinning(const char* key, uint32_t factor);
    bool readBinning(const char* key, uint32_t& factor);

    bool                       m_canBinning = false;   ///< evaluated while stopped (nodes are RO while grabbing)
    bool                       m_canRoi     = false;

    std::mutex                 m_streamMtx;            ///< guards the two flags below
    bool                       m_streaming  = false;
    bool                       m_offline    = false;   ///< the connection broke; only close() helps
    FrameGapLog                m_gaps{ "HikCamera" };

    std::unique_ptr<MvsCamera> m_cam;   ///< last, so destroyed first: its callbacks use the members above
};

} // namespace hik

#endif // UC2HIK_HIKCAMERA_H
