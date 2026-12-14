#include "ImageConvert.h"

#include "ImageConvertKernels.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

// The pipeline of convertToRgba(): per target row, the source rows it covers
// are loaded into float planes (one plane per colour), summed with their
// vertical weights, reduced with the horizontal weights and written as RGBA.
// All inner loops are calls into a kernel set (ImageConvertKernels.h); only
// the generic channel gather and the horizontal pass for factors other than 2
// and 4 are plain loops here, the same for every set.

namespace hik {

namespace convert {

const Kernels* simdKernels()
{
#if defined(HIK_CONVERT_HAVE_NEON)
    return &neonKernels();        // NEON is part of every aarch64 CPU
#elif defined(HIK_CONVERT_HAVE_SSE41)
    static const bool supported = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("sse4.1") != 0;
    }();
    return supported ? &sse41Kernels() : nullptr;
#else
    return nullptr;
#endif
}

const Kernels& kernelsFor(bool forceScalar)
{
    if (!forceScalar)
    {
        if (const Kernels* k = simdKernels())
        {
            return *k;
        }
    }
    return scalarKernels();
}

} // namespace convert

namespace {

using convert::Kernels;
using convert::Mapping;

/// The source pixels that make up one target index along one axis.
struct Span
{
    uint32_t first;    ///< first source index
    uint32_t count;    ///< number of source indices
    uint32_t offset;   ///< their weights start at Axis::weights[offset]
};

/// Area weights along one axis, from n source to m target pixels.
struct Axis
{
    bool               identity = true;   ///< n == m: nothing to do
    uint32_t           factor   = 0;      ///< 2 or 4 if n == factor * m (regular spans), else 0
    std::vector<Span>  spans;
    std::vector<float> weights;
};

Axis makeAxis(uint32_t n, uint32_t m)
{
    Axis a;
    a.identity = (n == m);
    if (a.identity)
    {
        return a;
    }
    a.spans.resize(m);
    a.weights.reserve(static_cast<size_t>(n) + m);
    // Exact integer arithmetic in units of 1/m source pixel: target j covers
    // [j*n, (j+1)*n), source i covers [i*m, (i+1)*m). A weight is the overlap
    // divided by the target's extent n, so the weights of a span sum to 1.
    for (uint32_t j = 0; j < m; ++j)
    {
        const uint64_t lo = static_cast<uint64_t>(j) * n;
        const uint64_t hi = lo + n;
        const uint64_t i0 = lo / m;
        const uint64_t i1 = (hi + m - 1) / m;
        Span& s  = a.spans[j];
        s.first  = static_cast<uint32_t>(i0);
        s.count  = static_cast<uint32_t>(i1 - i0);
        s.offset = static_cast<uint32_t>(a.weights.size());
        for (uint64_t i = i0; i < i1; ++i)
        {
            const uint64_t overlap = std::min(hi, (i + 1) * m) - std::max(lo, i * m);
            a.weights.push_back(static_cast<float>(static_cast<double>(overlap) / static_cast<double>(n)));
        }
    }
    if (n % m == 0 && (n / m == 2 || n / m == 4))
    {
        a.factor = n / m;
    }
    return a;
}

template <typename T>
void loadStrided(const T* row, size_t n, uint32_t channels, uint32_t channel, float* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        dst[i] = static_cast<float>(row[i * channels + channel]);
    }
}

/// Mean of all channels of a pixel. Integer sums, one multiplication: the
/// result does not depend on the kernel set or on how the loop is vectorised.
template <typename T>
void loadMean(const T* row, size_t n, uint32_t channels, float* dst)
{
    const float share = 1.0f / static_cast<float>(channels);
    if (channels == 4)   // polarization images: a fixed count the compiler can vectorise
    {
        for (size_t i = 0; i < n; ++i)
        {
            const int32_t sum = static_cast<int32_t>(row[4 * i]) + row[4 * i + 1] + row[4 * i + 2]
                                + row[4 * i + 3];
            dst[i] = static_cast<float>(sum) * share;
        }
        return;
    }
    for (size_t i = 0; i < n; ++i)
    {
        uint64_t sum = 0;
        for (uint32_t c = 0; c < channels; ++c)
        {
            sum += row[i * channels + c];
        }
        dst[i] = static_cast<float>(sum) * share;
    }
}

