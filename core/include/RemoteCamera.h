#ifndef UC2HIK_REMOTECAMERA_H
#define UC2HIK_REMOTECAMERA_H

#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "CamIpc.h"
#include "CameraBase.h"
#include "DeviceSummary.h"
#include "UC2_RingBuff.h"

/// @file RemoteCamera.h
/// @brief A camera that runs in its own process (uc2_cam_worker, uc2_cam_worker_mvs).
///
/// RemoteCamera offers the same calls as CameraBase, with the same signatures,
/// but the device, the acquisition thread and the disk writer live in a camera
/// process of their own. Settings travel over a Unix socket; frames do not:
/// every session's ring buffer sits in a sealed memfd that the camera process
/// hands over, and RemoteCamera maps it with RingBuffer::attach(). readLatest(),
/// readSlot() and waitForFrame() therefore read shared memory directly, zero-copy
/// and without a round trip, exactly like the in-process path.
///
/// If the camera process dies or stops answering, the camera is "lost": one
/// error is logged, every further call fails (false / empty), and isRunning()
/// is false. Images already read stay valid -- their mapping belongs to this
/// process. Nothing the camera process does can make this process crash.

namespace hik {

class RemoteCamera
{
public:
    /// Vendor-specific options as text, e.g. {"frame_rate", "100"}.
    using Options = std::vector<std::pair<std::string, std::string>>;
    /// Environment variables set for the camera process only, e.g. what its SDK
    /// reads while it loads. This process's own environment stays as it is.
    using Environment = std::vector<std::pair<std::string, std::string>>;

    /// Start @p workerPath and open a camera in it.
    /// @param workerPath the program that serves @p vendor (see CamWorker.h).
    /// @param vendor "HikRobot", "Simulated" or "V4L2".
    /// @throws std::invalid_argument, std::out_of_range, std::runtime_error as
    ///         the in-process constructors do (bad arguments, index out of
    ///         range, no such camera); std::runtime_error also if the camera
    ///         process cannot be started.
    RemoteCamera(const std::string& workerPath, const std::string& vendor,
                 const std::string& connectionType, const std::string& serial, int index,
                 const Options& options, const Environment& environment = Environment());
    /// close()s the camera and collects the process.
    ~RemoteCamera();

    RemoteCamera(const RemoteCamera&)            = delete;
    RemoteCamera& operator=(const RemoteCamera&) = delete;

    /// Search for the cameras of @p vendor in a camera process that ends again
    /// afterwards, so the vendor's SDK is never loaded into this process. Only
    /// for vendors with an SDK (see WorkerVendor).
    /// @return one entry per camera, in the SDK's order (= index); may be empty.
    /// @throws std::runtime_error if the process cannot be started, dies, does
    ///         not answer within 30 s, or the search fails;
    ///         std::invalid_argument if it does not serve @p vendor.
    static std::vector<DeviceSummary> listDevices(const std::string& workerPath, const std::string& vendor,
                                                  const Environment& environment = Environment());

    // --- Identity ---------------------------------------------------------
    const std::string& vendor() const         { return m_vendor; }
    const std::string& model() const          { return m_model; }
    const std::string& serial() const         { return m_serial; }
    const std::string& connectionType() const { return m_connectionType; }
    int                index() const          { return m_index; }

    // --- The CameraBase calls ----------------------------------------------
    bool canSetExposure();
    bool canSetGain();
    bool canSetFrameRate();
    bool canSetBinning();
    bool canSetTrigger();
    bool canSetRoi();

    ValueRange exposureRangeMs();
    ValueRange frameRateRange();
    ValueRange gainRangeDb();
    std::vector<uint32_t> binningValues();

    bool getExposureMs(double& ms);
    bool getFrameRate(double& fps);
    bool getGainDb(double& db);
    bool getBinning(uint32_t& factor);
    bool getRoi(SensorRoi& roi);
    bool getSensorSize(int64_t& width, int64_t& height);
    bool getImageSize(int64_t& width, int64_t& height);
    int64_t pixelFormat();

    bool setExposureMs(double ms);
    bool setExposureAuto();
    bool setFrameRate(double fps);
    bool disableFrameRateLimit();
    bool setGainDb(double db);
    bool setGainAuto();

    bool setBinning(uint32_t factor);
    bool setRoi(const SensorRoi& roi);
    bool resetRoi();
    bool lastChangeRestarted() const { return m_lastRestarted.load(); }

    bool canSetTemperature();
    ValueRange temperatureSetpointRangeC();
    bool getTemperatureC(double& celsius);
    bool getTemperatureSetpointC(double& celsius);
    bool setTemperatureSetpointC(double celsius);
    bool disableCooling();
    bool getTemperatureReached(bool& reached);
    /// CameraBase::keepCoolingOnClose() of the camera in the camera process.
    bool keepCoolingOnClose();
    /// @return false if the camera process did not take it
    bool setKeepCoolingOnClose(bool keep);
    bool getPixelPitchUm(double& x, double& y);

    void setBufferConfig(const CameraBase::BufferConfig& cfg);
    CameraBase::BufferConfig bufferConfig() const;
    bool setStoragePath(const std::string& dirPath);

