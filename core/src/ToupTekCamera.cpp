#include "ToupTekCamera.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "hikLog.h"
#include "toupcam.h"

namespace hik {

namespace {

constexpr uint32_t fourcc(char a, char b, char c, char d)
{
    return static_cast<uint32_t>(static_cast<unsigned char>(a)) | (static_cast<uint32_t>(static_cast<unsigned char>(b)) << 8)
           | (static_cast<uint32_t>(static_cast<unsigned char>(c)) << 16)
           | (static_cast<uint32_t>(static_cast<unsigned char>(d)) << 24);
}

std::string joined(const std::vector<std::string>& names)
{
    std::string all;
    for (const std::string& n : names)
    {
        all += (all.empty() ? "'" : ", '") + n + "'";
    }
    return all;
}

/// Even, as put_Roi wants every value.
int64_t evenDown(int64_t v)
{
    return v - (v % 2 + 2) % 2;
}

} // namespace

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

namespace toupcam {

uint32_t exposureUs(double ms, uint32_t minUs, uint32_t maxUs)
{
    const double us = std::round(clampValue(ms * 1000.0, minUs, maxUs));
    return static_cast<uint32_t>(us);
}

double gainDb(uint32_t percent)
{
    return percent > 0 ? 20.0 * std::log10(percent / 100.0) : 0.0;
}

uint32_t gainPercent(double db, uint32_t minPercent, uint32_t maxPercent)
{
    const double percent = std::round(100.0 * std::pow(10.0, db / 20.0));
    return static_cast<uint32_t>(clampValue(percent, minPercent, maxPercent));
}

double celsius(int tenths)
{
    return tenths / 10.0;
}

int tenths(double celsius)
{
    return static_cast<int>(std::lround(celsius * 10.0));
}

ValueRange tecTargetRangeC(int packed)
{
    const auto bits = static_cast<uint32_t>(packed);
    const int  lo   = static_cast<int16_t>(bits & 0xffffu);
    const int  hi   = static_cast<int16_t>((bits >> 16) & 0xffffu);
    if (lo > hi)
    {
        return ValueRange();
    }
    return ValueRange{ true, celsius(lo), celsius(hi) };
}

int64_t pfncOf(uint32_t code, uint32_t bits)
{
    if (code == fourcc('Y', 'Y', 'Y', 'Y'))
    {
        switch (bits)
        {
        case 8:  return pfnc::Mono8;
        case 10: return pfnc::Mono10;
        case 12: return pfnc::Mono12;
        case 14: return pfnc::Mono14;
        case 16: return pfnc::Mono16;
        default: return 0;
        }
    }
    // PFNC numbers the four arrangements GR, RG, GB, BG in a row, per bit depth.
    int64_t offset = -1;
    if (code == fourcc('G', 'R', 'B', 'G'))      { offset = 0; }
    else if (code == fourcc('R', 'G', 'G', 'B')) { offset = 1; }
    else if (code == fourcc('G', 'B', 'R', 'G')) { offset = 2; }
    else if (code == fourcc('B', 'G', 'G', 'R')) { offset = 3; }
    if (offset < 0)
    {
        return 0;
    }
    switch (bits)
    {
    case 8:  return pfnc::BayerGR8 + offset;
    case 10: return pfnc::BayerGR10 + offset;
    case 12: return pfnc::BayerGR12 + offset;
    case 16: return pfnc::BayerGR16 + offset;
    default: return 0;   // no Bayer*14 in PFNC
    }
}

int rawPixelFormat(uint32_t bits)
{
    switch (bits)
    {
    case 8:  return TOUPCAM_PIXELFORMAT_RAW8;
    case 10: return TOUPCAM_PIXELFORMAT_RAW10;
    case 12: return TOUPCAM_PIXELFORMAT_RAW12;
    case 14: return TOUPCAM_PIXELFORMAT_RAW14;
    case 16: return TOUPCAM_PIXELFORMAT_RAW16;
    default: return -1;
    }
}

std::vector<uint32_t> rawBitDepths(uint64_t flags)
{
    std::vector<uint32_t> depths;
    if ((flags & TOUPCAM_FLAG_RAW8) != 0)  { depths.push_back(8); }
    if ((flags & TOUPCAM_FLAG_RAW10) != 0) { depths.push_back(10); }
    if ((flags & TOUPCAM_FLAG_RAW12) != 0) { depths.push_back(12); }
    if ((flags & TOUPCAM_FLAG_RAW14) != 0) { depths.push_back(14); }
    if ((flags & TOUPCAM_FLAG_RAW16) != 0) { depths.push_back(16); }
    return depths;
}

uint32_t defaultBitDepth(uint64_t flags)
{
    const std::vector<uint32_t> depths = rawBitDepths(flags);
    return depths.empty() ? 8 : depths.back();
}

std::string transportOf(uint64_t flags)
{
    return (flags & TOUPCAM_FLAG_USB30) != 0 && (flags & TOUPCAM_FLAG_USB30_OVER_USB20) == 0 ? "USB3" : "USB2";
}

bool canCool(uint64_t flags)
{
    return (flags & TOUPCAM_FLAG_TEC) != 0 && (flags & TOUPCAM_FLAG_TEC_ONOFF) != 0;
}

bool canReadTemperature(uint64_t flags)
{
    return (flags & (TOUPCAM_FLAG_GETTEMPERATURE | TOUPCAM_FLAG_TEC)) != 0;
}

bool hasPreciseFrameRate(uint64_t flags)
{
    return (flags & TOUPCAM_FLAG_PRECISE_FRAMERATE) != 0;
}

std::vector<std::pair<uint32_t, uint32_t>> binningLevels(const std::vector<std::pair<uint32_t, uint32_t>>& resolutions)
{
    std::vector<std::pair<uint32_t, uint32_t>> levels;
    if (resolutions.empty() || resolutions[0].first == 0 || resolutions[0].second == 0)
    {
        return levels;
    }
    levels.emplace_back(1, 0);
    for (uint32_t i = 1; i < resolutions.size(); ++i)
    {
        const auto& r = resolutions[i];
        if (r.first == 0 || r.second == 0)
        {
            continue;
        }
        const long kx = std::lround(static_cast<double>(resolutions[0].first) / r.first);
        const long ky = std::lround(static_cast<double>(resolutions[0].second) / r.second);
        const bool known = std::any_of(levels.begin(), levels.end(), [kx](const auto& l) { return l.first == kx; });
        if (kx == ky && (kx == 2 || kx == 4) && !known)
        {
            levels.emplace_back(static_cast<uint32_t>(kx), i);
        }
    }
    std::sort(levels.begin(), levels.end());
    return levels;
}

uint32_t binningOfLevel(const std::vector<std::pair<uint32_t, uint32_t>>& resolutions, uint32_t level)
{
    if (level >= resolutions.size() || resolutions[level].first == 0 || resolutions.empty())
    {
        return 1;
    }
    const long k = std::lround(static_cast<double>(resolutions[0].first) / resolutions[level].first);
    return k >= 1 ? static_cast<uint32_t>(k) : 1;
}

EventAction eventAction(unsigned event)
{
    switch (event)
    {
    case TOUPCAM_EVENT_DISCONNECTED:
    case TOUPCAM_EVENT_ERROR:           return EventAction::Lost;
    case TOUPCAM_EVENT_NOFRAMETIMEOUT:
    case TOUPCAM_EVENT_NOPACKETTIMEOUT:
    case TOUPCAM_EVENT_TRIGGERFAIL:     return EventAction::Warn;
    case TOUPCAM_EVENT_FRONT_OVERFLOW:
    case TOUPCAM_EVENT_BACK_OVERFLOW:   return EventAction::Overflow;
    default:                            return EventAction::Ignore;
    }
}

const char* eventName(unsigned event)
{
    switch (event)
    {
    case TOUPCAM_EVENT_DISCONNECTED:    return "DISCONNECTED";
    case TOUPCAM_EVENT_ERROR:           return "ERROR";
    case TOUPCAM_EVENT_NOFRAMETIMEOUT:  return "NOFRAMETIMEOUT";
    case TOUPCAM_EVENT_NOPACKETTIMEOUT: return "NOPACKETTIMEOUT";
    case TOUPCAM_EVENT_TRIGGERFAIL:     return "TRIGGERFAIL";
    case TOUPCAM_EVENT_FRONT_OVERFLOW:  return "FRONT_OVERFLOW";
    case TOUPCAM_EVENT_BACK_OVERFLOW:   return "BACK_OVERFLOW";
    default:                            return "other";
    }
}

} // namespace toupcam

// ---------------------------------------------------------------------------
// Opening
// ---------------------------------------------------------------------------

ToupTekCamera::Options ToupTekCamera::parseOptions(const std::vector<std::pair<std::string, std::string>>& options)
{
    Options o;
    for (const auto& kv : options)
    {
        if (kv.first == "pixel_format")
        {
            if (kv.second.empty())
            {
                throw std::invalid_argument("ToupTekCamera: pixel_format must not be empty");
            }
            o.pixelFormat = kv.second;
        }
        else
        {
            throw std::invalid_argument("ToupTekCamera: unexpected option '" + kv.first + "'");
        }
    }
    return o;
}

std::vector<DeviceSummary> ToupTekCamera::find(const std::string& connectionType)
{
    if (!connectionType.empty() && connectionType != "USB3" && connectionType != "USB2" && connectionType != "GigE")
    {
        throw std::invalid_argument("ToupTekCamera: unknown connection type '" + connectionType
                                    + "' (expected 'USB3', 'USB2' or 'GigE')");
    }
    std::vector<DeviceSummary> devices;
    for (const ToupcamFound& f : ToupcamDevice::enumerate())
    {
        DeviceSummary d;
        d.transport = toupcam::transportOf(f.model.flags);
        d.modelName = f.model.name.empty() ? f.displayName : f.model.name;
        d.userName  = f.displayName != d.modelName ? f.displayName : std::string();
        if (connectionType.empty() || connectionType == d.transport)
        {
            devices.push_back(d);
        }
    }
    if (devices.empty())
    {
        const std::string problem = ToupcamDevice::usbAccessProblem();
        if (!problem.empty())
        {
            WARN("ToupTekCamera: " + problem);
        }
    }
    return devices;
}

ToupTekCamera::Found ToupTekCamera::select(const std::string& connectionType, const std::string& serial, int index)
{
    if (!connectionType.empty() && connectionType != "USB3" && connectionType != "USB2")
    {
        throw std::invalid_argument("ToupTekCamera: connection type '" + connectionType
                                    + "' is not supported (expected 'USB3', 'USB2' or none)");
    }
    const std::string where = connectionType.empty() ? std::string() : " (" + connectionType + ")";
    std::vector<ToupcamFound> all = ToupcamDevice::enumerate();
    std::vector<size_t>       match;
    for (size_t i = 0; i < all.size(); ++i)
    {
        if (connectionType.empty() || toupcam::transportOf(all[i].model.flags) == connectionType)
        {
            match.push_back(i);
        }
    }
    if (match.empty())
    {
        const std::string problem = ToupcamDevice::usbAccessProblem();
        throw std::runtime_error("ToupTekCamera: no ToupTek camera found" + where
                                 + (problem.empty() ? std::string() : ": " + problem));
    }

    Found       f;
    std::string camId;
    if (!serial.empty())
    {
        camId = "sn:" + serial;   // the SDK finds it; the list has no serial numbers
    }
    else
    {
        size_t position = 0;
        if (index >= 0)
        {
            position = static_cast<size_t>(index);
            if (position >= match.size())
            {
                throw std::out_of_range("ToupTekCamera: index " + std::to_string(index) + " out of range ("
                                        + std::to_string(match.size()) + " camera(s)" + where + ")");
            }
        }
        camId   = all[match[position]].id;
        f.index = static_cast<int>(position);
    }

    f.device = std::make_unique<ToupcamDevice>();
    std::string error;
    if (!f.device->open(camId, error))
    {
        const std::string problem = ToupcamDevice::usbAccessProblem();
        if (!serial.empty())
        {
            throw std::runtime_error("ToupTekCamera: cannot open a camera with serial '" + serial + "'" + where
                                     + " (" + std::to_string(match.size()) + " ToupTek camera(s) found) - wrong "
                                       "serial, or in use by another program?"
                                     + (problem.empty() ? std::string() : " " + problem));
        }
        throw std::runtime_error("ToupTekCamera: cannot open the camera: " + error + " - in use by another program?"
                                 + (problem.empty() ? std::string() : " " + problem));
    }
    const ToupcamModel model = f.device->model();
    f.summary.transport = toupcam::transportOf(model.flags);
    f.summary.modelName = model.name;
    f.summary.serial    = f.device->serial();
    if (!connectionType.empty() && f.summary.transport != connectionType)
    {
        throw std::runtime_error("ToupTekCamera: the camera with serial '" + serial + "' is connected by "
                                 + f.summary.transport + ", not " + connectionType);
    }
    return f;
}

ToupTekCamera::ToupTekCamera(const std::string& connectionType, const std::string& serial, int index,
                             const Options& options)
    : ToupTekCamera(select(connectionType, serial, index), options)
{
}

ToupTekCamera::ToupTekCamera(Found found, const Options& options)
    : CameraBase("ToupTek", found.summary.modelName, found.summary.serial, found.summary.transport, found.index),
      m_dev(std::move(found.device))
{
    setup(options);   // if it throws, ~ToupcamDevice closes the camera
}

ToupTekCamera::~ToupTekCamera()
{
    close();
}

void ToupTekCamera::setup(const Options& options)
{
    m_model  = m_dev->model();
    m_levels = toupcam::binningLevels(m_model.resolutions);

    // Every open starts from the SDK's defaults; these are the ones that differ
    // from what the interface promises. Cooling and fan stay as they are.
    if (!m_dev->putOption(TOUPCAM_OPTION_RAW, 1, "RAW"))
    {
        throw std::runtime_error("ToupTekCamera: the camera does not deliver raw data");
    }
    m_dev->putOptionIfSupported(TOUPCAM_OPTION_TRIGGER, 0, "TRIGGER");                 // video mode
    m_dev->putOptionIfSupported(TOUPCAM_OPTION_NOFRAME_TIMEOUT, 0, "NOFRAME_TIMEOUT");  // long exposures are normal
    m_dev->putOptionIfSupported(TOUPCAM_OPTION_DEFECT_PIXEL, 1, "DEFECT_PIXEL");
    // By default the automatic exposure changes the gain, too. The interface has an
    // automatic for each of them, so this one may only touch the exposure.
    m_dev->putOptionIfSupported(TOUPCAM_OPTION_AUTOEXP_POLICY, 0, "AUTOEXP_POLICY");
    if ((m_model.flags & TOUPCAM_FLAG_BINSKIP_SUPPORTED) != 0)
    {
        m_dev->putBinMode();   // the lower resolution levels average instead of skipping
    }
    setPixelFormat(options.pixelFormat);

    // The ROI the camera has now stays, as with every other vendor.
    int64_t sensorWidth = 0, sensorHeight = 0;
    if (getRoi(m_wantedRoi) && getSensorSize(sensorWidth, sensorHeight))
    {
        m_fullRoi = m_wantedRoi.width >= sensorWidth && m_wantedRoi.height >= sensorHeight;
    }
    INFO("ToupTekCamera: " + model() + " (" + serial() + ", SDK " + ToupcamSdk::version() + "), "
         + pixelLayout(m_pfnc).name + (canSetTemperature() ? ", with cooling" : ""));
}

void ToupTekCamera::setPixelFormat(const std::string& name)
{
    uint32_t code = 0, bits = 0;
    if (!m_dev->getRawFormat(code, bits))
    {
        throw std::runtime_error("ToupTekCamera: cannot read the raw format of the camera");
    }
    // The bit depths it offers: from the camera, or else from the model table.
    std::vector<uint32_t> depths;
    for (int pf : m_dev->pixelFormats())
    {
        const int b = ToupcamDevice::pixelFormatBits(pf);
        if (toupcam::rawPixelFormat(static_cast<uint32_t>(b)) == pf)
        {
            depths.push_back(static_cast<uint32_t>(b));
        }
    }
    if (depths.empty())
    {
        depths = toupcam::rawBitDepths(m_model.flags);
    }
    std::sort(depths.begin(), depths.end());
    std::vector<std::string> offered;
    std::vector<uint32_t>    storable;
    for (uint32_t b : depths)
    {
        const int64_t pf = toupcam::pfncOf(code, b);
        if (pf != 0)
        {
            offered.push_back(pixelLayout(pf).name);
            storable.push_back(b);
        }
    }

    uint32_t wanted = storable.empty() ? 8 : storable.back();   // the highest bit depth by default
    if (!name.empty())
    {
        const auto it = std::find(offered.begin(), offered.end(), name);
        if (it == offered.end())
        {
            throw std::invalid_argument("ToupTekCamera: pixel_format '" + name + "' is not supported by " + model()
                                        + " (it offers " + joined(offered) + ")");
        }
        wanted = storable[static_cast<size_t>(it - offered.begin())];
    }
    // PIXEL_FORMAT where the camera has several, else BITDEPTH (8 or its highest).
    int pfNow = -1;
    if (m_dev->getOption(TOUPCAM_OPTION_PIXEL_FORMAT, pfNow))
    {
        if (pfNow != toupcam::rawPixelFormat(wanted))
        {
            m_dev->putOption(TOUPCAM_OPTION_PIXEL_FORMAT, toupcam::rawPixelFormat(wanted), "PIXEL_FORMAT");
        }
        m_dev->getOption(TOUPCAM_OPTION_PIXEL_FORMAT, pfNow);
        bits = static_cast<uint32_t>(ToupcamDevice::pixelFormatBits(pfNow));
    }
    else
    {
        m_dev->putOptionIfSupported(TOUPCAM_OPTION_BITDEPTH, wanted > 8 ? 1 : 0, "BITDEPTH");
        int high = 0;
        m_dev->getOption(TOUPCAM_OPTION_BITDEPTH, high);
        m_dev->getRawFormat(code, bits);
        bits = high != 0 ? bits : 8;
    }
    m_pfnc          = toupcam::pfncOf(code, bits);
    m_bytesPerPixel = bits > 8 ? 2 : 1;
    if (m_pfnc == 0 || !pixelLayout(m_pfnc).supported)
    {
        throw std::invalid_argument("ToupTekCamera: images of " + std::to_string(bits) + " bits cannot be stored; "
                                    "choose another with the option pixel_format (the camera offers "
                                    + joined(offered) + ")");
    }
    if (bits != wanted)
    {
        throw std::runtime_error("ToupTekCamera: the camera delivers " + std::to_string(bits) + " instead of "
                                 + std::to_string(wanted) + " bits");
    }
}

// ---------------------------------------------------------------------------
// Capabilities and ranges
// ---------------------------------------------------------------------------

bool ToupTekCamera::canSetExposure()
{
    uint32_t min = 0, max = 0;
    return m_dev->getExposureRangeUs(min, max) && min < max;
}

bool ToupTekCamera::canSetGain()
{
    uint32_t min = 0, max = 0;
    return m_dev->getGainRangePercent(min, max) && min < max;
}

bool ToupTekCamera::canSetFrameRate()
{
    return toupcam::hasPreciseFrameRate(m_model.flags);
}

bool ToupTekCamera::canSetBinning()
{
    return m_levels.size() > 1;
}

bool ToupTekCamera::canSetTrigger()
{
    return (m_model.flags & (TOUPCAM_FLAG_TRIGGER_SOFTWARE | TOUPCAM_FLAG_TRIGGER_EXTERNAL)) != 0;
}

bool ToupTekCamera::canSetRoi()
{
    return true;   // put_Roi works on every model, in the camera where it has ROI_HARDWARE
}

ValueRange ToupTekCamera::exposureRangeMs()
{
    uint32_t min = 0, max = 0;
    if (!m_dev->getExposureRangeUs(min, max) || min >= max)
    {
        return ValueRange();
    }
    return ValueRange{ true, min / 1000.0, max / 1000.0 };
}

ValueRange ToupTekCamera::frameRateRange()
{
    int min = 0, max = 0;
    if (!canSetFrameRate() || !m_dev->getOption(TOUPCAM_OPTION_MIN_PRECISE_FRAMERATE, min)
        || !m_dev->getOption(TOUPCAM_OPTION_MAX_PRECISE_FRAMERATE, max) || min <= 0 || min > max)
    {
        return ValueRange();
    }
    return ValueRange{ true, min / 10.0, max / 10.0 };
}

ValueRange ToupTekCamera::gainRangeDb()
{
    uint32_t min = 0, max = 0;
    if (!m_dev->getGainRangePercent(min, max) || min >= max)
    {
        return ValueRange();
    }
    return ValueRange{ true, toupcam::gainDb(min), toupcam::gainDb(max) };
}

std::vector<uint32_t> ToupTekCamera::binningValues()
{
    std::vector<uint32_t> values;
    for (const auto& l : m_levels)
    {
        values.push_back(l.first);
    }
    return values.empty() ? std::vector<uint32_t>{ 1 } : values;
}

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

bool ToupTekCamera::getExposureMs(double& ms)
{
    uint32_t us = 0;
    if (!m_dev->getExposureUs(us))
    {
        return false;
    }
    ms = us / 1000.0;
    return true;
}

bool ToupTekCamera::getFrameRate(double& fps)
{
    if (isRunning() && m_dev->getMeasuredFrameRate(fps) && fps > 0.0)
    {
        return true;
    }
    int tenthsFps = 0;
    if (canSetFrameRate() && m_dev->getOption(TOUPCAM_OPTION_PRECISE_FRAMERATE, tenthsFps) && tenthsFps > 0)
    {
        fps = tenthsFps / 10.0;
        return true;
    }
    return false;
}

bool ToupTekCamera::getGainDb(double& db)
{
    uint32_t percent = 0;
    if (!m_dev->getGainPercent(percent))
    {
        return false;
    }
    db = toupcam::gainDb(percent);
    return true;
}

bool ToupTekCamera::getBinning(uint32_t& factor)
{
    uint32_t level = 0;
    m_dev->getResolutionIndex(level);
    factor = toupcam::binningOfLevel(m_model.resolutions, level);
    return true;
}

bool ToupTekCamera::levelSize(int64_t& width, int64_t& height)
{
    uint32_t level = 0;
    if (!m_dev->getResolutionIndex(level) || level >= m_model.resolutions.size())
    {
        return false;
    }
    width  = m_model.resolutions[level].first;
    height = m_model.resolutions[level].second;
    return width > 0 && height > 0;
}

bool ToupTekCamera::getRoi(SensorRoi& roi)
{
    uint32_t b = 1;
    getBinning(b);
    SensorRoi d;
    uint32_t  x = 0, y = 0, w = 0, h = 0;
    if (m_dev->getRoi(x, y, w, h) && w > 0 && h > 0)
    {
        d = SensorRoi{ x, y, w, h };
    }
    else if (!levelSize(d.width, d.height))
    {
        return false;
    }
    roi = toSensor(d, b);
    return true;
}

bool ToupTekCamera::getSensorSize(int64_t& width, int64_t& height)
{
    if (m_model.resolutions.empty())
    {
        return false;
    }
    width  = m_model.resolutions[0].first;
    height = m_model.resolutions[0].second;
    return width > 0 && height > 0;
}

bool ToupTekCamera::getImageSize(int64_t& width, int64_t& height)
{
    return m_dev->getFinalSize(width, height);
}

int64_t ToupTekCamera::pixelFormat()
{
    return m_pfnc;
}

// ---------------------------------------------------------------------------
// Setters
// ---------------------------------------------------------------------------

bool ToupTekCamera::setExposureMs(double ms)
{
    uint32_t min = 0, max = 0;
    if (!m_dev->getExposureRangeUs(min, max))
    {
        return false;
    }
    int mode = 0;
    if (m_dev->getAutoExposure(mode) && mode != 0)
    {
        m_dev->putAutoExposure(0);
    }
    return m_dev->putExposureUs(toupcam::exposureUs(ms, min, max));
}

bool ToupTekCamera::setExposureAuto()
{
    return m_dev->putAutoExposure(1);   // the exposure only, see setup()
}

bool ToupTekCamera::setFrameRate(double fps)
{
    const ValueRange r = frameRateRange();
    if (!r.valid)
    {
        return false;
    }
    return m_dev->putOption(TOUPCAM_OPTION_PRECISE_FRAMERATE, static_cast<int>(std::lround(clampValue(fps, r.min, r.max) * 10.0)),
                            "PRECISE_FRAMERATE");
}

bool ToupTekCamera::disableFrameRateLimit()
{
    const ValueRange r = frameRateRange();
    if (r.valid)
    {
        return m_dev->putOption(TOUPCAM_OPTION_PRECISE_FRAMERATE, static_cast<int>(std::lround(r.max * 10.0)),
                                "PRECISE_FRAMERATE");
    }
    // The limit of the other models: none is the SDK's default, and it can only be set while stopped.
    int limit = 0;
    if (m_dev->getOption(TOUPCAM_OPTION_FRAMERATE, limit) && limit == 0)
    {
        return true;
    }
    return !isRunning() && m_dev->putOptionIfSupported(TOUPCAM_OPTION_FRAMERATE, 0, "FRAMERATE");
}

bool ToupTekCamera::setGainDb(double db)
{
    uint32_t min = 0, max = 0;
    return m_dev->getGainRangePercent(min, max) && m_dev->putGainPercent(toupcam::gainPercent(db, min, max));
}

bool ToupTekCamera::setGainAuto()
{
    return false;
}

// ---------------------------------------------------------------------------
// Temperature
// ---------------------------------------------------------------------------

bool ToupTekCamera::canSetTemperature()
{
    std::lock_guard<std::mutex> lk(m_streamMtx);
    return toupcam::canCool(m_model.flags) && !m_offline;
}

ValueRange ToupTekCamera::temperatureSetpointRangeC()
{
    int packed = 0;
    if (!canSetTemperature() || !m_dev->getOption(TOUPCAM_OPTION_TECTARGET_RANGE, packed))
    {
        return ValueRange();
    }
    return toupcam::tecTargetRangeC(packed);
}

bool ToupTekCamera::getTemperatureC(double& celsius)
{
    int t = 0;
    if (!toupcam::canReadTemperature(m_model.flags) || !m_dev->getTemperatureTenths(t))
    {
        return false;
    }
    celsius = toupcam::celsius(t);
    return true;
}

bool ToupTekCamera::getTemperatureSetpointC(double& celsius)
{
    int on = 0, target = 0;
    if (!canSetTemperature() || !m_dev->getOption(TOUPCAM_OPTION_TEC, on) || on == 0
        || !m_dev->getOption(TOUPCAM_OPTION_TECTARGET, target))
    {
        return false;
    }
    celsius = toupcam::celsius(target);
    return true;
}

bool ToupTekCamera::setTemperatureSetpointC(double celsius)
{
    if (!canSetTemperature())
    {
        return false;
    }
    const ValueRange r = temperatureSetpointRangeC();
    const double     c = r.valid ? clampValue(celsius, r.min, r.max) : celsius;
    return m_dev->putOption(TOUPCAM_OPTION_TECTARGET, toupcam::tenths(c), "TECTARGET")
           && m_dev->putOption(TOUPCAM_OPTION_TEC, 1, "TEC");
}

bool ToupTekCamera::disableCooling()
{
    return canSetTemperature() && m_dev->putOption(TOUPCAM_OPTION_TEC, 0, "TEC");
}

bool ToupTekCamera::getTemperatureReached(bool& reached)
{
    double setpoint = 0.0, now = 0.0;
    if (!getTemperatureSetpointC(setpoint) || !getTemperatureC(now))
    {
        return false;
    }
    reached = std::fabs(now - setpoint) <= kTemperatureToleranceC;
    return true;
}

bool ToupTekCamera::getPixelPitchUm(double& x, double& y)
{
    if (m_model.pixelUmX <= 0.0 || m_model.pixelUmY <= 0.0)
    {
        return false;
    }
    // float in the SDK: 3.76f is 3.7599999904...; to the precision it was written with.
    x = std::round(m_model.pixelUmX * 1000.0) / 1000.0;
    y = std::round(m_model.pixelUmY * 1000.0) / 1000.0;
    return true;
}

// ---------------------------------------------------------------------------
// Geometry (only reached while stopped; CameraBase restarts around it)
// ---------------------------------------------------------------------------

bool ToupTekCamera::doSetBinning(uint32_t factor)
{
    const uint32_t b = nearestBinning(factor, binningValues());
    const auto     it = std::find_if(m_levels.begin(), m_levels.end(), [b](const auto& l) { return l.first == b; });
    if (it == m_levels.end())
    {
        return b == 1;
    }
    const bool ok = m_dev->putResolutionIndex(it->second);
    // The ROI belonged to the other level: apply the wanted one again.
    return (m_fullRoi ? doResetRoi() : applyRoi(m_wantedRoi)) && ok;
}

bool ToupTekCamera::doSetRoi(const SensorRoi& roi)
{
    if (!applyRoi(roi))
    {
        return false;
    }
    m_fullRoi   = false;
    m_wantedRoi = roi;
    return true;
}

bool ToupTekCamera::doResetRoi()
{
    if (!m_dev->putRoi(0, 0, 0, 0))   // all zero: no ROI
    {
        return false;
    }
    m_fullRoi = true;
    return true;
}

bool ToupTekCamera::applyRoi(const SensorRoi& roi)
{
    uint32_t b = 1;
    getBinning(b);
    int64_t fullWidth = 0, fullHeight = 0;
    if (!levelSize(fullWidth, fullHeight))
    {
        return false;
    }
    // Hardware binning: the coordinates are those of the level (binned pixels).
    const SensorRoi d    = toBinned(roi, b);
    const int64_t   maxW = evenDown(fullWidth), maxH = evenDown(fullHeight);
    const int64_t   w    = std::min(std::max<int64_t>(evenDown(d.width), 8), maxW);
    const int64_t   h    = std::min(std::max<int64_t>(evenDown(d.height), 8), maxH);
    const int64_t   x    = std::min(std::max<int64_t>(evenDown(d.x), 0), evenDown(fullWidth - w));
    const int64_t   y    = std::min(std::max<int64_t>(evenDown(d.y), 0), evenDown(fullHeight - h));
    if (x == 0 && y == 0 && w == maxW && h == maxH)
    {
        return m_dev->putRoi(0, 0, 0, 0);
    }
    return m_dev->putRoi(static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(w),
                         static_cast<uint32_t>(h));
}

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------

void ToupTekCamera::onFrame(const ToupcamFrame& f)
{
    if (f.data == nullptr)
    {
        countRejected();   // the SDK reports an error in place of a frame
        return;
    }
    if (f.still)
    {
        return;
    }
    m_gaps.note(f.seq, monotonicNs());
    if (f.width != m_width || f.height != m_height)
    {
        countRejected();
        return;
    }
    deliverFrame(f.data, static_cast<uint64_t>(f.width) * f.height * m_bytesPerPixel);
}

void ToupTekCamera::onEvent(unsigned event)
{
    switch (toupcam::eventAction(event))
    {
    case toupcam::EventAction::Lost:
    {
        // The lock makes doStopStream() wait for this call, as reportDeviceLost() needs.
        std::lock_guard<std::mutex> lk(m_streamMtx);
        m_offline = true;
        if (m_streaming)
        {
            m_streaming = false;
            reportDeviceLost(event == TOUPCAM_EVENT_DISCONNECTED
                                 ? "the camera was disconnected (unplugged, or without power)"
                                 : "the SDK reports an error, the acquisition cannot go on");
        }
        break;
    }
    case toupcam::EventAction::Warn:
        if (!m_warnedNoFrame.exchange(true))
        {
            WARN(std::string("ToupTekCamera: the SDK reports ") + toupcam::eventName(event)
                 + " - no data from the camera for a while (further ones are not logged)");
        }
        break;
    case toupcam::EventAction::Overflow:
        if (m_overflows.fetch_add(1) == 0)
        {
            WARN(std::string("ToupTekCamera: ") + toupcam::eventName(event)
                 + ": a buffer of the camera or the SDK overflowed, frames were lost");
        }
        break;
    case toupcam::EventAction::Ignore:
        break;
    }
}

bool ToupTekCamera::doStartStream()
{
    int64_t width = 0, height = 0;
    if (!m_dev->getFinalSize(width, height))
    {
        ERR("ToupTekCamera: cannot read the image size - is the camera still connected?");
        return false;
    }
    m_width  = static_cast<uint32_t>(width);
    m_height = static_cast<uint32_t>(height);
    m_gaps.reset();
    m_overflows      = 0;
    m_warnedNoFrame  = false;
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        if (m_offline)
        {
            ERR("ToupTekCamera: the camera was disconnected; close it and open it again");
            return false;
        }
        m_streaming = true;
    }
    if (!m_dev->startStream([this](const ToupcamFrame& f) { onFrame(f); }, [this](unsigned e) { onEvent(e); }))
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        m_streaming = false;
        return false;
    }
    return true;
}

void ToupTekCamera::doStopStream()
{
    {
        std::lock_guard<std::mutex> lk(m_streamMtx);
        m_streaming = false;
    }
    m_dev->stopStream();   // not under the lock: it waits for the SDK's threads
    m_gaps.logSummary();
    int dropped = 0;
    if (m_dev->getOption(TOUPCAM_OPTION_NUMBER_DROP_FRAME, dropped) && dropped > 0)
    {
        WARN("ToupTekCamera: the SDK dropped " + std::to_string(dropped) + " frame(s) it had received");
    }
    if (m_overflows.load() > 1)
    {
        WARN("ToupTekCamera: " + std::to_string(m_overflows.load()) + " buffer overflows in this acquisition");
    }
}

void ToupTekCamera::doClose()
{
    m_dev->close();
}

} // namespace hik
