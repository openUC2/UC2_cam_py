// NEON kernels of convertToRgba() (aarch64, where NEON is always present).
// Built only for aarch64, with -ffp-contract=off.
//
// Rules (ImageConvertKernels.h): bit-identical to the scalar kernels - hence
// separate vmulq/vaddq and never vfmaq/vmlaq - the rest of a row that does not
// fill a vector goes through the element functions, and only freestanding
// headers here, so the file can also be compiled on a machine without an
// aarch64 sysroot: clang++ --target=aarch64-linux-gnu -ffreestanding -c.

#include <arm_neon.h>

#include "ImageConvertKernels.h"

#if defined(HIK_CONVERT_HAVE_NEON)

namespace hik {
namespace convert {

namespace {

/// 16 bytes -> 16 floats.
inline void u8x16ToFloat(uint8x16_t v, float* dst)
{
    const uint16x8_t lo = vmovl_u8(vget_low_u8(v));
    const uint16x8_t hi = vmovl_u8(vget_high_u8(v));
    vst1q_f32(dst,      vcvtq_f32_u32(vmovl_u16(vget_low_u16(lo))));
    vst1q_f32(dst + 4,  vcvtq_f32_u32(vmovl_u16(vget_high_u16(lo))));
    vst1q_f32(dst + 8,  vcvtq_f32_u32(vmovl_u16(vget_low_u16(hi))));
    vst1q_f32(dst + 12, vcvtq_f32_u32(vmovl_u16(vget_high_u16(hi))));
}

/// 8 uint16 -> 8 floats.
inline void u16x8ToFloat(uint16x8_t v, float* dst)
{
    vst1q_f32(dst,     vcvtq_f32_u32(vmovl_u16(vget_low_u16(v))));
    vst1q_f32(dst + 4, vcvtq_f32_u32(vmovl_u16(vget_high_u16(v))));
}

void load1U8(const uint8_t* src, size_t n, float* dst)
{
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        u8x16ToFloat(vld1q_u8(src + i), dst + i);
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
        u16x8ToFloat(vld1q_u16(src + i), dst + i);
    }
    for (; i < n; ++i)
    {
        dst[i] = static_cast<float>(src[i]);
    }
}

void load3U8(const uint8_t* src, size_t n, float* c0, float* c1, float* c2)
{
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        const uint8x16x3_t t = vld3q_u8(src + 3 * i);   // de-interleaving load
        u8x16ToFloat(t.val[0], c0 + i);
        u8x16ToFloat(t.val[1], c1 + i);
        u8x16ToFloat(t.val[2], c2 + i);
    }
    for (; i < n; ++i)
    {
        c0[i] = static_cast<float>(src[3 * i]);
        c1[i] = static_cast<float>(src[3 * i + 1]);
        c2[i] = static_cast<float>(src[3 * i + 2]);
    }
}

void load3U16(const uint16_t* src, size_t n, float* c0, float* c1, float* c2)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
        const uint16x8x3_t t = vld3q_u16(src + 3 * i);
        u16x8ToFloat(t.val[0], c0 + i);
        u16x8ToFloat(t.val[1], c1 + i);
        u16x8ToFloat(t.val[2], c2 + i);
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
    const float32x4_t vw = vdupq_n_f32(w);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
    {
        vst1q_f32(dst + i, vmulq_f32(vw, vld1q_f32(src + i)));
    }
    for (; i < n; ++i)
    {
        dst[i] = w * src[i];
    }
}

void axpy(const float* src, size_t n, float w, float* dst)
{
    const float32x4_t vw = vdupq_n_f32(w);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
    {
        vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vmulq_f32(vw, vld1q_f32(src + i))));
    }
    for (; i < n; ++i)
    {
        dst[i] = dst[i] + w * src[i];
    }
}

void hsum2(const float* src, size_t nOut, float w0, float w1, float* dst)
{
    const float32x4_t v0 = vdupq_n_f32(w0);
    const float32x4_t v1 = vdupq_n_f32(w1);
    size_t j = 0;
    for (; j + 4 <= nOut; j += 4)
    {
        const float32x4x2_t t = vld2q_f32(src + 2 * j);   // val[0] even, val[1] odd elements
        vst1q_f32(dst + j, vaddq_f32(vmulq_f32(v0, t.val[0]), vmulq_f32(v1, t.val[1])));
    }
    for (; j < nOut; ++j)
    {
        dst[j] = hsum2Value(src + 2 * j, w0, w1);
    }
}

