#include "V4l2Camera.h"

#include "hikLog.h"

#include <linux/videodev2.h>

#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace hik {

namespace {

/// Stream buffers: at 60 images/s about 60 ms the host may fall behind (e.g.
/// under the wait policy) before the driver drops frames.
const uint32_t kBuffers = 4;
const int64_t  kLostLogIntervalNs = 5000000000ll;

std::string realPath(const std::string& path)
{
    char buf[PATH_MAX];
    return ::realpath(path.c_str(), buf) != nullptr ? std::string(buf) : std::string();
}

std::string baseName(const std::string& path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

double nearestRate(const std::vector<double>& rates, double want)
{
    double best = rates.front();
    for (double r : rates)
    {
        if (std::fabs(r - want) < std::fabs(best - want))
        {
            best = r;
        }
    }
    return best;
}

std::string rateText(double fps)
{
    std::ostringstream os;
    os << fps;
    return os.str();
}

bool storable(const v4l2::Format& f)
{
    return !f.compressed && v4l2::pfncFromFourcc(f.fourcc) != 0 && !f.sizes.empty();
}

std::string sizeList(const v4l2::Format& f)
{
    std::string s;
    for (const v4l2::FrameSize& z : f.sizes)
    {
        s += (s.empty() ? "" : ", ") + std::to_string(z.width) + "x" + std::to_string(z.height);
    }
    return s;
}

} // namespace

const char* const V4l2Camera::kVendor = "V4L2";

// ---------------------------------------------------------------------------
// Opening
// ---------------------------------------------------------------------------

V4l2Camera::Opened V4l2Camera::openDevice(const Options& opt)
{
    if (!opt.connectionType.empty() && opt.connectionType != "USB3" && opt.connectionType != "USB2")
    {
        throw std::invalid_argument("V4l2Camera: connection type must be 'USB3', 'USB2' or empty, got '"
                                    + opt.connectionType + "'");
    }
    Opened o;
    if (!opt.device.empty())
    {
        if (!opt.serial.empty() || opt.index >= 0)
        {
            throw std::invalid_argument("V4l2Camera: give the device, a serial number or an index, not several");
        }
        o.info.path = opt.device;
        // Who it is, and its index among the cameras found (for CameraBase::index()),
        // if it is one of the USB cameras; otherwise at least what sysfs tells.
        const std::string target = realPath(opt.device);
        const std::vector<v4l2::DeviceInfo> listed = v4l2::listDevices(true);
        for (size_t i = 0; i < listed.size() && o.index < 0; ++i)
        {
            if (!target.empty() && realPath(listed[i].node) == target)
            {
                o.info      = listed[i];
                o.info.path = opt.device;   // keep the name it was opened by
                o.index     = static_cast<int>(i);
            }
        }
        for (const v4l2::NodeEntry& e : o.index < 0 ? v4l2::scanNodes() : std::vector<v4l2::NodeEntry>())
        {
            if (!target.empty() && realPath(e.node) == target)
            {
                o.info.node           = e.node;
                o.info.model          = e.product;
                o.info.serial         = e.serial;
                o.info.usbId          = e.usbId;
                o.info.connectionType = e.connectionType;
                break;
            }
        }
    }
    else
    {
        std::vector<v4l2::DeviceInfo> found;
        for (const v4l2::DeviceInfo& d : v4l2::listDevices(true))
        {
            if (opt.connectionType.empty() || d.connectionType == opt.connectionType)
            {
                found.push_back(d);
            }
        }
        const std::string what = opt.connectionType.empty() ? "USB" : opt.connectionType;
        if (!opt.serial.empty())
        {
            std::vector<int> hits;
            for (size_t i = 0; i < found.size(); ++i)
            {
                if (found[i].serial == opt.serial)
                {
                    hits.push_back(static_cast<int>(i));
                }
            }
            if (hits.empty())
            {
                throw std::runtime_error("V4l2Camera: no " + what + " camera with serial number '" + opt.serial
                                         + "' found");
            }
            if (hits.size() > 1)
            {
                throw std::invalid_argument(
                    "V4l2Camera: serial number '" + opt.serial + "' is not unique (" + std::to_string(hits.size())
                    + " cameras have it; cheap cameras often share one) - open the camera by its device, e.g. "
                    + found[static_cast<size_t>(hits.front())].path);
            }
            o.index = hits.front();
        }
        else if (opt.index >= 0)
        {
            if (static_cast<size_t>(opt.index) >= found.size())
            {
                throw std::out_of_range("V4l2Camera: index " + std::to_string(opt.index) + " out of range ("
                                        + std::to_string(found.size()) + " " + what + " camera(s))");
            }
            o.index = opt.index;
        }
        else
        {
            if (found.empty())
            {
                throw std::runtime_error("V4l2Camera: no " + what + " camera found");
            }
            o.index = 0;
        }
        o.info = found[static_cast<size_t>(o.index)];
    }

    o.dev = std::unique_ptr<v4l2::Device>(new v4l2::Device());
    std::string err;
    if (!o.dev->open(o.info.path, &err))
    {
        throw std::runtime_error("V4l2Camera: " + err);
    }
    o.info.card    = o.dev->card();
    o.info.driver  = o.dev->driver();
    o.info.busInfo = o.dev->busInfo();
    if (o.info.model.empty())
    {
        o.info.model = o.dev->card();
    }
    if (o.info.node.empty())
    {
        o.info.node = realPath(o.info.path);
    }

    // Pixel format: the requested one, else the first that can be stored raw.
    const std::vector<v4l2::Format> formats = o.dev->formats();
    std::string offered;
    for (const v4l2::Format& f : formats)
    {
        if (storable(f))
        {
            offered += (offered.empty() ? "" : ", ") + v4l2::fourccName(f.fourcc);
        }
    }
    const v4l2::Format* fmt = nullptr;
    if (!opt.pixelFormat.empty())
    {
        const uint32_t code = v4l2::fourcc(opt.pixelFormat);
        for (const v4l2::Format& f : formats)
        {
            if (f.fourcc == code)
            {
                fmt = &f;
            }
        }
        if (fmt == nullptr)
        {
            throw std::invalid_argument("V4l2Camera: " + o.info.path + " offers no " + opt.pixelFormat
                                        + "; raw formats: " + (offered.empty() ? "none" : offered));
        }
        if (!storable(*fmt))
        {
            throw std::invalid_argument("V4l2Camera: " + opt.pixelFormat
                                        + " is compressed or cannot be stored raw; raw formats: "
                                        + (offered.empty() ? "none" : offered));
        }
    }
    else
    {
        for (const v4l2::Format& f : formats)
        {
            if (fmt == nullptr && storable(f))
            {
                fmt = &f;
            }
        }
        if (fmt == nullptr)
        {
            throw std::runtime_error("V4l2Camera: " + o.info.path
                                     + " offers no format that can be stored raw (only compressed ones such as MJPG)");
        }
    }

    // Size: the requested one, else the largest.
    const v4l2::FrameSize* size = nullptr;
    if (opt.width == 0 && opt.height == 0)
    {
        for (const v4l2::FrameSize& z : fmt->sizes)
        {
            if (size == nullptr || uint64_t(z.width) * z.height > uint64_t(size->width) * size->height)
            {
                size = &z;
            }
        }
    }
    else if (opt.width == 0 || opt.height == 0)
    {
        throw std::invalid_argument("V4l2Camera: give width and height together");
    }
    else
    {
        for (const v4l2::FrameSize& z : fmt->sizes)
        {
            if (z.width == opt.width && z.height == opt.height)
            {
                size = &z;
            }
        }
        if (size == nullptr)
        {
            throw std::invalid_argument("V4l2Camera: " + v4l2::fourccName(fmt->fourcc) + " comes in "
                                        + sizeList(*fmt) + ", not " + std::to_string(opt.width) + "x"
                                        + std::to_string(opt.height));
        }
    }

    o.pfnc = v4l2::pfncFromFourcc(fmt->fourcc);
    const PixelLayout lay = pixelLayout(o.pfnc);
    const uint32_t bpp = lay.channels * itemSize(lay.depth);
    if (!o.dev->setFormat(fmt->fourcc, size->width, size->height, bpp, &err))
    {
        throw std::runtime_error("V4l2Camera: " + err);
    }
    o.frameBytes = static_cast<uint64_t>(size->width) * size->height * bpp;
    o.rates      = size->rates;
    if (!o.rates.empty())
    {
        const double want = opt.frameRate > 0.0 ? opt.frameRate : o.rates.front();
        double applied    = nearestRate(o.rates, want);
        if (!o.dev->setFrameRate(applied, applied, &err))
        {
            WARN("V4l2Camera: " + err);
        }
        o.rate = applied;
    }
    else if (opt.frameRate > 0.0)
    {
        WARN("V4l2Camera: " + o.info.path + " names no frame rates; the requested rate is ignored");
    }
    return o;
}

V4l2Camera::V4l2Camera(const Options& opt)
    : V4l2Camera(openDevice(opt))
{
}

V4l2Camera::V4l2Camera(Opened&& o)
    : CameraBase(kVendor, o.info.model, o.info.serial.empty() ? baseName(o.info.node) : o.info.serial,
                 o.info.connectionType, o.index)
    , m_dev(std::move(o.dev))
    , m_path(o.info.path)
    , m_pfnc(o.pfnc)
    , m_frameBytes(o.frameBytes)
    , m_width(m_dev->width())
    , m_height(m_dev->height())
    , m_rates(std::move(o.rates))
{
    m_stopFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_stopFd < 0)
    {
        throw std::runtime_error(std::string("V4l2Camera: eventfd failed: ") + std::strerror(errno));
    }
    std::string where = m_path;
    if (!o.info.node.empty() && o.info.node != m_path)
    {
        where += " (" + o.info.node + ")";
    }
    INFO("V4l2Camera: " + model() + " (serial " + (o.info.serial.empty() ? "-" : o.info.serial)
         + (connectionType().empty() ? "" : ", " + connectionType()) + ") at " + where + ": "
         + v4l2::fourccName(m_dev->fourccCode()) + " " + std::to_string(m_width) + "x"
         + std::to_string(m_height) + (o.rate > 0.0 ? ", " + rateText(o.rate) + " images/s" : std::string()));
}

