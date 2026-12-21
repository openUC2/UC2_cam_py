#include "CamWorker.h"

#include "CamIpc.h"
#include "CameraBase.h"
#include "SimCamera.h"
#include "UC2Version.h"
#include "hikLog.h"

#if HIK_HAVE_V4L2
#include "V4l2Camera.h"
#endif

#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace hik {

namespace {

using ipc::Capability;
using ipc::ErrorKind;
using ipc::Kind;
using ipc::Message;
using ipc::Op;
using ipc::Quantity;

/// Longest log text forwarded in one message; the rest is cut off.
const size_t kMaxLogText = 16 * 1024;

volatile sig_atomic_t g_terminate = 0;

/// Ends the process if the camera is not released within the given time: an SDK
/// that hangs must neither keep the camera (the kernel frees it with the process)
/// nor the application waiting. Says so on the socket, if anyone listens, and on
/// stderr, without the logging, which the hanging thread may hold.
class ReleaseWatchdog
{
public:
    ReleaseWatchdog(int sock, int limitMs) : m_thread([this, sock, limitMs] { watch(sock, limitMs); }) {}
    ~ReleaseWatchdog()
    {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_done = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }

    ReleaseWatchdog(const ReleaseWatchdog&)            = delete;
    ReleaseWatchdog& operator=(const ReleaseWatchdog&) = delete;

private:
    void watch(int sock, int limitMs)
    {
        std::unique_lock<std::mutex> lk(m_mtx);
        if (m_cv.wait_for(lk, std::chrono::milliseconds(limitMs), [this] { return m_done; }))
        {
            return;
        }
        const std::string text = "uc2_cam_worker: releasing the camera took longer than " + std::to_string(limitMs)
                                 + " ms (the SDK hangs?) - the camera process ends without it";
        if (sock >= 0)
        {
            Message m(Kind::Event, Op::Log, 0);
            m.putU32(static_cast<uint32_t>(LogLevel::Warning)).putStr(text);
            ipc::sendMessage(sock, m, -1, true);
        }
        const std::string line = text + "\n";
        const ssize_t written = ::write(STDERR_FILENO, line.data(), line.size());
        (void)written;
        ::_exit(3);
    }

