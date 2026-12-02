#include "V4l2Device.h"

#include "CameraBase.h"

#include <linux/videodev2.h>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>

namespace hik {
namespace v4l2 {

namespace {

int xioctl(int fd, unsigned long request, void* arg)
{
    int r = 0;
    do
    {
        r = ::ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

// strerror_r comes as the XSI (int) or the GNU (char*) variant; take either.
inline const char* pickMessage(int /*xsi*/, const char* buf) { return buf; }
inline const char* pickMessage(const char* gnu, const char* /*buf*/) { return gnu; }

std::string errnoText(int e)
{
    char buf[256] = { 0 };
    return pickMessage(::strerror_r(e, buf, sizeof(buf)), buf);
}

/// "<what>: <errno text>", with what to do for the errors a user can fix.
std::string explain(int e, const std::string& what)
{
    std::string s = what + ": " + errnoText(e);
    switch (e)
    {
    case EACCES:
    case EPERM:
        s += " - add the user to the group 'video' (then log in again)";
        break;
    case EBUSY:
        s += " - another program is using the camera";
        break;
    case ENOSPC:
        s += " - not enough USB bandwidth: use a USB 3 port, a smaller size or a lower frame rate";
        break;
    case ENODEV:
    case ENXIO:
    case EIO:
        s += " - the camera is gone (unplugged?)";
        break;
    default:
        break;
    }
    return s;
}

void setError(std::string* error, const std::string& text)
{
    if (error != nullptr)
    {
        *error = text;
    }
}

std::string hex32(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08x", v);
    return b;
}

std::string fromC(const uint8_t* s, size_t n)
{
    const char* c = reinterpret_cast<const char*>(s);
    return std::string(c, ::strnlen(c, n));
}

std::string realPath(const std::string& path)
{
    char buf[PATH_MAX];
    return ::realpath(path.c_str(), buf) != nullptr ? std::string(buf) : std::string();
}

std::string readLine(const std::string& path)
{
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' '))
    {
        line.pop_back();
    }
    return line;
}

bool isFile(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::vector<std::string> listDir(const std::string& dir)
{
    std::vector<std::string> names;
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr)
    {
        return names;
    }
    while (dirent* e = ::readdir(d))
    {
        const std::string n = e->d_name;
        if (n != "." && n != "..")
        {
            names.push_back(n);
        }
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    return names;
}

/// Number N of "videoN", or -1 for any other name.
long videoNumber(const std::string& name)
{
    if (name.size() <= 5 || name.compare(0, 5, "video") != 0)
    {
        return -1;
    }
    long n = 0;
    for (size_t i = 5; i < name.size(); ++i)
    {
        if (name[i] < '0' || name[i] > '9')
        {
            return -1;
        }
        n = n * 10 + (name[i] - '0');
    }
    return n;
}

void addRate(std::vector<double>& rates, double r)
{
    if (!(r > 0.0) || !std::isfinite(r))
    {
        return;
    }
    for (double have : rates)
    {
        if (std::fabs(have - r) < 1e-6 * r)
        {
            return;
        }
    }
    rates.push_back(r);
}

} // namespace

// ---------------------------------------------------------------------------
// Pixel formats
// ---------------------------------------------------------------------------

uint32_t fourcc(const std::string& name)
{
    std::string s = name.substr(0, 4);
    s.resize(4, ' ');
    return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) | (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 8)
           | (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 16)
           | (static_cast<uint32_t>(static_cast<uint8_t>(s[3])) << 24);
}

std::string fourccName(uint32_t code)
{
    std::string s;
    for (int i = 0; i < 4; ++i)
    {
        const char c = static_cast<char>((code >> (8 * i)) & 0xFF);
        s += (c >= 32 && c < 127) ? c : '?';
    }
    while (!s.empty() && s.back() == ' ')
    {
        s.pop_back();
    }
    return s;
}

int64_t pfncFromFourcc(uint32_t code)
{
    switch (code)
    {
    case V4L2_PIX_FMT_YUYV:    return pfnc::YUV422_8;
    case V4L2_PIX_FMT_UYVY:    return pfnc::YUV422_8_UYVY;
    case V4L2_PIX_FMT_GREY:    return pfnc::Mono8;
    case V4L2_PIX_FMT_Y10:     return pfnc::Mono10;
    case V4L2_PIX_FMT_Y12:     return pfnc::Mono12;
    case V4L2_PIX_FMT_Y16:     return pfnc::Mono16;
    case V4L2_PIX_FMT_RGB24:   return pfnc::RGB8;
    case V4L2_PIX_FMT_BGR24:   return pfnc::BGR8;
    // Bayer: the PFNC codes run GR, RG, GB, BG (see pixelLayout()).
    case V4L2_PIX_FMT_SGRBG8:  return pfnc::BayerGR8;
    case V4L2_PIX_FMT_SRGGB8:  return pfnc::BayerRG8;
    case V4L2_PIX_FMT_SGBRG8:  return pfnc::BayerGB8;
    case V4L2_PIX_FMT_SBGGR8:  return pfnc::BayerBG8;
    case V4L2_PIX_FMT_SGRBG10: return pfnc::BayerGR10;
    case V4L2_PIX_FMT_SRGGB10: return pfnc::BayerGR10 + 1;
    case V4L2_PIX_FMT_SGBRG10: return pfnc::BayerGR10 + 2;
    case V4L2_PIX_FMT_SBGGR10: return pfnc::BayerBG10;
    case V4L2_PIX_FMT_SGRBG12: return pfnc::BayerGR12;
    case V4L2_PIX_FMT_SRGGB12: return pfnc::BayerGR12 + 1;
    case V4L2_PIX_FMT_SGBRG12: return pfnc::BayerGR12 + 2;
    case V4L2_PIX_FMT_SBGGR12: return pfnc::BayerBG12;
    case V4L2_PIX_FMT_SGRBG16: return pfnc::BayerGR16;
    case V4L2_PIX_FMT_SRGGB16: return pfnc::BayerGR16 + 1;
    case V4L2_PIX_FMT_SGBRG16: return pfnc::BayerGR16 + 2;
    case V4L2_PIX_FMT_SBGGR16: return pfnc::BayerBG16;
    default:                   return 0;
    }
}

// ---------------------------------------------------------------------------
// Enumeration
// ---------------------------------------------------------------------------

std::string connectionTypeFromSpeed(const std::string& speedMbit)
{
    char* end = nullptr;
    const double mbit = std::strtod(speedMbit.c_str(), &end);
    if (end == speedMbit.c_str() || !(mbit > 0.0))
    {
        return std::string();
    }
    return mbit >= 5000.0 ? "USB3" : "USB2";
}

uint64_t framesDroppedBetween(uint32_t last, uint32_t next)
{
    return next > last ? static_cast<uint64_t>(next) - last - 1 : 0;
}

std::vector<NodeEntry> scanNodes(const std::string& sysRoot, const std::string& devRoot)
{
    const std::string classDir = sysRoot + "/class/video4linux";
    std::vector<std::pair<long, std::string>> names;
    for (const std::string& n : listDir(classDir))
    {
        const long num = videoNumber(n);
        if (num >= 0)
        {
            names.emplace_back(num, n);
        }
    }
    std::sort(names.begin(), names.end());

    // Stable links: target (resolved) -> link, in name order.
    auto links = [&devRoot](const char* sub) {
        const std::string dir = devRoot + "/v4l/" + sub;
        std::vector<std::pair<std::string, std::string>> out;
        for (const std::string& n : listDir(dir))
        {
            const std::string link   = dir + "/" + n;
            const std::string target = realPath(link);
            if (!target.empty())
            {
                out.emplace_back(target, link);
            }
        }
        return out;
    };
    const auto byId   = links("by-id");
    const auto byPath = links("by-path");
    auto firstFor = [](const std::vector<std::pair<std::string, std::string>>& l, const std::string& target) {
        for (const auto& b : l)
        {
            if (!target.empty() && b.first == target)
            {
                return b.second;
            }
        }
        return std::string();
    };

    std::vector<NodeEntry> out;
    for (const auto& nn : names)
    {
        NodeEntry e;
        e.name = nn.second;
        e.node = devRoot + "/" + nn.second;
        const std::string target = realPath(e.node);
        e.byId   = firstFor(byId, target);
        e.byPath = firstFor(byPath, target);
        // device -> the USB interface (uvcvideo); its parent is the USB device.
        const std::string dev = realPath(classDir + "/" + nn.second + "/device");
        for (const std::string& dir : { dev.empty() ? std::string() : dev.substr(0, dev.rfind('/')), dev })
        {
            if (!dir.empty() && isFile(dir + "/idVendor"))
            {
                e.usbId          = readLine(dir + "/idVendor") + ":" + readLine(dir + "/idProduct");
                e.product        = readLine(dir + "/product");
                e.serial         = readLine(dir + "/serial");
                e.connectionType = connectionTypeFromSpeed(readLine(dir + "/speed"));
                break;
            }
        }
        out.push_back(e);
    }
    return out;
}

std::vector<DeviceInfo> listDevices(bool usbOnly)
{
    std::vector<DeviceInfo> out;
    for (const NodeEntry& e : scanNodes())
    {
        if (usbOnly && e.usbId.empty())
        {
            continue;
        }
        Device d;
        if (!d.open(e.node, nullptr))
        {
            continue;   // a metadata node, no access, gone meanwhile ...
        }
        if (usbOnly && d.busInfo().compare(0, 4, "usb-") != 0)
        {
            continue;
        }
        bool storable = false;
        for (const Format& f : d.formats())
        {
            storable = storable || (!f.compressed && pfncFromFourcc(f.fourcc) != 0 && !f.sizes.empty());
        }
        if (!storable)
        {
            continue;
        }
        DeviceInfo i;
        i.path           = !e.byId.empty() ? e.byId : (!e.byPath.empty() ? e.byPath : e.node);
        i.node           = e.node;
        i.card           = d.card();
        i.model          = e.product.empty() ? d.card() : e.product;
        i.driver         = d.driver();
        i.busInfo        = d.busInfo();
        i.serial         = e.serial;
        i.usbId          = e.usbId;
        i.connectionType = e.connectionType;
        out.push_back(i);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------

Device::~Device()
{
    close();
}

bool Device::open(const std::string& path, std::string* error)
{
    close();
    const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        setError(error, explain(errno, "cannot open " + path));
        return false;
    }
    v4l2_capability cap;
    std::memset(&cap, 0, sizeof(cap));
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0)
    {
        const int e = errno;
        ::close(fd);
        setError(error, path + " is no V4L2 device (" + errnoText(e) + ")");
        return false;
    }
    const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    if ((caps & V4L2_CAP_VIDEO_CAPTURE) == 0 || (caps & V4L2_CAP_STREAMING) == 0
        || (caps & (V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE)) != 0)
    {
        ::close(fd);
        setError(error, path + " delivers no images: it is no streaming capture node "
                        "(e.g. the metadata node of a UVC camera)");
        return false;
    }
    m_fd      = fd;
    m_path    = path;
    m_card    = fromC(cap.card, sizeof(cap.card));
    m_driver  = fromC(cap.driver, sizeof(cap.driver));
    m_busInfo = fromC(cap.bus_info, sizeof(cap.bus_info));

    v4l2_format f;
    std::memset(&f, 0, sizeof(f));
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_G_FMT, &f) == 0)
    {
        m_width     = f.fmt.pix.width;
        m_height    = f.fmt.pix.height;
        m_fourcc    = f.fmt.pix.pixelformat;
        m_sizeImage = f.fmt.pix.sizeimage;
    }
    return true;
}