void hsum4(const float* src, size_t nOut, const float* w, float* dst)
{
    const float32x4_t v0 = vdupq_n_f32(w[0]);
    const float32x4_t v1 = vdupq_n_f32(w[1]);
    const float32x4_t v2 = vdupq_n_f32(w[2]);
    const float32x4_t v3 = vdupq_n_f32(w[3]);
    size_t j = 0;
    for (; j + 4 <= nOut; j += 4)
    {
        const float32x4x4_t t = vld4q_f32(src + 4 * j);   // val[k] = tap k of four target pixels
        float32x4_t a = vmulq_f32(v0, t.val[0]);
        a = vaddq_f32(a, vmulq_f32(v1, t.val[1]));
        a = vaddq_f32(a, vmulq_f32(v2, t.val[2]));
        a = vaddq_f32(a, vmulq_f32(v3, t.val[3]));
        vst1q_f32(dst + j, a);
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
        float32x4_t vl = vdupq_n_f32(l);
        float32x4_t vh = vdupq_n_f32(h);
        for (; i + 4 <= n; i += 4)
        {
            const float32x4_t v = vld1q_f32(src + i);
            vl = vminq_f32(vl, v);
            vh = vmaxq_f32(vh, v);
        }
        l = vminvq_f32(vl);
        h = vmaxvq_f32(vh);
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
    float32x4_t lo, scale, half, zero, top;

    explicit Mapper(Mapping m)
        : lo(vdupq_n_f32(m.lo)), scale(vdupq_n_f32(m.scale)), half(vdupq_n_f32(0.5f)),
          zero(vdupq_n_f32(0.0f)), top(vdupq_n_f32(255.0f))
    {
    }

    uint32x4_t map4(const float* p) const
    {
        float32x4_t t = vsubq_f32(vld1q_f32(p), lo);
        t = vmulq_f32(t, scale);
        t = vaddq_f32(t, half);
        t = vmaxq_f32(t, zero);
        t = vminq_f32(t, top);
        return vcvtq_u32_f32(t);   // truncates, like static_cast
    }

    uint8x16_t map16(const float* p) const
    {
        const uint16x8_t w01 = vcombine_u16(vqmovn_u32(map4(p)), vqmovn_u32(map4(p + 4)));
        const uint16x8_t w23 = vcombine_u16(vqmovn_u32(map4(p + 8)), vqmovn_u32(map4(p + 12)));
        return vcombine_u8(vqmovn_u16(w01), vqmovn_u16(w23));
    }
};

void storeGray(const float* v, size_t n, Mapping m, uint8_t* dst)
{
    const Mapper mp(m);
    const uint8x16_t ff = vdupq_n_u8(255);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        const uint8x16_t g = mp.map16(v + i);
        uint8x16x4_t px;
        px.val[0] = g;
        px.val[1] = g;
        px.val[2] = g;
        px.val[3] = ff;
        vst4q_u8(dst + 4 * i, px);   // interleaving store: R G B A per pixel
    }
    for (; i < n; ++i)
    {
        storeGrayPixel(v[i], m, dst + 4 * i);
    }
}

void storeRgb(const float* r, const float* g, const float* b, size_t n, Mapping m, uint8_t* dst)
{
    const Mapper mp(m);
    const uint8x16_t ff = vdupq_n_u8(255);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
    {
        uint8x16x4_t px;
        px.val[0] = mp.map16(r + i);
        px.val[1] = mp.map16(g + i);
        px.val[2] = mp.map16(b + i);
        px.val[3] = ff;
        vst4q_u8(dst + 4 * i, px);
    }
    for (; i < n; ++i)
    {
        storeRgbPixel(r[i], g[i], b[i], m, dst + 4 * i);
    }
}

/// Four pixels x..x+3 (x even) of a mosaic row, all neighbours inside the row.
/// Lanes 1 and 3 are the odd columns (mask kOdd).
template <bool RedRow, bool ColorOdd>
void demosaicSimd(const float* up, const float* mid, const float* down, size_t n,
                  float* r, float* g, float* b, size_t& x)
{
    static const uint32_t kOddBits[4] = { 0u, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu };
    const uint32x4_t  odd     = vld1q_u32(kOddBits);
    const float32x4_t quarter = vdupq_n_f32(0.25f);
    const float32x4_t half    = vdupq_n_f32(0.5f);
    for (; x + 5 <= n; x += 4)
    {
        const float32x4_t c  = vld1q_f32(mid + x);
        const float32x4_t lr = vaddq_f32(vld1q_f32(mid + x - 1), vld1q_f32(mid + x + 1));
        const float32x4_t ud = vaddq_f32(vld1q_f32(up + x), vld1q_f32(down + x));
        const float32x4_t cross = vmulq_f32(vaddq_f32(lr, ud), quarter);
        const float32x4_t diag  = vmulq_f32(vaddq_f32(vaddq_f32(vld1q_f32(up + x - 1), vld1q_f32(up + x + 1)),
                                                      vaddq_f32(vld1q_f32(down + x - 1), vld1q_f32(down + x + 1))),
                                            quarter);
        const float32x4_t h = vmulq_f32(lr, half);
        const float32x4_t v = vmulq_f32(ud, half);

        const float32x4_t colR = RedRow ? c : diag;
        const float32x4_t colB = RedRow ? diag : c;
        const float32x4_t grnR = RedRow ? h : v;
        const float32x4_t grnB = RedRow ? v : h;
        if (ColorOdd)   // odd lanes: R/B pixel
        {
            vst1q_f32(r + x, vbslq_f32(odd, colR, grnR));
            vst1q_f32(g + x, vbslq_f32(odd, cross, c));
            vst1q_f32(b + x, vbslq_f32(odd, colB, grnB));
        }
        else            // odd lanes: green
        {
            vst1q_f32(r + x, vbslq_f32(odd, grnR, colR));
            vst1q_f32(g + x, vbslq_f32(odd, c, cross));
            vst1q_f32(b + x, vbslq_f32(odd, grnB, colB));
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

const Kernels kNeon = {
    "neon",
    load1U8, load1U16, load3U8, load3U16,
    scaleRow, axpy,
    hsum2, hsum4,
    minMax,
    storeGray, storeRgb,
    demosaicRow,
};

} // namespace

const Kernels& neonKernels()
{
    return kNeon;
}

} // namespace convert
} // namespace hik

#endif // HIK_CONVERT_HAVE_NEON
