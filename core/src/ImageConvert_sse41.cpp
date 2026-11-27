// SSE4.1 kernels of convertToRgba() (x86-64). Built only for x86-64, with
// -msse4.1 and -ffp-contract=off for this file alone; chosen at run time only
// if the CPU has SSE4.1 (ImageConvert.cpp).
//
// Rules (ImageConvertKernels.h): bit-identical to the scalar kernels, the rest
// of a row that does not fill a vector goes through the element functions, and
// no C++ library header here - an inline function compiled with -msse4.1
// could otherwise be picked by the linker for other files.

#include <smmintrin.h>   // SSE4.1, includes SSSE3 (pshufb)

#include "ImageConvertKernels.h"

#if defined(HIK_CONVERT_HAVE_SSE41)

namespace hik {
namespace convert {

namespace {

inline __m128i loadI(const void* p)
{
    return _mm_loadu_si128(static_cast<const __m128i*>(p));
}

inline void storeI(void* p, __m128i v)
{
    _mm_storeu_si128(static_cast<__m128i*>(p), v);
}

/// 16 bytes -> 16 floats.
inline void u8x16ToFloat(__m128i v, float* dst)
{
    _mm_storeu_ps(dst,      _mm_cvtepi32_ps(_mm_cvtepu8_epi32(v)));
    _mm_storeu_ps(dst + 4,  _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(v, 4))));
    _mm_storeu_ps(dst + 8,  _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(v, 8))));
    _mm_storeu_ps(dst + 12, _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_srli_si128(v, 12))));
}

/// 8 uint16 -> 8 floats.
inline void u16x8ToFloat(__m128i v, float* dst)
{
    _mm_storeu_ps(dst,     _mm_cvtepi32_ps(_mm_cvtepu16_epi32(v)));
    _mm_storeu_ps(dst + 4, _mm_cvtepi32_ps(_mm_cvtepu16_epi32(_mm_srli_si128(v, 8))));
}

void load1U8(const uint8_t* src, size_t n, float* dst)
{
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        u8x16ToFloat(loadI(src + i), dst + i);
    }
    for (; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
}

void load1U16(const uint16_t* src, size_t n, float* dst)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
        u16x8ToFloat(loadI(src + i), dst + i);
    }
    for (; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
}

/// 16 RGB pixels (48 bytes in a, b, c) -> one channel as 16 bytes: each pshufb
/// picks that channel's bytes of one register into their target positions,
/// -1 lanes become 0, and the three parts are or-ed together.
void load3U8(const uint8_t* src, size_t n, float* c0, float* c1, float* c2)
{
    const __m128i m0a = _mm_setr_epi8(0, 3, 6, 9, 12, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m0b = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 2, 5, 8, 11, 14, -1, -1, -1, -1, -1);
    const __m128i m0c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1, 4, 7, 10, 13);
    const __m128i m1a = _mm_setr_epi8(1, 4, 7, 10, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m1b = _mm_setr_epi8(-1, -1, -1, -1, -1, 0, 3, 6, 9, 12, 15, -1, -1, -1, -1, -1);
    const __m128i m1c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 2, 5, 8, 11, 14);
    const __m128i m2a = _mm_setr_epi8(2, 5, 8, 11, 14, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m2b = _mm_setr_epi8(-1, -1, -1, -1, -1, 1, 4, 7, 10, 13, -1, -1, -1, -1, -1, -1);
    const __m128i m2c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 3, 6, 9, 12, 15);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        const uint8_t* p = src + 3 * i;
        const __m128i a = loadI(p);
        const __m128i b = loadI(p + 16);
        const __m128i c = loadI(p + 32);
        u8x16ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m0a), _mm_shuffle_epi8(b, m0b)),
                                  _mm_shuffle_epi8(c, m0c)), c0 + i);
        u8x16ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m1a), _mm_shuffle_epi8(b, m1b)),
                                  _mm_shuffle_epi8(c, m1c)), c1 + i);
        u8x16ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m2a), _mm_shuffle_epi8(b, m2b)),
                                  _mm_shuffle_epi8(c, m2c)), c2 + i);
    }
    for (; i < n; ++i)
    {
        c0[i] = static_cast<float>(src[3 * i]);
        c1[i] = static_cast<float>(src[3 * i + 1]);
        c2[i] = static_cast<float>(src[3 * i + 2]);
    }
}

