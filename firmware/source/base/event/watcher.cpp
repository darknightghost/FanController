#include <base/sync/spinlock.h>

#include <base/event/watcher.h>

#include <base/chrono/chrono.h>
#include <base/diagnostics/abort.h>
#include <base/event/event.h>
#include <base/types/types.h>

namespace base::event {

namespace {

base::sync::SpinLock watcher_lock; ///< Serializes watcher state against posts.

} // namespace

/** @brief Creates an empty handle owning no watch. */
WatchHandle::WatchHandle() noexcept : m_watcher(nullptr), m_entry(nullptr) {}

/** @brief Transfers the watch and leaves the source empty. */
WatchHandle::WatchHandle(WatchHandle &&other) noexcept :
    m_watcher(other.m_watcher), m_entry(other.m_entry)
{
    other.m_watcher = nullptr;
    other.m_entry   = nullptr;
}

/** @brief Removes this watch, then takes the source's watch. */
WatchHandle &WatchHandle::operator=(WatchHandle &&other) noexcept
{
    if (this != &other) {
        // Release any watch already owned by this handle.
        if (m_watcher != nullptr) {
            m_watcher->remove_entry(static_cast<detail::WatchEntry *>(m_entry));
        }

        // Take the source watch and leave the source empty.
        m_watcher       = other.m_watcher;
        m_entry         = other.m_entry;
        other.m_watcher = nullptr;
        other.m_entry   = nullptr;
    }
    return *this;
}

/** @brief Removes the owned watch when non-empty. */
WatchHandle::~WatchHandle() noexcept
{
    if (m_watcher != nullptr) {
        m_watcher->remove_entry(static_cast<detail::WatchEntry *>(m_entry));
    }
}

/** @brief Creates a watcher bound to one scheduler port. */
Watcher::Watcher(WaitPort &port) noexcept :
    m_port(&port), m_pending_head(nullptr), m_pending_tail(nullptr),
    m_deadline_head(nullptr)
{
    // Reset every watch entry to the free state.
    for (base::types::Size index = 0U; index < detail::WATCH_ENTRY_CAPACITY;
         ++index) {
        detail::WatchEntry &entry = m_entries[index];
        entry.callback_block      = nullptr;
        entry.next_entry          = nullptr;
        entry.next_queue          = nullptr;
        entry.node                = nullptr;
        entry.deadline            = {};
        entry.flags               = 0U;
    }

    // Reset every event node to the free state.
    for (base::types::Size index = 0U; index < detail::EVENT_NODE_CAPACITY;
         ++index) {
        detail::EventNode &node = m_nodes[index];
        node.next_node          = nullptr;
        node.service            = nullptr;
        node.watcher            = this;
        node.entries            = nullptr;
        node.key                = 0U;
        for (base::types::Size byte = 0U; byte < 8U; ++byte) {
            node.payload[byte] = base::types::Byte {};
        }
        node.pending_count = 0U;
        node.trigger       = false;
    }
}

/** @brief Releases the watcher's private storage. */
Watcher::~Watcher() noexcept
{
    // Leaked callback blocks or service nodes indicate destroyed services.
    for (const detail::WatchEntry &entry : m_entries) {
        if (entry.callback_block != nullptr) {
            base::diagnostics::abort();
        }
    }
    for (const detail::EventNode &node : m_nodes) {
        if (node.service != nullptr) {
            base::diagnostics::abort();
        }
    }
}

/** @brief Blocks until at least one watch entry is pending. */
void Watcher::wait() noexcept
{
    base::sync::SpinLockGuard const guard(watcher_lock);

    while (true) {
        // Move expired deadlines to pending before checking for work.
        collect_expired(m_port->now());
        if (m_pending_head != nullptr) {
            break;
        }

        // Sleep until the nearest deadline or any posted event.
        if (m_deadline_head != nullptr) {
            m_port->park_until(m_deadline_head->deadline);
        } else {
            m_port->park();
        }
    }
}

/** @brief Waits up to `duration` for a pending entry. */
WaitResult Watcher::wait_for(chrono::Milliseconds duration) noexcept
{
    base::sync::SpinLockGuard const               guard(watcher_lock);
    chrono::TimePoint<chrono::Milliseconds> const deadline
        = m_port->now() + duration;
    WaitResult result = WaitResult::Timeout;

    while (true) {
        chrono::TimePoint<chrono::Milliseconds> const now = m_port->now();

        // Move expired deadlines to pending and return on any pending entry.
        collect_expired(now);
        if (m_pending_head != nullptr) {
            result = WaitResult::Event;
            break;
        }
        if (! (now < deadline)) {
            break;
        }

        // Park until either the timeout or the nearest deadline arrives.
        chrono::TimePoint<chrono::Milliseconds> wake_limit = deadline;
        if (m_deadline_head != nullptr
            && m_deadline_head->deadline < wake_limit) {
            wake_limit = m_deadline_head->deadline;
        }
        m_port->park_until(wake_limit);
    }

    return result;
}

/** @brief Waits until `deadline` for a pending entry. */
WaitResult Watcher::wait_until(
    chrono::TimePoint<chrono::Milliseconds> deadline) noexcept
{
    base::sync::SpinLockGuard const guard(watcher_lock);
    WaitResult                      result = WaitResult::Timeout;

    while (true) {
        chrono::TimePoint<chrono::Milliseconds> const now = m_port->now();

        // Move expired deadlines to pending and return on any pending entry.
        collect_expired(now);
        if (m_pending_head != nullptr) {
            result = WaitResult::Event;
            break;
        }
        if (! (now < deadline)) {
            break;
        }

        // Park until either the timeout or the nearest deadline arrives.
        chrono::TimePoint<chrono::Milliseconds> wake_limit = deadline;
        if (m_deadline_head != nullptr
            && m_deadline_head->deadline < wake_limit) {
            wake_limit = m_deadline_head->deadline;
        }
        m_port->park_until(wake_limit);
    }

    return result;
}

/** @brief Runs at most one pending callback. */
void Watcher::dispatch() noexcept
{
    detail::EventNode *node = nullptr;
    base::types::Byte  payload[8U] {};
    void              *block = nullptr;

    // Take one pending callback and its payload under the lock.
    {
        base::sync::SpinLockGuard const guard(watcher_lock);
        collect_expired(m_port->now());
        if (m_pending_head == nullptr) {
            return;
        }

        detail::WatchEntry *const entry = m_pending_head;
        node                            = entry->node;
        if (node != nullptr) {
            for (base::types::Size index = 0U; index < 8U; ++index) {
                payload[index] = node->payload[index];
            }
        }
        block = entry->callback_block;

        remove_pending(*entry);
    }

    // Release the lock before invoking the callback.
    detail::invoke_callback_block(block, (node != nullptr) ? payload : nullptr);
}

/** @brief Claims one free watch entry. */
detail::WatchEntry *Watcher::allocate_entry() noexcept
{
    // Reuse the first entry without a callback block after resetting it.
    for (base::types::Size index = 0U; index < detail::WATCH_ENTRY_CAPACITY;
         ++index) {
        detail::WatchEntry &entry = m_entries[index];
        if (entry.callback_block == nullptr) {
            entry.callback_block = nullptr;
            entry.next_entry     = nullptr;
            entry.next_queue     = nullptr;
            entry.node           = nullptr;
            entry.deadline       = {};
            entry.flags          = 0U;
            return &entry;
        }
    }
    base::diagnostics::abort();
}

/** @brief Finds or creates the node for one service event. */
detail::EventNode *Watcher::find_or_create_node(IWatchedImpl    &service,
                                                base::types::U64 key) noexcept
{
    // Reuse an existing node for this service and key.
    for (detail::EventNode *node = service.m_nodes; node != nullptr;
         node                    = node->next_node) {
        if (node->watcher == this && node->key == key) {
            return node;
        }
    }

    // Allocate a free node and link it into the service's node list.
    for (detail::EventNode &node : m_nodes) {
        if (node.service != nullptr) {
            continue;
        }
        node.next_node = service.m_nodes;
        node.service   = &service;
        node.watcher   = this;
        node.entries   = nullptr;
        node.key       = key;
        for (base::types::Size index = 0U; index < 8U; ++index) {
            node.payload[index] = base::types::Byte {};
        }
        node.pending_count = 0U;
        node.trigger       = false;
        __atomic_store_n(&service.m_nodes, &node, __ATOMIC_RELEASE);
        return &node;
    }
    base::diagnostics::abort();
}

/** @brief Registers one event entry with its callback block. */
WatchHandle Watcher::register_event(IWatchedImpl    &service,
                                    base::types::U64 key,
                                    void            *block) noexcept
{
    detail::WatchEntry *entry = nullptr;

    // Allocate the entry and link it to its event node under the lock.
    {
        base::sync::SpinLockGuard const guard(watcher_lock);
        entry                         = allocate_entry();
        detail::EventNode *const node = find_or_create_node(service, key);
        entry->callback_block         = block;
        entry->node                   = node;
        entry->next_entry             = node->entries;
        node->entries                 = entry;
    }

    // Build a handle owning the registered entry.
    WatchHandle handle;
    handle.m_watcher = this;
    handle.m_entry   = entry;
    return handle;
}

/** @brief Registers one deadline entry with its callback block. */
WatchHandle
    Watcher::register_deadline(chrono::TimePoint<chrono::Milliseconds> deadline,
                               void *block) noexcept
{
    detail::WatchEntry *entry = nullptr;

    // Allocate the armed entry and insert it in deadline order.
    {
        base::sync::SpinLockGuard const guard(watcher_lock);
        entry                 = allocate_entry();
        entry->callback_block = block;
        entry->node           = nullptr;
        entry->deadline       = deadline;
        entry->flags          = detail::WatchEntry::ARMED;

        // Find the insertion point by ascending deadline.
        detail::WatchEntry *previous = nullptr;
        detail::WatchEntry *current  = m_deadline_head;
        while (current != nullptr && ! (deadline < current->deadline)) {
            previous = current;
            current  = current->next_queue;
        }

        // Splice the entry into the deadline list.
        entry->next_queue = current;
        if (previous != nullptr) {
            previous->next_queue = entry;
        } else {
            m_deadline_head = entry;
        }
    }

    // Build a handle owning the registered entry.
    WatchHandle handle;
    handle.m_watcher = this;
    handle.m_entry   = entry;
    return handle;
}

/** @brief Removes one entry and releases its callback outside the lock. */
void Watcher::remove_entry(detail::WatchEntry *entry) noexcept
{
    if (entry == nullptr) {
        return;
    }

    void *block = nullptr;
    {
        base::sync::SpinLockGuard const guard(watcher_lock);
        block = entry->callback_block;

        // Remove the entry from whichever queue currently holds it.
        if ((entry->flags & detail::WatchEntry::PENDING) != 0U) {
            remove_pending(*entry);
        }
        if ((entry->flags & detail::WatchEntry::ARMED) != 0U) {
            unlink_deadline(*entry);
        }

        // Unlink the entry from its event node's entry list.
        detail::EventNode *const node = entry->node;
        if (node != nullptr) {
            detail::WatchEntry *previous = nullptr;
            detail::WatchEntry *current  = node->entries;
            while (current != nullptr && current != entry) {
                previous = current;
                current  = current->next_entry;
            }
            if (current != nullptr) {
                if (previous != nullptr) {
                    previous->next_entry = entry->next_entry;
                } else {
                    node->entries = entry->next_entry;
                }
            }
            entry->next_entry = nullptr;
            entry->node       = nullptr;

            // Free the node when no entries reference it.
            if (node->entries == nullptr) {
                // Unlink the node from the service's node list.
                IWatchedImpl *const service   = node->service;
                detail::EventNode  *prev_node = nullptr;
                detail::EventNode  *cur_node  = service->m_nodes;
                while (cur_node != nullptr && cur_node != node) {
                    prev_node = cur_node;
                    cur_node  = cur_node->next_node;
                }
                if (cur_node != nullptr) {
                    if (prev_node != nullptr) {
                        prev_node->next_node = node->next_node;
                    } else {
                        __atomic_store_n(&service->m_nodes, node->next_node,
                                         __ATOMIC_RELEASE);
                    }
                }

                // Reset the node so it can be reused.
                node->next_node = nullptr;
                node->service   = nullptr;
                node->entries   = nullptr;
                node->key       = 0U;
                for (base::types::Size index = 0U; index < 8U; ++index) {
                    node->payload[index] = base::types::Byte {};
                }
                node->pending_count = 0U;
                node->trigger       = false;
            }
        }

        // Clear the entry so it can be reused.
        entry->callback_block = nullptr;
        entry->next_entry     = nullptr;
        entry->next_queue     = nullptr;
        entry->node           = nullptr;
        entry->deadline       = {};
        entry->flags          = 0U;
    }

    // Release the callback block after unlocking.
    detail::release_callback_block(block);
}

/** @brief Appends one entry to the pending list. */
void Watcher::append_pending(detail::WatchEntry &entry) noexcept
{
    // Link the entry at the tail of the pending queue.
    entry.next_queue = nullptr;
    entry.flags = static_cast<base::types::U8>(entry.flags
                                               | detail::WatchEntry::PENDING);
    if (m_pending_tail != nullptr) {
        m_pending_tail->next_queue = &entry;
    } else {
        m_pending_head = &entry;
    }
    m_pending_tail = &entry;

    // Track queued entries so the node's trigger clears only after dispatch.
    if (entry.node != nullptr) {
        entry.node->pending_count = entry.node->pending_count + 1U;
    }
}

/** @brief Unlinks one entry from the pending list. */
void Watcher::remove_pending(detail::WatchEntry &entry) noexcept
{
    // Find the entry in the pending queue.
    detail::WatchEntry *previous = nullptr;
    detail::WatchEntry *current  = m_pending_head;
    while (current != nullptr && current != &entry) {
        previous = current;
        current  = current->next_queue;
    }
    if (current == nullptr) {
        return;
    }

    // Unlink it from the queue and update the tail.
    if (previous != nullptr) {
        previous->next_queue = entry.next_queue;
    } else {
        m_pending_head = entry.next_queue;
    }
    if (m_pending_tail == &entry) {
        m_pending_tail = previous;
    }
    entry.next_queue = nullptr;

    // Clear the pending flag and update the node's queued-entry count.
    entry.flags = static_cast<base::types::U8>(entry.flags
                                               & ~detail::WatchEntry::PENDING);
    if (entry.node != nullptr) {
        if (entry.node->pending_count > 0U) {
            entry.node->pending_count = entry.node->pending_count - 1U;
        }
        if (entry.node->pending_count == 0U) {
            entry.node->trigger = false;
        }
    }
}

/** @brief Unlinks one entry from the deadline list. */
void Watcher::unlink_deadline(detail::WatchEntry &entry) noexcept
{
    // Find the entry in the deadline list.
    detail::WatchEntry *previous = nullptr;
    detail::WatchEntry *current  = m_deadline_head;
    while (current != nullptr && current != &entry) {
        previous = current;
        current  = current->next_queue;
    }
    if (current == nullptr) {
        return;
    }

    // Unlink it from the list and clear the armed flag.
    if (previous != nullptr) {
        previous->next_queue = entry.next_queue;
    } else {
        m_deadline_head = entry.next_queue;
    }
    entry.next_queue = nullptr;
    entry.flags = static_cast<base::types::U8>(entry.flags
                                               & ~detail::WatchEntry::ARMED);
}

/** @brief Moves expired deadline entries to the pending list. */
void Watcher::collect_expired(
    chrono::TimePoint<chrono::Milliseconds> now) noexcept
{
    // Move every expired deadline to the pending queue in order.
    while (m_deadline_head != nullptr && ! (now < m_deadline_head->deadline)) {
        detail::WatchEntry *const entry = m_deadline_head;
        m_deadline_head                 = entry->next_queue;
        entry->next_queue               = nullptr;
        entry->flags                    = static_cast<base::types::U8>(
            entry->flags & ~detail::WatchEntry::ARMED);
        append_pending(*entry);
    }
}

namespace detail {

/** @brief Posts one event value to every watcher of a service. */
void post_event(IWatchedImpl            &service,
                base::types::U64         key,
                const base::types::Byte *payload) noexcept
{
    base::sync::SpinLockGuard const guard(watcher_lock);

    // Publish the event to every matching node under the lock.
    for (EventNode *node = __atomic_load_n(&service.m_nodes, __ATOMIC_ACQUIRE);
         node != nullptr; node = node->next_node) {
        if (node->key != key) {
            continue;
        }

        // Queue every entry only on the first pending post for this node.
        bool const wake = ! node->trigger;
        if (wake) {
            node->trigger = true;
            for (WatchEntry *entry = node->entries; entry != nullptr;
                 entry             = entry->next_entry) {
                node->watcher->append_pending(*entry);
            }
        }

        // Store the latest payload for the dispatched callback.
        for (base::types::Size index = 0U; index < 8U; ++index) {
            node->payload[index]
                = (payload != nullptr) ? payload[index] : base::types::Byte {};
        }

        // Wake the port after queueing the first pending post.
        if (wake) {
            node->watcher->m_port->wake();
        }
    }
}

} // namespace detail

} // namespace base::event
