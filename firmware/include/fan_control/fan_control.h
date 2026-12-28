#pragma once

#include <base/collection/string_view.h>
#include <base/event/event.h>
#include <base/memory/shared_ptr.h>
#include <base/types/types.h>

#include <board_config.h>

#include <error_status/error_status.h>

#include <recorder/recorder.h>

namespace fan_control {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME = "fan_control";

/**
 * @brief   Requested mode of one fan channel.
 */
enum class FanMode : base::types::U8 {
    Off,        ///< Channel disabled: EN high and PWM duty 0 percent.
    Percent,    ///< Closed-loop speed percentage of `max_rpm`.
    Full,       ///< 100 percent PWM, open loop, bypassing the speed loop.
};

/**
 * @brief       Returns the fan mode's qualified name.
 *
 * @param[in]   value   Fan mode value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FanMode value) noexcept;

/**
 * @brief   Normalized command for one fan channel.
 *
 * @note    Every stored or returned command is normalized: `Off` carries
 *          percent 0, `Full` carries percent 100 and `Percent` carries a value
 *          in 0 to 100.
 */
struct FanCommand {
    // Command selection.
    FanMode         mode;       ///< Requested channel mode.
    base::types::U8 percent;    ///< Requested speed percentage, 0 to 100.
};

/**
 * @brief   Reason for a fan channel's aggregate fault.
 */
enum class FanFaultReason : base::types::U8 {
    None,       ///< No fan fault.
    NoFg,       ///< Tachometer signal missing; channel kept stopped.
    UnderSpeed, ///< Measured speed below the commanded target.
    EarlyAging, ///< Self-test found degradation of the fan.
    Replace,    ///< Self-test found damage requiring replacement.
    Unstable,   ///< Speed did not stabilize during a test.
    OutOfRange, ///< Full-speed RPM outside the valid range.
};

/**
 * @brief       Returns the fan fault reason's qualified name.
 *
 * @param[in]   value   Fan fault reason value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FanFaultReason value) noexcept;

/**
 * @brief   Aggregate fault of one fan channel.
 */
struct FanFault {
    // Fault details.
    error_status::FaultLevel level;     ///< Fault severity.
    FanFaultReason           reason;    ///< Cause of the fault.
};

/**
 * @brief   Published command and measurements of one fan channel.
 */
struct FanTelemetry {
    // Command and measurements.
    FanCommand       command;       ///< Effective normalized command.
    base::types::U16 rpm;           ///< Measured speed, RPM.
    base::types::U8  pwm_percent;   ///< Applied PWM duty, percent, 0 to 100.

