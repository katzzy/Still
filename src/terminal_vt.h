#pragma once

#include <ghostty/vt.h>
#include <string_view>

namespace still {

inline std::string_view view(GhosttyString string) {
    if (!string.ptr) return {};
    return {reinterpret_cast<const char*>(string.ptr), string.len};
}

inline uint32_t rgb(GhosttyColorRgb color) {
    return (uint32_t(color.r) << 16) | (uint32_t(color.g) << 8) | color.b;
}
}
