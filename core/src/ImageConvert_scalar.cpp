// Scalar reference kernels of convertToRgba(): the fallback on machines
// without a SIMD set, and the standard the SIMD sets are tested against
// (bit-identical, see ImageConvertKernels.h). Compiled with -ffp-contract=off.

#include "ImageConvertKernels.h"

namespace hik {
namespace convert {

namespace {

void load1U8(const uint8_t* src, size_t n, float* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
}

void load1U16(const uint16_t* src, size_t n, float* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
}

void load3U8(const uint8_t* src, size_t n, float* c0, float* c1, float* c2)
{
    for (size_t i = 0; i < n; ++i)
    {
        c0[i] = static_cast<float>(src[3 * i]);
        c1[i] = static_cast<float>(src[3 * i + 1]);
        c2[i] = static_cast<float>(src[3 * i + 2]);
    }
}

void load3U16(const uint16_t* src, size_t n, float* c0, float* c1, float* c2)
{
    for (size_t i = 0; i < n; ++i)
    {
        c0[i] = static_cast<float>(src[3 * i]);
        c1[i] = static_cast<float>(src[3 * i + 1]);
        c2[i] = static_cast<float>(src[3 * i + 2]);
    }
}

void scaleRow(const float* src, size_t n, float w, float* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        dst[i] = w * src[i];
    }
}

void axpy(const float* src, size_t n, float w, float* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        dst[i] = dst[i] + w * src[i];
    }
}

void hsum2(const float* src, size_t nOut, float w0, float w1, float* dst)
{
    for (size_t j = 0; j < nOut; ++j)
    {
        dst[j] = hsum2Value(src + 2 * j, w0, w1);
    }
}

void hsum4(const float* src, size_t nOut, const float* w, float* dst)
{
    for (size_t j = 0; j < nOut; ++j)
    {
        dst[j] = hsum4Value(src + 4 * j, w);
    }
}

void minMax(const float* src, size_t n, float* lo, float* hi)
{
    float l = *lo;
    float h = *hi;
    for (size_t i = 0; i < n; ++i)
    {
        l = src[i] < l ? src[i] : l;
        h = src[i] > h ? src[i] : h;
    }
    *lo = l;
    *hi = h;
}

void storeGray(const float* v, size_t n, Mapping m, uint8_t* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        storeGrayPixel(v[i], m, dst + 4 * i);
    }
}

void storeRgb(const float* r, const float* g, const float* b, size_t n, Mapping m, uint8_t* dst)
{
    for (size_t i = 0; i < n; ++i)
    {
        storeRgbPixel(r[i], g[i], b[i], m, dst + 4 * i);
    }
}

void demosaicRow(const float* up, const float* mid, const float* down, size_t n,
                 int redRow, int colorOdd, float* r, float* g, float* b)
{
    bayerRange(up, mid, down, n, 0, n, redRow, colorOdd, r, g, b);
}

const Kernels kScalar = {
    "scalar",
    load1U8, load1U16, load3U8, load3U16,
    scaleRow, axpy,
    hsum2, hsum4,
    minMax,
    storeGray, storeRgb,
    demosaicRow,
};

} // namespace

const Kernels& scalarKernels()
{
    return kScalar;
}

} // namespace convert
} // namespace hik
