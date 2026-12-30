#pragma once

#include <base/event/watcher.h> // NOLINT(misc-header-include-cycle)

namespace base::event {

/** @brief Registers a callback for one event of a service. */
template<auto Event, typename F>
    requires(base::traits::IsEnum<decltype(Event)>
             && MatchesEventCallback<Event, F>)
WatchHandle Watcher::add(IWatched<decltype(Event)> &service,
                         F                        &&callback) noexcept
{
    using Callback = typename EventCallbackRegister<Event>::Type;

    // Build the type-erased callback block.
    Callback    cb(static_cast<F &&>(callback));
    void *const block = cb.m_block;
    cb.m_block        = nullptr;

    // Register the block with the service event.
    return register_event(static_cast<IWatchedImpl &>(service),
                          static_cast<base::types::U64>(Event), block);
}

/** @brief Registers a one-shot callback fired at a deadline. */
template<typename F>
    requires CallableWith<F>
WatchHandle
    Watcher::add_deadline(chrono::TimePoint<chrono::Milliseconds> deadline,
                          F &&callback) noexcept
{
    // Build the type-erased callback block.
    EventCallback<> cb(static_cast<F &&>(callback));
    void *const     block = cb.m_block;
    cb.m_block            = nullptr;

    // Arm the deadline entry.
    return register_deadline(deadline, block);
}

} // namespace base::event
