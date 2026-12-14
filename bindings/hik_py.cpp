// pybind11 bindings for the uc2_cam_py core library (module `_hik`).
//
// Low-level layer only: the public, vendor-neutral Python API lives in
// python/uc2_cam_py (camera.py). This file marshals arguments, builds
// zero-copy numpy views onto ring-buffer slots, releases the GIL around every
// call that can block, and hands C++ log messages to Python through a queue.

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "CameraBase.h"
#include "DeviceSummary.h"
#include "ImageConvert.h"
#include "ImageWindow.h"
#include "RemoteCamera.h"
#include "SimCamera.h"
#include "UC2Version.h"
#include "V4l2Device.h"
#include "hikLog.h"

#if HIK_HAVE_V4L2
#include "V4l2Camera.h"
#endif

#if HIK_HAVE_MVS
#include "CaptureApp.h"
#include "HikCamera.h"
#include "MvsCamera.h"
#endif

#ifndef HIK_MVS_MISSING_REASON   // set by CMakeLists.txt from core/CMakeLists.txt
#define HIK_MVS_MISSING_REASON ""
#endif

namespace py = pybind11;

namespace {

// ---------------------------------------------------------------------------
// Log forwarding
//
// C++ threads (camera callback, disk writer, ...) must never wait for the GIL:
// the sink only appends to this queue. A Python daemon thread drains it with
// _pop_log(), which blocks WITHOUT the GIL, and calls the Python logger.
// Every entry carries the logging thread's source tag (hik::currentLogSource()):
// a RemoteCamera tags the messages of its camera process, so Python can hand
// them to that camera's logger.
// ---------------------------------------------------------------------------

using LogItem = std::tuple<int, std::string, int>;   ///< level, message, source

struct LogQueue
{
    std::mutex              mtx;
    std::condition_variable cv;
    std::deque<LogItem>     items;
    uint64_t                                dropped = 0;
    bool                                    wake    = false;   ///< release a waiting _pop_log()
};

const size_t kLogQueueMax = 10000;

/// Never destroyed on purpose: C++ threads may still log while the interpreter
/// and static destructors are already shutting down.
LogQueue& logQueue()
{
    static LogQueue* q = new LogQueue();
    return *q;
}

void queueSink(hik::LogLevel level, const char* message, void* ctx)
{
    auto* q = static_cast<LogQueue*>(ctx);
    {
        std::lock_guard<std::mutex> lk(q->mtx);
        if (q->items.size() >= kLogQueueMax)
        {
            ++q->dropped;
            return;
        }
        q->items.emplace_back(static_cast<int>(level), message, hik::currentLogSource());
    }
    q->cv.notify_one();
}

// ---------------------------------------------------------------------------
// Images
// ---------------------------------------------------------------------------

/// A pinned ring slot owned by Python. Keeps the ring alive (shared_ptr inside
/// CameraBase::Image) for as long as the handle or any numpy view of it lives.
struct ImageRef
{
    hik::CameraBase::Image img;
};

using FrameMark = hik::CameraBase::FrameMark;

py::dtype dtypeOf(uint8_t depth)
{
    switch (static_cast<hik::PixelDepth>(depth))
    {
    case hik::PixelDepth::UInt16:  return py::dtype::of<uint16_t>();
    case hik::PixelDepth::Float64: return py::dtype::of<double>();
    case hik::PixelDepth::UInt8:   break;
    }
    return py::dtype::of<uint8_t>();
}

/// Read-only numpy view onto the slot of @p self (an ImageHandle object), which
/// becomes the array's base and so stays alive as long as the array does.
/// Always (H, W, C) - also for one channel, (H, W, 1) - so callers need not
/// tell mono and colour cameras apart.
py::array imageArray(py::object self)
{
    const ImageRef& r = self.cast<const ImageRef&>();
    const hik::UC2_SessionHeader& h = r.img.header;
    const py::ssize_t item = static_cast<py::ssize_t>(hik::itemSize(static_cast<hik::PixelDepth>(h.depth)));
    const py::ssize_t c    = static_cast<py::ssize_t>(h.channels);
    const std::vector<py::ssize_t> shape   = { static_cast<py::ssize_t>(h.height),
                                               static_cast<py::ssize_t>(h.width), c };
    const std::vector<py::ssize_t> strides = { static_cast<py::ssize_t>(h.width) * c * item, c * item, item };
    py::array arr(dtypeOf(h.depth), shape, strides, r.img.handle.data(), self);
    // The slot belongs to the ring (and to the .uc2rb stream): no writing into it.
    arr.attr("flags").attr("writeable") = false;
    return arr;
}

hik::ColorLayout colorLayoutByName(const std::string& name)
{
    if (name == "channels") { return hik::ColorLayout::Channels; }
    if (name == "bayer_rg") { return hik::ColorLayout::BayerRG; }
    if (name == "bayer_gr") { return hik::ColorLayout::BayerGR; }
    if (name == "bayer_gb") { return hik::ColorLayout::BayerGB; }
    if (name == "bayer_bg") { return hik::ColorLayout::BayerBG; }
    if (name == "yuv422_yuyv") { return hik::ColorLayout::Yuv422Yuyv; }
    if (name == "yuv422_uyvy") { return hik::ColorLayout::Yuv422Uyvy; }
    throw std::invalid_argument(
        "to_rgba: layout must be 'channels', 'bayer_rg|gr|gb|bg' or 'yuv422_yuyv|uyvy'");
}

uint32_t dimension(py::ssize_t n, const char* what)
{
    if (n < 0 || static_cast<uint64_t>(n) > UINT32_MAX)
    {
        throw std::invalid_argument(std::string("to_rgba: ") + what + " is out of range");
    }
    return static_cast<uint32_t>(n);
}

/// The RGBA display image of @p src (H, W, C), see hik::convertToRgba(). The
/// result is allocated first; the conversion itself runs without the GIL (the
/// argument keeps @p src alive meanwhile).
py::array_t<uint8_t> toRgba(const py::array& src, const std::string& layout,
                            const std::array<int, 3>& channelMap, uint32_t outWidth, uint32_t outHeight,
                            double lo, double hi, bool autoRange, const std::string& kernels)
{
    hik::RgbaJob job;
    if (py::isinstance<py::array_t<uint8_t>>(src))
    {
        job.depth = hik::PixelDepth::UInt8;
    }
    else if (py::isinstance<py::array_t<uint16_t>>(src))
    {
        job.depth = hik::PixelDepth::UInt16;
    }
    else
    {
        throw py::type_error("to_rgba: src must be a uint8 or uint16 array (native byte order)");
    }
    if (src.ndim() != 3)
    {
        throw std::invalid_argument("to_rgba: src must have the shape (H, W, C)");
    }
    if ((src.flags() & py::array::c_style) == 0)
    {
        throw std::invalid_argument("to_rgba: src must be C-contiguous");
    }
    if (kernels != "auto" && kernels != "scalar")
    {
        throw std::invalid_argument("to_rgba: kernels must be 'auto' or 'scalar'");
    }
    job.src         = src.data();
    job.height      = dimension(src.shape(0), "the height");
    job.width       = dimension(src.shape(1), "the width");
    job.channels    = dimension(src.shape(2), "the channel count");
    job.layout      = colorLayoutByName(layout);
    job.outWidth    = outWidth;
    job.outHeight   = outHeight;
    job.lo          = lo;
    job.hi          = hi;
    job.autoRange   = autoRange;
    job.forceScalar = (kernels == "scalar");
    for (int c = 0; c < 3; ++c)
    {
        job.channelMap[c] = channelMap[static_cast<size_t>(c)];
    }

    py::array_t<uint8_t> out({ static_cast<py::ssize_t>(outHeight), static_cast<py::ssize_t>(outWidth),
                               static_cast<py::ssize_t>(4) });
    uint8_t*    dst = out.mutable_data();
    std::string error;
    bool        ok  = false;
    {
        py::gil_scoped_release release;
        ok = hik::convertToRgba(job, dst, &error);
    }
    if (!ok)
    {
        throw std::invalid_argument(error);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Small converters
// ---------------------------------------------------------------------------

py::object rangeOrNone(const hik::ValueRange& r)
{
    if (!r.valid)
    {
        return py::none();
    }
    return py::make_tuple(r.min, r.max);
}

/// Run @p f without the GIL: every camera call may block, a RemoteCamera call
/// is a round trip to its camera process.
template <typename F>
auto noGil(F f) -> decltype(f())
{
    py::gil_scoped_release release;
    return f();
}

template <typename T, typename F>
py::object valueOrNone(F read)
{
    T v{};
    if (!noGil([&] { return read(v); }))
    {
        return py::none();
    }
    return py::cast(v);
}

py::dict headerDict(const hik::UC2_SessionHeader& h)
{
    py::dict d;
    d["magic"]          = std::string(h.magic, strnlen(h.magic, sizeof(h.magic)));
    d["format_version"] = h.formatVersion;
    d["header_bytes"]   = h.headerBytes;
    d["width"]          = h.width;
    d["height"]         = h.height;
    d["channels"]       = h.channels;
    d["depth"]          = h.depth;
    d["frame_bytes"]    = h.frameBytes;
    d["slot_count"]     = h.slotCount;
    d["layout_version"] = h.layoutVersion;
    d["start_wall_ns"]  = h.startWallNs;
    d["start_mono_ns"]  = h.startMonoNs;
    d["slot_stride"]    = h.slotStride;
    d["camera_id"]      = std::string(h.cameraId);
    d["comment"]        = std::string(h.comment);
    d["software_version"] = std::string(h.softwareVersion,
                                        strnlen(h.softwareVersion, sizeof(h.softwareVersion)));
    return d;
}

int64_t simPixelFormat(const std::string& name)
{
    int64_t code = 0;
    if (!hik::SimCamera::pixelFormatByName(name, code))
    {
        throw std::invalid_argument("SimCamera: pixel_format must be 'Mono8' or 'Mono16'");
    }
    return code;
}

/// "overwrite" or "wait" -> hik::FullPolicy; ValueError for anything else.
hik::FullPolicy fullPolicyByName(const std::string& name)
{
    if (name == "overwrite")
    {
        return hik::FullPolicy::Overwrite;
    }
    if (name == "wait")
    {
        return hik::FullPolicy::Wait;
    }
    throw py::value_error("full_policy must be 'overwrite' or 'wait', got '" + name + "'");
}

template <typename Cam>
py::object readImage(Cam& c, bool latest, uint32_t slot)
{
    std::unique_ptr<ImageRef> ref(new ImageRef());
    const bool ok = latest ? c.readLatest(ref->img) : c.readSlot(slot, ref->img);
    if (!ok)
    {
        return py::none();
    }
    return py::cast(std::move(ref));
}

/// Wait without the GIL for an image newer than the one @p after marks, see
/// CameraBase::waitForImage(). Without @p after: the next one, or with
/// @p anyFrame any image (also one that is already there). The caller holds
/// @p after, so the pointer stays valid while the GIL is released.
template <typename Cam>
py::object waitImage(Cam& c, const FrameMark* after, uint32_t timeoutMs, bool anyFrame)
{
    std::unique_ptr<ImageRef> ref(new ImageRef());
    const FrameMark none;   // of no session: older than every image
    const bool ok = noGil([&] {
        return after != nullptr || anyFrame
                   ? c.waitForImage(ref->img, timeoutMs, after != nullptr ? *after : none)
                   : c.waitForImage(ref->img, timeoutMs);
    });
    if (!ok)
    {
        return py::none();
    }
    return py::cast(std::move(ref));
}

/// The camera calls, bound identically for CameraBase (device in this process)
/// and RemoteCamera (device in a camera process), so the Python layer cannot
/// tell the two apart. Every call that reaches the device runs without the GIL.
template <typename Cam, typename Holder>
void bindCameraApi(py::class_<Cam, Holder>& cls)
{
    using GilFree = py::call_guard<py::gil_scoped_release>;
    cls
        .def_property_readonly("vendor", &Cam::vendor)
        .def_property_readonly("model", &Cam::model)
        .def_property_readonly("serial", &Cam::serial)
        .def_property_readonly("connection_type", &Cam::connectionType)
        .def_property_readonly("index", &Cam::index)

        .def("can_set_exposure", &Cam::canSetExposure, GilFree())
        .def("can_set_gain", &Cam::canSetGain, GilFree())
        .def("can_set_frame_rate", &Cam::canSetFrameRate, GilFree())
        .def("can_set_binning", &Cam::canSetBinning, GilFree())
        .def("can_set_trigger", &Cam::canSetTrigger, GilFree())
        .def("can_set_roi", &Cam::canSetRoi, GilFree())

        .def("exposure_range_ms", [](Cam& c) { return rangeOrNone(noGil([&c] { return c.exposureRangeMs(); })); })
        .def("frame_rate_range", [](Cam& c) { return rangeOrNone(noGil([&c] { return c.frameRateRange(); })); })
        .def("gain_range_db", [](Cam& c) { return rangeOrNone(noGil([&c] { return c.gainRangeDb(); })); })
        .def("binning_values", &Cam::binningValues, GilFree())

        .def("get_exposure_ms", [](Cam& c) {
            return valueOrNone<double>([&c](double& v) { return c.getExposureMs(v); }); })
        .def("get_frame_rate", [](Cam& c) {
            return valueOrNone<double>([&c](double& v) { return c.getFrameRate(v); }); })
        .def("get_gain_db", [](Cam& c) {
            return valueOrNone<double>([&c](double& v) { return c.getGainDb(v); }); })
        .def("get_binning", [](Cam& c) {
            return valueOrNone<uint32_t>([&c](uint32_t& v) { return c.getBinning(v); }); })
        .def("get_roi", [](Cam& c) -> py::object {
                hik::SensorRoi r;
                if (!noGil([&] { return c.getRoi(r); })) { return py::none(); }
                return py::make_tuple(r.x, r.y, r.width, r.height); },
            "tuple[int, int, int, int] | None: (x, y, width, height) in unbinned sensor pixels.")
        .def("sensor_size", [](Cam& c) -> py::object {
                int64_t w = 0, h = 0;
                if (!noGil([&] { return c.getSensorSize(w, h); })) { return py::none(); }
                return py::make_tuple(w, h); })
        .def("image_size", [](Cam& c) -> py::object {
                int64_t w = 0, h = 0;
                if (!noGil([&] { return c.getImageSize(w, h); })) { return py::none(); }
                return py::make_tuple(w, h); })
        .def("pixel_format", &Cam::pixelFormat, GilFree(), "int: PFNC code of the pixel format.")
        .def("pixel_layout", [](Cam& c) {
                const hik::PixelLayout l = hik::pixelLayout(noGil([&c] { return c.pixelFormat(); }));
                return py::make_tuple(l.supported, l.channels, hik::itemSize(l.depth),
                                      std::string(l.name)); },
            "tuple[bool, int, int, str]: (storable, channels, bytes per sample, format name).")

        .def("set_exposure_ms", &Cam::setExposureMs, py::arg("ms"), GilFree())
        .def("set_exposure_auto", &Cam::setExposureAuto, GilFree())
        .def("set_frame_rate", &Cam::setFrameRate, py::arg("fps"), GilFree())
        .def("disable_frame_rate_limit", &Cam::disableFrameRateLimit, GilFree())
        .def("set_gain_db", &Cam::setGainDb, py::arg("db"), GilFree())
        .def("set_gain_auto", &Cam::setGainAuto, GilFree())
        .def("set_binning", &Cam::setBinning, py::arg("factor"), GilFree())
        .def("set_roi",
             [](Cam& c, int64_t x, int64_t y, int64_t w, int64_t h) {
                 hik::SensorRoi r;
                 r.x = x; r.y = y; r.width = w; r.height = h;
                 py::gil_scoped_release release;
                 return c.setRoi(r);
             },
             py::arg("x"), py::arg("y"), py::arg("width"), py::arg("height"))
        .def("reset_roi", &Cam::resetRoi, GilFree())
        .def("last_change_restarted", &Cam::lastChangeRestarted)

        .def("can_set_temperature", &Cam::canSetTemperature, GilFree())
        .def("temperature_setpoint_range_c", [](Cam& c) {
                return rangeOrNone(noGil([&c] { return c.temperatureSetpointRangeC(); })); },
            "tuple[float, float] | None: (min, max) setpoint in degrees Celsius (min may be negative).")
        .def("get_temperature_c", [](Cam& c) {
                return valueOrNone<double>([&c](double& v) { return c.getTemperatureC(v); }); },
            "float | None: Measured sensor temperature in degrees Celsius.")
        .def("get_temperature_setpoint_c", [](Cam& c) {
                return valueOrNone<double>([&c](double& v) { return c.getTemperatureSetpointC(v); }); },
            "float | None: Setpoint in degrees Celsius; None if not settable or cooling is off.")
        .def("set_temperature_setpoint_c", &Cam::setTemperatureSetpointC, py::arg("celsius"), GilFree())
        .def("disable_cooling", &Cam::disableCooling, GilFree())
        .def("temperature_reached", [](Cam& c) {
                return valueOrNone<bool>([&c](bool& v) { return c.getTemperatureReached(v); }); },
            "bool | None: Setpoint reached; None if unknown (not settable, cooling off).")

        .def("set_buffer_config",
             [](Cam& c, uint32_t slot_count, const std::string& storage_path,
                const std::string& comment, bool write_stats, const std::string& full_policy,
                uint32_t wait_timeout_ms) {
                 hik::CameraBase::BufferConfig cfg;
                 cfg.slotCount     = slot_count;
                 cfg.storagePath   = storage_path;
                 cfg.comment       = comment;
                 cfg.writeStats    = write_stats;
                 cfg.policy        = fullPolicyByName(full_policy);
                 cfg.waitTimeoutMs = wait_timeout_ms;
                 py::gil_scoped_release release;
                 c.setBufferConfig(cfg);
             },
             py::arg("slot_count"), py::arg("storage_path"), py::arg("comment"),
             py::arg("write_stats") = false, py::arg("full_policy") = "wait",
             py::arg("wait_timeout_ms") = 1000,
             "Buffer settings for the next start(); write_stats: time every frame write to disk; "
             "full_policy 'wait' (up to wait_timeout_ms per frame) or 'overwrite'.")
        .def("start", &Cam::start, GilFree())
        .def("stop", &Cam::stop, GilFree())
        .def("close", &Cam::close, GilFree())
        .def_property_readonly("is_running", &Cam::isRunning)

        .def("read_latest", [](Cam& c) { return readImage(c, true, 0); },
            "ImageHandle | None: The newest complete frame, None if there is none yet.")
        .def("wait_for_image",
             [](Cam& c, const FrameMark* after, uint32_t timeout_ms, bool any_frame) {
                 return waitImage(c, after, timeout_ms, any_frame); },
             py::arg("after").none(true), py::arg("timeout_ms"), py::arg("any_frame") = false,
             "ImageHandle | None: Wait (without the GIL) for a frame newer than `after` (a FrameMark\n"
             "or ImageHandle; None: the next one; with any_frame=True any frame) and return the\n"
             "newest. A restart is followed into the new session. None after `timeout_ms`, or at once\n"
             "when none can come (not started, stopped, closed, lost).")
        .def("read_slot", [](Cam& c, uint32_t slot) { return readImage(c, false, slot); },
            py::arg("slot"),
            "ImageHandle | None: Frame in ring slot `slot`, None if empty or out of range.")
        .def("slot_count", [](Cam& c) -> uint32_t {
                auto r = c.ring();
                return r ? r->slotCount() : c.bufferConfig().slotCount; })
        .def("session_header", [](Cam& c) -> py::object {
                hik::UC2_SessionHeader h{};
                if (!c.sessionHeader(h)) { return py::none(); }
                return headerDict(h); })
        .def("set_storage_path", &Cam::setStoragePath, py::arg("path"), GilFree(),
            "bool: Store to disk in `path` from now on ('' = off); while running without a restart.")
        .def("recording_file", [](Cam& c) { return noGil([&c] { return c.recordingFile(); }); })
        .def("frames_written", [](Cam& c) -> uint64_t {
                auto r = c.ring();
                return r ? r->framesWritten() : 0; })
        .def("frames_rejected", [](Cam& c) { return noGil([&c] { return c.framesRejected(); }); })
        .def("stream_stats", [](Cam& c) {
                uint64_t saved = 0, dropped = 0;
                bool error = false;
                noGil([&] { c.streamStats(saved, dropped, error); });
                return py::make_tuple(saved, dropped, error); },
            "tuple[int, int, bool]: (frames saved, frames dropped, write error) of the disk stream.");
}

} // namespace

PYBIND11_MODULE(_hik, m)
{
    m.doc() = "Low-level bindings of the uc2_cam_py camera core (use uc2_cam_py.create_camera).";
    m.attr("__version__") = hik::version();   // from the file VERSION, compiled in

    // Without the MVS SDK the package offers only the simulated camera: the
    // HikRobot functions below then report that instead of failing to load.
    m.attr("HAVE_MVS") = static_cast<bool>(HIK_HAVE_MVS);
    m.attr("MVS_MISSING_REASON") = std::string(HIK_MVS_MISSING_REASON);   // "" with the SDK
    // V4L2 cameras (USB webcams): built wherever linux/videodev2.h is there.
    m.attr("HAVE_V4L2") = static_cast<bool>(HIK_HAVE_V4L2);

    // --- Devices -------------------------------------------------------------
    py::class_<hik::DeviceSummary>(m, "DeviceInfo",
        "Description of one enumerated HikRobot camera (read-only).")
        .def_readonly("transport", &hik::DeviceSummary::transport,
                      "str: Transport layer, 'GigE' or 'USB3'.")
        .def_readonly("model_name", &hik::DeviceSummary::modelName, "str: Camera model name.")
        .def_readonly("serial", &hik::DeviceSummary::serial, "str: Serial number.")
        .def_readonly("user_name", &hik::DeviceSummary::userName,
                      "str: User-defined name (may be empty).")
        .def_readonly("ip", &hik::DeviceSummary::ip, "str: Current IP (GigE only, else empty).")
        .def("__repr__", [](const hik::DeviceSummary& d) {
            std::string r = "<DeviceInfo " + d.transport + " " + d.modelName + " SN=" + d.serial;
            if (!d.ip.empty())
            {
                r += " IP=" + d.ip;
            }
            return r + ">";
        });

    m.def("list_devices",
          [](const std::string& connection_type) {
              std::vector<hik::DeviceSummary> out;
#if HIK_HAVE_MVS
              std::vector<hik::DeviceInfo> all;
              {
                  py::gil_scoped_release release;
                  all = hik::listDevices();
              }
              for (const hik::DeviceInfo& d : all)
              {
                  if (connection_type.empty() || d.transport == connection_type)
                  {
                      out.push_back(d);   // the description, without the SDK's descriptor
                  }
              }
#else
              (void)connection_type;
#endif
              return out;
          },
          py::arg("connection_type") = std::string(),
          "Enumerate the connected HikRobot cameras.\n\n"
          "Args:\n"
          "    connection_type (str): 'USB3', 'GigE' or '' for both (default).\n\n"
          "Returns:\n"
          "    list[DeviceInfo]: One entry per camera, in enumeration order. Always empty\n"
          "    in a build without the MVS SDK.");

    m.def("initialize",
          []() {
#if HIK_HAVE_MVS
              return hik::MvsCamera::initSdk();
#else
              return false;
#endif
          },
          "Initialise the MVS SDK (done automatically on import).\n\n"
          "Returns:\n"
          "    bool: True on success; always False without the MVS SDK.");
    m.def("finalize",
          []() {
#if HIK_HAVE_MVS
              hik::MvsCamera::finalizeSdk();
#endif
          },
          "Release the explicit SDK reference taken by initialize().");
    m.def("sdk_path",
          []() {
#if HIK_HAVE_MVS
              return hik::MvsCamera::sdkPath();
#else
              return std::string();
#endif
          },
          "str: Root of the MVS SDK this process loaded (diagnostics); '' without it.");

    m.def("run_connection_test",
          [](int index, long frames, const std::string& snapshot, bool display) -> int {
#if HIK_HAVE_MVS
              hik::CaptureOptions opts;
              opts.index    = index;
              opts.frames   = frames;
              opts.snapshot = snapshot;
              opts.display  = display;
              py::gil_scoped_release release;
              return hik::runCapture(opts);
#else
              (void)index; (void)frames; (void)snapshot; (void)display;
              throw std::runtime_error(
                  "HikRobot cameras are not available: uc2_cam_py was built without the MVS SDK");
#endif
          },
          py::arg("index") = -1, py::arg("frames") = 0, py::arg("snapshot") = std::string(),
          py::arg("display") = true,
          "Quick connection test: open a HikRobot camera, grab a few frames, optionally\n"
          "show a preview and save a snapshot. A diagnostic tool, not the acquisition API.\n\n"
          "Args:\n"
          "    index (int): Device index, or -1 to prompt on the terminal (default -1).\n"
          "    frames (int): Stop after N frames, 0 = until Enter/window close (default 0).\n"
          "    snapshot (str): Path for the first-frame snapshot; empty to skip.\n"
          "    display (bool): Open a preview window when available (default True).\n\n"
          "Returns:\n"
          "    int: 0 on success, 2 if no camera was found, 1 on other errors.");

    // --- Logging -------------------------------------------------------------
    m.def("_set_log_forwarding",
          [](bool on) {
              LogQueue& q = logQueue();
              if (on)
              {
                  hik::setLogSink(&queueSink, &q);
                  return;
              }
              hik::setLogSink(nullptr, nullptr);
              {
                  std::lock_guard<std::mutex> lk(q.mtx);
                  q.wake = true;
              }
              q.cv.notify_all();
          },
          py::arg("on"),
          "Route C++ log messages into the queue read by _pop_log() (True) or back to stderr.");

    m.def("_pop_log",
          [](unsigned int timeout_ms, size_t max_items) {
              std::vector<LogItem> out;
              {
                  py::gil_scoped_release release;
                  LogQueue& q = logQueue();
                  std::unique_lock<std::mutex> lk(q.mtx);
                  q.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                [&q] { return !q.items.empty() || q.wake; });
                  q.wake = false;
                  while (!q.items.empty() && out.size() < max_items)
                  {
                      out.push_back(std::move(q.items.front()));
                      q.items.pop_front();
                  }
              }
              return out;
          },
          py::arg("timeout_ms") = 200, py::arg("max_items") = 256,
          "Wait up to timeout_ms (without the GIL) for queued C++ log messages.\n\n"
          "Returns:\n"
          "    list[tuple[int, str, int]]: (level, message, source); levels are the logging\n"
          "    values, source is a RemoteCamera's log_source or 0.");

    m.def("_wake_log",
          [] {
              LogQueue& q = logQueue();
              {
                  std::lock_guard<std::mutex> lk(q.mtx);
                  q.wake = true;
              }
              q.cv.notify_all();
          },
          "Release a thread blocked in _pop_log() (used at shutdown).");

    m.def("_log_dropped",
          [] {
              LogQueue& q = logQueue();
              std::lock_guard<std::mutex> lk(q.mtx);
              const uint64_t n = q.dropped;
              q.dropped = 0;
              return n;
          },
          "Number of messages dropped because the queue was full (and reset it).");

    m.def("_set_log_level",
          [](int level) { hik::setLogLevel(static_cast<hik::LogLevel>(level)); },
          py::arg("level"), "Drop C++ messages below this logging level before they are queued.");

    m.def("_emit_log",
          [](int level, const std::string& msg) {
              hik::logMessage(static_cast<hik::LogLevel>(level), msg);
          },
          py::arg("level"), py::arg("message"),
          "Emit a message through the C++ logging path (for tests).");

    m.def("_emit_flush_marker",
          [](const std::string& text) {
              LogQueue& q = logQueue();
              {
                  std::lock_guard<std::mutex> lk(q.mtx);
                  // Past the size limit and the level filter on purpose: a dropped
                  // marker would leave _logging.flush() waiting for nothing. Every
                  // message logged before this call is already queued ahead of it.
                  q.items.emplace_back(static_cast<int>(hik::LogLevel::Error), text, 0);
              }
              q.cv.notify_one();
          },
          py::arg("text"),
          "Queue a flush marker for _logging.flush(); never dropped, even when the queue is full.");

    // --- Images --------------------------------------------------------------
    py::class_<FrameMark> frameMark(m, "FrameMark",
        "Remembers which frame an ImageHandle held, for wait_for_image(). Holds no slot.");

    py::class_<ImageRef>(m, "ImageHandle",
        "One pinned ring-buffer slot. Its `array` is a zero-copy, read-only view;\n"
        "handle and array keep the ring memory alive (even after the camera closed).")
        .def_property_readonly("array", &imageArray,
            "numpy.ndarray: Read-only view of the pixels, (H, W) or (H, W, 3).")
        .def_property_readonly("sequence", [](const ImageRef& r) { return r.img.handle.sequence(); },
            "int: Global frame index within the session.")
        .def_property_readonly("slot", [](const ImageRef& r) { return r.img.handle.slot(); },
            "int: Ring slot the frame occupies.")
        .def_property_readonly("ts_before_ns", [](const ImageRef& r) { return r.img.handle.tsBeforeNs(); },
            "int: Monotonic ns when the frame reached the host.")
        .def_property_readonly("ts_after_ns", [](const ImageRef& r) { return r.img.handle.tsAfterNs(); },
            "int: Monotonic ns when the copy into the slot was complete.")
        .def_property_readonly("nbytes", [](const ImageRef& r) { return r.img.handle.nbytes(); },
            "int: Valid payload bytes.")
        .def_property_readonly("address",
            [](const ImageRef& r) { return reinterpret_cast<std::uintptr_t>(r.img.handle.data()); },
            "int: Address of the slot payload (identical to the array's data pointer).")
        .def_property_readonly("comment",
            [](const ImageRef& r) {
                const hik::UC2_SessionHeader& h = r.img.header;
                return std::string(h.comment, strnlen(h.comment, sizeof(h.comment)));
            },
            "str: Comment of the session the frame belongs to (JSON with the camera settings).")
        .def("mark", [](const ImageRef& r) { return FrameMark(r.img); },
            "FrameMark: Reference to this frame for wait_for_image() that does not hold the slot.")
        .def("still_valid", [](const ImageRef& r) { return r.img.handle.stillValid(); },
            "bool: True if the producer has not recycled the slot since it was read.");
    frameMark.def(py::init([](const ImageRef& r) { return FrameMark(r.img); }), py::arg("image"));
    py::implicitly_convertible<ImageRef, FrameMark>();   // wait_for_image() takes both

    // --- Display conversion ---------------------------------------------------
    m.def("to_rgba", &toRgba, py::arg("src"), py::arg("layout"), py::arg("channel_map"),
          py::arg("out_width"), py::arg("out_height"), py::arg("lo"), py::arg("hi"),
          py::arg("auto_range"), py::arg("kernels") = std::string("auto"),
          "numpy.ndarray: (out_height, out_width, 4) uint8 RGBA image of the C-contiguous\n"
          "(H, W, C) uint8/uint16 array `src` (hik::convertToRgba, without the GIL).\n"
          "layout: 'channels', 'bayer_rg|gr|gb|bg' or 'yuv422_yuyv|uyvy'; channel_map: source\n"
          "channel of R, G, B\n"
          "(-1 = black); lo/hi: mapped to 0/255 unless auto_range; kernels='scalar' forces\n"
          "the scalar kernels (tests, timing). ValueError for an invalid job.");
    m.def("convert_kernels", [] { return std::string(hik::convertKernelName()); },
          "str: Kernel set of to_rgba on this machine: 'sse4.1', 'neon' or 'scalar'.");

    // --- Cameras -------------------------------------------------------------
    py::class_<hik::CameraBase, std::shared_ptr<hik::CameraBase>> cameraBase(m, "CameraBase",
        "Vendor-neutral camera core (abstract). Units: ms, fps, dB, unbinned sensor pixels.");
    bindCameraApi(cameraBase);

#if HIK_HAVE_MVS
    py::class_<hik::HikCamera, hik::CameraBase, std::shared_ptr<hik::HikCamera>>(m, "HikCamera",
        "HikRobot (MVS) camera. Raises ValueError (connection type), IndexError (index)\n"
        "or RuntimeError (no such camera / cannot open). Missing without the MVS SDK.")
        .def(py::init<const std::string&, const std::string&, int>(),
             py::arg("connection_type") = std::string(), py::arg("serial") = std::string(),
             py::arg("index") = -1, py::call_guard<py::gil_scoped_release>());
#endif

    py::class_<hik::SimCamera, hik::CameraBase, std::shared_ptr<hik::SimCamera>>(m, "SimCamera",
        "Simulated camera producing a walking Gaussian spot (for tests without hardware).")
        .def(py::init([](const std::string& serial, const std::string& connection_type,
                         const std::string& pixel_format, uint32_t sensor_width,
                         uint32_t sensor_height, double frame_rate) {
                 hik::SimCamera::Options o;
                 o.serial         = serial;
                 o.connectionType = connection_type;
                 o.pixelFormat    = simPixelFormat(pixel_format);
                 o.sensorWidth    = sensor_width;
                 o.sensorHeight   = sensor_height;
                 o.frameRate      = frame_rate;
                 return std::make_shared<hik::SimCamera>(o);
             }),
             py::arg("serial") = std::string("SIM-0001"), py::arg("connection_type") = std::string("USB3"),
             py::arg("pixel_format") = std::string("Mono16"), py::arg("sensor_width") = 1920,
             py::arg("sensor_height") = 1200, py::arg("frame_rate") = 10.0)
        .def("spot_position", [](const hik::SimCamera& c, uint64_t sequence) {
                 const hik::sim::SpotPosition p = c.spotPositionFor(sequence);
                 return py::make_tuple(p.x, p.y); },
             py::arg("sequence"),
             "tuple[float, float]: Expected spot centre (sensor pixels) of frame `sequence`.")
        .def("exposure_auto", &hik::SimCamera::exposureAuto)
        .def("gain_auto", &hik::SimCamera::gainAuto);

    // --- V4L2 cameras (USB webcams) -------------------------------------------
    py::class_<hik::v4l2::DeviceInfo>(m, "V4l2DeviceInfo",
        "Description of one V4L2 camera that can be opened (read-only).")
        .def_readonly("path", &hik::v4l2::DeviceInfo::path,
                      "str: Stable name /dev/v4l/by-id/... if there is one, else the node.")
        .def_readonly("node", &hik::v4l2::DeviceInfo::node, "str: /dev/videoN (changes on replugging).")
        .def_readonly("model", &hik::v4l2::DeviceInfo::model, "str: USB product name, else the card name.")
        .def_readonly("card", &hik::v4l2::DeviceInfo::card, "str: Name the driver reports.")
        .def_readonly("driver", &hik::v4l2::DeviceInfo::driver, "str: Kernel driver, e.g. 'uvcvideo'.")
        .def_readonly("bus_info", &hik::v4l2::DeviceInfo::busInfo, "str: Bus position, e.g. 'usb-0000:06:00.4-2'.")
        .def_readonly("serial", &hik::v4l2::DeviceInfo::serial, "str: USB serial number (may be empty).")
        .def_readonly("usb_id", &hik::v4l2::DeviceInfo::usbId, "str: USB vendor:product, e.g. '0bda:5858'.")
        .def_readonly("connection_type", &hik::v4l2::DeviceInfo::connectionType,
                      "str: 'USB3', 'USB2' or '' (not USB).")
        .def("__repr__", [](const hik::v4l2::DeviceInfo& d) {
            return "<V4l2DeviceInfo " + d.model + " SN=" + d.serial + " " + d.connectionType + " " + d.path + ">";
        });

    m.def("list_v4l2_devices",
          []() {
              std::vector<hik::v4l2::DeviceInfo> out;
#if HIK_HAVE_V4L2
              py::gil_scoped_release release;
              out = hik::v4l2::listDevices(true);
#endif
              return out;
          },
          "Enumerate the V4L2 cameras on USB that deliver a format that can be stored raw.\n\n"
          "Returns:\n"
          "    list[V4l2DeviceInfo]: One entry per camera, in node order. Always empty in a\n"
          "    build without V4L2.");

#if HIK_HAVE_V4L2
    py::class_<hik::V4l2Camera, hik::CameraBase, std::shared_ptr<hik::V4l2Camera>>(m, "V4l2Camera",
        "V4L2 camera (USB webcam), images stored raw. Raises ValueError (options), IndexError\n"
        "(index) or RuntimeError (no such camera / cannot open). Missing without V4L2.")
        .def(py::init([](const std::string& device, const std::string& connection_type, const std::string& serial,
                         int index, const std::string& pixel_format, uint32_t width, uint32_t height,
                         double frame_rate) {
                 hik::V4l2Camera::Options o;
                 o.device         = device;
                 o.connectionType = connection_type;
                 o.serial         = serial;
                 o.index          = index;
                 o.pixelFormat    = pixel_format;
                 o.width          = width;
                 o.height         = height;
                 o.frameRate      = frame_rate;
                 py::gil_scoped_release release;
                 return std::make_shared<hik::V4l2Camera>(o);
             }),
             py::arg("device") = std::string(), py::arg("connection_type") = std::string(),
             py::arg("serial") = std::string(), py::arg("index") = -1, py::arg("pixel_format") = std::string(),
             py::arg("width") = 0, py::arg("height") = 0, py::arg("frame_rate") = 0.0)
        .def_property_readonly("device_path", &hik::V4l2Camera::devicePath,
            "str: The path the camera was opened by.")
        .def("frames_lost_at_device", &hik::V4l2Camera::framesLostAtDevice,
            "int: Frames the device dropped since the last start (gaps in its sequence counter).");
#endif

    py::class_<hik::RemoteCamera, std::shared_ptr<hik::RemoteCamera>> remote(m, "RemoteCamera",
        "Camera in its own process (uc2_cam_worker): the same calls as CameraBase, frames read\n"
        "zero-copy from the shared ring buffer. Raises like HikCamera/SimCamera when opening\n"
        "fails, RuntimeError also if the camera process cannot be started.");
    remote.def(py::init([](const std::string& worker_path, const std::string& vendor,
                           const std::string& connection_type, const std::string& serial, int index,
                           const std::map<std::string, std::string>& options) {
                 hik::RemoteCamera::Options opts(options.begin(), options.end());
                 py::gil_scoped_release release;
                 return std::make_shared<hik::RemoteCamera>(worker_path, vendor, connection_type,
                                                            serial, index, opts);
             }),
             py::arg("worker_path"), py::arg("vendor"), py::arg("connection_type") = std::string(),
             py::arg("serial") = std::string(), py::arg("index") = -1,
             py::arg("options") = std::map<std::string, std::string>());
    bindCameraApi(remote);
    remote
        .def_property_readonly("pid", [](const hik::RemoteCamera& c) { return static_cast<int64_t>(c.pid()); },
            "int: Process id of the camera process.")
        .def_property_readonly("is_lost", &hik::RemoteCamera::isLost,
            "bool: True once the camera process died or stopped answering.")
        .def_property_readonly("log_source", &hik::RemoteCamera::logSource,
            "int: Source tag of this camera's log messages (third field of _pop_log()).")
        .def("spot_position", [](hik::RemoteCamera& c, uint64_t sequence) -> py::object {
                 double x = 0, y = 0;
                 if (!noGil([&] { return c.spotPositionFor(sequence, x, y); })) { return py::none(); }
                 return py::make_tuple(x, y); },
             py::arg("sequence"),
             "tuple[float, float]: Expected spot centre of frame `sequence` (Simulated only).")
        .def("exposure_auto", &hik::RemoteCamera::exposureAuto, py::call_guard<py::gil_scoped_release>())
        .def("gain_auto", &hik::RemoteCamera::gainAuto, py::call_guard<py::gil_scoped_release>());

    // --- Preview window -------------------------------------------------------
    py::class_<hik::ImageWindow>(m, "ImageWindow",
        "Minimal X11 window that shows 8-bit grey images (see uc2_cam_py.preview).")
        .def(py::init<unsigned int, unsigned int, const std::string&>(),
             py::arg("width"), py::arg("height"), py::arg("title"))
        .def_property_readonly("is_valid", &hik::ImageWindow::isValid)
        .def_property_readonly("close_requested", &hik::ImageWindow::closeRequested)
        .def("pump_events", &hik::ImageWindow::pumpEvents,
             "bool: Process window events; False once the window was closed.")
        .def("show_gray8",
             [](hik::ImageWindow& w, py::array_t<uint8_t, py::array::c_style | py::array::forcecast> img) {
                 if (img.ndim() != 2)
                 {
                     throw std::invalid_argument("show_gray8 expects a 2-D uint8 array");
                 }
                 return w.showGray8(img.data(), static_cast<unsigned int>(img.shape(1)),
                                    static_cast<unsigned int>(img.shape(0)));
             },
             py::arg("image"), "bool: Draw a (H, W) uint8 image at the top-left corner.")
        .def_static("display_supported", &hik::ImageWindow::displaySupported);
}
