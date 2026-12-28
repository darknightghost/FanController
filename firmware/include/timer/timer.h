#pragma once

#include <base/collection/string_view.h>
#include <base/types/types.h>

#include <platform/platform.h>

namespace timer {

/// Fan PWM frequency, Hz.
inline constexpr base::types::U32 PWM_HZ = 25'000;
/// Fan PWM auto-reload value, timer counts.
inline constexpr base::types::U32 PWM_ARR
    = platform::Clk.timer0_hz / PWM_HZ - 1;

static_assert(platform::Clk.timer0_hz % PWM_HZ == 0);
static_assert(platform::Clk.timer1_hz == platform::Clk.timer0_hz);
static_assert(platform::Clk.timer15_hz == platform::Clk.timer0_hz);
static_assert(PWM_ARR <= 0xFFFF);

/**
 * @brief   Fan channel PWM output.
 */
enum class PwmChannel : base::types::U8 {
    Fan1,   ///< FAN1 F1 PWM on PA6, TIMER15_CH0.
    Fan2,   ///< FAN2 F2 PWM on PA0, TIMER1_CH0.
    Fan3,   ///< FAN3 F3 PWM on PA1, TIMER1_CH1.
    Fan4,   ///< FAN4 F4 PWM on PA11, TIMER0_CH3.
    Fan5,   ///< FAN5 F5 PWM on PA8, TIMER0_CH0.
};

/**
 * @brief       Returns the PWM channel's qualified name.
 *
 * @param[in]   value   PWM channel value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(PwmChannel value) noexcept;

/**
 * @brief   Initializes the five fan PWM outputs and the F4 tachometer counter.
 *
 * @note    Init phase only. Opens the timer and port clock gates, drives the
 *          five PWM pins low as GPIO outputs before selecting alternate
 *          function, programs each channel to PWM mode with compare value zero,
 *          configures TIMER0, TIMER1 and TIMER15 for edge-aligned 25 kHz PWM,
 *          enables TIMER0 main output, configures TIMER2 channel 0 as an
 *          external-clock input counter for F4 and starts the counters.
 *          Registers no interrupt and does not configure the channel enables.
 */
void init() noexcept;

/**
 * @brief       Sets one fan channel's PWM duty.
 *
 * @note        The compare value is `(percent * (PWM_ARR + 1) + 50) / 100`; 0
 *              keeps the output inactive for the whole period, and 100 produces
 *              one past the last counter value for true 100 percent. The
 *              preloaded compare value takes effect at the next period
 *              boundary. Safe in task and interrupt context; performs register
 *              writes only and never blocks.
 *
 * @param[in]   channel Fan PWM output to update.
 * @param[in]   percent Duty in percent, 0 to 100.
 */
void set_pwm_duty(PwmChannel channel, base::types::U8 percent) noexcept;

/**
 * @brief   Reads the live F4 FG pulse counter.
 *
 * @note    Returns the 16-bit TIMER2 channel 0 count for F4; the fan task
 *          samples it together with `clock::microseconds()` every 100 ms. Task
 *          context only; performs a register read and never blocks.
 *
 * @return  Current 16-bit pulse count, counts.
 */
base::types::U16 f4_fg_count() noexcept;

} // namespace timer