void Device::close()
{
    if (m_fd < 0)
    {
        return;
    }
    stopStreaming();
    ::close(m_fd);
    m_fd = -1;
}

std::vector<Format> Device::formats() const
{
    std::vector<Format> out;
    for (uint32_t i = 0; m_fd >= 0 && i < 256; ++i)
    {
        v4l2_fmtdesc d;
        std::memset(&d, 0, sizeof(d));
        d.index = i;
        d.type  = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(m_fd, VIDIOC_ENUM_FMT, &d) < 0)
        {
            break;
        }
        Format f;
        f.fourcc      = d.pixelformat;
        f.description = fromC(d.description, sizeof(d.description));
        f.compressed  = (d.flags & V4L2_FMT_FLAG_COMPRESSED) != 0;
        for (uint32_t j = 0; j < 1024; ++j)
        {
            v4l2_frmsizeenum s;
            std::memset(&s, 0, sizeof(s));
            s.index        = j;
            s.pixel_format = d.pixelformat;
            if (xioctl(m_fd, VIDIOC_ENUM_FRAMESIZES, &s) < 0)
            {
                break;
            }
            uint32_t w = 0, h = 0;
            if (s.type == V4L2_FRMSIZE_TYPE_DISCRETE)
            {
                w = s.discrete.width;
                h = s.discrete.height;
            }
            else
            {
                w = s.stepwise.max_width;   // stepwise / continuous: offer the largest
                h = s.stepwise.max_height;
            }
            auto it = std::find_if(f.sizes.begin(), f.sizes.end(),
                                   [w, h](const FrameSize& z) { return z.width == w && z.height == h; });
            if (it == f.sizes.end())
            {
                f.sizes.push_back(FrameSize{ w, h, {} });
                it = f.sizes.end() - 1;
            }
            for (uint32_t k = 0; k < 256; ++k)
            {
                v4l2_frmivalenum iv;
                std::memset(&iv, 0, sizeof(iv));
                iv.index        = k;
                iv.pixel_format = d.pixelformat;
                iv.width        = w;
                iv.height       = h;
                if (xioctl(m_fd, VIDIOC_ENUM_FRAMEINTERVALS, &iv) < 0)
                {
                    break;
                }
                if (iv.type == V4L2_FRMIVAL_TYPE_DISCRETE)
                {
                    if (iv.discrete.numerator != 0)
                    {
                        addRate(it->rates, static_cast<double>(iv.discrete.denominator) / iv.discrete.numerator);
                    }
                }
                else
                {
                    // Stepwise / continuous: the fastest and the slowest rate.
                    if (iv.stepwise.min.numerator != 0)
                    {
                        addRate(it->rates, static_cast<double>(iv.stepwise.min.denominator) / iv.stepwise.min.numerator);
                    }
                    if (iv.stepwise.max.numerator != 0)
                    {
                        addRate(it->rates, static_cast<double>(iv.stepwise.max.denominator) / iv.stepwise.max.numerator);
                    }
                    break;
                }
            }
            std::sort(it->rates.begin(), it->rates.end(), std::greater<double>());
            if (s.type != V4L2_FRMSIZE_TYPE_DISCRETE)
            {
                break;
            }
        }
        out.push_back(f);
    }
    return out;
}

