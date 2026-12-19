#include "ToupcamDevice.h"

#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include "ToupcamError.h"
#include "hikLog.h"
#include "toupcam.h"

namespace hik {

namespace {

const int kNotImplemented = static_cast<int>(0x80004001u);   ///< E_NOTIMPL

HToupcam handleOf(void* h)
{
    return static_cast<HToupcam>(h);
}

/// The SDK logs nothing unless asked; say so once, so that a newer SDK with
/// another default stays quiet as well.
void quietSdkLog()
{
    static std::once_flag once;
    std::call_once(once, [] { Toupcam_log_Level(0); });
}

ToupcamModel modelFrom(const ToupcamModelV2* m)
{
    ToupcamModel out;
    if (m == nullptr)
    {
        return out;
    }
    out.name        = m->name != nullptr ? m->name : "";
    out.flags       = m->flag;
    out.maxSpeed    = m->maxspeed;
    out.maxFanSpeed = m->maxfanspeed;
    out.ioControls  = m->ioctrol;
    out.pixelUmX    = m->xpixsz;
    out.pixelUmY    = m->ypixsz;
    const unsigned levels = m->preview < 16 ? m->preview : 16;
    for (unsigned i = 0; i < levels; ++i)
    {
        out.resolutions.emplace_back(m->res[i].width, m->res[i].height);
    }
    return out;
}

/// First line of a small file in sysfs, "" if it cannot be read.
std::string firstLine(const std::string& path)
{
    std::ifstream f(path);
    std::string   line;
    std::getline(f, line);
    return line;
}

/// Whether the camera itself can be read: a model need not have all of these, but one of them.
bool answers(HToupcam h)
{
    char serial[32] = "", firmware[16] = "", hardware[16] = "";
    return SUCCEEDED(Toupcam_get_SerialNumber(h, serial)) || SUCCEEDED(Toupcam_get_FwVersion(h, firmware))
           || SUCCEEDED(Toupcam_get_HwVersion(h, hardware));
}

bool logged(HRESULT hr, const char* call, const char* what)
{
    if (SUCCEEDED(hr))
    {
        return true;
    }
    ERR(std::string(call) + "(" + what + ") failed: " + toupcamErrorLabel(hr));
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// ToupcamSdk
// ---------------------------------------------------------------------------

std::string ToupcamSdk::version()
{
    const char* v = Toupcam_Version();
    return v != nullptr ? v : "";
}

std::string ToupcamSdk::path()
{
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&Toupcam_Version), &info) == 0 || info.dli_fname == nullptr)
    {
        return std::string();
    }
    const std::string file = info.dli_fname;   // <root>/linux/<arch>/libtoupcam.so
    const size_t      cut  = file.rfind("/linux/");
    return cut == std::string::npos ? file : file.substr(0, cut);
}

// ---------------------------------------------------------------------------
// ToupcamDevice
// ---------------------------------------------------------------------------

struct ToupcamDevice::Callbacks
{
    static void __stdcall data(const void* pData, const ToupcamFrameInfoV3* pInfo, int bSnap, void* ctx)
    {
        if (ctx == nullptr)
        {
            return;
        }
        ToupcamFrame f;
        f.data  = pData;
        f.still = bSnap != 0;
        if (pInfo != nullptr)
        {
            f.width  = pInfo->width;
            f.height = pInfo->height;
            f.seq    = pInfo->seq;
        }
        static_cast<ToupcamDevice*>(ctx)->m_onFrame(f);
    }

    static void __stdcall event(unsigned nEvent, void* ctx)
    {
        if (ctx != nullptr)
        {
            static_cast<ToupcamDevice*>(ctx)->m_onEvent(nEvent);
        }
    }
};

ToupcamDevice::~ToupcamDevice()
{
    close();
}

std::vector<ToupcamFound> ToupcamDevice::enumerate()
{
    quietSdkLog();
    std::vector<ToupcamDeviceV2> arr(TOUPCAM_MAX);
    const unsigned n = Toupcam_EnumV2(arr.data());
    std::vector<ToupcamFound> found;
    for (unsigned i = 0; i < n && i < TOUPCAM_MAX; ++i)
    {
        ToupcamFound f;
        f.id          = std::string(arr[i].id, strnlen(arr[i].id, sizeof(arr[i].id)));
        f.displayName = std::string(arr[i].displayname, strnlen(arr[i].displayname, sizeof(arr[i].displayname)));
        f.model       = modelFrom(arr[i].model);
        found.push_back(f);
    }
    return found;
}

bool ToupcamDevice::modelOf(uint16_t vendorId, uint16_t productId, ToupcamModel& out)
{
    const ToupcamModelV2* m = Toupcam_get_Model(vendorId, productId);
    if (m == nullptr)
    {
        return false;
    }
    out = modelFrom(m);
    return true;
}