/// 8 RGB pixels of uint16 (48 bytes) -> one channel as 8 uint16, the same way
/// with byte pairs.
void load3U16(const uint16_t* src, size_t n, float* c0, float* c1, float* c2)
{
    const __m128i m0a = _mm_setr_epi8(0, 1, 6, 7, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m0b = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 2, 3, 8, 9, 14, 15, -1, -1, -1, -1);
    const __m128i m0c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 4, 5, 10, 11);
    const __m128i m1a = _mm_setr_epi8(2, 3, 8, 9, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m1b = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 4, 5, 10, 11, -1, -1, -1, -1, -1, -1);
    const __m128i m1c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 6, 7, 12, 13);
    const __m128i m2a = _mm_setr_epi8(4, 5, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i m2b = _mm_setr_epi8(-1, -1, -1, -1, 0, 1, 6, 7, 12, 13, -1, -1, -1, -1, -1, -1);
    const __m128i m2c = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 2, 3, 8, 9, 14, 15);
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
        const uint16_t* p = src + 3 * i;
        const __m128i a = loadI(p);
        const __m128i b = loadI(p + 8);
        const __m128i c = loadI(p + 16);
        u16x8ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m0a), _mm_shuffle_epi8(b, m0b)),
                                  _mm_shuffle_epi8(c, m0c)), c0 + i);
        u16x8ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m1a), _mm_shuffle_epi8(b, m1b)),
                                  _mm_shuffle_epi8(c, m1c)), c1 + i);
        u16x8ToFloat(_mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, m2a), _mm_shuffle_epi8(b, m2b)),
                                  _mm_shuffle_epi8(c, m2c)), c2 + i);
    }
    for (; i < n; ++i)
    {
        c0[i] = static_cast<float>(src[3 * i]);
        c1[i] = static_cast<float>(src[3 * i + 1]);
        c2[i] = static_cast<float>(src[3 * i + 2]);
    }
}

void scaleRow(const float* src, size_t n, float w, float* dst)
{
    const __m128 vw = _mm_set1_ps(w);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
    {
        _mm_storeu_ps(dst + i, _mm_mul_ps(vw, _mm_loadu_ps(src + i)));
    }
    for (; i < n; ++i)
    {
        dst[i] = w * src[i];
    }
}

void axpy(const float* src, size_t n, float w, float* dst)
{
    const __m128 vw = _mm_set1_ps(w);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
    {
        _mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_mul_ps(vw, _mm_loadu_ps(src + i))));
    }
    for (; i < n; ++i)
    {
        dst[i] = dst[i] + w * src[i];
    }
}

void hsum2(const float* src, size_t nOut, float w0, float w1, float* dst)
{
    const __m128 v0 = _mm_set1_ps(w0);
    const __m128 v1 = _mm_set1_ps(w1);
    size_t j = 0;
    for (; j + 4 <= nOut; j += 4)
    {
        const __m128 a    = _mm_loadu_ps(src + 2 * j);
        const __m128 b    = _mm_loadu_ps(src + 2 * j + 4);
        const __m128 even = _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0));
        const __m128 odd  = _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1));
        _mm_storeu_ps(dst + j, _mm_add_ps(_mm_mul_ps(v0, even), _mm_mul_ps(v1, odd)));
    }
    for (; j < nOut; ++j)
    {
        dst[j] = hsum2Value(src + 2 * j, w0, w1);
    }
}