V4l2Camera::~V4l2Camera()
{
    close();
    if (m_stopFd >= 0)
    {
        ::close(m_stopFd);
    }
}

// ---------------------------------------------------------------------------
// Exposure, frame rate, geometry
// ---------------------------------------------------------------------------

bool V4l2Camera::canSetExposure()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    v4l2::Control c;
    return m_dev->isOpen() && m_dev->queryControl(V4L2_CID_EXPOSURE_ABSOLUTE, c);
}

ValueRange V4l2Camera::exposureRangeMs()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    v4l2::Control c;
    if (!m_dev->isOpen() || !m_dev->queryControl(V4L2_CID_EXPOSURE_ABSOLUTE, c))
    {
        return ValueRange();
    }
    ValueRange r;
    r.valid = true;
    r.min   = c.minimum * 0.1;   // the control counts 100 us
    r.max   = c.maximum * 0.1;
    return r;
}

bool V4l2Camera::getExposureMs(double& ms)
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    int32_t v = 0;
    if (!m_dev->isOpen() || !m_dev->getControl(V4L2_CID_EXPOSURE_ABSOLUTE, v))
    {
        return false;
    }
    ms = v * 0.1;
    return true;
}

bool V4l2Camera::setExposureMs(double ms)
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    v4l2::Control c;
    if (!m_dev->isOpen() || !m_dev->queryControl(V4L2_CID_EXPOSURE_ABSOLUTE, c) || !std::isfinite(ms))
    {
        return false;
    }
    std::string err;
    v4l2::Control mode;
    int32_t current = 0;
    if (m_dev->queryControl(V4L2_CID_EXPOSURE_AUTO, mode) && m_dev->getControl(V4L2_CID_EXPOSURE_AUTO, current)
        && current != V4L2_EXPOSURE_MANUAL && !m_dev->setControl(V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_MANUAL, &err))
    {
        WARN("V4l2Camera: cannot switch the exposure to manual: " + err);
        return false;
    }
    const double  units = std::max(-1e9, std::min(1e9, ms * 10.0));
    const int64_t value = nearestOnGrid(static_cast<int64_t>(std::llround(units)), c.minimum, c.maximum,
                                        std::max<int32_t>(1, c.step));
    if (!m_dev->setControl(V4L2_CID_EXPOSURE_ABSOLUTE, static_cast<int32_t>(value), &err))
    {
        WARN("V4l2Camera: " + err);
        return false;
    }
    return true;
}

