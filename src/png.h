#pragma once

#include <ghostty/vt.h>

bool decodePng(void*, const GhosttyAllocator* allocator, const uint8_t* bytes,
               size_t length, GhosttySysImage* image);
