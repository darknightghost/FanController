// Local clangd stand-in for the CMake-generated board_config.h.
#pragma once

#include <base/types/types.h>

inline constexpr base::types::U32 HXTAL_HZ = 8'000'000;

namespace board {
inline constexpr base::types::U32 FAN_COUNT = 5;
} // namespace board
