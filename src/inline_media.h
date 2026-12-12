#pragma once

#include "png.h"

namespace still {

RasterImage decodePdf(std::span<const uint8_t> bytes);
AnimatedRaster decodeVideo(std::span<const uint8_t> bytes);

}
