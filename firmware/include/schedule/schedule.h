#pragma once

#include <base/chrono/chrono.h>
#include <base/collection/span.h>
#include <base/collection/string_view.h>
#include <base/event/event.h>
#include <base/event/watcher.h>
#include <base/types/types.h>

#include <clock/clock.h>

namespace schedule {

/// Registered task identifier; `IDLE_TASK` is the boot and idle context.
using TaskId = base::types::U8;

/// Scheduling priority; lower numbers run first.
using TaskPriority = base::types::U8;

/// Identifier of the boot and idle context.
inline constexpr TaskId IDLE_TASK = 0;

/// Maximum number of registered worker tasks.
inline constexpr base::types::Size WORKER_TASK_CAPACITY = 8;

/**
 * @brief   Entry function of a registered worker task.
 *
 * @note    Runs in task context once the task is started. A normal shutdown
 *          makes the task return from its entry, after which the scheduler
 *          retires it and calls its final `watchdog::feed()` while the task
 *          identity is still valid.
 *
 * @return  None.
 */
using TaskEntry = void (*)() noexcept;

/**
 * @brief   Scheduler events posted to tasks.
 */
enum class Event : base::types::U16 {
    Exit,   ///< Normal shutdown requested.
};

/**
 * @brief       Returns the scheduler event's qualified name.
 *
 * @param[in]   value   Scheduler event value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Event value) noexcept;

/**
 * @brief   Registers the tick entry and makes the boot context the idle task.
 *
 * @note    Boot context once after `clock::init()` and before any module `init`
 *          or worker start. Registers the scheduler tick entry through the
 *          clock and makes the current context the idle task; no ready task
 *          exists yet.
 */
void init() noexcept;

/**
 * @brief       Records one worker task before the task set starts.
 *
 * @note        Init phase only, before `schedule::start_tasks()`. Records only
 *              the entry, priority and stack size; the task becomes ready only
 *              in `start_tasks()`. No allocation. More than
 *              `WORKER_TASK_CAPACITY` registrations is a configuration defect.
 *
 * @param[in]   entry       Task entry function.
 * @param[in]   priority    Scheduling priority; lower numbers run first.
 * @param[in]   stack_size  Stack size in bytes.
 *
 * @return      Registered task identifier, 1 to `WORKER_TASK_CAPACITY`.
 */
[[nodiscard]] TaskId register_task(TaskEntry         entry,
                                   TaskPriority      priority,
                                   base::types::Size stack_size) noexcept;

/**
 * @brief   Paints the task stacks, marks all tasks ready and pends the first
 *          switch.
 *
 * @note    Boot context once, with interrupts masked, after `watchdog::start()`
 *          and immediately before the caller unmasks; the pending PendSV
 *          performs the hand-over before the boot context reaches
 *          `schedule::idle_task()`.
 */
void start_tasks() noexcept;

/**
 * @brief   Runs the idle WFI loop until a normal shutdown retires every task.
 *
 * @note    Called by `main` after `start_tasks()`; the boot context became the
 *          idle task at `init()`. Returns only after a normal shutdown has
 *          retired every registered task, with interrupts masked. `main` then
 *          calls `watchdog::prereboot()`, runs destructors and performs the
 *          final feed and `platform::reboot()`.
 */
void idle_task() noexcept;

/**
 * @brief   Starts the normal shutdown and wakes every sleeper.
 *
 * @note    Task context. Sets the shutdown state, posts the scheduler-owned
 *          exit service, wakes every sleeper with an immediate expiry and
 *          returns to its caller, which exits at its next wait or loop check.
 *          Every task returns from its entry and retires only after its
 *          interface objects have been destroyed and released; when the last
 *          task retires, `idle_task()` masks interrupts and returns. Does not
 *          reset hardware itself.
 */
void reboot() noexcept;

/**
 * @brief       Blocks the calling task for a relative duration.
 *
 * @note        Task context only. Computes `now() + duration` with wrapped time
 *              comparison; an expired deadline returns immediately. Time only,
 *              with no watcher or callback. The wait joins the deadline-ordered
 *              sleeper list and is woken by `reboot()`.
 *
 * @param[in]   duration    Time to sleep.
 */
void sleep_for(clock::SteadyClock::Duration duration) noexcept;

/**
 * @brief       Blocks the calling task until an absolute deadline.
 *
 * @note        Task context only. An expired deadline returns immediately; the
 *              comparison is the wrapped difference of the time points. Time
 *              only, with no watcher or callback. The wait joins the
 *              deadline-ordered sleeper list and is woken by `reboot()`.
 *
 * @param[in]   deadline    Absolute wake time point.
 */
void sleep_until(clock::SteadyClock::TimePoint deadline) noexcept;

/**
 * @brief   Returns the last completed CPU usage statistic.
 *
 * @note    The tick entry samples the idle task only when the interrupt came
 *          from thread mode while the idle loop was running; interrupt time
 *          counts as busy. Until the idle loop starts, reads 1000 per-mille.
 *          The statistic covers the last 1000 ticks.
 *
 * @return  Busy ticks per thousand over the last 1 s window, 0 to 1000.
 */
base::types::U32 cpu_usage_permille() noexcept;

/**
 * @brief   Returns the calling task's WaitPort.
 *
 * @note    Worker task context only; the port belongs to the calling task and
 *          stays valid for its lifetime. The scheduler implements the WaitPort
 *          that `base::event::Watcher` uses for locking, parking and waking.
 *
 * @return  Scheduler wait port of the calling task.
 */
base::event::WaitPort &wait_port() noexcept;

/**
 * @brief   Returns the scheduler-owned exit service.
 *
 * @note    Tasks watch `Event::Exit` on this service to learn that
 *          `schedule::reboot()` requested a normal shutdown.
 *
 * @return  Exit service carrying `Event::Exit`.
 */
base::event::IWatched<Event> &exit_service() noexcept;

/**
 * @brief   Returns the calling task's identity.
 *
 * @note    Callable in every context; boot and idle report `IDLE_TASK`.
 *
 * @return  Current task identifier, or `IDLE_TASK` outside a worker task.
 */
TaskId current_task() noexcept;

/**
 * @brief   Returns the registered non-idle worker task set.
 *
 * @note    Callable after registration; excludes `IDLE_TASK`. The span refers
 *          to scheduler-owned static storage valid through the run, in
 *          registration order; `watchdog` uses it to map one freshness slot per
 *          worker.
 *
 * @return  Span of registered worker task identifiers.
 */
base::collection::Span<const TaskId> registered_tasks() noexcept;

/**
 * @brief   Reports whether a normal shutdown has been requested.
 *
 * @note    Callable in every context; becomes true after `schedule::reboot()`
 *          and stays true until reset. Tasks check it at loop checks.
 *
 * @return  True after a normal shutdown was requested.
 */
bool shutdown_requested() noexcept;

/**
 * @brief   Short priority-2 BASEPRI save/restore critical section.
 *
 * @note    Leaves priority-0 EXTI and priority-1 SysTick unmasked. Allocates
 *          and blocks nowhere; scoped to one block by construction. The saved
 *          interrupt state is restored on destruction.
 */
class CriticalSection {
  public:
    // Lifetime.
    /**
     * @brief   Raises BASEPRI to priority 2 and saves the previous state.
     */
    CriticalSection() noexcept;
    /**
     * @brief   Restores the saved interrupt state.
     */
    ~CriticalSection() noexcept;
    /** @brief Critical section cannot be copied. */
    CriticalSection(const CriticalSection &) = delete;
    /** @brief Critical section cannot be copy-assigned. */
    CriticalSection &operator=(const CriticalSection &) = delete;
};

/**
 * @brief   Global interrupt-mask save/restore scope.
 *
 * @note    Uses `PRIMASK` to mask every configurable interrupt; intended for
 *          boot and shutdown entry sections. Allocates and blocks nowhere;
 *          restores the saved state on destruction.
 */
class InterruptMask {
  public:
    // Lifetime.
    /**
     * @brief   Masks interrupts and saves the previous state.
     */
    InterruptMask() noexcept;
    /**
     * @brief   Restores the saved interrupt state.
     */
    ~InterruptMask() noexcept;
    /** @brief Interrupt mask cannot be copied. */
    InterruptMask(const InterruptMask &) = delete;
    /** @brief Interrupt mask cannot be copy-assigned. */
    InterruptMask &operator=(const InterruptMask &) = delete;
};

} // namespace schedule
