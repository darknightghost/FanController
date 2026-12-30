#pragma once

#include <base/event/event.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/allocator.h>
#include <base/memory/placement_new.h>
#include <base/traits/type_traits.h>
#include <base/types/types.h>

namespace base::event::detail {

/**
 * @brief   Raw storage for one event argument pack.
 *
 * @tparam  Size Number of stored bytes.
 */
template<base::types::Size Size>
struct ArgumentBytes {
    base::types::Byte bytes[Size];  ///< Raw argument representation.
};

/**
 * @brief   Compile-time index pack.
 *
 * @tparam  Indices Packed zero-based indices.
 */
template<base::types::Size... Indices>
struct IndexSequence {};

/**
 * @brief   Builds an index sequence from `Count` down to zero.
 *
 * @tparam  Count Next index to emit.
 * @tparam  Index Emitted index position.
 * @tparam  Indices Already emitted indices.
 */
template<base::types::Size Count,
         base::types::Size Index,
         base::types::Size... Indices>
struct MakeIndexSequenceImpl :
    MakeIndexSequenceImpl<Count - 1, Index + 1, Indices..., Index> {};

/**
 * @brief   Terminates index generation with the finished pack.
 *
 * @tparam  Index Final emitted index position.
 * @tparam  Indices Emitted indices.
 */
template<base::types::Size Index, base::types::Size... Indices>
struct MakeIndexSequenceImpl<0, Index, Indices...> {
    using Type = IndexSequence<Indices...>; ///< Index pack.
};

/**
 * @brief   Computes one argument's byte offset in a payload.
 *
 * @tparam  Zero True when `Index` is zero.
 * @tparam  Index Zero-based argument index.
 * @tparam  Args Argument type pack.
 */
template<bool Zero, base::types::Size Index, typename... Args>
struct ArgumentOffsetImpl;

/**
 * @brief   Base case returning the first argument offset.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  Args Argument type pack.
 */
template<base::types::Size Index, typename... Args>
struct ArgumentOffsetImpl<true, Index, Args...> {
    static constexpr base::types::U32 VALUE = 0U;   ///< First offset, bytes.
};

/**
 * @brief   Recursive case summing preceding argument sizes.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  First First argument type.
 * @tparam  Rest Remaining argument types.
 */
template<base::types::Size Index, typename First, typename... Rest>
struct ArgumentOffsetImpl<false, Index, First, Rest...> {
    static constexpr base::types::U32 VALUE = static_cast<base::types::U32>(
        sizeof(First)
        + ArgumentOffsetImpl<(Index - 1U) == 0U,
                             Index - 1U,
                             Rest...>::VALUE);  ///< Argument offset, bytes.
};

/**
 * @brief   Selects the payload byte offset of one argument.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  Args Argument type pack.
 */
template<base::types::Size Index, typename... Args>
struct ArgumentOffset : ArgumentOffsetImpl<(Index == 0U), Index, Args...> {};

/**
 * @brief   Selects the type at one position in an argument pack.
 *
 * @tparam  Zero True when `Index` is zero.
 * @tparam  Index Zero-based position to select.
 * @tparam  Args Argument type pack.
 */
template<bool Zero, base::types::Size Index, typename... Args>
struct ArgumentTypeImpl;

/**
 * @brief   Base case selecting the first argument type.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  First Selected argument type.
 * @tparam  Rest Remaining argument types.
 */
template<base::types::Size Index, typename First, typename... Rest>
struct ArgumentTypeImpl<true, Index, First, Rest...> {
    using Type = First; ///< Selected argument type.
};

/**
 * @brief   Recursive case advancing through the argument pack.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  First Skipped argument type.
 * @tparam  Rest Remaining argument types.
 */
template<base::types::Size Index, typename First, typename... Rest>
struct ArgumentTypeImpl<false, Index, First, Rest...> :
    ArgumentTypeImpl<(Index - 1U) == 0U, Index - 1U, Rest...> {};

/**
 * @brief   Selects one argument type from a pack.
 *
 * @tparam  Index Zero-based argument index.
 * @tparam  Args Argument type pack.
 */
template<base::types::Size Index, typename... Args>
struct ArgumentType : ArgumentTypeImpl<(Index == 0U), Index, Args...> {};

/**
 * @brief           Copies one argument into the payload and advances the
 *                  offset.
 *
 * @tparam          T Argument type.
 *
 * @param[out]      payload Destination payload buffer.
 * @param[in, out]  offset  Destination offset; advanced by `sizeof(T)`.
 * @param[in]       value   Argument value to copy.
 */
template<typename T>
void copy_argument(base::types::Byte *payload,
                   base::types::U32  &offset,
                   const T           &value) noexcept
{
    __builtin_memcpy(static_cast<void *>(payload + offset),
                     static_cast<const void *>(&value), sizeof(T));
    offset = static_cast<base::types::U32>(offset + sizeof(T));
}

/**
 * @brief       Packs every argument contiguously into `payload`.
 *
 * @tparam      Args Argument types.
 *
 * @param[out]  payload Destination payload buffer.
 * @param[in]   args    Arguments to pack.
 */
template<typename... Args>
void pack_payload(base::types::Byte *payload, const Args &...args) noexcept
{
    if constexpr (sizeof...(Args) == 0U) {
        static_cast<void>(payload);
    } else {
        // Pack each argument at the offset after the preceding ones.
        base::types::U32 offset = 0U;
        ((copy_argument(payload, offset, args)), ...);
    }
}

/**
 * @brief       Reads one trivially copyable argument from a payload.
 *
 * @tparam      T Argument type.
 *
 * @param[in]   payload Source payload buffer.
 * @param[in]   offset  Byte offset in the payload.
 *
 * @return      Argument reconstructed from the payload bytes.
 */
template<typename T>
T read_argument(const base::types::Byte *payload,
                base::types::U32         offset) noexcept
{
    // Assemble a complete object representation before bit-casting.
    ArgumentBytes<sizeof(T)> raw {};
    for (base::types::U32 index = 0U; index < sizeof(T); ++index) {
        raw.bytes[index] = payload[offset + index];
    }
    return __builtin_bit_cast(T, raw);
}

/**
 * @brief   Function-pointer header embedded in every callback block.
 */
struct CallbackBlockHeader {
    void (*destroy)(void *) noexcept;                           ///< Destroys
                                                                ///< the stored
                                                                ///< callable.
    void (*invoke)(void *, const base::types::Byte *) noexcept; ///< Invokes it.
};

/**
 * @brief   Type-erased callable block with its thunk header.
 *
 * @tparam  Stored Stored callable type.
 * @tparam  Args Callback argument types.
 */
template<typename Stored, typename... Args>
struct CallbackBlock {
    CallbackBlockHeader header;         ///< Fixed thunk header.
    alignas(Stored) Stored callable;    ///< Type-erased stored callable.
};

/**
 * @brief       Destroys one stored callable without freeing its block.
 *
 * @tparam      Stored Stored callable type.
 * @tparam      Args Callback argument types.
 *
 * @param[in]   raw Callback block address.
 */
template<typename Stored, typename... Args>
void destroy_callback_block(void *raw) noexcept
{
    auto *const block = static_cast<CallbackBlock<Stored, Args...> *>(raw);
    block->callable.~Stored();
}

/**
 * @brief   Reconstructs callback arguments from a payload thunk.
 *
 * @tparam  Stored Stored callable type.
 * @tparam  Args Callback argument types.
 */
template<typename Stored, typename... Args>
struct InvokeHelper {
    /**
     * @brief       Invokes the stored callable with unpacked arguments.
     *
     * @tparam      Indices Zero-based argument indices.
     *
     * @param[in]   callable        Stored callable.
     * @param[in]   payload         Argument payload.
     * @param[in]   index_sequence  Compile-time index selector.
     */
    template<base::types::Size... Indices>
    static void call(Stored                   &callable,
                     const base::types::Byte  *payload,
                     IndexSequence<Indices...> indices) noexcept
    {
        static_cast<void>(payload);
        static_cast<void>(indices);
        callable(read_argument<Args>(
            payload, ArgumentOffset<Indices, Args...>::VALUE)...);
    }
};

/**
 * @brief       Invokes one callback block through its stored thunk.
 *
 * @tparam      Stored Stored callable type.
 * @tparam      Args Callback argument types.
 *
 * @param[in]   raw     Callback block address.
 * @param[in]   payload Argument payload.
 */
template<typename Stored, typename... Args>
void invoke_callback_block_impl(void                    *raw,
                                const base::types::Byte *payload) noexcept
{
    auto *const block = static_cast<CallbackBlock<Stored, Args...> *>(raw);
    InvokeHelper<Stored, Args...>::call(
        block->callable, payload,
        typename MakeIndexSequenceImpl<sizeof...(Args), 0U>::Type {});
}

} // namespace base::event::detail