void hsum4(const float* src, size_t nOut, const float* w, float* dst)
{
    const __m128 v0 = _mm_set1_ps(w[0]);
    const __m128 v1 = _mm_set1_ps(w[1]);
    const __m128 v2 = _mm_set1_ps(w[2]);
    const __m128 v3 = _mm_set1_ps(w[3]);
    size_t j = 0;
    for (; j + 4 <= nOut; j += 4)
    {
        // Rows = 4 target pixels; after the transpose each register holds one tap of all four.
        __m128 t0 = _mm_loadu_ps(src + 4 * j);
        __m128 t1 = _mm_loadu_ps(src + 4 * j + 4);
        __m128 t2 = _mm_loadu_ps(src + 4 * j + 8);
        __m128 t3 = _mm_loadu_ps(src + 4 * j + 12);
        _MM_TRANSPOSE4_PS(t0, t1, t2, t3);
        __m128 a = _mm_mul_ps(v0, t0);
        a = _mm_add_ps(a, _mm_mul_ps(v1, t1));
        a = _mm_add_ps(a, _mm_mul_ps(v2, t2));
        a = _mm_add_ps(a, _mm_mul_ps(v3, t3));
        _mm_storeu_ps(dst + j, a);
    }
    for (; j < nOut; ++j)
    {
        dst[j] = hsum4Value(src + 4 * j, w);
    }
}

void minMax(const float* src, size_t n, float* lo, float* hi)
{
    float l = *lo;
    float h = *hi;
    size_t i = 0;
    if (n >= 4)
    {
        __m128 vl = _mm_set1_ps(l);
        __m128 vh = _mm_set1_ps(h);
        for (; i + 4 <= n; i += 4)
        {
            const __m128 v = _mm_loadu_ps(src + i);
            vl = _mm_min_ps(vl, v);
            vh = _mm_max_ps(vh, v);
        }
        float bl[4];
        float bh[4];
        _mm_storeu_ps(bl, vl);
        _mm_storeu_ps(bh, vh);
        for (int k = 0; k < 4; ++k)
        {
            l = bl[k] < l ? bl[k] : l;
            h = bh[k] > h ? bh[k] : h;
        }
    }
    for (; i < n; ++i)
    {
        l = src[i] < l ? src[i] : l;
        h = src[i] > h ? src[i] : h;
    }
    *lo = l;
    *hi = h;
}

/// The mapping of mapValue() on 16 floats -> 16 bytes.
struct Mapper
{
    __m128 lo, scale, half, zero, top;

    explicit Mapper(Mapping m)
        : lo(_mm_set1_ps(m.lo)), scale(_mm_set1_ps(m.scale)), half(_mm_set1_ps(0.5f)),
          zero(_mm_setzero_ps()), top(_mm_set1_ps(255.0f))
    {
    }

    __m128i map4(const float* p) const
    {
        __m128 t = _mm_sub_ps(_mm_loadu_ps(p), lo);
        t = _mm_mul_ps(t, scale);
        t = _mm_add_ps(t, half);
        t = _mm_max_ps(t, zero);
        t = _mm_min_ps(t, top);
        return _mm_cvttps_epi32(t);
    }

    __m128i map16(const float* p) const
    {
        const __m128i w01 = _mm_packus_epi32(map4(p), map4(p + 4));
        const __m128i w23 = _mm_packus_epi32(map4(p + 8), map4(p + 12));
        return _mm_packus_epi16(w01, w23);
    }
};

/// Interleave 16 R, G, B bytes with A = 255 into 64 bytes RGBA.
inline void storeRgba16(__m128i r, __m128i g, __m128i b, uint8_t* dst)
{
    const __m128i ff   = _mm_set1_epi8(-1);
    const __m128i rgLo = _mm_unpacklo_epi8(r, g);    // r0 g0 r1 g1 ... r7 g7
    const __m128i rgHi = _mm_unpackhi_epi8(r, g);
    const __m128i baLo = _mm_unpacklo_epi8(b, ff);   // b0 ff b1 ff ...
    const __m128i baHi = _mm_unpackhi_epi8(b, ff);
    storeI(dst,      _mm_unpacklo_epi16(rgLo, baLo));   // pixels 0..3
    storeI(dst + 16, _mm_unpackhi_epi16(rgLo, baLo));   // 4..7
    storeI(dst + 32, _mm_unpacklo_epi16(rgHi, baHi));   // 8..11
    storeI(dst + 48, _mm_unpackhi_epi16(rgHi, baHi));   // 12..15
}

void storeGray(const float* v, size_t n, Mapping m, uint8_t* dst)
{
    const Mapper mp(m);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        const __m128i g = mp.map16(v + i);
        storeRgba16(g, g, g, dst + 4 * i);
    }
    for (; i < n; ++i)
    {
        storeGrayPixel(v[i], m, dst + 4 * i);
    }
}

