#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::event {

class Watcher;

class IWatchedImpl;

namespace detail {

struct EventNode;

/**
 * @brief       Releases one callback block and its stored callable.
 *
 * @param[in]   block   Callback block to release; ignored when null.
 */
void release_callback_block(void *block) noexcept;

/**
 * @brief       Invokes one callback block with an optional argument payload.
 *
 * @param[in]   block   Callback block to invoke; ignored when null.
 * @param[in]   payload Argument payload, or null when there are none.
 */
void invoke_callback_block(void                    *block,
                           const base::types::Byte *payload) noexcept;

/**
 * @brief           Posts one event value to every watcher of a service.
 *
 * @note            Takes the watcher lock internally and coalesces repeated
 *                  posts while the trigger flag is set (Section 1.3.2).
 *
 * @param[in, out]  service Service posting the event.
 * @param[in]       key     Event enumerator value.
 * @param[in]       payload Latest argument pack, or null when empty.
 */
void post_event(IWatchedImpl            &service,
                base::types::U64         key,
                const base::types::Byte *payload) noexcept;

} // namespace detail

/**
 * @brief   Whether a callable accepts one argument list.
 *
 * @tparam  F Callable type.
 * @tparam  Args Argument types of the call.
 */
template<typename F, typename... Args>
concept CallableWith = requires(F &callable, Args... args) {
    callable(static_cast<Args &&>(args)...);
};

/**
 * @brief   Whether an event argument pack fits one stored event value.
 *
 * @tparam  Args Argument types delivered by the event.
 */
template<typename... Args>
concept EventArguments = (base::traits::IsTriviallyCopyable<Args> && ...)
                         && (sizeof(Args) + ... + 0) <= 8;

/**
 * @brief   A move-only type-erased functor callable with `Args...`.
 *
 * Holds one allocator block containing the stored callable and its invoke
 * thunk (Section 1.3.1). Copying is deleted. Moving transfers the block and
 * leaves the source empty; calling an empty callback does nothing.
 *
 * @tparam  Args Argument types passed when the callback is invoked.
 */
template<typename... Args>
    requires EventArguments<Args...>
class EventCallback {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty callback.
     */
    EventCallback() noexcept;

    /**
     * @brief   Copying is deleted because the stored callable is owned once.
     */
    EventCallback(const EventCallback &) = delete;

    /**
     * @brief   Copy assignment is deleted because the stored callable is owned
     *          once.
     */
    EventCallback &operator=(const EventCallback &) = delete;

    /**
     * @brief           Transfers the stored callable and leaves the source
     *                  empty.
     *
     * @param[in, out]  other   Callback to move from.
     */
    EventCallback(EventCallback &&other) noexcept;

    /**
     * @brief           Releases any stored callable and takes the source's
     *                  callable.
     *
     * @param[in, out]  other   Callback to move from; left empty.
     *
     * @return          A reference to this callback.
     */
    EventCallback &operator=(EventCallback &&other) noexcept;

    /**
     * @brief   Releases the stored callable.
     */
    ~EventCallback() noexcept;

    // Callable binding.
    /**
     * @brief       Stores a callable compatible with `Args...`.
     *
     * @note        Allocates one allocator block.
     *
     * @tparam      F Callable type.
     *
     * @param[in]   callable    Functor to store.
     */
    template<typename F>
        requires CallableWith<base::traits::RemoveCvref<F>, Args...>
    explicit EventCallback(F &&callable) noexcept;

    // Invocation and inspection.
    /**
     * @brief       Invokes the stored callable; does nothing when empty.
     *
     * @note        Runs in the owning task's dispatch context with the watcher
     *              lock released; must not block (Section 1.3.1).
     *
     * @param[in]   args    Arguments reconstructed from the event value.
     */
    void operator()(Args... args) noexcept;

    /**
     * @brief   Reports whether a callable is stored.
     *
     * @return  True when the callback is not empty.
     */
    explicit operator bool() const noexcept;

  private:
    friend class Watcher;

    void *m_block;  ///< Allocator block holding the callable; null when empty.
};

/**
 * @brief   Maps one event value to the callback type it delivers.
 *
 * The primary maps an event without data to `EventCallback<>`; a service
 * specializes it once per value that carries data to name the callback alias
 * it declares beside the event (Section 1.3.1).
 *
 * @tparam  Event Event enumerator value.
 */
template<auto Event>
    requires base::traits::IsEnum<decltype(Event)>
struct EventCallbackRegister {
    using Type = EventCallback<>;   ///< Nullary callback for events without
                                    ///< data.
};

/**
 * @brief   Whether a callable matches the callback registered for an event.
 *
 * Holds when the registered `EventCallback` type can be constructed from `F`,
 * which its constrained constructor accepts exactly when `F` satisfies
 * `CallableWith` for the event's argument pack.
 *
 * @tparam  Event Event enumerator value.
 * @tparam  F Candidate callable type.
 */
template<auto Event, typename F>
concept MatchesEventCallback
    = base::traits::IsEnum<decltype(Event)> && requires(F &&callable) {
          static_cast<typename EventCallbackRegister<Event>::Type>(
              static_cast<F &&>(callable));
      };

/**
 * @brief   Watched-service base carrying the service side of the watcher index.
 *
 * @note    Watcher entries are managed through this base; services are not
 *          copied or moved. Only `Watcher` inspects the index link.
 */
class IWatchedImpl {
  protected:
    // Lifetime.
    /**
     * @brief   Creates a service with no watcher registrations.
     */
    IWatchedImpl() noexcept;
    /**
     * @brief   Destroys the service when no watcher entries remain.
     */
    ~IWatchedImpl() noexcept;
    IWatchedImpl(const IWatchedImpl &)            = delete;
    IWatchedImpl &operator=(const IWatchedImpl &) = delete;
    IWatchedImpl(IWatchedImpl &&)                 = delete;
    IWatchedImpl &operator=(IWatchedImpl &&)      = delete;

    friend class Watcher;
    friend void detail::post_event(IWatchedImpl            &service,
                                   base::types::U64         key,
                                   const base::types::Byte *payload) noexcept;

    // Watcher index.
    detail::EventNode *m_nodes; ///< Watched-event nodes; null when unused.
};

/**
 * @brief   A service posting events of one enumeration type.
 *
 * @tparam  Event Enumeration identifying the service's event values.
 */
template<typename Event>
    requires base::traits::IsEnum<Event>
class IWatched : public IWatchedImpl {
  protected:
    // Lifetime.
    /**
     * @brief   Creates a service with no watcher registrations.
     */
    IWatched() noexcept;
    /**
     * @brief   Destroys the service after all watcher registrations are gone.
     */
    ~IWatched() noexcept;

  public:
    // Event posting.
    /**
     * @brief       Posts one event value with optional inline arguments.
     *
     * @note        Takes the watcher lock internally and is safe in any
     *              context. While the value's trigger flag is already set,
     *              repeated posts coalesce and keep the latest argument pack
     *              (Section 1.3.2).
     *
     * @tparam      Value Event enumerator to post.
     * @tparam      Args Argument pack of trivially copyable values whose
     *              combined size fits eight bytes.
     *
     * @param[in]   args    Inline event arguments.
     */
    template<auto Value, typename... Args>
        requires(
            base::traits::IsSame<base::traits::RemoveCv<decltype(Value)>, Event>
            && EventArguments<Args...>)
    void set_event(Args... args) noexcept;
};

} // namespace base::event

#include <base/event/event.hpp>
