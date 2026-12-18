#include "GxDevice.h"

#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "GxError.h"
#include "GxIAPI.h"
#include "hikLog.h"

namespace hik {

namespace {

/// The search takes exactly this long when it includes GigE, where the cameras
/// answer a broadcast; USB cameras alone are found at once.
const uint32_t kSearchMs = 300;

/// Frame buffers of the SDK. They are copied out at once; a few spare ones keep
/// the camera going while the ring makes it wait.
const uint64_t kSdkBuffers = 8;

const char* const kUsbVendorId = "2ba2";   ///< Daheng Imaging

/// A GXStreamOff that takes longer is logged with its duration. On the ARM SDK
/// 2.4 it waited 10-20 s after the camera was unplugged (Raspberry Pi 5, 2026-12-18).
const long long kSlowStreamOffMs = 1000;

std::mutex g_sdkMtx;
bool       g_sdkReady = false;

/// A fixed-size, NUL-terminated SDK string.
template <typename Char, size_t N>
std::string text(const Char (&field)[N])
{
    const char* s = reinterpret_cast<const char*>(field);
    return std::string(s, strnlen(s, N));
}

/// First line of a small file in sysfs, "" if it cannot be read.
std::string firstLine(const std::string& path)
{
    std::ifstream f(path);
    std::string   line;
    std::getline(f, line);
    return line;
}

/// Warn about Daheng USB cameras whose device file this user may not open. The
/// SDK leaves them out without a word, so it looks as if there were no camera.
void warnAboutMissingUsbRights()
{
    const std::string base = "/sys/bus/usb/devices/";
    DIR* dir = opendir(base.c_str());
    if (dir == nullptr)
    {
        return;
    }
    while (const dirent* entry = readdir(dir))
    {
        const std::string device = base + entry->d_name;
        if (firstLine(device + "/idVendor") != kUsbVendorId)
        {
            continue;
        }
        char node[64];
        std::snprintf(node, sizeof(node), "/dev/bus/usb/%03d/%03d", std::atoi(firstLine(device + "/busnum").c_str()),
                      std::atoi(firstLine(device + "/devnum").c_str()));
        if (access(node, R_OK | W_OK) != 0)
        {
            WARN("DahengCamera: a Daheng USB camera (" + firstLine(device + "/product") + ", "
                 + firstLine(device + "/serial") + ") is connected, but this user may not open " + node
                 + ". It needs a udev rule for the USB vendor 2ba2, see the README of uc2_cam_py, \"Daheng\"");
        }
    }
    closedir(dir);
}

DeviceSummary describe(uint32_t sdkIndex)
{
    DeviceSummary  d;
    GX_DEVICE_INFO info;
    std::memset(&info, 0, sizeof(info));
    const int rc = GXGetDeviceInfo(sdkIndex, &info);
    if (rc != GX_STATUS_SUCCESS)
    {
        throw std::runtime_error("DahengCamera: reading the device list failed: " + gxErrorLabel(rc));
    }
    if (info.emDevType == GX_DEVICE_CLASS_GEV)
    {
        const auto& g = info.DevInfo.stGEVDevInfo;
        d.transport = "GigE";
        d.modelName = text(g.chModelName);
        d.serial    = text(g.chSerialNumber);
        d.userName  = text(g.chUserDefinedName);
        // As text from the older call: the byte order of nCurrentIp is not documented.
        GX_DEVICE_IP_INFO ip;
        std::memset(&ip, 0, sizeof(ip));
        if (GXGetDeviceIPInfo(sdkIndex, &ip) == GX_STATUS_SUCCESS)
        {
            d.ip = text(ip.szIP);
        }
    }
    else
    {
        const auto& u = info.DevInfo.stU3VDevInfo;
        d.transport = info.emDevType == GX_DEVICE_CLASS_U3V ? "USB3" : "other";
        d.modelName = text(u.chModelName);
        d.serial    = text(u.chSerialNumber);
        d.userName  = text(u.chUserDefinedName);
    }
    return d;
}

bool logged(int rc, const char* call, const char* key)
{
    if (rc == GX_STATUS_SUCCESS)
    {
        return true;
    }
    ERR(std::string(call) + "(" + key + ") failed: " + gxErrorLabel(rc));
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// GxSdk
// ---------------------------------------------------------------------------

bool GxSdk::init()
{
    std::lock_guard<std::mutex> lk(g_sdkMtx);
    if (g_sdkReady)
    {
        return true;
    }
    const int rc = GXInitLib();
    if (rc != GX_STATUS_SUCCESS)
    {
        ERR("GXInitLib failed: " + gxErrorLabel(rc));
        return false;
    }
    g_sdkReady = true;
    DBG("Galaxy SDK " + std::string(GXGetLibVersion()) + " in " + path());
    return true;
}

void GxSdk::shutdown()
{
    std::lock_guard<std::mutex> lk(g_sdkMtx);
    if (g_sdkReady)
    {
        GXCloseLib();
        g_sdkReady = false;
    }
}

std::string GxSdk::path()
{
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&GXInitLib), &info) == 0 || info.dli_fname == nullptr)
    {
        return std::string();
    }
    const std::string file = info.dli_fname;   // <root>/lib/<arch>/libgxiapi.so
    const size_t      cut  = file.rfind("/lib/");
    return cut == std::string::npos ? file : file.substr(0, cut);
}