bool V4l2Camera::setExposureAuto()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    v4l2::Control mode;
    if (!m_dev->isOpen() || !m_dev->queryControl(V4L2_CID_EXPOSURE_AUTO, mode))
    {
        return false;
    }
    // Aperture priority: the camera regulates the exposure time and keeps the
    // frame rate; plain "auto" (which may also touch the iris) as the fallback.
    for (const int32_t wanted : { static_cast<int32_t>(V4L2_EXPOSURE_APERTURE_PRIORITY),
                                  static_cast<int32_t>(V4L2_EXPOSURE_AUTO) })
    {
        for (const auto& item : mode.menu)
        {
            if (item.first == wanted)
            {
                std::string err;
                if (m_dev->setControl(V4L2_CID_EXPOSURE_AUTO, wanted, &err))
                {
                    return true;
                }
                WARN("V4l2Camera: " + err);
                return false;
            }
        }
    }
    return false;
}

bool V4l2Camera::canSetFrameRate()
{
    return m_rates.size() > 1;   // one rate only (many webcams at a size): nothing to choose
}

ValueRange V4l2Camera::frameRateRange()
{
    if (m_rates.size() < 2)
    {
        return ValueRange();
    }
    ValueRange r;
    r.valid = true;
    r.min   = m_rates.back();
    r.max   = m_rates.front();
    return r;
}

