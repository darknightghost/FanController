#pragma once

#include <base/collection/string_view.h>
#include <base/types/types.h>

#include <clock/clock.h>

#include <error_status/error_status.h>

#include <fan_control/fan_control.h>

#include <sensors/sensors.h>

namespace executor {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME = "executor";

/**
 * @brief   Kind of active self-test.
 */
enum class TestKind : base::types::U8 {
    None,       ///< No self-test active.
    PowerOn,    ///< Automatic power-on self-test.
    Fan,        ///< Console-triggered fan self-test.
};

/**
 * @brief       Returns the test kind's qualified name.
 *
 * @param[in]   value   Test kind value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(TestKind value) noexcept;

/**
 * @brief   Current self-test state.
 */
enum class TestState : base::types::U8 {
    Idle,       ///< No self-test active.
    Prepare,    ///< Save commands and pre-test faults and check abort
                ///< conditions.
    Search,     ///< Find the start duty and first valid FG signal.
    Ramp,       ///< Step the duty to 100 percent through the scheduler.
    Settle,     ///< Wait for stability: under 2 percent change for 2 s.
    Measure,    ///< Validate thresholds and emit the result.
    Restore,    ///< Restore the saved command and re-attach the channel.
    Done,       ///< Summarize, apply faults and post TestDone.
    Canceled,   ///< Restore and post the canceled completion.
};

/**
 * @brief       Returns the test state's qualified name.
 *
 * @param[in]   value   Test state value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(TestState value) noexcept;

/**
 * @brief   Step of the factory test flow.
 */
enum class FactoryStep : base::types::U8 {
    Idle,       ///< Factory test not active.
    Takeover,   ///< Assign control and passive sessions.
    Confirm,    ///< Wait for the confirmation answer; no hardware changed.
    Format,     ///< Format the recorder once.
    Led,        ///< Test READY and FAULT LEDs.
    Uart,       ///< Passive fixed string on USART0 and USART1 and prompt.
    Uv,         ///< Raw POWER_LOW debounce and recovery.
    Fan,        ///< Factory fan test on F1 to F5.
    Sensor,     ///< Direct sensor cycle on both buses.
    Summary,    ///< Build and frame the summary snapshot and wait for ack.
    Exit,       ///< Restore defaults, recovery and cleanup.
};

/**
 * @brief       Returns the factory step's qualified name.
 *
 * @param[in]   value   Factory step value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FactoryStep value) noexcept;

/**
 * @brief   Prompt currently awaited during the factory test.
 */
enum class FactoryPrompt : base::types::U8 {
    None,       ///< No prompt awaited.
    Confirm,    ///< Confirmation prompt.
    ReadyLed,   ///< READY LED confirmation prompt.
    FaultLed,   ///< FAULT LED confirmation prompt.
    Uart0,      ///< USART0 passive prompt.
    Uart1,      ///< USART1 passive prompt.
    UvLow,      ///< Undervoltage condition prompt.
    UvRestore,  ///< Undervoltage recovery prompt.
};

/**
 * @brief       Returns the factory prompt's qualified name.
 *
 * @param[in]   value   Factory prompt value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FactoryPrompt value) noexcept;

/**
 * @brief   Overall result of the factory test.
 */
enum class FactoryResult : base::types::U8 {
    None,       ///< Not finished.
    Pass,       ///< All checks passed.
    Fail,       ///< One or more checks failed.
    Canceled,   ///< Aborted, declined or canceled.
};

/**
 * @brief       Returns the factory result's qualified name.
 *
 * @param[in]   value   Factory result value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FactoryResult value) noexcept;

/**
 * @brief   Aggregate fault state published for the system.
 */
struct FaultState {
    // Subsystem faults.
    error_status::FaultLevel sensor_ctrl;   ///< CTRL sensor group fault level.
    error_status::FaultLevel sensor_env;    ///< ENV sensor group fault level.
    fan_control::FanFault    fan[5];        ///< Per-channel fan fault, F1 to
                                            ///< F5.
    error_status::FaultLevel factory_test;  ///< Factory test fault level.

    // Protection latches.
    bool over_temperature;  ///< Over-temperature latch state.
    bool undervoltage;      ///< Undervoltage protector active.
};

/**
 * @brief   Published system snapshot.
 */
struct SystemStatus {
    // Sensor readings.
    sensors::SensorGroupReading ctrl;   ///< Latest published CTRL group
                                        ///< reading.
    sensors::SensorGroupReading env;    ///< Latest published ENV group reading.

    // Fan telemetry and faults.
    fan_control::FanTelemetry fans[5];  ///< Fan telemetry, F1 to F5.
    FaultState                faults;   ///< Current aggregate fault state.

    // Self-test state.
    TestKind        test_kind;          ///< Active self-test kind.
    TestState       test_state;         ///< Current self-test state.
    base::types::U8 test_current_fan;   ///< Active test fan, 0 none, or 1 to 5.
    bool            test_active;        ///< Whether a self-test is active.

    // Uptime.
    clock::SteadyClock::TimePoint uptime;   ///< Steady clock uptime, ms.
};

/**
 * @brief   Clears the shared executor state and registers its three tasks.
 *
 * @note    Init phase only. Clears the shared state and registers `system_task`
 *          at priority 7 and the two terminal tasks `terminal0` and `terminal1`
 *          at priority 8; the scheduler owns their stacks. The terminal tasks
 *          start parked and no Tty exists yet; the command service stays
 *          disabled until the system task releases it after startup completes.
 *          Allocates no heap beyond transient command snapshots. Internal
 *          types, command flows and shared state remain private to the module.
 */
void init() noexcept;

} // namespace executor
