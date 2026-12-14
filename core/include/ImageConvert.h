#ifndef UC2HIK_IMAGECONVERT_H
#define UC2HIK_IMAGECONVERT_H

#include <cstdint>
#include <string>

#include "UC2_RingBuff.h"

/// @file ImageConvert.h
/// @brief Conversion of a camera image into an 8-bit RGBA display image.
///
/// One pass over the source, row by row: load the row (split the channels, or
/// demosaic a Bayer mosaic), scale it by area averaging, map the values
/// linearly to 0..255 and write R, G, B, 255. No intermediate image of full
/// size is made; the work memory is a few rows.
///
/// The inner loops exist three times: SSE4.1 (x86-64), NEON (aarch64) and a
/// scalar reference. The best set is chosen once at run time; all three give
/// bit-identical results (the rules are in core/src/ImageConvertKernels.h).

namespace hik {

/// How the source samples become colours.
enum class ColorLayout : uint8_t
{
    Channels = 0,   ///< interleaved channels, picked by RgbaJob::channelMap
    BayerRG  = 1,   ///< raw Bayer mosaic: first row R G R G ..., second row G B G B ...
    BayerGR  = 2,   ///< first row G R ..., second row B G ...
    BayerGB  = 3,   ///< first row G B ..., second row R G ...
    BayerBG  = 4,   ///< first row B G ..., second row G R ...
    /// YUV 4:2:2, 2 x uint8 per pixel, converted to colour with BT.601 in the
    /// limited range (Y 16..235): YUYV = Y0 U Y1 V, UYVY = U Y0 V Y1. A pixel
    /// pair shares U and V. The width must be even.
    Yuv422Yuyv = 5,
    Yuv422Uyvy = 6,
    /// Grey from the mean of all channels, e.g. of the four directions of a
    /// polarization camera: the image without its polarization.
    Mean = 7
};

/// One conversion. The source is row-major and tightly packed: @ref height
/// rows of @ref width * @ref channels samples of type @ref depth.
struct RgbaJob
{
    const void* src      = nullptr;
    PixelDepth  depth    = PixelDepth::UInt8;   ///< UInt8 or UInt16 (Float64 is rejected)
    uint32_t    width    = 0;
    uint32_t    height   = 0;
    uint32_t    channels = 1;                   ///< samples per pixel, >= 1

    ColorLayout layout = ColorLayout::Channels;
    /// Source channel shown as R, G and B (Channels layout only); -1 = black.
    /// Three equal indices make a grey image, computed once and replicated.
    int channelMap[3] = { 0, 0, 0 };

    uint32_t outWidth  = 0;   ///< target size; equal to width x height = no scaling
    uint32_t outHeight = 0;

    /// Linear mapping lo -> 0, hi -> 255, clamped outside. Ignored with autoRange.
    double lo = 0.0;
    double hi = 255.0;
    /// Map minimum..maximum of the converted image (over the shown channels)
    /// to 0..255 instead; a flat image becomes black.
    bool autoRange = false;

    /// Use the scalar kernels even where SIMD kernels exist (tests, timing).
    bool forceScalar = false;
};

/// Convert @p job into @p dst: outHeight rows of outWidth RGBA pixels
/// (outWidth * outHeight * 4 bytes), alpha 255.
///
/// Scaling is area averaging: a target pixel is the mean of the source area it
/// covers, partly covered pixels weighted by their share. Enlarging repeats
/// pixels; a target pixel on the border of two source pixels mixes them. A
/// Bayer mosaic is demosaiced bilinearly first (borders mirrored).
///
/// Thread-safe; it blocks only for the computation.
///
/// @param error  receives the reason when the job is invalid (may be nullptr)
/// @return false if the job is invalid; @p dst is then untouched.
bool convertToRgba(const RgbaJob& job, uint8_t* dst, std::string* error = nullptr);

/// @return name of the kernel set convertToRgba() uses on this machine:
///         "sse4.1", "neon" or "scalar".
const char* convertKernelName();

} // namespace hik

#endif // UC2HIK_IMAGECONVERT_H