void fillBlack(uint8_t* dst, size_t pixels)
{
    for (size_t i = 0; i < pixels; ++i)
    {
        dst[4 * i]     = 0;
        dst[4 * i + 1] = 0;
        dst[4 * i + 2] = 0;
        dst[4 * i + 3] = 255;
    }
}

bool fail(std::string* error, const char* message)
{
    if (error != nullptr)
    {
        *error = message;
    }
    return false;
}

bool isBayer(ColorLayout l)
{
    return l == ColorLayout::BayerRG || l == ColorLayout::BayerGR || l == ColorLayout::BayerGB
           || l == ColorLayout::BayerBG;
}

bool isYuv422(ColorLayout l)
{
    return l == ColorLayout::Yuv422Yuyv || l == ColorLayout::Yuv422Uyvy;
}

/// One conversion: plane bookkeeping, row caches and the row loop.
class Converter
{
public:
    Converter(const RgbaJob& job, const Kernels& k)
        : m_job(job), m_k(k),
          m_ax(makeAxis(job.width, job.outWidth)),
          m_ay(makeAxis(job.height, job.outHeight))
    {
        const size_t w  = job.width;
        const size_t ow = job.outWidth;

        if (isBayer(job.layout))
        {
            m_loader = Loader::Bayer;
            m_planes = 3;
            for (int c = 0; c < 3; ++c)
            {
                m_out[c] = c;
            }
            // R position (row, column parity) of the pattern at the image origin.
            m_redY = (job.layout == ColorLayout::BayerGB || job.layout == ColorLayout::BayerBG) ? 1 : 0;
            m_redX = (job.layout == ColorLayout::BayerGR || job.layout == ColorLayout::BayerBG) ? 1 : 0;
            m_mosaic.assign(kMosaicRows * w, 0.0f);
            for (size_t i = 0; i < kMosaicRows; ++i)
            {
                m_mosaicTag[i] = -1;
            }
        }
        else if (isYuv422(job.layout))
        {
            m_loader = Loader::Yuv422;
            m_planes = 3;
            for (int c = 0; c < 3; ++c)
            {
                m_out[c] = c;
            }
        }
        else if (job.layout == ColorLayout::Mean)
        {
            m_loader = Loader::Mean;
            m_planes = 1;
            m_gray   = true;
            for (int& plane : m_out)
            {
                plane = 0;
            }
        }
        else
        {
            const int* map = job.channelMap;
            m_gray = map[0] >= 0 && map[0] == map[1] && map[1] == map[2];
            if (job.channels == 1 || job.channels == 3)
            {
                // load1 / load3 give plane c = source channel c.
                m_loader = (job.channels == 1) ? Loader::One : Loader::Three;
                m_planes = job.channels;
                for (int c = 0; c < 3; ++c)
                {
                    m_out[c] = map[c];
                }
            }
            else
            {
                // Any other channel count: gather only the shown channels.
                m_loader = Loader::Strided;
                m_planes = 0;
                for (int c = 0; c < 3; ++c)
                {
                    m_out[c] = -1;
                    if (map[c] < 0)
                    {
                        continue;
                    }
                    for (uint32_t p = 0; p < m_planes; ++p)
                    {
                        if (m_srcChannel[p] == static_cast<uint32_t>(map[c]))
                        {
                            m_out[c] = static_cast<int>(p);
                        }
                    }
                    if (m_out[c] < 0)
                    {
                        m_srcChannel[m_planes] = static_cast<uint32_t>(map[c]);
                        m_out[c] = static_cast<int>(m_planes++);
                    }
                }
            }
        }
        for (int c = 0; c < 3; ++c)
        {
            if (m_out[c] >= 0)
            {
                m_used[m_out[c]] = true;
            }
        }

        for (RowSet& rs : m_rows)
        {
            rs.data.assign(m_planes * w, 0.0f);
            for (uint32_t p = 0; p < m_planes; ++p)
            {
                rs.ptr[p] = rs.data.data() + p * w;
            }
        }
        if (!m_ay.identity)
        {
            m_acc.assign(m_planes * w, 0.0f);
            for (uint32_t p = 0; p < m_planes; ++p)
            {
                m_accPtr[p] = m_acc.data() + p * w;
            }
        }
        if (!m_ax.identity)
        {
            m_hout.assign(m_planes * ow, 0.0f);
            for (uint32_t p = 0; p < m_planes; ++p)
            {
                m_houtPtr[p] = m_hout.data() + p * ow;
            }
        }
        m_zero.assign(ow, 0.0f);
    }