    // State and fault.
    bool     enabled;   ///< Whether the channel is enabled.
    bool     fg_valid;  ///< Whether the latest FG speed sample is valid.
    FanFault fault;     ///< Channel fault level and reason.
};

/**
 * @brief   Outcome class of one tested fan.
 */
enum class TestResult : base::types::U8 {
    Pass,       ///< Healthy fan.
    Warning,    ///< Fan runs but is aging or degraded.
    Severe,     ///< Fan damaged or unable to run.
    Canceled,   ///< Test stopped before this fan's result was committed.
};

/**
 * @brief       Returns the test result's qualified name.
 *
 * @param[in]   value   Test result value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(TestResult value) noexcept;

/**
 * @brief   Detail token accompanying one test result.
 */
enum class TestDetail : base::types::U8 {
    Ok,             ///< Healthy result.
    EarlyAging,     ///< 90% to below 95% of `nominal_rpm`.
    Replace,        ///< 70% to below 90%, or severe below 70% or start only at
                    ///< 100%.
    NoFg,           ///< No tach feedback appeared during the search.
    Unstable,       ///< Speed did not settle within the test limit.
    Undervoltage,   ///< The test was aborted by undervoltage.
    Canceled,       ///< The test was canceled or aborted by another protection.
    OutOfRange,     ///< Full-speed RPM outside 100-20000 RPM.
};

/**
 * @brief       Returns the test detail's qualified name.
 *
 * @param[in]   value   Test detail value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(TestDetail value) noexcept;

/**
 * @brief   Outcome of one channel in a factory fan test.
 *
 * @note    Factory fan testing has no normal fan-fault mapping and never
 *          updates learned floors or the recorder.
 */
enum class FactoryFanOutcome : base::types::U8 {
    Pass,           ///< Full-speed RPM and 50% drop and stop all passed.
    NoFg,           ///< No valid tach feedback appeared within 10 s.
    OutOfRange,     ///< Stable full-speed RPM outside 100-20000 RPM.
    UnderSpeed,     ///< Stable full RPM below 70 percent of nominal_rpm.
    Unstable,       ///< Speed did not stabilize during full or half step.
    NoDrop,         ///< 50 percent duty produced no measurable RPM drop.
    StillRunning,   ///< FG remained active past the 1 s EN-off stop timeout.
    Canceled,       ///< Test canceled while this channel was in progress.
};

/**
 * @brief       Returns the factory fan outcome's qualified name.
 *
 * @param[in]   value   Factory fan outcome value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView
    to_text(FactoryFanOutcome value) noexcept;

/**
 * @brief   Events posted by the tester.
 */
enum class Event : base::types::U16 {
    FanTested,          ///< One normal test result row is ready.
    TestDone,           ///< A normal test has finished and posted all rows.
    FactoryFanTested,   ///< One factory fan result row is ready.
    FactoryTestDone,    ///< A factory fan test finished with all fans off.
};

/**
 * @brief       Returns the tester event's qualified name.
 *
 * @param[in]   value   Tester event value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Event value) noexcept;

/**
 * @brief       Called when one fan's test step commits a result.
 *
 * @note        Runs in the consuming task's dispatch context with the watcher
 *              lock released; must not block (Section 1.3.1). A canceled or
 *              aborted fan reports `rpm` 0 and the `start_pwm` found so far or
 *              0.
 *
 * @param[in]   fan         Fan number, 1 to 5.
 * @param[in]   result      Outcome class of the fan.
 * @param[in]   detail      Detail of the outcome.
 * @param[in]   rpm         Stable measured speed, or 0 when none was obtained.
 * @param[in]   start_pwm   First PWM duty that produced stable FG, or 0 when
 *                          none.
 */
using FanTestedCallback = base::event::EventCallback<base::types::U8,
                                                     TestResult,
                                                     TestDetail,
                                                     base::types::U16,
                                                     base::types::U8>;

/**
 * @brief   Called when the whole test sequence has finished.
 *
 * @note    Runs in the consuming task's dispatch context with the watcher lock
 *          released; must not block (Section 1.3.1). Posted after the last
 *          `FanTested` and after the tested channel's saved command has been
 *          restored or committed; `busy()` is false once it is posted.
 */
using TestDoneCallback = base::event::EventCallback<>;

/**
 * @brief       Called when one factory fan test step commits a result.
 *
 * @note        Runs in the consuming task's dispatch context with the watcher
 *              lock released; must not block (Section 1.3.1). A canceled
 *              in-progress channel reports zero for measurements not obtained,
 *              and untested channels emit no row at all.
 *
 * @param[in]   fan         Fan number, 1 to 5.
 * @param[in]   outcome     Outcome class of the fan.
 * @param[in]   full_rpm    Stable full-speed RPM, or 0 when not measured.
 * @param[in]   half_rpm    Stable 50 percent RPM, or 0 when not measured.
 */
using FactoryFanTestedCallback = base::event::EventCallback<base::types::U8,
                                                            FactoryFanOutcome,
                                                            base::types::U16,
                                                            base::types::U16>;

/**
 * @brief   Called when the whole factory fan test sequence has finished.
 *
 * @note    Runs in the consuming task's dispatch context with the watcher lock
 *          released; must not block (Section 1.3.1). Posted after the last
 *          `FactoryFanTested` or after a cancel with no further rows; all fans
 *          are left off and `busy()` is false once it is posted.
 */
using FactoryTestDoneCallback = base::event::EventCallback<>;

/**
 * @brief   Per-channel outcome of a global setter call.
 */
enum class FanSetStatus : base::types::U8 {
    Applied,        ///< The requested command took effect.
    DefaultFull,    ///< No detection data: a speed request was replaced by
                    ///< `Full`.
    FaultFull,      ///< A severe fan fault forces `Full` over the request.
    Off,            ///< A stop request took effect.
};

/**
 * @brief       Returns the fan set status's qualified name.
 *
 * @param[in]   value   Fan set status value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FanSetStatus value) noexcept;

/**
 * @brief   Effective command and outcome for one channel.
 */
struct FanSetResult {
    // Command and outcome.
    FanCommand   command;   ///< Effective normalized command.
    FanSetStatus status;    ///< Why that command resulted.
};

/**
 * @brief   Effective command and outcome for all five channels.
 */
struct FanSetResults {
    FanSetResult fan[board::FAN_COUNT]; ///< One result per fan, F1 to F5.
};

/**
 * @brief   Service interface for asynchronous fan self-testing.
 *
 * @note    Created by `init()` and handed to the executor through
 *          `get_tester()`; calls come from the `system_task` task, events are
 *          posted from the `fan` task. The last release retires the fan task
 *          and cuts the fans (Sections 1.5 and 1.7).
 */
class Tester : public base::event::IWatched<Event> {
  public:
    // Lifetime.
    /**
     * @brief   Creates the service object.
     *
     * @note    Only `init()` calls it; consumers receive a copy through
     *          `get_tester()`.
     */
    Tester() noexcept;