    std::mutex              m_mtx;
    std::condition_variable m_cv;
    bool                    m_done = false;
    std::thread             m_thread;   ///< last: started once the members above exist
};

extern "C" void onTerminate(int /*sig*/)
{
    g_terminate = 1;
}

// ---------------------------------------------------------------------------
// Log forwarding
// ---------------------------------------------------------------------------

struct LogTarget
{
    int                   sock = -1;
    std::thread::id       commandThread;
    std::atomic<uint64_t> dropped{0};
};

LogTarget g_log;

void socketSink(LogLevel level, const char* message, void* ctx)
{
    LogTarget* t = static_cast<LogTarget*>(ctx);
    std::string text(message);
    if (text.size() > kMaxLogText)
    {
        text.resize(kMaxLogText);
    }
    Message m(Kind::Event, Op::Log, 0);
    m.putU32(static_cast<uint32_t>(level)).putStr(text);
    // The command thread's messages must arrive before its response, so it
    // waits for room; the camera and writer threads never block on a log line.
    const bool dontWait = std::this_thread::get_id() != t->commandThread;
    if (!ipc::sendMessage(t->sock, m, -1, dontWait))
    {
        t->dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------------------
// Request helpers
// ---------------------------------------------------------------------------

/// Thrown for a request whose fields do not match its operation.
struct MalformedRequest : std::runtime_error
{
    explicit MalformedRequest(const std::string& what) : std::runtime_error(what) {}
};

template <typename T, typename F>
T field(F get, const char* what)
{
    T v{};
    if (!get(v))
    {
        throw MalformedRequest(std::string("missing or mistyped field: ") + what);
    }
    return v;
}

uint32_t u32(Message& m, const char* what) { return field<uint32_t>([&m](uint32_t& v) { return m.getU32(v); }, what); }
int64_t  i64(Message& m, const char* what) { return field<int64_t>([&m](int64_t& v) { return m.getI64(v); }, what); }
double   f64(Message& m, const char* what) { return field<double>([&m](double& v) { return m.getF64(v); }, what); }
bool     flag(Message& m, const char* what) { return field<bool>([&m](bool& v) { return m.getFlag(v); }, what); }
std::string str(Message& m, const char* what)
{
    return field<std::string>([&m](std::string& v) { return m.getStr(v); }, what);
}

uint32_t parseUnsigned(const char* who, const std::string& key, const std::string& value)
{
    char* end = nullptr;
    errno = 0;
    const unsigned long v = std::strtoul(value.c_str(), &end, 10);
    if (value.empty() || *end != '\0' || errno != 0 || v > 0xFFFFFFFFul || value[0] == '-')
    {
        throw std::invalid_argument(std::string(who) + ": " + key + " must be an unsigned integer, got '" + value
                                    + "'");
    }
    return static_cast<uint32_t>(v);
}

double parseReal(const char* who, const std::string& key, const std::string& value)
{
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(value.c_str(), &end);
    if (value.empty() || *end != '\0' || errno != 0)
    {
        throw std::invalid_argument(std::string(who) + ": " + key + " must be a number, got '" + value + "'");
    }
    return v;
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------

class Worker
{
public:
    Worker(int sock, const WorkerVendor* sdk) : m_sock(sock), m_sdk(sdk) {}

    int run();

private:
    /// Execute @p req and send its response. @return false when the process
    /// should end (after Close).
    bool handle(Message& req);
    void open(Message& req);
    void listDevices(Message& req);
    /// Open a camera that needs no SDK.
    void openBuiltin(const std::string& vendor, const std::string& connection, const std::string& serial,
                     int64_t index, const WorkerVendor::Options& options);
    void announceRing();
    /// Response to @p req: success, the acquisition state, then the payload
    /// @p fill appends.
    template <typename F>
    void reply(const Message& req, F fill);
    void replyError(const Message& req, ErrorKind kind, const std::string& text);
    CameraBase& cam();
    SimCamera&  sim();
    void closeCamera();

    int                          m_sock;
    const WorkerVendor*          m_sdk;            ///< the only vendor served, or null: Simulated and V4L2
    std::shared_ptr<CameraBase>  m_cam;
    SimCamera*                   m_sim = nullptr;
    std::shared_ptr<RingBuffer>  m_announced;      ///< last ring sent to the application
    int64_t                      m_generation = 0;
};

CameraBase& Worker::cam()
{
    if (!m_cam)
    {
        throw std::runtime_error("no camera is open in this process");
    }
    return *m_cam;
}

SimCamera& Worker::sim()
{
    if (m_sim == nullptr)
    {
        throw std::runtime_error("only available for the Simulated vendor");
    }
    return *m_sim;
}

template <typename F>
void Worker::reply(const Message& req, F fill)
{
    // A new session's ring must be known on the other side before the call
    // that created it (start, ROI, binning) returns there.
    announceRing();
    Message m(Kind::Response, req.op(), req.id());
    m.putU32(static_cast<uint32_t>(ErrorKind::None));
    m.putFlag(m_cam && m_cam->isRunning());
    m.putFlag(m_cam && m_cam->lastChangeRestarted());
    fill(m);
    ipc::sendMessage(m_sock, m);
}

void Worker::replyError(const Message& req, ErrorKind kind, const std::string& text)
{
    Message m(Kind::Response, req.op(), req.id());
    m.putU32(static_cast<uint32_t>(kind));
    m.putStr(text);
    ipc::sendMessage(m_sock, m);
}

void Worker::announceRing()
{
    if (!m_cam)
    {
        return;
    }
    std::shared_ptr<RingBuffer> r = m_cam->ring();
    if (!r || r == m_announced || r->sharedFd() < 0)
    {
        return;
    }
    Message m(Kind::Event, Op::Ring, 0);
    m.putI64(++m_generation);
    if (!ipc::sendMessage(m_sock, m, r->sharedFd()))
    {
        ERR("uc2_cam_worker: cannot hand the ring buffer to the application: "
            + std::string(std::strerror(errno)));
        return;
    }
    m_announced = r;
}

void Worker::open(Message& req)
{
    if (m_cam)
    {
        throw std::runtime_error("a camera is already open in this process");
    }
    const std::string vendor     = str(req, "vendor");
    const std::string connection = str(req, "connection type");
    const std::string serial     = str(req, "serial");
    const int64_t     index      = i64(req, "index");
    const uint32_t    level      = u32(req, "log level");
    const uint32_t    n          = u32(req, "option count");
    WorkerVendor::Options options;
    for (uint32_t i = 0; i < n; ++i)
    {
        std::string key   = str(req, "option key");
        std::string value = str(req, "option value");
        options.emplace_back(std::move(key), std::move(value));
    }
    setLogLevel(static_cast<LogLevel>(level));

    if (m_sdk == nullptr)
    {
        openBuiltin(vendor, connection, serial, index, options);
    }
    else if (vendor == m_sdk->name)
    {
        m_cam = m_sdk->open(connection, serial, static_cast<int>(index), options);
    }
    else
    {
        throw std::invalid_argument("this camera process serves " + std::string(m_sdk->name) + " cameras, not '"
                                    + vendor + "'");
    }

    // Visible in ps/top/htop: which process serves which camera.
    const std::string name = ("uc2cam-" + m_cam->serial()).substr(0, 15);
    ::prctl(PR_SET_NAME, name.c_str(), 0, 0, 0);
    DBG("uc2_cam_worker " + std::to_string(::getpid()) + ": serving " + m_cam->vendor() + " "
        + m_cam->model() + " " + m_cam->serial());

    reply(req, [this](Message& m) {
        m.putStr(m_cam->vendor()).putStr(m_cam->model()).putStr(m_cam->serial())
         .putStr(m_cam->connectionType()).putI64(m_cam->index());
    });
}

void Worker::openBuiltin(const std::string& vendor, const std::string& connection, const std::string& serial,
                         int64_t index, const WorkerVendor::Options& options)
{
    if (vendor == "Simulated")
    {
        SimCamera::Options o;
        if (!serial.empty())     { o.serial = serial; }
        if (!connection.empty()) { o.connectionType = connection; }
        for (const auto& kv : options)
        {
            if (kv.first == "pixel_format")
            {
                if (!SimCamera::pixelFormatByName(kv.second, o.pixelFormat))
                {
                    throw std::invalid_argument(std::string("SimCamera: pixel_format must be ")
                                                + SimCamera::kPixelFormats);
                }
            }
            else if (kv.first == "sensor_width")  { o.sensorWidth  = parseUnsigned("SimCamera", kv.first, kv.second); }
            else if (kv.first == "sensor_height") { o.sensorHeight = parseUnsigned("SimCamera", kv.first, kv.second); }
            else if (kv.first == "frame_rate")    { o.frameRate    = parseReal("SimCamera", kv.first, kv.second); }
            else
            {
                throw std::invalid_argument("SimCamera: unexpected option '" + kv.first + "'");
            }
        }
        auto s = std::make_shared<SimCamera>(o);
        m_sim = s.get();
        m_cam = s;
    }
    else if (vendor == "V4L2")
    {
#if HIK_HAVE_V4L2
        V4l2Camera::Options o;
        o.connectionType = connection;
        o.serial         = serial;
        o.index          = static_cast<int>(index);
        for (const auto& kv : options)
        {
            if (kv.first == "device")            { o.device      = kv.second; }
            else if (kv.first == "pixel_format") { o.pixelFormat = kv.second; }
            else if (kv.first == "width")        { o.width       = parseUnsigned("V4l2Camera", kv.first, kv.second); }
            else if (kv.first == "height")       { o.height      = parseUnsigned("V4l2Camera", kv.first, kv.second); }
            else if (kv.first == "frame_rate")   { o.frameRate   = parseReal("V4l2Camera", kv.first, kv.second); }
            else
            {
                throw std::invalid_argument("V4l2Camera: unexpected option '" + kv.first + "'");
            }
        }
        m_cam = std::make_shared<V4l2Camera>(o);
#else
        throw std::runtime_error("V4L2 cameras are not available: uc2_cam_py was built without linux/videodev2.h");
#endif
    }
    else
    {
        throw std::invalid_argument("unknown vendor '" + vendor + "'");
    }
}

void Worker::listDevices(Message& req)
{
    const std::string vendor = str(req, "vendor");
    const uint32_t    level  = u32(req, "log level");
    setLogLevel(static_cast<LogLevel>(level));
    if (m_sdk == nullptr || vendor != m_sdk->name)
    {
        throw std::invalid_argument("this camera process cannot search for '" + vendor + "' cameras");
    }
    ::prctl(PR_SET_NAME, "uc2cam-search", 0, 0, 0);
    const std::vector<DeviceSummary> found = m_sdk->list();
    reply(req, [&found](Message& m) {
        m.putU32(static_cast<uint32_t>(found.size()));
        for (const DeviceSummary& d : found)
        {
            m.putStr(d.transport).putStr(d.modelName).putStr(d.serial).putStr(d.userName).putStr(d.ip);
        }
    });
}

bool Worker::handle(Message& req)
{
    switch (req.op())
    {
    case Op::Open:
        open(req);
        return true;

    case Op::ListDevices:
        listDevices(req);
        return true;

    case Op::CanSet:
    {
        const uint32_t what = u32(req, "capability");
        bool v = false;
        switch (static_cast<Capability>(what))
        {
        case Capability::Exposure:  v = cam().canSetExposure();  break;
        case Capability::Gain:      v = cam().canSetGain();      break;
        case Capability::FrameRate: v = cam().canSetFrameRate(); break;
        case Capability::Binning:   v = cam().canSetBinning();   break;
        case Capability::Trigger:   v = cam().canSetTrigger();   break;
        case Capability::Roi:       v = cam().canSetRoi();       break;
        case Capability::Temperature: v = cam().canSetTemperature(); break;
        default: throw MalformedRequest("unknown capability " + std::to_string(what));
        }
        reply(req, [v](Message& m) { m.putFlag(v); });
        return true;
    }

    case Op::Range:
    {
        const uint32_t what = u32(req, "quantity");
        ValueRange r;
        switch (static_cast<Quantity>(what))
        {
        case Quantity::ExposureMs: r = cam().exposureRangeMs(); break;
        case Quantity::FrameRate:  r = cam().frameRateRange();  break;
        case Quantity::GainDb:     r = cam().gainRangeDb();     break;
        case Quantity::TemperatureSetpointC: r = cam().temperatureSetpointRangeC(); break;
        case Quantity::TemperatureC:
            throw MalformedRequest("the measured temperature has no range");
        default: throw MalformedRequest("unknown quantity " + std::to_string(what));
        }
        reply(req, [&r](Message& m) { m.putFlag(r.valid).putF64(r.min).putF64(r.max); });
        return true;
    }

    case Op::BinningValues:
    {
        const std::vector<uint32_t> v = cam().binningValues();
        reply(req, [&v](Message& m) {
            m.putU32(static_cast<uint32_t>(v.size()));
            for (uint32_t b : v) { m.putU32(b); }
        });
        return true;
    }

    case Op::GetValue:
    {
        const uint32_t what = u32(req, "quantity");
        double v  = 0.0;
        bool   ok = false;
        switch (static_cast<Quantity>(what))
        {
        case Quantity::ExposureMs: ok = cam().getExposureMs(v); break;
        case Quantity::FrameRate:  ok = cam().getFrameRate(v);  break;
        case Quantity::GainDb:     ok = cam().getGainDb(v);     break;
        case Quantity::TemperatureC:         ok = cam().getTemperatureC(v);         break;
        case Quantity::TemperatureSetpointC: ok = cam().getTemperatureSetpointC(v); break;
        default: throw MalformedRequest("unknown quantity " + std::to_string(what));
        }
        reply(req, [ok, v](Message& m) { m.putFlag(ok).putF64(v); });
        return true;
    }

    case Op::GetBinning:
    {
        uint32_t v = 0;
        const bool ok = cam().getBinning(v);
        reply(req, [ok, v](Message& m) { m.putFlag(ok).putU32(v); });
        return true;
    }

    case Op::GetRoi:
    {
        SensorRoi r;
        const bool ok = cam().getRoi(r);
        reply(req, [ok, &r](Message& m) { m.putFlag(ok).putI64(r.x).putI64(r.y).putI64(r.width).putI64(r.height); });
        return true;
    }

    case Op::GetSensorSize:
    case Op::GetImageSize:
    {
        int64_t w = 0, h = 0;
        const bool ok = (req.op() == Op::GetSensorSize) ? cam().getSensorSize(w, h) : cam().getImageSize(w, h);
        reply(req, [ok, w, h](Message& m) { m.putFlag(ok).putI64(w).putI64(h); });
        return true;
    }

    case Op::PixelFormat:
    {
        const int64_t pf = cam().pixelFormat();
        reply(req, [pf](Message& m) { m.putI64(pf); });
        return true;
    }

    case Op::SetValue:
    {
        const uint32_t what = u32(req, "quantity");
        const double   v    = f64(req, "value");
        bool ok = false;
        switch (static_cast<Quantity>(what))
        {
        case Quantity::ExposureMs: ok = cam().setExposureMs(v); break;
        case Quantity::FrameRate:  ok = cam().setFrameRate(v);  break;
        case Quantity::GainDb:     ok = cam().setGainDb(v);     break;
        case Quantity::TemperatureSetpointC: ok = cam().setTemperatureSetpointC(v); break;
        case Quantity::TemperatureC:
            throw MalformedRequest("the measured temperature cannot be set");
        default: throw MalformedRequest("unknown quantity " + std::to_string(what));
        }
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::SetAuto:
    {
        const uint32_t what = u32(req, "quantity");
        bool ok = false;
        switch (static_cast<Quantity>(what))
        {
        case Quantity::ExposureMs: ok = cam().setExposureAuto(); break;
        case Quantity::GainDb:     ok = cam().setGainAuto();     break;
        default: throw MalformedRequest("no automatic mode for quantity " + std::to_string(what));
        }
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::DisableFrameRateLimit:
    {
        const bool ok = cam().disableFrameRateLimit();
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::DisableCooling:
    {
        const bool ok = cam().disableCooling();
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::TemperatureReached:
    {
        bool reached = false;
        const bool known = cam().getTemperatureReached(reached);
        reply(req, [known, reached](Message& m) { m.putFlag(known).putFlag(known && reached); });
        return true;
    }

    case Op::SetBinning:
    {
        const bool ok = cam().setBinning(u32(req, "factor"));
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::SetRoi:
    {
        SensorRoi r;
        r.x      = i64(req, "x");
        r.y      = i64(req, "y");
        r.width  = i64(req, "width");
        r.height = i64(req, "height");
        const bool ok = cam().setRoi(r);
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::ResetRoi:
    {
        const bool ok = cam().resetRoi();
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::SetBufferConfig:
    {
        CameraBase::BufferConfig c;
        c.slotCount    = u32(req, "slot count");
        c.storagePath  = str(req, "storage path");
        c.comment      = str(req, "comment");
        c.writeStats   = flag(req, "write stats");
        const uint32_t policy = u32(req, "full policy");
        if (policy > static_cast<uint32_t>(FullPolicy::Wait))
        {
            throw MalformedRequest("unknown full policy " + std::to_string(policy));
        }
        c.policy        = static_cast<FullPolicy>(policy);
        c.waitTimeoutMs = u32(req, "wait timeout");
        c.sharedMemory  = true;   // the application reads the ring from this process
        cam().setBufferConfig(c);
        reply(req, [](Message&) {});
        return true;
    }

    case Op::SetStoragePath:
    {
        const bool ok = cam().setStoragePath(str(req, "path"));
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::Start:
    {
        const bool ok = cam().start();
        reply(req, [ok](Message& m) { m.putFlag(ok); });
        return true;
    }

    case Op::Stop:
        cam().stop();
        reply(req, [](Message&) {});
        return true;

    case Op::Close:
        // Answered once the recording is complete; the camera is released after
        // the answer, in run(), under a time limit.
        if (m_cam)
        {
            m_cam->stop();
        }
        reply(req, [](Message&) {});
        return false;

    case Op::GetKeepCooling:
    {
        const bool v = cam().keepCoolingOnClose();
        reply(req, [v](Message& m) { m.putFlag(v); });
        return true;
    }

    case Op::SetKeepCooling:
        cam().setKeepCoolingOnClose(flag(req, "keep"));
        reply(req, [](Message&) {});
        return true;

    case Op::PixelPitch:
    {
        double x = 0.0, y = 0.0;
        const bool known = cam().getPixelPitchUm(x, y);
        reply(req, [known, x, y](Message& m) { m.putFlag(known).putF64(x).putF64(y); });
        return true;
    }

    case Op::RecordingFile:
    {
        const std::string path = cam().recordingFile();
        reply(req, [&path](Message& m) { m.putStr(path); });
        return true;
    }

    case Op::FramesRejected:
    {
        const uint64_t n = cam().framesRejected();
        reply(req, [n](Message& m) { m.putI64(static_cast<int64_t>(n)); });
        return true;
    }

    case Op::StreamStats:
    {
        uint64_t saved = 0, dropped = 0;
        bool error = false;
        cam().streamStats(saved, dropped, error);
        reply(req, [=](Message& m) {
            m.putI64(static_cast<int64_t>(saved)).putI64(static_cast<int64_t>(dropped)).putFlag(error);
        });
        return true;
    }

    case Op::SimSpotPosition:
    {
        const sim::SpotPosition p = sim().spotPositionFor(static_cast<uint64_t>(i64(req, "sequence")));
        reply(req, [&p](Message& m) { m.putF64(p.x).putF64(p.y); });
        return true;
    }

    case Op::SimExposureAuto:
    {
        const bool v = sim().exposureAuto();
        reply(req, [v](Message& m) { m.putFlag(v); });
        return true;
    }

    case Op::SimGainAuto:
    {
        const bool v = sim().gainAuto();
        reply(req, [v](Message& m) { m.putFlag(v); });
        return true;
    }

    default:
        throw MalformedRequest("unknown operation " + std::to_string(static_cast<int>(req.op())));
    }
}

void Worker::closeCamera()
{
    if (m_cam)
    {
        m_cam->close();   // stops the stream and completes the recording file
    }
}

int Worker::run()
{
    g_log.sock          = m_sock;
    g_log.commandThread = std::this_thread::get_id();
    setLogSink(&socketSink, &g_log);

    Message hello(Kind::Event, Op::Hello, 0);
    hello.putU32(ipc::kProtocolVersion).putI64(static_cast<int64_t>(::getpid())).putStr(version());
    if (!ipc::sendMessage(m_sock, hello))
    {
        setLogSink(nullptr, nullptr);
        return 1;   // nobody to serve
    }

    bool applicationGone = false;
    while (g_terminate == 0)
    {
        Message req;
        int fd = -1;
        std::string why;
        const ipc::RecvStatus st = ipc::recvMessage(m_sock, req, fd, 200, why);
        if (st == ipc::RecvStatus::Timeout)
        {
            continue;
        }
        if (st == ipc::RecvStatus::Closed || st == ipc::RecvStatus::Error)
        {
            applicationGone = true;
            break;
        }
        if (fd >= 0)
        {
            ::close(fd);   // requests never carry a descriptor
        }
        if (st == ipc::RecvStatus::Malformed)
        {
            ERR("uc2_cam_worker: malformed message ignored: " + why);
            continue;
        }
        if (req.kind() != Kind::Request)
        {
            WARN("uc2_cam_worker: ignoring a message that is not a request");
            continue;
        }

        const uint64_t dropped = g_log.dropped.exchange(0, std::memory_order_relaxed);
        if (dropped != 0)
        {
            WARN("uc2_cam_worker: " + std::to_string(dropped) + " log message(s) dropped (socket full)");
        }

        bool keepGoing = true;
        try
        {
            keepGoing = handle(req);
        }
        catch (const MalformedRequest& e)
        {
            replyError(req, ErrorKind::Runtime, std::string("malformed request: ") + e.what());
        }
        catch (const std::invalid_argument& e)
        {
            replyError(req, ErrorKind::InvalidArgument, e.what());
        }
        catch (const std::out_of_range& e)
        {
            replyError(req, ErrorKind::OutOfRange, e.what());
        }
        catch (const std::exception& e)
        {
            replyError(req, ErrorKind::Runtime, e.what());
        }
        if (!keepGoing)
        {
            break;
        }
    }

    if (applicationGone)
    {
        // Nobody listens any more: keep only what matters on stderr.
        setLogSink(nullptr, nullptr);
        setLogLevel(LogLevel::Warning);
    }
    // First the recording, without a time limit: complete is what stop() and
    // Close promise (Close has stopped already, before its answer).
    if (m_cam)
    {
        m_cam->stop();
    }
    // Then the release: cooling off (keep_cooling_on_close), device, SDK. Its
    // messages still reach an application that closed the camera.
    ReleaseWatchdog watchdog(applicationGone ? -1 : m_sock, ipc::kReleaseMs);
    closeCamera();
    m_cam.reset();
    m_sim = nullptr;
    m_announced.reset();
    // From here on messages go to the application's stderr, past its logging setup:
    // only what matters, not the SDK's "Finalizing" after every camera search.
    setLogSink(nullptr, nullptr);
    setLogLevel(LogLevel::Warning);
    if (m_sdk != nullptr)
    {
        m_sdk->shutdown();
    }
    return 0;
}

} // namespace

int runCameraWorker(int sock, const WorkerVendor* sdk)
{
    ::signal(SIGINT, SIG_IGN);
    ::signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = &onTerminate;
    ::sigemptyset(&sa.sa_mask);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGHUP, &sa, nullptr);

    Worker w(sock, sdk);
    return w.run();
}

int cameraWorkerMain(int argc, char** argv, const WorkerVendor* sdk)
{
    const std::string path = (argc > 0) ? argv[0] : "uc2_cam_worker";
    const std::string self = path.substr(path.rfind('/') + 1);   // npos + 1 == 0: no slash
    int fd = 3;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--version") == 0)
        {
            std::printf("%s %s\n", self.c_str(), version());
            return 0;
        }
        if (sdk != nullptr && std::strcmp(argv[i], "--sdk-path") == 0)
        {
            std::printf("%s\n", sdk->sdkPath().c_str());
            return 0;
        }
        if (std::strcmp(argv[i], "--fd") == 0 && i + 1 < argc)
        {
            fd = std::atoi(argv[++i]);
        }
        else
        {
            std::fprintf(stderr, "usage: %s [--fd N] | --version%s   (started by uc2_cam_py, not by hand)\n",
                         self.c_str(), sdk != nullptr ? " | --sdk-path" : "");
            return 2;
        }
    }

    struct stat st;
    int type = 0;
    socklen_t len = sizeof(type);
    if (::fstat(fd, &st) != 0 || !S_ISSOCK(st.st_mode)
        || ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 || type != SOCK_SEQPACKET)
    {
        std::fprintf(stderr, "%s: file descriptor %d is not the socket of a uc2_cam_py application - "
                             "this program is started by uc2_cam_py, not by hand\n", self.c_str(), fd);
        return 2;
    }
    // Standard output belongs to the application: what it prints may be read by
    // another program. The SDKs print there as well (HikRobot's libMVRender, for
    // one, without an X display), so in this process it leads to stderr.
    ::dup2(STDERR_FILENO, STDOUT_FILENO);
    return runCameraWorker(fd, sdk);
}

} // namespace hik