bool Device::setFormat(uint32_t fourccCode, uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                       std::string* error)
{
    v4l2_format f;
    std::memset(&f, 0, sizeof(f));
    f.type                = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width       = width;
    f.fmt.pix.height      = height;
    f.fmt.pix.pixelformat = fourccCode;
    f.fmt.pix.field       = V4L2_FIELD_NONE;
    if (xioctl(m_fd, VIDIOC_S_FMT, &f) < 0)
    {
        setError(error, explain(errno, "cannot set " + fourccName(fourccCode) + " " + std::to_string(width) + "x"
                                           + std::to_string(height) + " on " + m_path));
        return false;
    }
    const v4l2_pix_format& p = f.fmt.pix;
    if (p.width != width || p.height != height || p.pixelformat != fourccCode)
    {
        setError(error, m_path + ": the driver chose " + fourccName(p.pixelformat) + " " + std::to_string(p.width)
                            + "x" + std::to_string(p.height) + " instead of " + fourccName(fourccCode) + " "
                            + std::to_string(width) + "x" + std::to_string(height));
        return false;
    }
    if (p.bytesperline != 0 && p.bytesperline != width * bytesPerPixel)
    {
        setError(error, m_path + ": the rows are padded (" + std::to_string(p.bytesperline) + " bytes instead of "
                            + std::to_string(width * bytesPerPixel) + "), which is not supported");
        return false;
    }
    m_width     = p.width;
    m_height    = p.height;
    m_fourcc    = p.pixelformat;
    m_sizeImage = p.sizeimage;
    return true;
}