std::string ToupcamDevice::usbAccessProblem()
{
    // ToupTek's USB vendor ids are those of the USB chip (Cypress), which other
    // devices use as well: only what the SDK's model table knows is a camera.
    std::string     problem;
    const std::string base = "/sys/bus/usb/devices/";
    DIR*            dir  = opendir(base.c_str());
    if (dir == nullptr)
    {
        return problem;
    }
    while (const dirent* entry = readdir(dir))
    {
        const std::string device = base + entry->d_name;
        const std::string vendor = firstLine(device + "/idVendor");
        if (vendor != "0547" && vendor != "04b4")
        {
            continue;
        }
        const unsigned long vid = std::strtoul(vendor.c_str(), nullptr, 16);
        const unsigned long pid = std::strtoul(firstLine(device + "/idProduct").c_str(), nullptr, 16);
        const ToupcamModelV2* m = Toupcam_get_Model(static_cast<unsigned short>(vid), static_cast<unsigned short>(pid));
        if (m == nullptr)
        {
            continue;
        }
        char node[64];
        std::snprintf(node, sizeof(node), "/dev/bus/usb/%03d/%03d", std::atoi(firstLine(device + "/busnum").c_str()),
                      std::atoi(firstLine(device + "/devnum").c_str()));
        if (access(node, R_OK | W_OK) != 0)
        {
            problem += std::string(problem.empty() ? "" : "; ") + "a ToupTek USB camera ("
                       + (m->name != nullptr ? m->name : "?") + ") is connected, but this user may not open " + node;
        }
    }
    closedir(dir);
    if (!problem.empty())
    {
        problem += ". It needs a udev rule for the USB vendors 0547 and 04b4, see the README of uc2_cam_py, "
                   "\"USB cameras: udev rules\"";
    }
    return problem;
}

bool ToupcamDevice::open(const std::string& camId, std::string& error)
{
    if (m_handle != nullptr)
    {
        error = "a camera is already open";
        return false;
    }
    quietSdkLog();
    m_handle = Toupcam_Open(camId.c_str());
    if (m_handle == nullptr)
    {
        error = "Toupcam_Open failed";   // the SDK tells no reason
        return false;
    }
    if (!answers(handleOf(m_handle)))
    {
        // While another process has the camera, the SDK (60.32226, on Linux) opens it all the same:
        // the handle knows the model, but nothing that has to be read from the camera, and starting
        // the stream fails with "busy". The other process is not disturbed.
        Toupcam_Close(handleOf(m_handle));
        m_handle = nullptr;
        error = "it does not answer";
        return false;
    }
    return true;
}

void ToupcamDevice::close()
{
    if (m_handle == nullptr)
    {
        return;
    }
    stopStream();
    Toupcam_Close(handleOf(m_handle));
    m_handle = nullptr;
}

ToupcamModel ToupcamDevice::model() const
{
    return m_handle != nullptr ? modelFrom(Toupcam_query_Model(handleOf(m_handle))) : ToupcamModel();
}

std::string ToupcamDevice::serial() const
{
    char sn[32] = "";
    if (m_handle == nullptr || FAILED(Toupcam_get_SerialNumber(handleOf(m_handle), sn)))
    {
        return std::string();
    }
    return std::string(sn, strnlen(sn, sizeof(sn)));
}

bool ToupcamDevice::startStream(FrameHandler onFrame, EventHandler onEvent)
{
    if (m_handle == nullptr || m_streaming)
    {
        return false;
    }
    m_onFrame = std::move(onFrame);
    m_onEvent = std::move(onEvent);
    const HRESULT hr = Toupcam_StartPushModeV4(handleOf(m_handle), &Callbacks::data, this, &Callbacks::event, this);
    if (!logged(hr, "Toupcam_StartPushModeV4", "video"))
    {
        return false;
    }
    m_streaming = true;
    return true;
}

void ToupcamDevice::stopStream()
{
    if (m_handle == nullptr || !m_streaming)
    {
        return;
    }
    m_streaming = false;
    const HRESULT hr = Toupcam_Stop(handleOf(m_handle));
    if (FAILED(hr))
    {
        // After an unplug it cannot work, and the loss is reported already.
        DBG("Toupcam_Stop failed: " + toupcamErrorLabel(hr));
    }
}

// --- Settings ---------------------------------------------------------------

bool ToupcamDevice::getOption(unsigned option, int& value) const
{
    return m_handle != nullptr && SUCCEEDED(Toupcam_get_Option(handleOf(m_handle), option, &value));
}

bool ToupcamDevice::putOption(unsigned option, int value, const char* what)
{
    return m_handle != nullptr && logged(Toupcam_put_Option(handleOf(m_handle), option, value), "Toupcam_put_Option", what);
}

bool ToupcamDevice::putOptionIfSupported(unsigned option, int value, const char* what)
{
    if (m_handle == nullptr)
    {
        return false;
    }
    const HRESULT hr = Toupcam_put_Option(handleOf(m_handle), option, value);
    if (hr == kNotImplemented)
    {
        DBG(std::string("ToupTekCamera: the camera has no option ") + what);
        return false;
    }
    return logged(hr, "Toupcam_put_Option", what);
}

