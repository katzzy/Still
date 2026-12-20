#pragma once

#include <ghostty/vt.h>
#include <span>
#include <vector>

namespace still {
inline constexpr size_t ImageBytesPerSession = 16 * 1024 * 1024;

struct RasterImage {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> bgra;
};

RasterImage decodeRaster(std::span<const uint8_t> bytes, size_t pixelBudget = ImageBytesPerSession);
struct AnimatedRaster {
    struct Frame {
        RasterImage image;
        uint32_t delay = 0;
    };
    std::vector<Frame> frames;
    uint32_t loops = 1; // Zero repeats indefinitely.
};
AnimatedRaster decodeAnimation(std::span<const uint8_t> bytes);
}

bool decodePng(void*, const GhosttyAllocator* allocator, const uint8_t* bytes,
               size_t length, GhosttySysImage* image);