void storeRgb(const float* r, const float* g, const float* b, size_t n, Mapping m, uint8_t* dst)
{
    const Mapper mp(m);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        storeRgba16(mp.map16(r + i), mp.map16(g + i), mp.map16(b + i), dst + 4 * i);
    }
    for (; i < n; ++i)
    {
        storeRgbPixel(r[i], g[i], b[i], m, dst + 4 * i);
    }
}

/// Four pixels x..x+3 (x even) of a mosaic row, all neighbours inside the row.
/// Lanes 0 and 2 are even columns, 1 and 3 odd: the R/B and the green columns
/// are picked with the constant mask 0b1010.
template <bool RedRow, bool ColorOdd>
void demosaicSimd(const float* up, const float* mid, const float* down, size_t n,
                  float* r, float* g, float* b, size_t& x)
{
    const __m128 quarter = _mm_set1_ps(0.25f);
    const __m128 half    = _mm_set1_ps(0.5f);
    for (; x + 5 <= n; x += 4)
    {
        const __m128 c  = _mm_loadu_ps(mid + x);
        const __m128 lr = _mm_add_ps(_mm_loadu_ps(mid + x - 1), _mm_loadu_ps(mid + x + 1));
        const __m128 ud = _mm_add_ps(_mm_loadu_ps(up + x), _mm_loadu_ps(down + x));
        const __m128 cross = _mm_mul_ps(_mm_add_ps(lr, ud), quarter);
        const __m128 diag  = _mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_loadu_ps(up + x - 1), _mm_loadu_ps(up + x + 1)),
                                                   _mm_add_ps(_mm_loadu_ps(down + x - 1), _mm_loadu_ps(down + x + 1))),
                                        quarter);
        const __m128 h = _mm_mul_ps(lr, half);
        const __m128 v = _mm_mul_ps(ud, half);

        const __m128 colR = RedRow ? c : diag;
        const __m128 colB = RedRow ? diag : c;
        const __m128 grnR = RedRow ? h : v;
        const __m128 grnB = RedRow ? v : h;
        if (ColorOdd)   // odd lanes: R/B pixel
        {
            _mm_storeu_ps(r + x, _mm_blend_ps(grnR, colR, 0xA));
            _mm_storeu_ps(g + x, _mm_blend_ps(c, cross, 0xA));
            _mm_storeu_ps(b + x, _mm_blend_ps(grnB, colB, 0xA));
        }
        else            // odd lanes: green
        {
            _mm_storeu_ps(r + x, _mm_blend_ps(colR, grnR, 0xA));
            _mm_storeu_ps(g + x, _mm_blend_ps(cross, c, 0xA));
            _mm_storeu_ps(b + x, _mm_blend_ps(colB, grnB, 0xA));
        }
    }
}

void demosaicRow(const float* up, const float* mid, const float* down, size_t n,
                 int redRow, int colorOdd, float* r, float* g, float* b)
{
    // Columns 0 and 1 (mirrored border) as elements; the vector loop starts
    // at x = 2 so that every block begins on an even column.
    const size_t head = n < 2 ? n : 2;
    bayerRange(up, mid, down, n, 0, head, redRow, colorOdd, r, g, b);
    size_t x = head;
    if (redRow)
    {
        if (colorOdd) { demosaicSimd<true, true>(up, mid, down, n, r, g, b, x); }
        else          { demosaicSimd<true, false>(up, mid, down, n, r, g, b, x); }
    }
    else
    {
        if (colorOdd) { demosaicSimd<false, true>(up, mid, down, n, r, g, b, x); }
        else          { demosaicSimd<false, false>(up, mid, down, n, r, g, b, x); }
    }
    bayerRange(up, mid, down, n, x, n, redRow, colorOdd, r, g, b);
}

const Kernels kSse41 = {
    "sse4.1",
    load1U8, load1U16, load3U8, load3U16,
    scaleRow, axpy,
    hsum2, hsum4,
    minMax,
    storeGray, storeRgb,
    demosaicRow,
};

} // namespace

const Kernels& sse41Kernels()
{
    return kSse41;
}

} // namespace convert
} // namespace hik

#endif // HIK_CONVERT_HAVE_SSE41
