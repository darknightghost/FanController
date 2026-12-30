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
 * @brief   Scheduler-provided clock and parking primitives for a watcher.
 *
 * @note    Each task owns one port supplied by its scheduler. The watcher
 *          itself serializes state with `base::sync::SpinLock`. `park()` and
 *          `park_until()` are called with the watcher lock held and return
 *          with the lock still held after the task is woken; `wake()` makes
 *          the owning task ready and is safe from any context.
 */
class WaitPort {
  public:
    // Time.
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

namespace detail {

inline constexpr base::types::U32 WATCH_ENTRY_CAPACITY
    = 16U;  ///< Entry pool size.
inline constexpr base::types::U32 EVENT_NODE_CAPACITY
    = 12U;  ///< Node pool size.

struct EventNode;

/**
 * @brief   One watch registration or deadline watch owned by a watcher.
 */
struct WatchEntry {
    static constexpr base::types::U8 ARMED
        = 0x01U;    ///< Linked in deadline list.
    static constexpr base::types::U8 PENDING
        = 0x02U;    ///< Linked in pending list.

    // Links and ownership.
    void       *callback_block;                         ///< Allocator block;
                                                        ///< null when slot is
                                                        ///< free.
    WatchEntry *next_entry;                             ///< Next entry of the
                                                        ///< same event node.
    WatchEntry *next_queue;                             ///< Next entry in its
                                                        ///< queue list.
    EventNode  *node;                                   ///< Event node; null
                                                        ///< for a deadline
                                                        ///< watch.
    chrono::TimePoint<chrono::Milliseconds> deadline;   ///< Absolute deadline.
    base::types::U8                         flags;      ///< `ARMED` and
                                                        ///< `PENDING` bits.
};

/**
 * @brief   One `(service, event)` index node owned by a watcher.
 */
struct EventNode {
    // Service index link.
    EventNode    *next_node;    ///< Next node of the same service.
    IWatchedImpl *service;      ///< Watched service; null when slot is free.
    Watcher      *watcher;      ///< Owning watcher.

    // Registered entries and posted value.
    WatchEntry       *entries;          ///< Registered watch entries.
    base::types::U64  key;              ///< Event enumerator value.
    base::types::Byte payload[8U];      ///< Latest argument pack, zero padded.
    base::types::U32  pending_count;    ///< Entries currently pending.
    bool              trigger;          ///< True while an event notification
                                        ///< pends.
};

} // namespace detail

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
    friend class WatchHandle;
    friend void detail::post_event(IWatchedImpl            &service,
                                   base::types::U64         key,
                                   const base::types::Byte *payload) noexcept;

    // Pool management.
    /**
     * @brief   Claims one free watch entry.
     *
     * @note    Traps when the entry pool is exhausted.
     *
     * @return  Claimed entry.
     */
    detail::WatchEntry *allocate_entry() noexcept;
    /**
     * @brief       Finds or creates the node for one service event.
     *
     * @note        Traps when the node pool is exhausted.
     *
     * @param[in]   service Service owning the event.
     * @param[in]   key     Event enumerator value.
     *
     * @return      Matching node owned by this watcher.
     */
    detail::EventNode *find_or_create_node(IWatchedImpl    &service,
                                           base::types::U64 key) noexcept;
    /**
     * @brief       Registers one event entry with its callback block.
     *
     * @param[in]   service Service posting the event.
     * @param[in]   key     Event enumerator value.
     * @param[in]   block   Allocated callback block.
     *
     * @return      Handle owning the registration.
     */
    WatchHandle register_event(IWatchedImpl    &service,
                               base::types::U64 key,
                               void            *block) noexcept;
    /**
     * @brief       Registers one deadline entry with its callback block.
     *
     * @param[in]   deadline Absolute deadline.
     * @param[in]   block    Allocated callback block.
     *
     * @return      Handle owning the deadline watch.
     */
    WatchHandle
        register_deadline(chrono::TimePoint<chrono::Milliseconds> deadline,
                          void *block) noexcept;
    /**
     * @brief       Removes one entry and releases its callback outside the
     * lock.
     *
     * @param[in]   entry Entry to remove; ignored when null.
     */
    void remove_entry(detail::WatchEntry *entry) noexcept;

    // Queue and index helpers.
    /**
     * @brief       Appends one entry to the pending list.
     *
     * @note        The watcher lock must be held.
     *
     * @param[in]   entry Entry to append.
     */
    void append_pending(detail::WatchEntry &entry) noexcept;
    /**
     * @brief       Unlinks one entry from the pending list.
     *
     * @note        The watcher lock must be held; the entry must be pending.
     *
     * @param[in]   entry Entry to unlink.
     */
    void remove_pending(detail::WatchEntry &entry) noexcept;
    /**
     * @brief       Unlinks one entry from the deadline list.
     *
     * @note        The watcher lock must be held; the entry must be armed.
     *
     * @param[in]   entry Entry to unlink.
     */
    void unlink_deadline(detail::WatchEntry &entry) noexcept;
    /**
     * @brief       Moves expired deadline entries to the pending list.
     *
     * @note        The watcher lock must be held.
     *
     * @param[in]   now Current millisecond time point.
     */
    void collect_expired(chrono::TimePoint<chrono::Milliseconds> now) noexcept;

    // Queue heads.
    WaitPort           *m_port;             ///< Scheduler port.
    detail::WatchEntry *m_pending_head;     ///< Pending list head; null if
                                            ///< empty.
    detail::WatchEntry *m_pending_tail;     ///< Pending list tail; null if
                                            ///< empty.
    detail::WatchEntry *m_deadline_head;    ///< Earliest armed deadline; null
                                            ///< if none.

    // Fixed storage pools.
    detail::WatchEntry
        m_entries[detail::WATCH_ENTRY_CAPACITY];            ///< Watch entries.
    detail::EventNode m_nodes[detail::EVENT_NODE_CAPACITY]; ///< Event nodes.
};

} // namespace base::event

#include <base/event/watcher.hpp>