// ---------------------------------------------------------------------------
// GxDevice
// ---------------------------------------------------------------------------

struct GxDevice::Callbacks
{
    static void GX_STDC frame(GX_FRAME_CALLBACK_PARAM* p)
    {
        if (p == nullptr || p->pUserParam == nullptr)
        {
            return;
        }
        GxFrame f;
        f.data     = p->pImgBuf;
        f.bytes    = p->nImgSize > 0 ? static_cast<uint64_t>(p->nImgSize) : 0;
        f.width    = p->nWidth > 0 ? static_cast<uint32_t>(p->nWidth) : 0;
        f.height   = p->nHeight > 0 ? static_cast<uint32_t>(p->nHeight) : 0;
        f.id       = p->nFrameID;
        f.complete = p->status == GX_FRAME_STATUS_SUCCESS && p->pImgBuf != nullptr;
        static_cast<GxDevice*>(p->pUserParam)->m_onFrame(f);
    }

    static void GX_STDC offline(void* user)
    {
        auto* self = static_cast<GxDevice*>(user);
        self->m_offline = true;
        self->m_onOffline();
    }
};

GxDevice::~GxDevice()
{
    close();
}

std::vector<DeviceSummary> GxDevice::find(bool usb, bool gige)
{
    const uint64_t types = (usb ? static_cast<uint64_t>(GX_TL_TYPE_U3V) : 0)
                           | (gige ? static_cast<uint64_t>(GX_TL_TYPE_GEV) : 0);
    uint32_t  count = 0;
    const int rc    = GXUpdateAllDeviceListEx(types, &count, kSearchMs);
    if (rc != GX_STATUS_SUCCESS)
    {
        throw std::runtime_error("DahengCamera: searching for cameras failed: " + gxErrorLabel(rc));
    }
    if (usb)
    {
        warnAboutMissingUsbRights();
    }
    std::vector<DeviceSummary> devices;
    for (uint32_t i = 1; i <= count; ++i)   // the SDK counts from 1
    {
        devices.push_back(describe(i));
    }
    return devices;
}

bool GxDevice::open(size_t index, OfflineHandler offline, std::string& error)
{
    if (m_handle != nullptr)
    {
        error = "a camera is already open";
        return false;
    }
    std::string   position = std::to_string(index + 1);
    GX_OPEN_PARAM param;
    std::memset(&param, 0, sizeof(param));
    param.pszContent = &position[0];
    param.openMode   = GX_OPEN_INDEX;
    param.accessMode = GX_ACCESS_EXCLUSIVE;
    int rc = GXOpenDevice(&param, &m_handle);
    if (rc != GX_STATUS_SUCCESS)
    {
        error    = gxErrorLabel(rc);
        m_handle = nullptr;
        return false;
    }
    m_offline   = false;
    m_onOffline = std::move(offline);
    rc = GXRegisterDeviceOfflineCallback(m_handle, this, &Callbacks::offline, &m_offlineId);
    if (rc != GX_STATUS_SUCCESS)
    {
        WARN("GXRegisterDeviceOfflineCallback failed, an unplugged camera will not be noticed: " + gxErrorLabel(rc));
        m_offlineId = nullptr;
    }
    // GigE only (no such node on USB): the largest packets the network takes.
    uint32_t packet = 0;
    if (exists("GevSCPSPacketSize") && GXGetOptimalPacketSize(m_handle, &packet) == GX_STATUS_SUCCESS && packet > 0)
    {
        setInt("GevSCPSPacketSize", packet);
    }
    return true;
}

void GxDevice::close()
{
    if (m_handle == nullptr)
    {
        return;
    }
    stopStream();
    if (m_offlineId != nullptr)
    {
        GXUnregisterDeviceOfflineCallback(m_handle, m_offlineId);
        m_offlineId = nullptr;
    }
    const int rc = GXCloseDevice(m_handle);
    if (rc != GX_STATUS_SUCCESS)
    {
        WARN("GXCloseDevice failed: " + gxErrorLabel(rc));
    }
    m_handle = nullptr;
}

bool GxDevice::startStream(FrameHandler handler)
{
    if (m_handle == nullptr || m_streaming)
    {
        return false;
    }
    m_onFrame = std::move(handler);
    int rc = GXSetAcqusitionBufferNumber(m_handle, kSdkBuffers);
    if (rc != GX_STATUS_SUCCESS)
    {
        WARN("GXSetAcqusitionBufferNumber failed, using the SDK's default: " + gxErrorLabel(rc));
    }
    rc = GXRegisterCaptureCallback(m_handle, this, &Callbacks::frame);
    if (rc != GX_STATUS_SUCCESS)
    {
        ERR("GXRegisterCaptureCallback failed: " + gxErrorLabel(rc));
        return false;
    }
    rc = GXStreamOn(m_handle);
    if (rc != GX_STATUS_SUCCESS)
    {
        ERR("GXStreamOn failed: " + gxErrorLabel(rc));
        GXUnregisterCaptureCallback(m_handle);
        return false;
    }
    m_streaming = true;
    return true;
}

