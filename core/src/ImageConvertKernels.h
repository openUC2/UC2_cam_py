#ifndef UC2HIK_IMAGECONVERTKERNELS_H
#define UC2HIK_IMAGECONVERTKERNELS_H

// Internal to ImageConvert*.cpp and core/tests/test_image_convert.cpp.
//
// The inner loops of convertToRgba() exist as three kernel sets: scalar
// (ImageConvert_scalar.cpp), SSE4.1 (ImageConvert_sse41.cpp) and NEON
// (ImageConvert_neon.cpp). All three must give BIT-IDENTICAL results, which
// the tests check with memcmp. That holds because:
//
//  - every kernel performs the same float operations in the same order as the
//    element functions below (each SIMD lane computes exactly what the scalar
//    code computes for that element);
//  - nothing is fused: all ImageConvert*.cpp are compiled with
//    -ffp-contract=off, and the SIMD code uses separate multiply and add
//    (no FMA intrinsics);
//  - float -> integer conversion truncates everywhere;
//  - the SIMD kernels compute the elements that do not fill a whole vector
//    with these same element functions.
//
// Only C headers here on purpose: the SIMD files are compiled with extra ISA
// flags (-msse4.1) and must not instantiate inline C++ library code, which the
// linker could then pick for other files and so run SSE4.1 code on a CPU
// without it.

#include <stddef.h>
#include <stdint.h>

namespace hik {
namespace convert {

/// The 8-bit mapping v -> clamp((v - lo) * scale + 0.5, 0, 255), truncated.
struct Mapping
{
    float lo;
    float scale;
};

/// One kernel set. n counts elements (pixels of one plane), nOut target pixels.
struct Kernels
{
    const char* name;

    /// Convert n samples to float.
    void (*load1U8)(const uint8_t* src, size_t n, float* dst);
    void (*load1U16)(const uint16_t* src, size_t n, float* dst);
    /// Split n interleaved 3-channel pixels into three float planes.
    void (*load3U8)(const uint8_t* src, size_t n, float* c0, float* c1, float* c2);
    void (*load3U16)(const uint16_t* src, size_t n, float* c0, float* c1, float* c2);

    /// dst = w * src
    void (*scaleRow)(const float* src, size_t n, float w, float* dst);
    /// dst = dst + w * src
    void (*axpy)(const float* src, size_t n, float w, float* dst);

    /// dst[j] = w0 * src[2j] + w1 * src[2j+1]   (reads 2 * nOut elements)
    void (*hsum2)(const float* src, size_t nOut, float w0, float w1, float* dst);
    /// dst[j] = ((w[0] src[4j] + w[1] src[4j+1]) + w[2] src[4j+2]) + w[3] src[4j+3]
    void (*hsum4)(const float* src, size_t nOut, const float* w, float* dst);

    /// *lo = min(*lo, src[..]), *hi = max(*hi, src[..])
    void (*minMax)(const float* src, size_t n, float* lo, float* hi);

    /// Write n RGBA pixels: grey (R = G = B) or three planes.
    void (*storeGray)(const float* v, size_t n, Mapping m, uint8_t* dst);
    void (*storeRgb)(const float* r, const float* g, const float* b, size_t n, Mapping m, uint8_t* dst);

