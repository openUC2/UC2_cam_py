#include "PolarMosaic.h"

#include <cstddef>

namespace hik {

namespace {

/// Output channel of the pixel at (@p row, @p col) of a block.
constexpr size_t channelOf(int row, int col)
{
    for (size_t c = 0; c < kPolarAnglesDeg.size(); ++c)
    {
        if (kPolarAnglesDeg[c] == kPolarPatternDeg[row][col])
        {
            return c;
        }
    }
    return kPolarAnglesDeg.size();   // an angle without a channel: rejected below
}

constexpr size_t kTopLeft     = channelOf(0, 0);
constexpr size_t kTopRight    = channelOf(0, 1);
constexpr size_t kBottomLeft  = channelOf(1, 0);
constexpr size_t kBottomRight = channelOf(1, 1);

static_assert(kTopLeft + kTopRight + kBottomLeft + kBottomRight == 6 && kTopLeft != kTopRight
                  && kTopLeft != kBottomLeft && kTopLeft != kBottomRight && kTopRight != kBottomLeft
                  && kTopRight != kBottomRight && kBottomLeft != kBottomRight,
              "every angle of kPolarAnglesDeg must occur exactly once in kPolarPatternDeg");

// A plain loop on purpose: at -O3 (the Release build) the compiler turns it
// into shuffles (x86) or LD2/ST4 (ARM). 5 megapixels of 8 bit then take less
// than a millisecond, in the range of the memcpy this replaces.
template <typename T>
void split(const T* src, uint32_t width, uint32_t height, T* dst)
{
    const size_t blocks = width / 2;
    for (uint32_t y = 0; y < height; y += 2)
    {
        const T* top    = src + static_cast<size_t>(y) * width;
        const T* bottom = top + width;
        T*       out    = dst + static_cast<size_t>(y) * width;   // half the rows, twice as long
        for (size_t x = 0; x < blocks; ++x)
        {
            out[4 * x + kTopLeft]     = top[2 * x];
            out[4 * x + kTopRight]    = top[2 * x + 1];
            out[4 * x + kBottomLeft]  = bottom[2 * x];
            out[4 * x + kBottomRight] = bottom[2 * x + 1];
        }
    }
}

} // namespace

bool splitPolarMosaic(const void* src, uint32_t width, uint32_t height, PixelDepth depth, void* dst)
{
    if (src == nullptr || dst == nullptr || width % 2 != 0 || height % 2 != 0)
    {
        return false;
    }
    if (depth == PixelDepth::UInt8)
    {
        split(static_cast<const uint8_t*>(src), width, height, static_cast<uint8_t*>(dst));
        return true;
    }
    if (depth == PixelDepth::UInt16)
    {
        split(static_cast<const uint16_t*>(src), width, height, static_cast<uint16_t*>(dst));
        return true;
    }
    return false;
}

} // namespace hik