namespace base::event {

/** @brief Releases one callback block and its stored callable. */
inline void detail::release_callback_block(void *block) noexcept
{
    if (block == nullptr) {
        return;
    }

    // Destroy the callable, then free the block allocation.
    auto *const header = static_cast<detail::CallbackBlockHeader *>(block);
    header->destroy(block);
    base::memory::deallocate(block);
}

/** @brief Invokes one callback block with an optional argument payload. */
inline void
    detail::invoke_callback_block(void                    *block,
                                  const base::types::Byte *payload) noexcept
{
    if (block == nullptr) {
        return;
    }

    // Dispatch through the block's invoke thunk.
    auto *const header = static_cast<detail::CallbackBlockHeader *>(block);
    header->invoke(block, payload);
}

/** @brief Creates an empty callback. */
template<typename... Args>
    requires EventArguments<Args...>
EventCallback<Args...>::EventCallback() noexcept : m_block(nullptr)
{}

/** @brief Transfers the stored callable and leaves the source empty. */
template<typename... Args>
    requires EventArguments<Args...>
EventCallback<Args...>::EventCallback(EventCallback &&other) noexcept :
    m_block(other.m_block)
{
    other.m_block = nullptr;
}

/** @brief Releases any stored callable and takes the source's callable. */
template<typename... Args>
    requires EventArguments<Args...>
EventCallback<Args...> &
    EventCallback<Args...>::operator=(EventCallback &&other) noexcept
{
    if (this != &other) {
        // Release the old callable, then take the source's block.
        detail::release_callback_block(m_block);
        m_block       = other.m_block;
        other.m_block = nullptr;
    }
    return *this;
}

/** @brief Releases the stored callable. */
template<typename... Args>
    requires EventArguments<Args...>
EventCallback<Args...>::~EventCallback() noexcept
{
    detail::release_callback_block(m_block);
}

/** @brief Stores a callable compatible with `Args...`. */
template<typename... Args>
    requires EventArguments<Args...>
template<typename F>
    requires CallableWith<base::traits::RemoveCvref<F>, Args...>
EventCallback<Args...>::EventCallback(F &&callable) noexcept
{
    using Stored = base::traits::RemoveCvref<F>;
    using Block  = detail::CallbackBlock<Stored, Args...>;

    // Allocate the block and install the destroy and invoke thunks.
    void *const raw   = base::memory::allocate(sizeof(Block));
    auto *const block = ::new (raw) Block {
        detail::CallbackBlockHeader {
            &detail::destroy_callback_block<Stored, Args...>,
            &detail::invoke_callback_block_impl<Stored, Args...>,
        },
        static_cast<F &&>(callable),
    };
    m_block = block;
}

/** @brief Invokes the stored callable; does nothing when empty. */
template<typename... Args>
    requires EventArguments<Args...>
void EventCallback<Args...>::operator()(Args... args) noexcept
{
    if (m_block == nullptr) {
        return;
    }

    // Pack the arguments and dispatch through the block thunk.
    base::types::Byte payload[8U] {};
    detail::pack_payload(payload, args...);
    detail::invoke_callback_block(m_block, payload);
}

/** @brief Reports whether a callable is stored. */
template<typename... Args>
    requires EventArguments<Args...>
EventCallback<Args...>::operator bool() const noexcept
{
    return m_block != nullptr;
}

/** @brief Creates a service with no watcher registrations. */
inline IWatchedImpl::IWatchedImpl() noexcept : m_nodes(nullptr) {}

/** @brief Destroys the service when no watcher entries remain. */
inline IWatchedImpl::~IWatchedImpl() noexcept
{
    // Catch a service destroyed while watcher nodes still reference it.
    if (m_nodes != nullptr) {
        base::diagnostics::abort();
    }
}

/** @brief Creates a service with no watcher registrations. */
template<typename Event>
    requires base::traits::IsEnum<Event>
IWatched<Event>::IWatched() noexcept = default;

/** @brief Destroys the service after all watcher registrations are gone. */
template<typename Event>
    requires base::traits::IsEnum<Event>
IWatched<Event>::~IWatched() noexcept = default;

/** @brief Posts one event value with optional inline arguments. */
template<typename Event>
    requires base::traits::IsEnum<Event>
template<auto Value, typename... Args>
    requires(
        base::traits::IsSame<base::traits::RemoveCv<decltype(Value)>, Event>
        && EventArguments<Args...>)
void IWatched<Event>::set_event(Args... args) noexcept
{
    // Pack inline arguments, then publish the event key and payload.
    base::types::Byte payload[8U] {};
    detail::pack_payload(payload, args...);
    detail::post_event(static_cast<IWatchedImpl &>(*this),
                       static_cast<base::types::U64>(Value), payload);
}

} // namespace base::event