bool Device::setFrameRate(double fps, double& applied, std::string* error)
{
    v4l2_streamparm sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_G_PARM, &sp) < 0 || (sp.parm.capture.capability & V4L2_CAP_TIMEPERFRAME) == 0)
    {
        setError(error, m_path + ": the driver cannot set the frame rate");
        return false;
    }
    sp.parm.capture.timeperframe.numerator   = 1000;
    sp.parm.capture.timeperframe.denominator = static_cast<uint32_t>(std::lround(fps * 1000.0));
    if (xioctl(m_fd, VIDIOC_S_PARM, &sp) < 0)
    {
        setError(error, explain(errno, "cannot set the frame rate of " + m_path));
        return false;
    }
    const v4l2_fract& t = sp.parm.capture.timeperframe;
    applied = t.numerator != 0 ? static_cast<double>(t.denominator) / t.numerator : fps;
    return true;
}

bool Device::getFrameRate(double& fps) const
{
    v4l2_streamparm sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_G_PARM, &sp) < 0 || sp.parm.capture.timeperframe.numerator == 0)
    {
        return false;
    }
    fps = static_cast<double>(sp.parm.capture.timeperframe.denominator) / sp.parm.capture.timeperframe.numerator;
    return true;
}

bool Device::queryControl(uint32_t id, Control& out) const
{
    v4l2_queryctrl q;
    std::memset(&q, 0, sizeof(q));
    q.id = id;
    if (xioctl(m_fd, VIDIOC_QUERYCTRL, &q) < 0 || (q.flags & V4L2_CTRL_FLAG_DISABLED) != 0)
    {
        return false;
    }
    out              = Control();
    out.id           = q.id;
    out.name         = fromC(q.name, sizeof(q.name));
    out.type         = q.type;
    out.minimum      = q.minimum;
    out.maximum      = q.maximum;
    out.step         = q.step;
    out.defaultValue = q.default_value;
    out.flags        = q.flags;
    if (q.type == V4L2_CTRL_TYPE_MENU)
    {
        for (int32_t v = q.minimum; v <= q.maximum; ++v)
        {
            v4l2_querymenu m;
            std::memset(&m, 0, sizeof(m));
            m.id    = q.id;
            m.index = static_cast<uint32_t>(v);
            if (xioctl(m_fd, VIDIOC_QUERYMENU, &m) == 0)
            {
                out.menu.emplace_back(v, fromC(m.name, sizeof(m.name)));
            }
        }
    }
    return true;
}