    /// Bilinear demosaic of one mosaic row @p mid (n >= 2) with its neighbour
    /// rows @p up and @p down (already mirrored at the image border).
    /// @p redRow: this row holds R samples (else B). @p colorOdd: the R/B
    /// sample sits at odd x (else at even x); the other columns are green.
    void (*demosaicRow)(const float* up, const float* mid, const float* down, size_t n,
                        int redRow, int colorOdd, float* r, float* g, float* b);
};

/// The scalar reference set (always available).
const Kernels& scalarKernels();
/// SSE4.1 set; defined only in a build for x86-64 (HIK_CONVERT_HAVE_SSE41).
const Kernels& sse41Kernels();
/// NEON set; defined only in a build for aarch64 (HIK_CONVERT_HAVE_NEON).
const Kernels& neonKernels();

/// The SIMD set this machine can run, or nullptr if there is none.
const Kernels* simdKernels();
/// The set convertToRgba() uses: simdKernels() unless @p forceScalar or there is none.
const Kernels& kernelsFor(bool forceScalar);

// ---------------------------------------------------------------------------
// Element functions: the definition of every kernel, shared by all sets.
// static: each file gets its own copy, compiled with that file's flags.
// ---------------------------------------------------------------------------

static inline uint8_t mapValue(float v, Mapping m)
{
    float t = v - m.lo;
    t = t * m.scale;
    t = t + 0.5f;
    t = t > 0.0f ? t : 0.0f;       // = max(t, 0), as _mm_max_ps / vmaxq_f32 for every non-NaN t
    t = t < 255.0f ? t : 255.0f;   // = min(t, 255)
    return static_cast<uint8_t>(static_cast<int32_t>(t));
}

static inline void storeGrayPixel(float v, Mapping m, uint8_t* dst)
{
    const uint8_t g = mapValue(v, m);
    dst[0] = g;
    dst[1] = g;
    dst[2] = g;
    dst[3] = 255;
}

static inline void storeRgbPixel(float r, float g, float b, Mapping m, uint8_t* dst)
{
    dst[0] = mapValue(r, m);
    dst[1] = mapValue(g, m);
    dst[2] = mapValue(b, m);
    dst[3] = 255;
}

static inline float hsum2Value(const float* s, float w0, float w1)
{
    return (w0 * s[0]) + (w1 * s[1]);
}

static inline float hsum4Value(const float* s, const float* w)
{
    float a = w[0] * s[0];
    a = a + w[1] * s[1];
    a = a + w[2] * s[2];
    a = a + w[3] * s[3];
    return a;
}

/// Demosaic pixel x of a mosaic row; xl/xr are its (mirrored) neighbours.
static inline void bayerPixel(const float* up, const float* mid, const float* down,
                              size_t x, size_t xl, size_t xr, int redRow, int colorPixel,
                              float* r, float* g, float* b)
{
    const float c  = mid[x];
    const float lr = mid[xl] + mid[xr];
    const float ud = up[x] + down[x];
    if (colorPixel)
    {
        const float cross = (lr + ud) * 0.25f;
        const float diag  = ((up[xl] + up[xr]) + (down[xl] + down[xr])) * 0.25f;
        if (redRow) { *r = c;    *g = cross; *b = diag; }
        else        { *r = diag; *g = cross; *b = c;    }
    }
    else
    {
        const float h = lr * 0.5f;
        const float v = ud * 0.5f;
        if (redRow) { *r = h; *g = c; *b = v; }
        else        { *r = v; *g = c; *b = h; }
    }
}

/// Demosaic the pixels [x0, x1) of a row of width n >= 2, mirroring at the
/// left and right border (reflect-101: -1 -> 1, n -> n-2).
static inline void bayerRange(const float* up, const float* mid, const float* down, size_t n,
                              size_t x0, size_t x1, int redRow, int colorOdd,
                              float* r, float* g, float* b)
{
    for (size_t x = x0; x < x1; ++x)
    {
        const size_t xl = (x == 0) ? 1 : x - 1;
        const size_t xr = (x + 1 == n) ? n - 2 : x + 1;
        const int colorPixel = (static_cast<int>(x & 1u) == colorOdd) ? 1 : 0;
        bayerPixel(up, mid, down, x, xl, xr, redRow, colorPixel, r + x, g + x, b + x);
    }
}

/// One pixel of YUV 4:2:2, BT.601 limited range (Y 16..235, U/V 16..240 around
/// 128), to R, G, B in 0..255. Not clamped: the mapping to 8 bit clamps.
static inline void yuvPixel(float y, float u, float v, float* r, float* g, float* b)
{
    const float yy = (y - 16.0f) * 1.164383f;
    const float cb = u - 128.0f;
    const float cr = v - 128.0f;
    *r = yy + 1.596027f * cr;
    *g = (yy - 0.391762f * cb) - 0.812968f * cr;
    *b = yy + 2.017232f * cb;
}

/// Convert one YUV 4:2:2 row of @p n pixels (n even) to three float planes.
/// @p uyvy: the byte order is U Y0 V Y1, else Y0 U Y1 V (YUYV).
///
/// No kernel set has its own version: ImageConvert.cpp calls this one for all
/// of them, so the results are bit-identical by construction. A SIMD version
/// comes only when a measurement asks for it.
static inline void yuv422Row(const uint8_t* src, size_t n, int uyvy, float* r, float* g, float* b)
{
    const int y0 = uyvy ? 1 : 0;
    const int uo = uyvy ? 0 : 1;
    for (size_t x = 0; x + 1 < n; x += 2)
    {
        const uint8_t* s = src + 2 * x;
        const float u = static_cast<float>(s[uo]);
        const float v = static_cast<float>(s[uo + 2]);
        yuvPixel(static_cast<float>(s[y0]), u, v, r + x, g + x, b + x);
        yuvPixel(static_cast<float>(s[y0 + 2]), u, v, r + x + 1, g + x + 1, b + x + 1);
    }
}

} // namespace convert
} // namespace hik

#endif // UC2HIK_IMAGECONVERTKERNELS_H
