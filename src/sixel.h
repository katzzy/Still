#pragma once

#include "png.h"
#include <array>
#include <string_view>

namespace still {

inline constexpr unsigned SixelColorCount = 256;
inline constexpr unsigned SixelMaxDimension = 4096;
using SixelPalette = std::array<uint32_t, SixelColorCount>;

SixelPalette defaultSixelPalette();
RasterImage decodeSixel(std::string_view parameters, std::string_view data, unsigned colorCount,
                        uint32_t background, SixelPalette& palette);

}