    bool start();
    void stop();
    /// Close the camera, let the camera process end and collect it. Returns
    /// once the recording is complete and the process has released the camera,
    /// which it does within ipc::kReleaseMs, or ends itself; killed if it is
    /// still there 2 s later. Idempotent.
    void close();
    /// Also false as soon as the camera process ended the acquisition by itself
    /// (device unplugged): read from the shared ring buffer, without a round trip.
    bool isRunning() const;

    bool readLatest(CameraBase::Image& out);
    /// As CameraBase::waitForImage(). Also returns false at once when the
    /// camera is closed or lost during the wait.
    bool waitForImage(CameraBase::Image& out, uint32_t timeoutMs, const CameraBase::Image* after = nullptr);
    bool waitForImage(CameraBase::Image& out, uint32_t timeoutMs, const CameraBase::FrameMark& after);
    bool readSlot(uint32_t slot, CameraBase::Image& out);

    std::shared_ptr<RingBuffer> ring() const;
    bool sessionHeader(UC2_SessionHeader& out) const;
    std::string recordingFile();
    uint64_t framesRejected();
    void streamStats(uint64_t& saved, uint64_t& dropped, bool& error);

    // --- Simulated camera extras (std::runtime_error for other vendors) ----
    bool spotPositionFor(uint64_t sequence, double& x, double& y);
    bool exposureAuto();
    bool gainAuto();

    // --- The camera process -------------------------------------------------
    /// @return process id of the camera process.
    pid_t pid() const { return m_pid; }
    /// @return true once the camera process died or stopped answering.
    bool isLost() const;
    /// @return the tag its log messages carry (see ScopedLogSource); unique per instance.
    int logSource() const { return m_source; }

private:
    struct Reply
    {
        ipc::Message   msg;   ///< positioned at the payload on success
        ipc::ErrorKind error = ipc::ErrorKind::None;
        std::string    text;  ///< error text
    };

    /// Start the camera process and wait until it said hello; no camera yet.
    /// @throws std::runtime_error if it does not start or is of another build.
    RemoteCamera(const std::string& workerPath, const Environment& environment);

    void spawn(const std::string& workerPath, const Environment& environment);
    /// End the camera process for good after a failed request, so that nothing
    /// is left for close(). @return exitDescription().
    std::string abandon();
    ipc::Message newRequest(ipc::Op op);
    /// Send @p req and wait up to @p timeoutMs for its response.
    /// @return true for a success response; false if the camera is lost, does
    ///         not answer in time, or answered with an error (in @p out).
    bool call(ipc::Message& req, Reply& out, int timeoutMs);
    /// call() for operations answered with one flag; false on any failure.
    bool callFlag(ipc::Message req, int timeoutMs);
    /// call() whose error responses are logged (all but Open).
    bool callLogged(ipc::Message& req, Reply& out, int timeoutMs);
    bool callValue(ipc::Quantity q, double& v);
    bool callSize(ipc::Op op, int64_t& w, int64_t& h);
    ValueRange callRange(ipc::Quantity q);
    /// Run @p f, a call that can end or replace the session (start, stop, ROI,
    /// binning), counted in m_sessionCalls so that waitForImage() can tell a
    /// restart from a stop.
    template <typename F> auto sessionCall(F f) -> decltype(f());
    /// The current ring once no session call is in flight; null if the camera
    /// is lost or closing, or @p deadline passes first.
    std::shared_ptr<RingBuffer> settledRing(std::chrono::steady_clock::time_point deadline);
    /// waitForImage(); @p after == nullptr: the next frame.
    bool waitNewer(CameraBase::Image& out, uint32_t timeoutMs, const CameraBase::FrameMark* after);
    void receiveLoop();
    void handleEvent(ipc::Message& msg, int fd);
    /// Declare the camera lost (once): fail all waiting and future calls, log why.
    void markLost(const std::string& reason);
    /// Collect the camera process; wait up to @p timeoutMs (-1: for ever).
    /// @return true once it has been collected.
    bool reap(int timeoutMs);
    void shutdownProcess();
    std::string exitDescription();

    std::string m_vendor;
    std::string m_model;
    std::string m_serial;
    std::string m_connectionType;
    int         m_index  = -1;
    int         m_source = 0;

    int         m_sock = -1;
    pid_t       m_pid  = -1;
    std::thread m_receiver;

    mutable std::mutex                m_mtx;        ///< everything below up to m_ring
    std::condition_variable           m_cv;
    uint32_t                          m_nextId = 1;
    std::set<uint32_t>                m_waiting;    ///< ids of calls waiting for a response
    std::map<uint32_t, ipc::Message>  m_replies;    ///< responses not yet picked up
    bool                              m_hello   = false;
    std::string                       m_badHello;        ///< why the first message was not a valid Hello, or ""
    std::string                       m_workerVersion;   ///< from the Hello, "" if it had none
    bool                              m_lost    = false;
    bool                              m_closing = false;
    int                               m_sessionCalls = 0;   ///< see sessionCall()
    std::shared_ptr<RingBuffer>       m_ring;       ///< attached ring of the current session
    CameraBase::BufferConfig          m_cfg;

    std::mutex        m_closeMtx;   ///< serialises close()
    bool              m_closed = false;
    std::mutex        m_reapMtx;    ///< guards m_reaped / m_status
    bool              m_reaped = false;
    int               m_status = 0;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_lastRestarted{false};
};

} // namespace hik

#endif // UC2HIK_REMOTECAMERA_H
