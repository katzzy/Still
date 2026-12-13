#pragma once

#include "png.h"

#include <atomic>

namespace still {

RasterImage decodePdf(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled);
AnimatedRaster decodeVideo(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled);

}