bool Device::getControl(uint32_t id, int32_t& value) const
{
    v4l2_control c;
    std::memset(&c, 0, sizeof(c));
    c.id = id;
    if (xioctl(m_fd, VIDIOC_G_CTRL, &c) < 0)
    {
        return false;
    }
    value = c.value;
    return true;
}

bool Device::setControl(uint32_t id, int32_t value, std::string* error)
{
    v4l2_control c;
    std::memset(&c, 0, sizeof(c));
    c.id    = id;
    c.value = value;
    if (xioctl(m_fd, VIDIOC_S_CTRL, &c) < 0)
    {
        setError(error, explain(errno, "cannot set control " + hex32(id) + " to " + std::to_string(value) + " on "
                                           + m_path));
        return false;
    }
    return true;
}

bool Device::startStreaming(uint32_t buffers, std::string* error)
{
    stopStreaming();
    v4l2_requestbuffers rb;
    std::memset(&rb, 0, sizeof(rb));
    rb.count  = buffers;
    rb.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(m_fd, VIDIOC_REQBUFS, &rb) < 0)
    {
        setError(error, explain(errno, "cannot allocate the stream buffers of " + m_path));
        return false;
    }
    if (rb.count < 2)
    {
        setError(error, m_path + ": the driver gave only " + std::to_string(rb.count) + " stream buffer(s)");
        unmapBuffers();
        return false;
    }
    m_buffers.assign(rb.count, Buffer());
    for (uint32_t i = 0; i < rb.count; ++i)
    {
        v4l2_buffer b;
        std::memset(&b, 0, sizeof(b));
        b.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index  = i;
        if (xioctl(m_fd, VIDIOC_QUERYBUF, &b) < 0)
        {
            setError(error, explain(errno, "cannot query stream buffer " + std::to_string(i) + " of " + m_path));
            unmapBuffers();
            return false;
        }
        void* p = ::mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, b.m.offset);
        if (p == MAP_FAILED)
        {
            setError(error, explain(errno, "cannot map stream buffer " + std::to_string(i) + " of " + m_path));
            unmapBuffers();
            return false;
        }
        m_buffers[i].start  = p;
        m_buffers[i].length = b.length;
        if (xioctl(m_fd, VIDIOC_QBUF, &b) < 0)
        {
            setError(error, explain(errno, "cannot queue stream buffer " + std::to_string(i) + " of " + m_path));
            unmapBuffers();
            return false;
        }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &type) < 0)
    {
        setError(error, explain(errno, "cannot start the stream of " + m_path));
        unmapBuffers();
        return false;
    }
    m_streaming = true;
    return true;
}

