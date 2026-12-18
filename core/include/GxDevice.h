#ifndef UC2HIK_GXDEVICE_H
#define UC2HIK_GXDEVICE_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "DeviceSummary.h"

/// @file GxDevice.h
/// @brief Thin wrapper around Daheng's Galaxy SDK (GxIAPI.h) for one camera.
///
/// The SDK's header is included by GxDevice.cpp and GxError.cpp only. Its
/// structures differ between the SDK versions for x86 (2.6) and ARM (2.4), so
/// nothing of them shows here.

namespace hik {

/// Process-wide life of the SDK.
class GxSdk
{
public:
    /// Initialise the SDK if that has not been done yet. Logs an error.
    static bool init();
    /// Finalise it, if init() was called. No GxDevice may be open any more.
    static void shutdown();
    /// Root directory of the SDK this process loaded (it holds lib/x86_64 or
    /// lib/armv8), for diagnostics.
    static std::string path();
};

/// One frame as the SDK delivers it, valid during the callback only.
struct GxFrame
{
    const void* data     = nullptr;
    uint64_t    bytes    = 0;
    uint32_t    width    = 0;
    uint32_t    height   = 0;
    uint64_t    id       = 0;       ///< counts every frame of the camera, also those that got lost
    bool        complete = false;   ///< false: parts of it did not arrive
};

/// One open camera: node access and the stream. Owns the SDK's device handle.
class GxDevice
{
public:
    /// Called on a thread of the SDK.
    using FrameHandler   = std::function<void(const GxFrame&)>;
    using OfflineHandler = std::function<void()>;

    GxDevice() = default;
    ~GxDevice();

    GxDevice(const GxDevice&)            = delete;
    GxDevice& operator=(const GxDevice&) = delete;

    /// Search for cameras, in the order of their SDK index. Needs GxSdk::init().
    /// Warns about USB cameras that are connected but that this user may not
    /// open (no udev rule): the SDK does not list those.
    /// @throws std::runtime_error if the search fails; no camera is an empty list
    static std::vector<DeviceSummary> find(bool usb, bool gige);

    /// Open the camera at position @p index of the last find() of this process.
    /// @param offline called once when the connection breaks
    /// @param error   [out] why it failed
    bool open(size_t index, OfflineHandler offline, std::string& error);
    /// Stop the stream and release the camera. Does nothing when closed.
    void close();
    bool isOpen() const { return m_handle != nullptr; }

    bool startStream(FrameHandler handler);
    /// Returns when the last call of the frame handler has ended.
    void stopStream();

    /// Read the first register of the camera (U3V and GigE both have one at
    /// address 0), straight from the device. Any thread; silent (DBG on failure).
    /// @return false if the camera does not answer, or when closed
    bool isAnswering();
    /// The connection broke, though the SDK did not report it (StallWatch): a
    /// failing GXStreamOff is then expected and logged as DBG only.
    void markOffline() { m_offline = true; }

    // --- GenICam nodes ----------------------------------------------------
    // The set*() writers log an ERR on failure. The get*() readers are silent,
    // so optional nodes can be probed; any out pointer may be null. Node access
    // and isAnswering() are serialised: the latter runs on a thread of its own.

    bool exists(const char* key);
    bool isWritable(const char* key);

    bool getInt(const char* key, int64_t* cur, int64_t* min = nullptr, int64_t* max = nullptr,
                int64_t* inc = nullptr);
    bool getFloat(const char* key, double* cur, double* min = nullptr, double* max = nullptr);
    /// @param name  [out] the entry's name, e.g. "Mono8"
    /// @param names [out] all entries the node accepts now
    bool getEnum(const char* key, int64_t* value, std::string* name = nullptr,
                 std::vector<std::string>* names = nullptr);

    bool setInt(const char* key, int64_t value);
    bool setFloat(const char* key, double value);
    /// By name, because the numbers are Daheng's own: ExposureAuto has
    /// Continuous = 1 and Once = 2, other cameras have them the other way round.
    bool setEnum(const char* key, const char* name);
    bool setBool(const char* key, bool value);

private:
    struct Callbacks;   // the C functions the SDK calls

    void*          m_handle    = nullptr;
    void*          m_offlineId = nullptr;   ///< registration of the offline callback
    bool           m_streaming = false;
    std::atomic<bool> m_offline{ false };   ///< the connection broke; set by a thread of the SDK
    FrameHandler   m_onFrame;
    OfflineHandler m_onOffline;
    std::mutex     m_ioMtx;   ///< node access and isAnswering(), see above
};

} // namespace hik

#endif // UC2HIK_GXDEVICE_H
