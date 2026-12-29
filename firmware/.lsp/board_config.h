// Local clangd stand-in for the CMake-generated board_config.h.
#pragma once

#include <base/types/types.h>

#include <gpio/gpio.h>

inline constexpr base::types::U32 HXTAL_HZ = 8'000'000;

inline constexpr gpio::GPIOPin POWER_LOW = gpio::GPIOPin::PA15;

namespace board {
inline constexpr base::types::U32  FAN_COUNT             = 5;
inline constexpr base::types::U32  RECORDER_BASE_ADDRESS = 0x0801'C000;
inline constexpr base::types::Size RECORDER_SIZE         = 16U * 1024U;
} // namespace board
