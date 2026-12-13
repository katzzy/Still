#pragma once

#include <atomic>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace still {
std::vector<uint8_t> inflateKittyImage(std::span<const uint8_t> compressed, size_t bytes);
std::vector<uint8_t> readKittyImage(std::string_view utf8Path, unsigned offset, unsigned size, bool temporary,
                                    const std::atomic_bool& cancelled);
}