    /// One pass over the image: write RGBA to @p dst, or only collect
    /// minimum and maximum (@p minMaxPass; @p dst unused).
    void run(bool minMaxPass, Mapping m, uint8_t* dst)
    {
        for (RowSet& rs : m_rows)
        {
            rs.y = -1;
        }
        const size_t ow = m_job.outWidth;
        for (uint32_t k = 0; k < m_job.outHeight; ++k)
        {
            const float* const* out = horizontal(vertical(k));
            if (minMaxPass)
            {
                for (uint32_t p = 0; p < m_planes; ++p)
                {
                    if (m_used[p])
                    {
                        m_k.minMax(out[p], ow, &m_lo, &m_hi);
                    }
                }
            }
            else
            {
                store(out, m, dst + static_cast<size_t>(k) * ow * 4);
            }
        }
    }

    float lo() const { return m_lo; }
    float hi() const { return m_hi; }

private:
    enum class Loader { One, Three, Strided, Bayer, Yuv422, Mean };

    /// Planes of one source row, tagged with the row index.
    struct RowSet
    {
        int64_t            y = -1;
        std::vector<float> data;
        float*             ptr[3] = { nullptr, nullptr, nullptr };
    };

    static constexpr size_t kMosaicRows = 4;   ///< 3 rows per demosaic + 1 to load the next one

    const uint8_t*  src8() const  { return static_cast<const uint8_t*>(m_job.src); }
    const uint16_t* src16() const { return static_cast<const uint16_t*>(m_job.src); }

    /// The planes of target row @p k before the horizontal pass (width = source width).
    const float* const* vertical(uint32_t k)
    {
        if (m_ay.identity)
        {
            return fetch(k).ptr;
        }
        const Span& s = m_ay.spans[k];
        for (uint32_t t = 0; t < s.count; ++t)
        {
            const RowSet& rs = fetch(s.first + t);
            const float   w  = m_ay.weights[s.offset + t];
            for (uint32_t p = 0; p < m_planes; ++p)
            {
                if (!m_used[p])
                {
                    continue;
                }
                if (t == 0)
                {
                    m_k.scaleRow(rs.ptr[p], m_job.width, w, m_accPtr[p]);
                }
                else
                {
                    m_k.axpy(rs.ptr[p], m_job.width, w, m_accPtr[p]);
                }
            }
        }
        return m_accPtr;
    }

    /// The planes after the horizontal pass (width = target width).
    const float* const* horizontal(const float* const* rows)
    {
        if (m_ax.identity)
        {
            return rows;
        }
        const size_t ow = m_job.outWidth;
        const float* w  = m_ax.weights.data();
        for (uint32_t p = 0; p < m_planes; ++p)
        {
            if (!m_used[p])
            {
                continue;
            }
            if (m_ax.factor == 2)
            {
                m_k.hsum2(rows[p], ow, w[0], w[1], m_houtPtr[p]);
            }
            else if (m_ax.factor == 4)
            {
                m_k.hsum4(rows[p], ow, w, m_houtPtr[p]);
            }
            else
            {
                // Spans of varying length: no SIMD set gains here, the cost is
                // 1/factor of the vertical pass.
                const float* src = rows[p];
                float*       dst = m_houtPtr[p];
                for (size_t j = 0; j < ow; ++j)
                {
                    const Span&  s  = m_ax.spans[j];
                    const float* ws = w + s.offset;
                    float a = ws[0] * src[s.first];
                    for (uint32_t t = 1; t < s.count; ++t)
                    {
                        a = a + ws[t] * src[s.first + t];
                    }
                    dst[j] = a;
                }
            }
        }
        return m_houtPtr;
    }

    void store(const float* const* out, Mapping m, uint8_t* dst)
    {
        const size_t ow = m_job.outWidth;
        if (m_gray)
        {
            m_k.storeGray(out[m_out[0]], ow, m, dst);
            return;
        }
        const float* rgb[3];
        for (int c = 0; c < 3; ++c)
        {
            rgb[c] = (m_out[c] < 0) ? m_zero.data() : out[m_out[c]];
        }
        m_k.storeRgb(rgb[0], rgb[1], rgb[2], ow, m, dst);
    }

