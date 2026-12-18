#include "DahengCamera.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <iterator>
#include <stdexcept>

#include "PolarMosaic.h"
#include "hikLog.h"

namespace hik {

namespace {

std::string joined(const std::vector<std::string>& names)
{
    std::string all;
    for (const std::string& n : names)
    {
        all += (all.empty() ? "'" : ", '") + n + "'";
    }
    return all;
}

/// A grid step that keeps 2 x 2 blocks whole. Daheng's steps are even already.
int64_t evenStep(int64_t inc)
{
    return inc % 2 == 0 ? inc : 2 * inc;
}

} // namespace

// ---------------------------------------------------------------------------
// Opening
// ---------------------------------------------------------------------------

DahengCamera::Options DahengCamera::parseOptions(const std::vector<std::pair<std::string, std::string>>& options)
{
    Options o;
    for (const auto& kv : options)
    {
        const std::string& value = kv.second;
        if (kv.first == "polarization")
        {
            if (value == "channels")    { o.polarization = Polarization::Channels; }
            else if (value == "mosaic") { o.polarization = Polarization::Mosaic; }
            else
            {
                throw std::invalid_argument("DahengCamera: polarization must be 'channels' or 'mosaic', got '"
                                            + value + "'");
            }
        }
        else if (kv.first == "pixel_format")
        {
            if (value.empty())
            {
                throw std::invalid_argument("DahengCamera: pixel_format must not be empty");
            }
            o.pixelFormat = value;
        }
        else if (kv.first == "link_throughput_mb_per_s")
        {
            char* end = nullptr;
            errno     = 0;
            const long v = std::strtol(value.c_str(), &end, 10);
            if (value.empty() || *end != '\0' || errno != 0 || v < 1 || v > 100000)
            {
                throw std::invalid_argument("DahengCamera: link_throughput_mb_per_s must be a positive integer, got '"
                                            + value + "'");
            }
            o.linkThroughputMBps = static_cast<uint32_t>(v);
        }
        else
        {
            throw std::invalid_argument("DahengCamera: unexpected option '" + kv.first + "'");
        }
    }
    return o;
}

std::vector<DeviceSummary> DahengCamera::find(const std::string& connectionType)
{
    if (!connectionType.empty() && connectionType != "USB3" && connectionType != "GigE")
    {
        throw std::invalid_argument("DahengCamera: unknown connection type '" + connectionType
                                    + "' (expected 'USB3' or 'GigE')");
    }
    if (!GxSdk::init())   // logs the SDK's error
    {
        throw std::runtime_error("DahengCamera: Galaxy SDK initialisation failed");
    }
    return GxDevice::find(connectionType != "GigE", connectionType != "USB3");
}

DahengCamera::Found DahengCamera::select(const std::string& connectionType, const std::string& serial, int index)
{
    const std::vector<DeviceSummary> devs  = find(connectionType);
    const std::string                where = connectionType.empty() ? std::string() : " (" + connectionType + ")";
    if (devs.empty())
    {
        throw std::runtime_error("DahengCamera: no Daheng camera found" + where);
    }
    size_t position = 0;
    if (!serial.empty())
    {
        std::string found;
        while (position < devs.size() && devs[position].serial != serial)
        {
            found += (found.empty() ? "" : ", ") + devs[position].serial;
            ++position;
        }
        if (position == devs.size())
        {
            throw std::runtime_error("DahengCamera: no camera with serial '" + serial + "'" + where + " (found: "
                                     + found + ")");
        }
    }
    else if (index >= 0)
    {
        position = static_cast<size_t>(index);
        if (position >= devs.size())
        {
            throw std::out_of_range("DahengCamera: index " + std::to_string(index) + " out of range ("
                                    + std::to_string(devs.size()) + " camera(s)" + where + ")");
        }
    }
    Found f;
    f.summary = devs[position];
    f.index   = static_cast<int>(position);
    return f;
}

DahengCamera::DahengCamera(const std::string& connectionType, const std::string& serial, int index,
                           const Options& options)
    : DahengCamera(select(connectionType, serial, index), options)
{
}

DahengCamera::DahengCamera(const Found& found, const Options& options)
    : CameraBase("Daheng", found.summary.modelName, found.summary.serial, found.summary.transport, found.index)
{
    std::string error;
    if (!m_dev.open(static_cast<size_t>(found.index), [this] { onOffline(); }, error))
    {
        throw std::runtime_error("DahengCamera: cannot open camera " + found.summary.serial + ": " + error
                                 + " - in use by another program?");
    }
    setup(options);   // if it throws, ~GxDevice closes the camera
}

DahengCamera::~DahengCamera()
{
    close();
}

void DahengCamera::setup(const Options& options)
{
    // There is no node that tells; Daheng marks these models "... POL".
    m_isPolar = model().find("POL") != std::string::npos;
    if (!m_isPolar && options.polarization != Polarization::Default)
    {
        throw std::invalid_argument("DahengCamera: " + model() + " is not a polarization camera, so the option "
                                    "polarization is not allowed");
    }
    m_split = m_isPolar && options.polarization != Polarization::Mosaic;

    // Free run. The camera keeps its settings while it has power, so another
    // program may have left a trigger or metadata behind the image switched on.
    std::vector<std::string> selectors;
    if (m_dev.getEnum("TriggerSelector", nullptr, nullptr, &selectors) && m_dev.isWritable("TriggerSelector"))
    {
        for (auto it = selectors.rbegin(); it != selectors.rend(); ++it)   // ends with the first, FrameStart
        {
            if (m_dev.setEnum("TriggerSelector", it->c_str()) && m_dev.isWritable("TriggerMode"))
            {
                m_dev.setEnum("TriggerMode", "Off");
            }
        }
    }
    else if (m_dev.isWritable("TriggerMode"))
    {
        m_dev.setEnum("TriggerMode", "Off");
    }
    if (m_dev.isWritable("AcquisitionMode")) { m_dev.setEnum("AcquisitionMode", "Continuous"); }
    if (m_dev.isWritable("ChunkModeActive")) { m_dev.setBool("ChunkModeActive", false); }

    setPixelFormat(options.pixelFormat);
    if (options.linkThroughputMBps != 0)
    {
        setLinkThroughput(options.linkThroughputMBps);
    }
    if (m_isPolar)
    {
        makeMosaicRegular();
    }

    // The ROI the camera has now stays, as with every other vendor.
    int64_t sensorWidth = 0, sensorHeight = 0;
    if (getRoi(m_wantedRoi) && getSensorSize(sensorWidth, sensorHeight))
    {
        m_fullRoi = m_wantedRoi.width >= sensorWidth && m_wantedRoi.height >= sensorHeight;
    }
    canSetBinning();   // takes the state of the nodes while the camera is stopped
    canSetRoi();

    if (m_dev.isWritable("DeviceTemperatureSelector")) { m_dev.setEnum("DeviceTemperatureSelector", "Sensor"); }
    if (m_isPolar)
    {
        INFO("DahengCamera: " + model() + " is a polarization camera, images have "
             + (m_split ? "four channels (0, 45, 90, 135 degrees)" : "one channel, the raw mosaic"));
    }
}

void DahengCamera::setPixelFormat(const std::string& name)
{
    std::vector<std::string> supported;
    int64_t                  now = 0;
    std::string              nowName;
    m_dev.getEnum("PixelFormat", &now, &nowName, &supported);
    if (!name.empty())
    {
        if (std::find(supported.begin(), supported.end(), name) == supported.end())
        {
            throw std::invalid_argument("DahengCamera: pixel_format '" + name + "' is not supported by " + model()
                                        + " (it offers " + joined(supported) + ")");
        }
        if (!m_dev.setEnum("PixelFormat", name.c_str()))
        {
            throw std::runtime_error("DahengCamera: the pixel format could not be set to " + name);
        }
        m_dev.getEnum("PixelFormat", &now, &nowName);
    }
    else if (!pixelLayout(now).supported)
    {
        // A packed format another program left behind.
        for (int64_t alternative : unpackedAlternatives(now))
        {
            const std::string other = pixelLayout(alternative).name;
            if (std::find(supported.begin(), supported.end(), other) != supported.end()
                && m_dev.setEnum("PixelFormat", other.c_str()))
            {
                INFO("DahengCamera: pixel format " + nowName + " cannot be stored, switched to " + other);
                m_dev.getEnum("PixelFormat", &now, &nowName);
                break;
            }
        }
    }
    if (!pixelLayout(now).supported || (m_split && polarPixelFormat(now) == 0))
    {
        throw std::invalid_argument("DahengCamera: images in the pixel format " + nowName + " cannot be "
                                    + (m_split ? "sorted into polarization channels" : "stored")
                                    + "; choose another with the option pixel_format (the camera offers "
                                    + joined(supported) + ")");
    }
}

void DahengCamera::setLinkThroughput(uint32_t megabytesPerSecond)
{
    const int64_t mega = 1000000;
    int64_t       min = 0, max = 0, inc = 1;
    if (!m_dev.getInt("DeviceLinkThroughputLimit", nullptr, &min, &max, &inc))
    {
        throw std::invalid_argument("DahengCamera: " + model() + " has no link throughput limit");
    }
    const int64_t wanted = megabytesPerSecond * mega;
    if (wanted < min || wanted > max)
    {
        throw std::invalid_argument("DahengCamera: link_throughput_mb_per_s must be "
                                    + std::to_string((min + mega - 1) / mega) + ".." + std::to_string(max / mega)
                                    + " for " + model() + ", got " + std::to_string(megabytesPerSecond));
    }
    if (m_dev.isWritable("DeviceLinkThroughputLimitMode"))
    {
        m_dev.setEnum("DeviceLinkThroughputLimitMode", "On");
    }
    if (!m_dev.setInt("DeviceLinkThroughputLimit", nearestOnGrid(wanted, min, max, inc)))
    {
        throw std::runtime_error("DahengCamera: the link throughput limit could not be set");
    }
}

void DahengCamera::makeMosaicRegular()
{
    for (const char* key : { "ReverseX", "ReverseY" })   // mirrored, the blocks start with another direction
    {
        if (m_dev.isWritable(key)) { m_dev.setBool(key, false); }
    }
    if (!m_split)
    {
        return;
    }
    bool changed = false;
    for (const char* key : { "BinningHorizontal", "BinningVertical", "DecimationHorizontal", "DecimationVertical",
                             "SensorDecimationHorizontal", "SensorDecimationVertical" })
    {
        int64_t factor = 1;
        if (m_dev.getInt(key, &factor) && factor != 1)
        {
            changed = m_dev.setInt(key, 1) || changed;
        }
    }
    if (changed)
    {
        INFO("DahengCamera: binning or decimation left over in the camera was switched off, it would mix the "
             "polarization directions");
        doResetRoi();   // the ROI belonged to the reduced image
    }
}

// ---------------------------------------------------------------------------
// Capabilities and ranges
// ---------------------------------------------------------------------------

bool DahengCamera::canSetExposure()
{
    // Read-only while ExposureAuto runs; setExposureMs() switches that off first.
    return m_dev.isWritable("ExposureTime") || (m_dev.exists("ExposureTime") && m_dev.isWritable("ExposureAuto"));
}

bool DahengCamera::canSetGain()
{
    return m_dev.isWritable("Gain") || (m_dev.exists("Gain") && m_dev.isWritable("GainAuto"));
}

bool DahengCamera::canSetFrameRate()
{
    return m_dev.isWritable("AcquisitionFrameRate");
}

bool DahengCamera::canSetBinning()
{
    if (!isRunning())
    {
        m_canBinning = !m_split && m_dev.isWritable("BinningHorizontal");
    }
    return m_canBinning;
}

bool DahengCamera::canSetTrigger()
{
    return m_dev.exists("TriggerMode");
}

bool DahengCamera::canSetRoi()
{
    if (!isRunning())
    {
        m_canRoi = m_dev.isWritable("Width");
    }
    return m_canRoi;
}

ValueRange DahengCamera::exposureRangeMs()
{
    double min = 0.0, max = 0.0;
    if (!canSetExposure() || !m_dev.getFloat("ExposureTime", nullptr, &min, &max))
    {
        return ValueRange{};
    }
    return ValueRange{ true, min / 1000.0, max / 1000.0 };   // us -> ms
}

ValueRange DahengCamera::frameRateRange()
{
    double min = 0.0, max = 0.0;
    if (!canSetFrameRate() || !m_dev.getFloat("AcquisitionFrameRate", nullptr, &min, &max))
    {
        return ValueRange{};
    }
    if (m_freeRate <= 0.0)
    {
        // CurrentAcquisitionFrameRate tells what is possible, but only without a
        // limit. Lifting it for a few ms can let one image come early, so this is
        // done only after a setting has changed, not on every call.
        std::string mode;
        const bool limited = m_dev.getEnum("AcquisitionFrameRateMode", nullptr, &mode) && mode == "On";
        if (limited) { m_dev.setEnum("AcquisitionFrameRateMode", "Off"); }
        double rate = 0.0;
        if (m_dev.getFloat("CurrentAcquisitionFrameRate", &rate) && rate > 0.0)
        {
            m_freeRate = rate;
        }
        if (limited) { m_dev.setEnum("AcquisitionFrameRateMode", "On"); }
    }
    return ValueRange{ true, min, m_freeRate > 0.0 ? clampValue(m_freeRate, min, max) : max };
}

ValueRange DahengCamera::gainRangeDb()
{
    double min = 0.0, max = 0.0;
    if (!canSetGain() || !m_dev.getFloat("Gain", nullptr, &min, &max))
    {
        return ValueRange{};
    }
    return ValueRange{ true, min, max };
}

std::vector<uint32_t> DahengCamera::binningValues()
{
    auto valuesOf = [this](const char* key) {
        std::vector<uint32_t> out;
        int64_t min = 0, max = 0, inc = 1;
        if (m_dev.getInt(key, nullptr, &min, &max, &inc))
        {
            for (int64_t v = std::max<int64_t>(min, 1); v <= std::min<int64_t>(max, 16); v += std::max<int64_t>(inc, 1))
            {
                out.push_back(static_cast<uint32_t>(v));
            }
        }
        return out;
    };
    if (m_split)
    {
        return { 1 };
    }
    const std::vector<uint32_t> h = valuesOf("BinningHorizontal");
    const std::vector<uint32_t> v = valuesOf("BinningVertical");
    std::vector<uint32_t>       both;
    std::set_intersection(h.begin(), h.end(), v.begin(), v.end(), std::back_inserter(both));
    return both.empty() ? std::vector<uint32_t>{ 1 } : both;
}

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

bool DahengCamera::getExposureMs(double& ms)
{
    double us = 0.0;
    if (!m_dev.getFloat("ExposureTime", &us))
    {
        return false;
    }
    ms = us / 1000.0;
    return true;
}

bool DahengCamera::getFrameRate(double& fps)
{
    return m_dev.getFloat("CurrentAcquisitionFrameRate", &fps) || m_dev.getFloat("AcquisitionFrameRate", &fps);
}

bool DahengCamera::getGainDb(double& db)
{
    return m_dev.getFloat("Gain", &db);
}

bool DahengCamera::getTemperatureC(double& celsius)
{
    return m_dev.getFloat("DeviceTemperature", &celsius);
}

bool DahengCamera::getBinning(uint32_t& factor)
{
    int64_t v = 1;
    if (!m_dev.getInt("BinningHorizontal", &v))
    {
        v = 1;   // a model without binning
    }
    factor = static_cast<uint32_t>(std::max<int64_t>(v, 1));
    return true;
}

bool DahengCamera::getRoi(SensorRoi& roi)
{
    uint32_t b = 1;
    getBinning(b);
    SensorRoi d;
    if (!m_dev.getInt("Width", &d.width) || !m_dev.getInt("Height", &d.height))
    {
        return false;
    }
    m_dev.getInt("OffsetX", &d.x);
    m_dev.getInt("OffsetY", &d.y);
    roi = toSensor(d, b);
    return true;
}

bool DahengCamera::getSensorSize(int64_t& width, int64_t& height)
{
    return m_dev.getInt("SensorWidth", &width) && m_dev.getInt("SensorHeight", &height) && width > 0 && height > 0;
}

bool DahengCamera::getImageSize(int64_t& width, int64_t& height)
{
    if (!m_dev.getInt("Width", &width) || !m_dev.getInt("Height", &height))
    {
        return false;
    }
    if (m_split)
    {
        width /= 2;
        height /= 2;
    }
    return true;
}

int64_t DahengCamera::pixelFormat()
{
    int64_t pf = 0;
    m_dev.getEnum("PixelFormat", &pf);
    return m_split ? polarPixelFormat(pf) : pf;
}

// ---------------------------------------------------------------------------
// Setters
// ---------------------------------------------------------------------------

bool DahengCamera::setExposureMs(double ms)
{
    if (m_dev.isWritable("ExposureAuto"))
    {
        m_dev.setEnum("ExposureAuto", "Off");   // the node is read-only otherwise
    }
    m_freeRate = 0.0;
    const ValueRange r = exposureRangeMs();
    return m_dev.setFloat("ExposureTime", 1000.0 * (r.valid ? clampValue(ms, r.min, r.max) : ms));   // ms -> us
}

bool DahengCamera::setExposureAuto()
{
    m_freeRate = 0.0;
    return m_dev.isWritable("ExposureAuto") && m_dev.setEnum("ExposureAuto", "Continuous");
}

bool DahengCamera::setFrameRate(double fps)
{
    double min = 0.0, max = 0.0;
    if (m_dev.getFloat("AcquisitionFrameRate", nullptr, &min, &max))
    {
        fps = clampValue(fps, min, max);
    }
    return m_dev.setFloat("AcquisitionFrameRate", fps)
           && (!m_dev.isWritable("AcquisitionFrameRateMode") || m_dev.setEnum("AcquisitionFrameRateMode", "On"));
}

bool DahengCamera::disableFrameRateLimit()
{
    return m_dev.isWritable("AcquisitionFrameRateMode") && m_dev.setEnum("AcquisitionFrameRateMode", "Off");
}

bool DahengCamera::setGainDb(double db)
{
    if (m_dev.isWritable("GainAuto"))
    {
        m_dev.setEnum("GainAuto", "Off");
    }
    const ValueRange r = gainRangeDb();
    return m_dev.setFloat("Gain", r.valid ? clampValue(db, r.min, r.max) : db);
}

bool DahengCamera::setGainAuto()
{
    return m_dev.isWritable("GainAuto") && m_dev.setEnum("GainAuto", "Continuous");
}

// ---------------------------------------------------------------------------
// Geometry (only reached while stopped; CameraBase restarts around it)
// ---------------------------------------------------------------------------

bool DahengCamera::doSetBinning(uint32_t factor)
{
    const uint32_t b = nearestBinning(factor, binningValues());
    if (!canSetBinning())
    {
        return b == 1;
    }
    m_freeRate = 0.0;
    const bool ok = m_dev.setInt("BinningHorizontal", b) && m_dev.setInt("BinningVertical", b);
    // The camera keeps the size in binned pixels where it can: without this, going
    // back from 4 to 1 leaves an image of 2432 instead of 2448 columns.
    return (m_fullRoi ? doResetRoi() : applyRoi(m_wantedRoi)) && ok;
}

bool DahengCamera::doSetRoi(const SensorRoi& roi)
{
    if (!applyRoi(roi))
    {
        return false;
    }
    m_fullRoi   = false;
    m_wantedRoi = roi;
    return true;
}

bool DahengCamera::doResetRoi()
{
    SensorRoi full;
    if (!getSensorSize(full.width, full.height) || !applyRoi(full))
    {
        return false;
    }
    m_fullRoi = true;
    return true;
}

bool DahengCamera::applyRoi(const SensorRoi& roi)
{
    m_freeRate = 0.0;
    uint32_t b = 1;
    getBinning(b);
    const SensorRoi d = toBinned(roi, b);
    auto set = [this](const char* key, int64_t value) {
        int64_t min = 0, max = 0, inc = 1;
        if (!m_dev.getInt(key, nullptr, &min, &max, &inc))
        {
            return false;
        }
        return m_dev.setInt(key, nearestOnGrid(value, min, max, m_split ? evenStep(inc) : inc));
    };
    // Offsets to zero first so the full size range is available, then the size,
    // then the offsets, whose maximum depends on the size.
    return set("OffsetX", 0) && set("OffsetY", 0) && set("Width", d.width) && set("Height", d.height)
           && set("OffsetX", d.x) && set("OffsetY", d.y);
}

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------

void DahengCamera::onFrame(const GxFrame& f)
{
    m_watch.frame();   // also an incomplete frame: the camera is there
    m_gaps.note(static_cast<uint32_t>(f.id), monotonicNs());
    if (!f.complete || f.width != m_rawWidth || f.height != m_rawHeight)
    {
        countRejected();
        return;
    }
    if (!m_split)
    {
        deliverFrame(f.data, f.bytes);
        return;
    }
    deliverFrame(f.bytes, [this, &f](void* slot) { splitPolarMosaic(f.data, f.width, f.height, m_depth, slot); });
}

void DahengCamera::onOffline()
{
    markLost("the connection broke (unplugged, or without power)");
}

void DahengCamera::onStalled()
{
    m_dev.markOffline();
    markLost("the camera stopped answering (unplugged, or without power)");
}

void DahengCamera::markLost(const std::string& reason)
{
    // The lock makes doStopStream() wait for this call, as reportDeviceLost() needs.
    std::lock_guard<std::mutex> lk(m_streamMtx);
    m_offline = true;
    if (m_streaming)
    {
        m_streaming = false;
        reportDeviceLost(reason);
    }
}

bool DahengCamera::doStartStream()
{
    int64_t width = 0, height = 0;
    if (!m_dev.getInt("Width", &width) || !m_dev.getInt("Height", &height))
    {
        ERR("DahengCamera: cannot read the image size - is the camera still connected?");
        return false;
    }
    m_rawWidth  = static_cast<uint32_t>(width);
    m_rawHeight = static_cast<uint32_t>(height);
    m_depth     = pixelLayout(pixelFormat()).depth;
    m_gaps.reset();
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        if (m_offline)
        {
            ERR("DahengCamera: the connection to the camera broke; close it and open it again");
            return false;
        }
        m_streaming = true;
    }
    if (!m_dev.startStream([this](const GxFrame& f) { onFrame(f); }))
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        m_streaming = false;
        return false;
    }
    // A camera that cannot be asked would count as lost after the first quiet
    // second, e.g. during a long exposure: then rely on the SDK alone.
    if (m_dev.isAnswering())
    {
        m_watch.start([this] { return m_dev.isAnswering(); }, [this] { onStalled(); });
    }
    else
    {
        WARN("DahengCamera: the camera does not answer a register read - an unplugged camera is noticed only "
             "if the SDK reports it");
    }
    return true;
}

void DahengCamera::doStopStream()
{
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        m_streaming = false;
    }
    // Neither under the lock: the watch's thread may wait for it in markLost(),
    // and stopStream() waits for the SDK's threads.
    m_watch.stop();
    m_dev.stopStream();
    m_gaps.logSummary();
}

void DahengCamera::doClose()
{
    m_watch.stop();   // after a loss its thread has ended, but is not joined yet
    m_dev.close();
}

} // namespace hik