void Device::stopStreaming()
{
    if (m_fd < 0)
    {
        return;
    }
    if (m_streaming)
    {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(m_fd, VIDIOC_STREAMOFF, &type);   // also fails harmlessly on a gone device
        m_streaming = false;
    }
    unmapBuffers();
}

void Device::unmapBuffers()
{
    for (Buffer& b : m_buffers)
    {
        if (b.start != nullptr)
        {
            ::munmap(b.start, b.length);
        }
    }
    const bool had = !m_buffers.empty();
    m_buffers.clear();
    if (had && m_fd >= 0)
    {
        v4l2_requestbuffers rb;
        std::memset(&rb, 0, sizeof(rb));
        rb.count  = 0;
        rb.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        rb.memory = V4L2_MEMORY_MMAP;
        xioctl(m_fd, VIDIOC_REQBUFS, &rb);
    }
}

Device::Wait Device::waitFrame(int stopFd, Frame& out, std::string* error)
{
    for (;;)
    {
        pollfd fds[2];
        fds[0].fd      = m_fd;
        fds[0].events  = POLLIN;
        fds[0].revents = 0;
        fds[1].fd      = stopFd;
        fds[1].events  = POLLIN;
        fds[1].revents = 0;
        if (::poll(fds, 2, -1) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setError(error, explain(errno, "waiting for a frame of " + m_path + " failed"));
            return Wait::Error;
        }
        if ((fds[1].revents & POLLIN) != 0)
        {
            return Wait::Stopped;
        }
        if ((fds[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) == 0)
        {
            continue;
        }
        v4l2_buffer b;
        std::memset(&b, 0, sizeof(b));
        b.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(m_fd, VIDIOC_DQBUF, &b) < 0)
        {
            if (errno == EAGAIN && (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) == 0)
            {
                continue;
            }
            // POLLERR with nothing to dequeue: the stream broke down (vb2 reports a gone device so).
            const int e = (errno == EAGAIN) ? EIO : errno;
            setError(error, explain(e, "reading a frame of " + m_path + " failed"));
            return Wait::Error;
        }
        if (b.index >= m_buffers.size())
        {
            setError(error, m_path + ": the driver returned an unknown buffer " + std::to_string(b.index));
            return Wait::Error;
        }
        out.index     = b.index;
        out.data      = m_buffers[b.index].start;
        out.bytesUsed = b.bytesused;
        out.sequence  = b.sequence;
        out.flags     = b.flags;
        return Wait::Frame;
    }
}

bool Device::requeue(const Frame& frame, std::string* error)
{
    v4l2_buffer b;
    std::memset(&b, 0, sizeof(b));
    b.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index  = frame.index;
    if (xioctl(m_fd, VIDIOC_QBUF, &b) < 0)
    {
        setError(error, explain(errno, "cannot give a frame back to " + m_path));
        return false;
    }
    return true;
}

} // namespace v4l2
} // namespace hik