bool V4l2Camera::getFrameRate(double& fps)
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    return m_dev->isOpen() && m_dev->getFrameRate(fps);
}

bool V4l2Camera::setFrameRate(double fps)
{
    if (m_rates.empty() || !(fps > 0.0) || !std::isfinite(fps))
    {
        return false;
    }
    std::lock_guard<std::mutex> lk(m_devMtx);
    return applyFrameRateLocked(nearestRate(m_rates, fps));
}

bool V4l2Camera::disableFrameRateLimit()
{
    if (m_rates.empty())
    {
        return false;
    }
    std::lock_guard<std::mutex> lk(m_devMtx);
    return applyFrameRateLocked(m_rates.front());
}

bool V4l2Camera::applyFrameRateLocked(double fps)
{
    if (!m_dev->isOpen())
    {
        return false;
    }
    double current = 0.0;
    if (m_dev->getFrameRate(current) && std::fabs(current - fps) <= 1e-6 * fps)
    {
        return true;
    }
    // UVC takes a new frame interval only while not streaming: restart the
    // stream around it. The ring session goes on; there is a short gap.
    const bool streaming = m_dev->isStreaming();
    if (streaming)
    {
        stopThreadLocked();
        m_dev->stopStreaming();
    }
    std::string err;
    double applied = fps;
    const bool ok = m_dev->setFrameRate(fps, applied, &err);
    if (!ok)
    {
        WARN("V4l2Camera: " + err);
    }
    if (streaming)
    {
        std::string err2;
        if (!m_dev->startStreaming(kBuffers, &err2))
        {
            reportDeviceLost("restarting the stream for the new frame rate failed: " + err2);
            return false;
        }
        startThreadLocked();
        DBG("V4l2Camera: stream restarted at " + rateText(applied) + " images/s");
    }
    return ok;
}

bool V4l2Camera::getRoi(SensorRoi& roi)
{
    roi.x      = 0;
    roi.y      = 0;
    roi.width  = m_width;
    roi.height = m_height;
    return true;
}

bool V4l2Camera::getSensorSize(int64_t& width, int64_t& height)
{
    width  = m_width;
    height = m_height;
    return true;
}

bool V4l2Camera::getImageSize(int64_t& width, int64_t& height)
{
    width  = m_width;
    height = m_height;
    return true;
}

bool V4l2Camera::doSetBinning(uint32_t factor)
{
    if (factor == 1)
    {
        return true;
    }
    WARN("V4l2Camera: binning is not available");
    return false;
}

