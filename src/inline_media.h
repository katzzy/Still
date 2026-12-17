#pragma once

#include "png.h"

#include <atomic>
#include <cstdint>

namespace still {

RasterImage decodePdf(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled, std::uintptr_t session);
AnimatedRaster decodeVideo(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled);

}
