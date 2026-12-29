#pragma once

#include "png.h"

#include <atomic>
#include <cstdint>
#include <string_view>

namespace still {

inline constexpr uint32_t MediaDecodeTimeoutMs = 10000;
inline constexpr std::wstring_view ImageWorkerArgument = L"--image-worker ";
AnimatedRaster decodeInlineMedia(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled,
                                 std::uintptr_t session);
std::vector<uint8_t> readInlineImageFile(std::span<const uint8_t> path, uint32_t offset, uint32_t size,
                                         bool temporary, const std::atomic_bool& cancelled, std::uintptr_t session);
int runImageWorker(std::wstring_view argument) noexcept;

}
