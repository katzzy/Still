#pragma once

#include <cstddef>

// Upper bound for live and retiring sessions across all application windows.
inline constexpr std::size_t SessionLimit = 32;