void GxDevice::stopStream()
{
    if (m_handle == nullptr || !m_streaming)
    {
        return;
    }
    m_streaming = false;
    const auto begin = std::chrono::steady_clock::now();
    const int  rc    = GXStreamOff(m_handle);
    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
    if (ms > kSlowStreamOffMs)
    {
        INFO("GXStreamOff took " + std::to_string(ms) + " ms");
    }
    if (rc != GX_STATUS_SUCCESS)
    {
        // Without the camera it cannot work, and the loss is reported already.
        (m_offline ? DBG : WARN)("GXStreamOff failed: " + gxErrorLabel(rc));
    }
    GXUnregisterCaptureCallback(m_handle);
}

bool GxDevice::isAnswering()
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    if (m_handle == nullptr)
    {
        return false;
    }
    uint32_t  value = 0;
    size_t    size  = sizeof(value);
    const int rc    = GXReadPort(m_handle, 0, &value, &size);
    if (rc != GX_STATUS_SUCCESS)
    {
        DBG("GXReadPort failed, the camera does not answer: " + gxErrorLabel(rc));
        return false;
    }
    return true;
}

// --- Nodes --------------------------------------------------------------------

bool GxDevice::exists(const char* key)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    GX_NODE_ACCESS_MODE mode = GX_NODE_ACCESS_MODE_UNDEF;
    return m_handle != nullptr && GXGetNodeAccessMode(m_handle, key, &mode) == GX_STATUS_SUCCESS
           && (mode == GX_NODE_ACCESS_MODE_RO || mode == GX_NODE_ACCESS_MODE_RW || mode == GX_NODE_ACCESS_MODE_WO);
}

bool GxDevice::isWritable(const char* key)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    GX_NODE_ACCESS_MODE mode = GX_NODE_ACCESS_MODE_UNDEF;
    return m_handle != nullptr && GXGetNodeAccessMode(m_handle, key, &mode) == GX_STATUS_SUCCESS
           && (mode == GX_NODE_ACCESS_MODE_RW || mode == GX_NODE_ACCESS_MODE_WO);
}

bool GxDevice::getInt(const char* key, int64_t* cur, int64_t* min, int64_t* max, int64_t* inc)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    GX_INT_VALUE v;
    std::memset(&v, 0, sizeof(v));
    if (m_handle == nullptr || GXGetIntValue(m_handle, key, &v) != GX_STATUS_SUCCESS)
    {
        return false;
    }
    if (cur != nullptr) { *cur = v.nCurValue; }
    if (min != nullptr) { *min = v.nMin; }
    if (max != nullptr) { *max = v.nMax; }
    if (inc != nullptr) { *inc = v.nInc; }
    return true;
}

bool GxDevice::getFloat(const char* key, double* cur, double* min, double* max)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    GX_FLOAT_VALUE v;
    std::memset(&v, 0, sizeof(v));
    if (m_handle == nullptr || GXGetFloatValue(m_handle, key, &v) != GX_STATUS_SUCCESS)
    {
        return false;
    }
    if (cur != nullptr) { *cur = v.dCurValue; }
    if (min != nullptr) { *min = v.dMin; }
    if (max != nullptr) { *max = v.dMax; }
    return true;
}

bool GxDevice::getEnum(const char* key, int64_t* value, std::string* name, std::vector<std::string>* names)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    GX_ENUM_VALUE v;
    std::memset(&v, 0, sizeof(v));
    if (m_handle == nullptr || GXGetEnumValue(m_handle, key, &v) != GX_STATUS_SUCCESS)
    {
        return false;
    }
    if (value != nullptr) { *value = v.stCurValue.nCurValue; }
    if (name != nullptr)  { *name = text(v.stCurValue.strCurSymbolic); }
    if (names != nullptr)
    {
        const uint32_t capacity = sizeof(v.nArrySupportedValue) / sizeof(v.nArrySupportedValue[0]);
        names->clear();
        for (uint32_t i = 0; i < v.nSupportedNum && i < capacity; ++i)
        {
            names->push_back(text(v.nArrySupportedValue[i].strCurSymbolic));
        }
    }
    return true;
}

bool GxDevice::setInt(const char* key, int64_t value)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    return m_handle != nullptr && logged(GXSetIntValue(m_handle, key, value), "GXSetIntValue", key);
}

bool GxDevice::setFloat(const char* key, double value)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    return m_handle != nullptr && logged(GXSetFloatValue(m_handle, key, value), "GXSetFloatValue", key);
}

bool GxDevice::setEnum(const char* key, const char* name)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    return m_handle != nullptr && logged(GXSetEnumValueByString(m_handle, key, name), "GXSetEnumValueByString", key);
}

bool GxDevice::setBool(const char* key, bool value)
{
    std::lock_guard<std::mutex> lk(m_ioMtx);
    return m_handle != nullptr && logged(GXSetBoolValue(m_handle, key, value), "GXSetBoolValue", key);
}

} // namespace hik
