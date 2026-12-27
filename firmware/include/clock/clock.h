#pragma once

#include <base/chrono/chrono.h>
#include <base/types/types.h>
#include <platform/platform.h>

namespace clock {

/// SysTick rate, Hz.
inline constexpr base::types::U32 SYSTICK_HZ = 1'000;
/// TIMER14 microsecond tick rate, Hz.
inline constexpr base::types::U32 TIME_US_HZ = 1'000'000;
/// SysTick reload value, core clocks minus one.
inline constexpr base::types::U32 SYSTICK_RELOAD
    = platform::CPU_HZ / SYSTICK_HZ - 1;
/// TIMER14 prescaler value, timer clocks minus one.
inline constexpr base::types::U32 TIMER14_PSC
    = platform::Clk.timer14_hz / TIME_US_HZ - 1;

static_assert(platform::CPU_HZ % SYSTICK_HZ == 0);
static_assert(SYSTICK_RELOAD <= 0xFFFFFF);
static_assert(platform::Clk.timer14_hz % TIME_US_HZ == 0);
static_assert(TIMER14_PSC <= 0xFFFF);

/**
 * @brief   The firmware's monotonic millisecond clock.
 */
class SteadyClock {
  public:
    using Duration  = base::chrono::Milliseconds;        ///< The tick length.
    using TimePoint = base::chrono::TimePoint<Duration>; ///< The instant type.

    /**
     * @brief   Returns the current coherent millisecond instant.
     *
     * @note    Callable in every context; the SysTick tick count advances only
     *          while the core services interrupts, so an FMC operation pauses
     *          it.
     *
     * @return  Milliseconds since the epoch set by `clock::init()`.
     */
    static TimePoint now() noexcept;
};

/**
 * @brief       Scheduler tick entry called by the SysTick handler after
 *              counting.
 *
 * @note        Runs in SysTick interrupt context at priority 1 with the
 *              captured `EXC_RETURN`; must not block (Section 1.3).
 *
 * @param[in]   exc_return  Raw `EXC_RETURN` captured by the vector stub; bit 2
 *                          selects thread mode.
 */
using TickEntry = void (*)(base::types::U32 exc_return) noexcept;

/**
 * @brief       Registers the scheduler tick entry.
 *
 * @note        Boot context once, called by `schedule::init()`. Until called
 *              the SysTick ISR counts only. The entry is called after each
 *              counted tick and decides from bit 2 of `exc_return` whether the
 *              interrupt came from thread mode.
 *
 * @param[in]   entry   Scheduler tick entry.
 */
void set_tick_entry(TickEntry entry) noexcept;

/**
 * @brief   Returns the extended TIMER14 microsecond time.
 *
 * @note    Callable in every context. Only `fan_control` consumes it for FG
 *          timestamps and count windows; it never feeds a scheduler deadline.
 *          The extended value pauses its wrap servicing during an FMC
 *          operation.
 *
 * @return  Microseconds since TIMER14 started.
 */
base::chrono::Microseconds microseconds() noexcept;

/**
 * @brief   Programs and starts SysTick and the TIMER14 time base.
 *
 * @note    Boot context once after `platform::init()` and before
 *          `schedule::init()`. Programs SysTick at 1 ms and the 64-bit tick
 *          counter, starts SysTick, and starts TIMER14 at 1 MHz with its wrap
 *          counter and interrupt. Holds no task, PendSV or frequency table.
 */
void init() noexcept;

} // namespace clock
