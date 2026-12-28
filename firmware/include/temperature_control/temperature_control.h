#pragma once

#include <base/collection/string_view.h>
#include <base/types/types.h>

#include <recorder/recorder.h>

#include <sensors/sensors.h>

namespace temperature_control {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME
    = "temperature_control";

/**
 * @brief   Snapshot of the temperature control service.
 */
struct TemperatureStatus {
    // Sensor readings.
    sensors::SensorGroupReading ctrl;   ///< Latest CTRL group reading.
    sensors::SensorGroupReading env;    ///< Latest ENV group reading.

    // Control state.
    base::types::U32 cycle_count;       ///< Completed normal cycles since
                                        ///< enable.
    bool             over_temperature;  ///< Active over-temperature latch.
    bool             enabled;           ///< Whether the temperature output is
                                        ///< enabled.
};

/**
 * @brief   Copies the current temperature parameter fields.
 *
 * @note    Task context only; the copy is taken atomically under a short
 *          priority-2 `BASEPRI` critical section.
 *
 * @return  Runtime copy of the shared parameter record fields used here.
 */
recorder::Parameters get_parameters() noexcept;

/**
 * @brief   Copies the latest integer temperature status.
 *
 * @note    Task context only; returns the last completed normal cycle snapshot,
 *          frozen while disabled, with the current `enabled` and overheat
 *          latch. The system_task reads it on demand, not by polling.
 *
 * @return  Latest status snapshot.
 */
TemperatureStatus get_status() noexcept;

/**
 * @brief       Replaces the temperature parameters used by the loop.
 *
 * @note        Called by the system_task after a successful `update` with
 *              preserved runtime learned floors, after a console-triggered
 *              learned self-test row refresh, and on factory exit with build
 *              defaults and zero/unlearned floors. Never called at boot. Takes
 *              effect on the next 5 s evaluation without resetting PID history
 *              or adapted gains.
 *
 * @param[in]   parameters  Runtime parameter copy; the loop keeps
 *                          `target_temp`, `stop_temp`, `overheat_temp`,
 *                          `min_speed_percent`, and the RAM-only per-channel
 *                          `min_pwm` and `min_pwm_learned`.
 */
void set_parameters(const recorder::Parameters &parameters) noexcept;

/**
 * @brief   Enables temperature control from a fresh state.
 *
 * @note    Caller context at startup completion or in the `system_task` task
 *          after an undervoltage recovery gate. Starts a fresh `Off` loop and
 *          fresh sensor cycle, clears the overheat latch and sets `enabled`;
 *          the previous output, loop state and adapted gains are not restored.
 *          Until the first complete post-enable cycle with usable readings from
 *          both groups, the loop selects `Full` as a fallback without setting
 *          the overheat latch.
 */
void enable() noexcept;

/**
 * @brief   Disables temperature control and stops sensor cycles.
 *
 * @note    Task context other than the temperature task. Nonblocking;
 *          atomically masks output, clears the overheat latch, abandons any
 *          in-flight sensor cycle and starts no new cycle until `enable()`. It
 *          issues no fan command; callers stop fans explicitly (undervoltage
 *          hold or factory `yes`). The last completed snapshot stays frozen
 *          with `enabled` false.
 */
void disable() noexcept;

/**
 * @brief   Loads the seven persisted user parameters into the runtime copy.
 *
 * @note    Called once by the `system_task` in its initial startup, after the
 *          module init and task start and before the power-on self-test; task
 *          context only. Calls `recorder::load()` (the first access may
 *          scan/recover flash under the armed watchdog) and keeps the module's
 *          build defaults when it returns null. Does not seed the recorder,
 *          write flash or call `set_parameters()`. The runtime learned tail
 *          stays zero/false.
 */
void load_parameters() noexcept;

/**
 * @brief   Initializes the temperature control module.
 *
 * @note    Init phase only; installs build-default parameters with a zero/false
 *          runtime learned tail and no flash access, and registers the
 *          `temperature` task. Starts disabled with no sensor cycle. Persisted
 *          parameter loading happens later in `load_parameters()`.
 */
void init() noexcept;

} // namespace temperature_control