    /**
     * @brief   Releases the caller's reference.
     *
     * @note    The last release posts the provider's `Released` event.
     */
    ~Tester() noexcept;

    // Test control.
    /**
     * @brief       Starts an asynchronous test of one fan.
     *
     * @note        Returns immediately; completion arrives as `FanTested` and
     *              then `TestDone` on `*this`. The caller must keep the tester
     *              alive and dispatch until `TestDone`.
     *
     * @param[in]   fan Fan number, 1 to 5.
     *
     * @return      False when a test is already active or `fan` is out of
     *              range.
     */
    bool test_one(base::types::U8 fan) noexcept;

    /**
     * @brief   Starts an asynchronous test of all five fans.
     *
     * @note    Returns immediately; five `FanTested` rows arrive in fan order,
     *          then `TestDone`.
     *
     * @return  False when a test is already active.
     */
    bool test_all() noexcept;

    /**
     * @brief   Starts an asynchronous factory test of all five fans.
     *
     * @note    Shares `busy()` and `cancel()` with `test_one` and `test_all`.
     *          Runs channels F1 to F5 sequentially under direct test control,
     *          which bypasses the normal command start-floor clamp and
     *          `running_floor` while every upward step still passes the
     *          bottom-layer scheduler. Each channel sets PWM to the
     *          build-default starting floor `FAN_DEFAULT_START_PWM` (100
     *          percent) while EN is off, enables EN, waits up to 10 s for valid
     *          FG (`NoFg`), runs the FG-adaptive bottom-layer scheduler to 100
     *          percent and measures stable full RPM, steps directly to 50
     *          percent and measures stable half RPM, then disables EN and waits
     *          up to 1 s for FG to stop (`StillRunning`). No valid FG within 10
     *          s or FG loss during the ramp, full-speed or half-speed
     *          measurement immediately drives that channel `Off` (EN high, PWM
     *          0), reports the matching failure, skips the channel's remaining
     *          checks and leaves it off while later channels continue. Pass
     *          requires full RPM in 100-20000 RPM and at least 70 percent of
     *          build-default `nominal_rpm`, a measurable RPM drop at 50
     *          percent, and no FG after stop; stability and drop thresholds are
     *          bench-tuned [P]. A channel failure does not stop the remaining
     *          channels. Cancel immediately disables the in-progress channel,
     *          emits `Canceled` only for it and no rows for untested channels.
     *          Completion posts `FactoryFanTested` rows and then
     *          `FactoryTestDone`, leaves all fans off, and performs no normal
     *          restore, learning or fault publication.
     *
     * @return  False when a test is already active.
     */
    bool test_factory() noexcept;

    // Cancellation and status.
    /**
     * @brief   Requests cancellation of the active test.
     *
     * @note    Applies to normal and factory fan tests. The fan in progress
     *          reports `Canceled` with rpm 0 (or the factory outcome row) and
     *          untested channels emit no row; the normal test restores its
     *          saved command (Section 2.8.4) except that a committed severe
     *          `NoFg` channel stays `Off`, a factory test immediately disables
     *          the in-progress channel and leaves all fans off, then the
     *          matching completion event follows.
     *
     * @return  False when no test is active or cancellation is already pending.
     */
    bool cancel() noexcept;