std::vector<int> ToupcamDevice::pixelFormats() const
{
    std::vector<int> formats;
    int count = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_PixelFormatSupport(handleOf(m_handle), -1, &count)))
    {
        return formats;
    }
    for (int i = 0; i < count && i < 64; ++i)
    {
        int pf = 0;
        if (SUCCEEDED(Toupcam_get_PixelFormatSupport(handleOf(m_handle), static_cast<char>(i), &pf)))
        {
            formats.push_back(pf);
        }
    }
    return formats;
}

int ToupcamDevice::pixelFormatBits(int pixelFormat)
{
    const int bits = Toupcam_get_PixelFormatBitdepth(pixelFormat);
    return bits > 0 ? bits : 0;
}

bool ToupcamDevice::getRawFormat(uint32_t& fourcc, uint32_t& bits) const
{
    unsigned f = 0, b = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_RawFormat(handleOf(m_handle), &f, &b)))
    {
        return false;
    }
    fourcc = f;
    bits   = b;
    return true;
}

bool ToupcamDevice::getResolutionIndex(uint32_t& index) const
{
    unsigned i = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_eSize(handleOf(m_handle), &i)))
    {
        return false;
    }
    index = i;
    return true;
}

bool ToupcamDevice::putResolutionIndex(uint32_t index)
{
    return m_handle != nullptr && logged(Toupcam_put_eSize(handleOf(m_handle), index), "Toupcam_put_eSize", "resolution");
}

bool ToupcamDevice::getFinalSize(int64_t& width, int64_t& height) const
{
    int w = 0, h = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_FinalSize(handleOf(m_handle), &w, &h)) || w <= 0 || h <= 0)
    {
        return false;
    }
    width  = w;
    height = h;
    return true;
}

bool ToupcamDevice::getRoi(uint32_t& x, uint32_t& y, uint32_t& width, uint32_t& height) const
{
    unsigned rx = 0, ry = 0, rw = 0, rh = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_Roi(handleOf(m_handle), &rx, &ry, &rw, &rh)))
    {
        return false;
    }
    x      = rx;
    y      = ry;
    width  = rw;
    height = rh;
    return true;
}

bool ToupcamDevice::putRoi(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    return m_handle != nullptr && logged(Toupcam_put_Roi(handleOf(m_handle), x, y, width, height), "Toupcam_put_Roi", "roi");
}

bool ToupcamDevice::putBinMode()
{
    return m_handle != nullptr && logged(Toupcam_put_Mode(handleOf(m_handle), 0), "Toupcam_put_Mode", "bin");
}

bool ToupcamDevice::getExposureRangeUs(uint32_t& min, uint32_t& max) const
{
    unsigned lo = 0, hi = 0, def = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_ExpTimeRange(handleOf(m_handle), &lo, &hi, &def)))
    {
        return false;
    }
    min = lo;
    max = hi;
    return true;
}

bool ToupcamDevice::getExposureUs(uint32_t& us) const
{
    unsigned t = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_ExpoTime(handleOf(m_handle), &t)))
    {
        return false;
    }
    us = t;
    return true;
}

bool ToupcamDevice::putExposureUs(uint32_t us)
{
    return m_handle != nullptr && logged(Toupcam_put_ExpoTime(handleOf(m_handle), us), "Toupcam_put_ExpoTime", "exposure");
}

bool ToupcamDevice::getAutoExposure(int& mode) const
{
    return m_handle != nullptr && SUCCEEDED(Toupcam_get_AutoExpoEnable(handleOf(m_handle), &mode));
}

bool ToupcamDevice::putAutoExposure(int mode)
{
    return m_handle != nullptr
           && logged(Toupcam_put_AutoExpoEnable(handleOf(m_handle), mode), "Toupcam_put_AutoExpoEnable", "auto exposure");
}

bool ToupcamDevice::getGainRangePercent(uint32_t& min, uint32_t& max) const
{
    unsigned short lo = 0, hi = 0, def = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_ExpoAGainRange(handleOf(m_handle), &lo, &hi, &def)))
    {
        return false;
    }
    min = lo;
    max = hi;
    return true;
}

bool ToupcamDevice::getGainPercent(uint32_t& percent) const
{
    unsigned short g = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_ExpoAGain(handleOf(m_handle), &g)))
    {
        return false;
    }
    percent = g;
    return true;
}

bool ToupcamDevice::putGainPercent(uint32_t percent)
{
    const unsigned short g = percent > 0xffffu ? 0xffffu : static_cast<unsigned short>(percent);
    return m_handle != nullptr && logged(Toupcam_put_ExpoAGain(handleOf(m_handle), g), "Toupcam_put_ExpoAGain", "gain");
}

bool ToupcamDevice::getTemperatureTenths(int& tenths) const
{
    short t = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_Temperature(handleOf(m_handle), &t)))
    {
        return false;
    }
    tenths = t;
    return true;
}

bool ToupcamDevice::getMeasuredFrameRate(double& fps) const
{
    unsigned frames = 0, ms = 0, total = 0;
    if (m_handle == nullptr || FAILED(Toupcam_get_FrameRate(handleOf(m_handle), &frames, &ms, &total)) || ms == 0)
    {
        return false;
    }
    fps = frames * 1000.0 / ms;
    return true;
}

} // namespace hik
