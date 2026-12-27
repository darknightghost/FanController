#pragma once

#include <base/collection/string_view.h>
#include <base/types/types.h>

namespace led {

/**
 * @brief   One panel LED.
 */
enum class Id : base::types::U8 {
    Ready,  ///< Front-panel READY LED on PF7, active-low.
    Fault,  ///< Front-panel FAULT LED on PF6, active-low.
};

/**
 * @brief       Returns the LED identifier's qualified name.
 *
 * @param[in]   value   LED identifier value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Id value) noexcept;

/**
 * @brief   One automatic LED pattern.
 */
enum class Pattern : base::types::U8 {
    Off,    ///< Output high, LED off.
    On,     ///< Output low, LED solid on.
    Blink,  ///< 1 Hz, 50%: 500 ms on then 500 ms off.
};

/**
 * @brief       Returns the LED pattern's qualified name.
 *
 * @param[in]   value   LED pattern value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Pattern value) noexcept;

/**
 * @brief   Initializes both LED pins and registers the private pattern task.
 *
 * @note    Boot context before tasks start. Writes both output latches high
 *          before configuring the pins as outputs; sets READY to `Blink` with
 *          its first half-cycle on and FAULT to `Off`.
 */
void init() noexcept;

/**
 * @brief       Sets one LED's automatic pattern.
 *
 * @note        Task context, or the boot context before tasks start for the
 *              boot gate's READY toggles; runs in a short priority-2 `BASEPRI`
 *              save/restore critical section that allocates nothing and blocks
 *              nowhere. The automatic pattern is stored even while a test is
 *              enabled on that LED, but the test blink masks it; without an
 *              enabled test the pattern applies immediately, including the
 *              output latch write. Entering `Blink` resets its phase to on;
 *              writing the same effective pattern does not reset it.
 *
 * @param[in]   id      LED to update.
 * @param[in]   pattern Automatic pattern to store and, without a test, apply.
 */
void set(Id id, Pattern pattern) noexcept;

/**
 * @brief       Enables the fixed 1 Hz, 50% test blink on one LED only.
 *
 * @note        Task context only; runs in a short priority-2 `BASEPRI`
 *              save/restore critical section that allocates nothing and blocks
 *              nowhere. The test blink starts on and hides that LED's automatic
 *              pattern; updates stored while it is enabled appear after
 *              `disable_test()`. The two LEDs are independent.
 *
 * @param[in]   id  LED whose test blink is enabled.
 */
void enable_test(Id id) noexcept;

/**
 * @brief       Disables the test blink on one LED only.
 *
 * @note        Task context only; runs in a short priority-2 `BASEPRI`
 *              save/restore critical section that allocates nothing and blocks
 *              nowhere. Immediately shows that LED's latest automatic pattern,
 *              including updates received while the test was active.
 *
 * @param[in]   id  LED whose test blink is disabled.
 */
void disable_test(Id id) noexcept;

/**
 * @brief       Reports whether one LED's test blink is enabled.
 *
 * @note        Task context only; reads the module-static flag in the same
 *              short priority-2 `BASEPRI` save/restore critical section as the
 *              setters.
 *
 * @param[in]   id  LED to query.
 *
 * @return      True while that LED's test blink is enabled.
 */
bool test_enabled(Id id) noexcept;

} // namespace led