    /**
     * @brief   Reports whether a test sequence is active.
     *
     * @return  True from an accepted `test_one`/`test_all`/`test_factory` until
     *          its completion event is posted.
     */
    [[nodiscard]] bool busy() const noexcept;
};

/**
 * @brief       Replaces the runtime parameter copy used by the fan layer.
 *
 * @note        Called by the executor's issuing terminal task after validation
 *              on `update`, preserving the runtime learned tail carried in
 *              `parameters`, and by the system_task on factory exit with
 *              build-default user fields and zero/unlearned floors. Never
 *              called at boot: `init()` installs build defaults and a
 *              zero/false runtime tail without flash access, and the
 *              system_task's initial startup calls `load_parameters()` to load
 *              the seven persisted fields from `recorder::load()`. The complete
 *              copy is replaced atomically under a short critical section and
 *              takes effect on the next fan task step. A qualifying completed
 *              console `test fan` row updates the fan layer's own runtime copy
 *              in place before the system_task snapshots it for the temperature
 *              layer; `set_parameters` is not called for that row.
 *
 * @param[in]   parameters  Runtime parameter copy; the fan layer uses
 *                          `nominal_rpm`, `max_rpm`, and the RAM-only
 *                          per-channel `min_pwm` and `min_pwm_learned`.
 */
void set_parameters(const recorder::Parameters &parameters) noexcept;

/**
 * @brief   Returns the current runtime parameter copy.
 *
 * @note    Task context only. The system_task uses this snapshot after a
 *          completed `test fan` row to refresh
 *          `temperature_control::set_parameters` with the new runtime floor
 *          without touching the recorder. The returned copy includes the seven
 *          persisted user fields and the RAM-only `min_pwm`/`min_pwm_learned`
 *          tail.
 *
 * @return  Consistent runtime parameter copy.
 */
recorder::Parameters get_parameters() noexcept;

/**
 * @brief   Enters the undervoltage hold and turns all fans off.
 *
 * @note    Called immediately by the recorder task after undervoltage is
 *          confirmed. Forces all five channels `Off`, cancels or overrides any
 *          active test and normal fan command, and keeps all five channels
 *          stopped until `release_undervoltage()` is called. The hold cannot be
 *          overridden by temperature, fan-fault or self-test commands; the FG
 *          fault path does not report while stopped.
 */
void hold_undervoltage() noexcept;

/**
 * @brief   Leaves the undervoltage hold.
 *
 * @note    Called by the system_task before the post-undervoltage temperature
 *          re-enable and automatic self-test. Fan commands remain stopped until
 *          normal arbitration issues new ones.
 */
void release_undervoltage() noexcept;

/**
 * @brief   Re-applies the current effective fan outputs after a rejected
 *          glitch.
 *
 * @note    Called by the recorder task after a low pulse shorter than the 1 ms
 *          undervoltage debounce is rejected. The PA15 ISR already forced the
 *          pins off on the low edge; this request makes the fan task rewrite
 *          the EN and PWM outputs for its current logical command and state
 *          without changing any command, fault, test or scheduler state. Task
 *          context only.
 */
void reapply_outputs() noexcept;

/**
 * @brief   Stops all fans.
 *
 * @note    Updates all five stored commands and wakes the `fan` task.
 *
 * @return  Per-channel results for the new stored commands.
 */
FanSetResults set_stop() noexcept;

/**
 * @brief       Requests the same closed-loop speed on all fans.
 *
 * @note        Values above 100 are clamped to 100. Updates all five stored
 *              commands and wakes the `fan` task.
 *
 * @param[in]   percent Target percentage of `max_rpm`, 0 to 100 after clamping.
 *
 * @return      Per-channel results for the new stored commands.
 */
FanSetResults set_speed(base::types::U8 percent) noexcept;

/**
 * @brief   Requests 100% PWM on all fans.
 *
 * @note    Updates all five stored commands and wakes the `fan` task.
 *
 * @return  Per-channel results for the new stored commands.
 */
FanSetResults set_full() noexcept;

/**
 * @brief   Returns the tester interface.
 *
 * @note    Task context only; `init()` has created it.
 *
 * @return  A copy of the tester interface.
 */
base::memory::SharedPtr<Tester> get_tester() noexcept;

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
 * @brief   Initializes the fan channels and creates the tester.
 *
 * @note    Init phase only; opens EN, PWM handover and FG resources, registers
 *          the fan task and the FG edge interrupts, and installs build-default
 *          parameters with a zero/false runtime learned tail and no flash
 *          access. Persisted parameter loading happens later in
 *          `load_parameters()`.
 */
void init() noexcept;

} // namespace fan_control

/**
 * @brief   Maps `fan_control::Event::FanTested` to its callback type.
 */
template<>
struct base::event::EventCallbackRegister<fan_control::Event::FanTested> {
    using Type = fan_control::FanTestedCallback;    ///< Fan result callback.
};

/**
 * @brief   Maps `fan_control::Event::FactoryFanTested` to its callback type.
 */
template<>
struct base::event::EventCallbackRegister<
    fan_control::Event::FactoryFanTested> {
    using Type
        = fan_control::FactoryFanTestedCallback;    ///< Factory row callback.
};