bool V4l2Camera::doSetRoi(const SensorRoi& roi)
{
    if (roi.x == 0 && roi.y == 0 && roi.width == m_width && roi.height == m_height)
    {
        return true;
    }
    WARN("V4l2Camera: no ROI - choose the size when opening the camera (width, height)");
    return false;
}

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------

bool V4l2Camera::doStartStream()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    stopThreadLocked();   // one that ended by itself after the device was lost
    m_lost.store(0);
    m_lostUnlogged = 0;
    m_lostLogged   = false;
    std::string err;
    if (!m_dev->isOpen())
    {
        ERR("V4l2Camera: the device is closed");
        return false;
    }
    if (!m_dev->startStreaming(kBuffers, &err))
    {
        ERR("V4l2Camera: " + err);
        return false;
    }
    startThreadLocked();
    return true;
}

void V4l2Camera::doStopStream()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    stopThreadLocked();
    m_dev->stopStreaming();
    logLostSummary();
}

void V4l2Camera::doClose()
{
    std::lock_guard<std::mutex> lk(m_devMtx);
    stopThreadLocked();
    m_dev->close();
}

void V4l2Camera::startThreadLocked()
{
    uint64_t v = 0;
    while (::read(m_stopFd, &v, sizeof(v)) > 0)
    {
        // drain an old stop request
    }
    m_haveSeq = false;   // the driver counts from 0 again after STREAMON
    m_thread  = std::thread(&V4l2Camera::run, this);
}

void V4l2Camera::stopThreadLocked()
{
    if (!m_thread.joinable())
    {
        return;
    }
    const uint64_t one = 1;
    if (::write(m_stopFd, &one, sizeof(one)) != static_cast<ssize_t>(sizeof(one)))
    {
        ERR("V4l2Camera: cannot signal the delivery thread to stop");
    }
    m_thread.join();
}

void V4l2Camera::run()
{
    for (;;)
    {
        v4l2::Device::Frame f;
        std::string err;
        const v4l2::Device::Wait w = m_dev->waitFrame(m_stopFd, f, &err);
        if (w == v4l2::Device::Wait::Stopped)
        {
            return;
        }
        if (w == v4l2::Device::Wait::Error)
        {
            reportDeviceLost(err);
            return;
        }
        noteSequence(f.sequence);
        if ((f.flags & V4L2_BUF_FLAG_ERROR) != 0 || f.bytesUsed < m_frameBytes)
        {
            countRejected();   // broken or short (typically the first frame after the start)
        }
        else
        {
            deliverFrame(f.data, m_frameBytes);   // the one copy
        }
        if (!m_dev->requeue(f, &err))
        {
            reportDeviceLost(err);
            return;
        }
    }
}

void V4l2Camera::noteSequence(uint32_t sequence)
{
    const uint64_t gap = m_haveSeq ? v4l2::framesDroppedBetween(m_lastSeq, sequence) : 0;
    if (gap != 0)
    {
        m_lost.fetch_add(gap);
        m_lostUnlogged += gap;
        const int64_t now = monotonicNs();
        if (!m_lostLogged)
        {
            WARN("V4l2Camera: the camera dropped " + std::to_string(gap) + " frame(s) before frame "
                 + std::to_string(sequence) + ": the host did not take them in time (wait policy, a held "
                 "image, a busy system); further losses are summarised every 5 s");
            m_lostLogged    = true;
            m_lostUnlogged  = 0;
            m_lastLostLogNs = now;
        }
        else if (now - m_lastLostLogNs >= kLostLogIntervalNs)
        {
            WARN("V4l2Camera: the camera dropped " + std::to_string(m_lostUnlogged) + " more frame(s) ("
                 + std::to_string(m_lost.load()) + " since the start)");
            m_lostUnlogged  = 0;
            m_lastLostLogNs = now;
        }
    }
    m_lastSeq = sequence;
    m_haveSeq = true;
}

void V4l2Camera::logLostSummary()
{
    const uint64_t lost = m_lost.load();
    if (lost != 0)
    {
        WARN("V4l2Camera: the camera dropped " + std::to_string(lost) + " frame(s) in this acquisition"
             + (m_lostUnlogged != 0 ? " (" + std::to_string(m_lostUnlogged) + " since the last report)"
                                    : std::string()));
    }
    m_lostUnlogged = 0;
}

} // namespace hik