    /// The planes of source row @p y; the last two rows stay loaded, so a row
    /// that contributes to two target rows (or more, when enlarging) is loaded once.
    RowSet& fetch(uint32_t y)
    {
        for (int i = 0; i < 2; ++i)
        {
            if (m_rows[i].y == static_cast<int64_t>(y))
            {
                m_lastRow = i;
                return m_rows[i];
            }
        }
        const int i = 1 - m_lastRow;
        loadRow(y, m_rows[i].ptr);
        m_rows[i].y = y;
        m_lastRow   = i;
        return m_rows[i];
    }

    void loadRow(uint32_t y, float* const* planes)
    {
        const size_t w   = m_job.width;
        const size_t row = static_cast<size_t>(y) * w * m_job.channels;   // sample index of the row
        const bool   u8  = (m_job.depth == PixelDepth::UInt8);
        switch (m_loader)
        {
        case Loader::One:
            if (u8) { m_k.load1U8(src8() + row, w, planes[0]); }
            else    { m_k.load1U16(src16() + row, w, planes[0]); }
            break;
        case Loader::Three:
            if (u8) { m_k.load3U8(src8() + row, w, planes[0], planes[1], planes[2]); }
            else    { m_k.load3U16(src16() + row, w, planes[0], planes[1], planes[2]); }
            break;
        case Loader::Strided:
            for (uint32_t p = 0; p < m_planes; ++p)
            {
                if (u8) { loadStrided(src8() + row, w, m_job.channels, m_srcChannel[p], planes[p]); }
                else    { loadStrided(src16() + row, w, m_job.channels, m_srcChannel[p], planes[p]); }
            }
            break;
        case Loader::Bayer:
        {
            // Mirror at the top and bottom border (reflect-101) keeps the colour parity.
            const uint32_t h   = m_job.height;
            const uint32_t yUp = (y == 0) ? 1 : y - 1;
            const uint32_t yDn = (y + 1 == h) ? h - 2 : y + 1;
            const float* rows[3];
            mosaicRows(yUp, y, yDn, rows);
            const int redRow   = (static_cast<int>(y & 1u) == m_redY) ? 1 : 0;
            const int colorOdd = redRow ? m_redX : 1 - m_redX;
            m_k.demosaicRow(rows[0], rows[1], rows[2], w, redRow, colorOdd, planes[0], planes[1], planes[2]);
            break;
        }
        case Loader::Yuv422:
            // The same code for every kernel set (see yuv422Row()).
            convert::yuv422Row(src8() + row, w, m_job.layout == ColorLayout::Yuv422Uyvy ? 1 : 0,
                               planes[0], planes[1], planes[2]);
            break;
        case Loader::Mean:
            if (u8) { loadMean(src8() + row, w, m_job.channels, planes[0]); }
            else    { loadMean(src16() + row, w, m_job.channels, planes[0]); }
            break;
        }
    }

    /// Mosaic rows a, b, c as float; loads only those not cached, and never
    /// into a slot that holds one of the three.
    void mosaicRows(uint32_t a, uint32_t b, uint32_t c, const float** out)
    {
        const int64_t need[3] = { a, b, c };
        const size_t  w = m_job.width;
        for (int i = 0; i < 3; ++i)
        {
            size_t slot = kMosaicRows;
            for (size_t s = 0; s < kMosaicRows; ++s)
            {
                if (m_mosaicTag[s] == need[i])
                {
                    slot = s;
                }
            }
            if (slot == kMosaicRows)
            {
                for (size_t s = 0; s < kMosaicRows && slot == kMosaicRows; ++s)
                {
                    const int64_t t = m_mosaicTag[s];
                    if (t != need[0] && t != need[1] && t != need[2])
                    {
                        slot = s;
                    }
                }
                const size_t sample = static_cast<size_t>(need[i]) * w;
                float*       dst    = m_mosaic.data() + slot * w;
                if (m_job.depth == PixelDepth::UInt8)
                {
                    m_k.load1U8(src8() + sample, w, dst);
                }
                else
                {
                    m_k.load1U16(src16() + sample, w, dst);
                }
                m_mosaicTag[slot] = need[i];
            }
            out[i] = m_mosaic.data() + slot * w;
        }
    }

    const RgbaJob& m_job;
    const Kernels& m_k;
    const Axis     m_ax;
    const Axis     m_ay;

