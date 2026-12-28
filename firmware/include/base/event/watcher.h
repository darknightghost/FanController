#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

#include <base/chrono/chrono.h>

#include <base/event/event.h>

namespace base::event {

/**
 * @brief   Result of a bounded watcher wait.
 */
enum class WaitResult : base::types::U8 {
    Event,      ///< A watch entry is pending.
    Timeout,    ///< The caller's deadline passed without a pending entry.
};

/**
 * @brief   Scheduler-provided blocking and locking primitives for a watcher.
 *
 * @note    Each task owns one port supplied by its scheduler. The lock is a
 *          short interrupt-mask critical section because services post from
 *          ISRs. `park()` and `park_until()` are called with the lock held and
 *          return with the lock still held after the task is woken; `wake()`
 *          makes the owning task ready and is safe from any context.
 */
class WaitPort {
  public:
    using LockState
        = base::types::U32; ///< Saved interrupt state returned by `lock()`.

    // Locking and time.
    /**
     * @brief   Takes the watcher lock.
     *
     * @return  Saved interrupt state for `unlock()`.
     */
    virtual LockState lock() noexcept = 0;
    /**
     * @brief       Releases the watcher lock.
     *
     * @param[in]   state   Saved state returned by the matching `lock()`.
     */
    virtual void unlock(LockState state) noexcept = 0;
    /**
     * @brief   Reads the scheduler's millisecond clock.
     *
     * @return  Current monotonic time point.
     */
    [[nodiscard]] virtual chrono::TimePoint<chrono::Milliseconds>
        now() const noexcept = 0;

    // Parking and wakeup.
    /**
     * @brief   Parks the owning task until woken.
     *
     * @note    Called with the watcher lock held; returns with it held.
     */
    virtual void park() noexcept = 0;
    /**
     * @brief       Parks the owning task until woken or the deadline passes.
     *
     * @note        Called with the watcher lock held; returns with it held. The
     *              deadline is compared by wrapped difference.
     *
     * @param[in]   deadline    Earliest time point to wake the task.
     */
    virtual void
        park_until(chrono::TimePoint<chrono::Milliseconds> deadline) noexcept
        = 0;
    /**
     * @brief   Wakes the owning task, making it ready to run.
     */
    virtual void wake() noexcept = 0;
};

class Watcher;

/**
 * @brief   Move-only RAII owner of one watch registration or deadline watch.
 *
 * @note    Destroying or replacing the handle removes its registration and
 *          destroys the callback block; it must run in the owning task and
 *          never inside the callback it owns (Section 1.3.2).
 */
class WatchHandle {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty handle owning no watch.
     */
    WatchHandle() noexcept;
    WatchHandle(const WatchHandle &)            = delete;
    WatchHandle &operator=(const WatchHandle &) = delete;
    /**
     * @brief           Transfers the watch and leaves the source empty.
     *
     * @param[in, out]  other   Handle to move from.
     */
    WatchHandle(WatchHandle &&other) noexcept;
    /**
     * @brief           Removes this watch, then takes the source's watch.
     *
     * @param[in, out]  other   Handle to move from; left empty.
     *
     * @return          A reference to this handle.
     */
    WatchHandle &operator=(WatchHandle &&other) noexcept;
    /**
     * @brief   Removes the owned watch when non-empty.
     */
    ~WatchHandle() noexcept;

  private:
    friend class Watcher;

    // Registration state.
    Watcher *m_watcher; ///< Owning watcher; null when empty.
    void    *m_entry;   ///< Registration entry; null when empty.
};

/**
 * @brief   A task's wait and dispatch object.
 *
 * @note    One watcher belongs to one task and runs all its callbacks in that
 *          task's context. `wait()` parks through the supplied `WaitPort`;
 *          `dispatch()` runs at most one pending callback with the watcher lock
 *          released and never waits. Callbacks must not block or destroy their
 *          own handle (Section 1.3.2).
 */
class Watcher {
  public:
    // Lifetime.
    /**
     * @brief       Creates a watcher bound to one scheduler port.
     *
     * @param[in]   port    Scheduler wait port of the owning task.
     */
    explicit Watcher(WaitPort &port) noexcept;
    /**
     * @brief   Releases the watcher's private storage.
     *
     * @note    All watch handles must already be destroyed.
     */
    ~Watcher() noexcept;

    Watcher(const Watcher &)            = delete;
    Watcher &operator=(const Watcher &) = delete;
    Watcher(Watcher &&)                 = delete;
    Watcher &operator=(Watcher &&)      = delete;

    // Waiting and dispatch.
    /**
     * @brief   Blocks until at least one watch entry is pending.
     *
     * @note    Collects expired deadline entries and consumes no entry. With an
     *          armed deadline watch, the task wakes at the earliest deadline.
     */
    void wait() noexcept;
    /**
     * @brief       Waits up to `duration` for a pending entry.
     *
     * @note        Expired deadlines join the pending list first. A timeout
     *              leaves later entries pending.
     *
     * @param[in]   duration    Maximum wait duration.
     *
     * @return      `Event` when an entry is pending, `Timeout` when the
     *              duration expired first.
     */
    WaitResult wait_for(chrono::Milliseconds duration) noexcept;
    /**
     * @brief       Waits until `deadline` for a pending entry.
     *
     * @note        Expired deadlines join the pending list first. A timeout
     *              leaves later entries pending.
     *
     * @param[in]   deadline    Absolute wait deadline.
     *
     * @return      `Event` when an entry is pending, `Timeout` when the
     *              deadline passed first.
     */
    WaitResult
        wait_until(chrono::TimePoint<chrono::Milliseconds> deadline) noexcept;
    /**
     * @brief   Runs at most one pending callback.
     *
     * @note    Never waits; releases the watcher lock while the callback runs.
     *          Returns immediately when no entry is pending.
     */
    void dispatch() noexcept;

    // Callback registration.
    /**
     * @brief           Registers a callback for one event of a service.
     *
     * @note            Allocates one callback block. The owning task normally
     *                  creates and destroys handles.
     *
     * @tparam          Event Event enumerator value to watch.
     * @tparam          F Callable matching the registered event callback type.
     *
     * @param[in, out]  service     Service posting the event.
     * @param[in]       callback    Callable invoked on dispatch.
     *
     * @return          Handle owning the registration.
     */
    template<auto Event, typename F>
        requires(base::traits::IsEnum<decltype(Event)>
                 && MatchesEventCallback<Event, F>)
    [[nodiscard]] WatchHandle add(IWatched<decltype(Event)> &service,
                                  F                        &&callback) noexcept;

    /**
     * @brief       Registers a one-shot callback fired at a deadline.
     *
     * @note        Allocates one callback block; the entry moves to the pending
     *              list once the deadline passes and is spent after dispatch.
     *              An armed deadline is part of the wake limit of a blocking
     *              wait.
     *
     * @tparam      F Nullary callable type.
     *
     * @param[in]   deadline    Absolute time point to fire.
     * @param[in]   callback    Callable invoked on dispatch.
     *
     * @return      Handle owning the deadline entry.
     */
    template<typename F>
        requires CallableWith<F>
    [[nodiscard]] WatchHandle
        add_deadline(chrono::TimePoint<chrono::Milliseconds> deadline,
                     F                                     &&callback) noexcept;

  private:
    WaitPort *m_port;   ///< Scheduler port bound to this watcher.
};

} // namespace base::event
