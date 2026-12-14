#ifndef UC2HIK_POLARMOSAIC_H
#define UC2HIK_POLARMOSAIC_H

#include <array>
#include <cstdint>

#include "UC2_RingBuff.h"

/// @file PolarMosaic.h
/// @brief The raw image of a polarization camera, sorted into four channels.
///
/// Such a sensor carries a wire-grid polarizer on every pixel, in blocks of
/// 2 x 2 with four directions. The raw image is therefore a mosaic, like a
/// Bayer pattern with angles instead of colours. splitPolarMosaic() turns
/// every block into one pixel with four channels, in the order of
/// kPolarAnglesDeg: an image of W x H becomes one of W/2 x H/2 x 4 with
/// exactly the same number of bytes. So a camera can sort straight into the
/// ring slot, in place of the one memcpy of CameraBase::deliverFrame().
///
/// Free of SDK types: the pattern belongs to the sensor (Sony IMX250MZR,
/// IMX264MZR), not to a camera vendor.

namespace hik {

/// Polarizer angle in degrees of the channels 0..3 of a sorted image: the
/// direction of the light that passes, 0 along the image rows, counted
/// counter-clockwise as seen from behind the camera.
constexpr std::array<int, 4> kPolarAnglesDeg = { 0, 45, 90, 135 };

/// Polarizer angle in degrees of each pixel of a block, [row][column], with the
/// block at the top left of the sensor. The only place that knows the pattern.
///
/// Source: Allied Vision's application note on cameras with this sensor.
/// Checked on a Daheng MER2-502-79U3M POL (2026-12-14) with the light of an LCD
/// monitor: at 0 and 90 degrees of camera rotation, and for the sense of it.
constexpr int kPolarPatternDeg[2][2] = { { 90, 45 }, { 135, 0 } };

/// Sort a polarization mosaic into four interleaved channels.
/// @param src    raw image: @p height rows of @p width samples, tightly packed,
///               starting at an even sensor row and column
/// @param width  samples per row; must be even
/// @param height rows; must be even
/// @param depth  UInt8 or UInt16
/// @param dst    (height/2) x (width/2) x 4 samples of the same type, i.e. as
///               many bytes as @p src; must not overlap it
/// @return false (nothing written) for an odd size or another depth.
bool splitPolarMosaic(const void* src, uint32_t width, uint32_t height, PixelDepth depth, void* dst);

} // namespace hik

#endif // UC2HIK_POLARMOSAIC_H