    Loader   m_loader = Loader::One;
    uint32_t m_planes = 1;                         ///< planes computed per source row (1..3)
    int      m_out[3] = { -1, -1, -1 };            ///< plane shown as R, G, B; -1 = black
    bool     m_used[3] = { false, false, false };  ///< plane is shown
    bool     m_gray = false;
    uint32_t m_srcChannel[3] = { 0, 0, 0 };        ///< Strided: source channel of each plane
    int      m_redY = 0;                           ///< Bayer: parity of the rows with R
    int      m_redX = 0;                           ///< Bayer: parity of the R columns in them

    RowSet              m_rows[2];
    int                 m_lastRow = 0;
    std::vector<float>  m_acc;
    float*              m_accPtr[3] = { nullptr, nullptr, nullptr };
    std::vector<float>  m_hout;
    float*              m_houtPtr[3] = { nullptr, nullptr, nullptr };
    std::vector<float>  m_zero;
    std::vector<float>  m_mosaic;
    int64_t             m_mosaicTag[kMosaicRows] = { -1, -1, -1, -1 };

    float m_lo = std::numeric_limits<float>::infinity();
    float m_hi = -std::numeric_limits<float>::infinity();
};

} // namespace

bool convertToRgba(const RgbaJob& job, uint8_t* dst, std::string* error)
{
    if (job.src == nullptr || dst == nullptr)
    {
        return fail(error, "convertToRgba: source or target is null");
    }
    if (job.depth != PixelDepth::UInt8 && job.depth != PixelDepth::UInt16)
    {
        return fail(error, "convertToRgba: only uint8 and uint16 samples are supported");
    }
    if (job.width == 0 || job.height == 0 || job.channels == 0)
    {
        return fail(error, "convertToRgba: the source image is empty");
    }
    if (job.outWidth == 0 || job.outHeight == 0)
    {
        return fail(error, "convertToRgba: the target size is empty");
    }
    if (isBayer(job.layout))
    {
        if (job.channels != 1)
        {
            return fail(error, "convertToRgba: a Bayer mosaic has exactly one channel");
        }
        if (job.width < 2 || job.height < 2)
        {
            return fail(error, "convertToRgba: a Bayer mosaic needs at least 2 x 2 pixels");
        }
    }
    else if (isYuv422(job.layout))
    {
        if (job.channels != 2 || job.depth != PixelDepth::UInt8)
        {
            return fail(error, "convertToRgba: YUV 4:2:2 has exactly two uint8 channels");
        }
        if (job.width % 2 != 0)
        {
            return fail(error, "convertToRgba: YUV 4:2:2 needs an even width");
        }
    }
    else if (job.layout == ColorLayout::Mean)
    {
        // Any channel count and depth.
    }
    else if (job.layout == ColorLayout::Channels)
    {
        for (int c = 0; c < 3; ++c)
        {
            const int ch = job.channelMap[c];
            if (ch < -1 || ch >= static_cast<int64_t>(job.channels))
            {
                return fail(error, "convertToRgba: channel index out of range");
            }
        }
    }
    else
    {
        return fail(error, "convertToRgba: unknown colour layout");
    }
    if (!job.autoRange && !(std::isfinite(job.lo) && std::isfinite(job.hi) && job.hi > job.lo))
    {
        return fail(error, "convertToRgba: the value range needs finite lo < hi");
    }

    const size_t pixels = static_cast<size_t>(job.outWidth) * job.outHeight;
    if (job.layout == ColorLayout::Channels && job.channelMap[0] < 0 && job.channelMap[1] < 0
        && job.channelMap[2] < 0)
    {
        fillBlack(dst, pixels);   // nothing shown
        return true;
    }

    Converter conv(job, convert::kernelsFor(job.forceScalar));
    Mapping   m{};
    if (job.autoRange)
    {
        conv.run(true, m, nullptr);
        const float lo = conv.lo();
        const float hi = conv.hi();
        // Flat within float precision (a constant image after area weights
        // that do not sum to exactly 1): black, as the debug window does.
        if (!(hi - lo > 1e-5f * std::max(std::fabs(lo), std::fabs(hi))))
        {
            fillBlack(dst, pixels);
            return true;
        }
        m.lo    = lo;
        m.scale = static_cast<float>(255.0 / (static_cast<double>(hi) - static_cast<double>(lo)));
    }
    else
    {
        m.lo    = static_cast<float>(job.lo);
        m.scale = static_cast<float>(255.0 / (job.hi - job.lo));
    }
    conv.run(false, m, dst);
    return true;
}

const char* convertKernelName()
{
    return convert::kernelsFor(false).name;
}

} // namespace hik
