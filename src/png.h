#pragma once

#include <ghostty/vt.h>

namespace still {
inline constexpr size_t ImageBytesPerSession = 16 * 1024 * 1024;
}

bool decodePng(void*, const GhosttyAllocator* allocator, const uint8_t* bytes,
               size_t length, GhosttySysImage* image);
