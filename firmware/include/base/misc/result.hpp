#pragma once

#include <base/misc/result.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/placement_new.h>

namespace base::misc {

/** @brief Creates an empty result. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result() noexcept :
    m_storage(), m_status(ResultStatus::NoValue)
{}

/** @brief Copies the active state and payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(const Result &other) noexcept
    requires(detail::CopyablePayload<T> && detail::CopyablePayload<E>)
    : m_storage(), m_status(ResultStatus::NoValue)
{
    copy_from(other);
}

/** @brief Moves the active state and payload and leaves the source valid. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(Result &&other) noexcept
    requires(detail::MoveablePayload<T> && detail::MoveablePayload<E>)
    : m_storage(), m_status(ResultStatus::NoValue)
{
    move_from(other);
}

/** @brief Replaces this result with a copy of another. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> &Result<T, E>::operator=(const Result &other) noexcept
    requires(detail::CopyablePayload<T> && detail::CopyablePayload<E>)
{
    // Guard self-assignment.
    if (this == &other) {
        return *this;
    }

    // Destroy the old payload and copy the source state.
    destroy_active();
    copy_from(other);
    return *this;
}

/** @brief Replaces this result with the active state of another. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> &Result<T, E>::operator=(Result &&other) noexcept
    requires(detail::MoveablePayload<T> && detail::MoveablePayload<E>)
{
    // Guard self-assignment.
    if (this == &other) {
        return *this;
    }

    // Destroy the old payload and move the source state.
    destroy_active();
    move_from(other);
    return *this;
}

/** @brief Destroys the active object payload, if any. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::~Result() noexcept
{
    destroy_active();
}

/** @brief Creates a success result carrying no payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_success() noexcept
    requires(base::traits::IsVoid<T>)
{
    return Result(SuccessTag {});
}

/** @brief Creates a success result holding a copied object payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>
    Result<T, E>::make_success(const ValueParam &value) noexcept
    requires(detail::CopyConstructibleObject<T>)
{
    return Result(SuccessTag {}, value);
}

/** @brief Creates a success result holding a moved object payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_success(ValueParam &&value) noexcept
    requires(detail::MoveConstructibleObject<T>)
{
    return Result(SuccessTag {}, static_cast<ValueType &&>(value));
}

/** @brief Creates a success result holding a reference payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_success(ValueRefParam value) noexcept
    requires(base::traits::IsReference<T>)
{
    return Result(SuccessTag {}, static_cast<T &&>(value));
}

/** @brief Creates an error result carrying no payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_error() noexcept
    requires(base::traits::IsVoid<E>)
{
    return Result(FailureTag {});
}

/** @brief Creates an error result holding a copied error payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>
    Result<T, E>::make_error(const ErrorParam &value) noexcept
    requires(detail::CopyConstructibleObject<E>)
{
    return Result(FailureTag {}, value);
}

/** @brief Creates an error result holding a moved error payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_error(ErrorParam &&value) noexcept
    requires(detail::MoveConstructibleObject<E>)
{
    return Result(FailureTag {}, static_cast<ErrorType &&>(value));
}

/** @brief Creates an error result holding an error reference. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E> Result<T, E>::make_error(ErrorRefParam value) noexcept
    requires(base::traits::IsReference<E>)
{
    return Result(FailureTag {}, static_cast<E &&>(value));
}

/** @brief Returns the current result state. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr ResultStatus Result<T, E>::status() const noexcept
{
    return m_status;
}

/** @brief Reports whether the result holds a success payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::operator bool() const noexcept
{
    return m_status == ResultStatus::Success;
}

/** @brief Returns the success payload or referent. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr typename detail::AccessOf<T>::Value Result<T, E>::success() noexcept
{
    // Reject access when the stored state is not success.
    if (m_status != ResultStatus::Success) {
        base::diagnostics::abort();
    }

    // Return the void marker, referenced object, or stored value.
    if constexpr (base::traits::IsVoid<T>) {
        return;
    } else if constexpr (base::traits::IsReference<T>) {
        return *m_storage.value;
    } else {
        return m_storage.value;
    }
}

/** @brief Returns the success payload or referent. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr typename detail::AccessOf<T>::ConstValue
    Result<T, E>::success() const noexcept
{
    // Reject access when the stored state is not success.
    if (m_status != ResultStatus::Success) {
        base::diagnostics::abort();
    }

    // Return the void marker, referenced object, or stored value.
    if constexpr (base::traits::IsVoid<T>) {
        return;
    } else if constexpr (base::traits::IsReference<T>) {
        return *m_storage.value;
    } else {
        return m_storage.value;
    }
}

/** @brief Returns the error payload or referent. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr typename detail::AccessOf<E>::Value Result<T, E>::error() noexcept
{
    // Reject access when the stored state is not failure.
    if (m_status != ResultStatus::Failure) {
        base::diagnostics::abort();
    }

    // Return the void marker, referenced object, or stored value.
    if constexpr (base::traits::IsVoid<E>) {
        return;
    } else if constexpr (base::traits::IsReference<E>) {
        return *m_storage.error;
    } else {
        return m_storage.error;
    }
}

/** @brief Returns the error payload or referent. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr typename detail::AccessOf<E>::ConstValue
    Result<T, E>::error() const noexcept
{
    // Reject access when the stored state is not failure.
    if (m_status != ResultStatus::Failure) {
        base::diagnostics::abort();
    }

    // Return the void marker, referenced object, or stored value.
    if constexpr (base::traits::IsVoid<E>) {
        return;
    } else if constexpr (base::traits::IsReference<E>) {
        return *m_storage.error;
    } else {
        return m_storage.error;
    }
}

/** @brief Creates a void success result. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(SuccessTag) noexcept
    requires(base::traits::IsVoid<T>)
    : m_storage(), m_status(ResultStatus::Success)
{}

/** @brief Creates a success result holding a copied object payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(SuccessTag, const ValueParam &value) noexcept
    requires(detail::CopyConstructibleObject<T>)
    : m_storage(), m_status(ResultStatus::Success)
{
    ::new (static_cast<void *>(&m_storage)) ValueStorage(value);
}

/** @brief Creates a success result holding a moved object payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(SuccessTag, ValueParam &&value) noexcept
    requires(detail::MoveConstructibleObject<T>)
    : m_storage(), m_status(ResultStatus::Success)
{
    ::new (static_cast<void *>(&m_storage))
        ValueStorage(static_cast<ValueType &&>(value));
}

/** @brief Creates a success result holding a reference payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(SuccessTag, ValueRefParam value) noexcept
    requires(base::traits::IsReference<T>)
    : m_storage(), m_status(ResultStatus::Success)
{
    ::new (static_cast<void *>(&m_storage))
        ValueStorage(__builtin_addressof(value));
}

/** @brief Creates a void error result. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(FailureTag) noexcept
    requires(base::traits::IsVoid<E>)
    : m_storage(), m_status(ResultStatus::Failure)
{}

/** @brief Creates an error result holding a copied error payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(FailureTag, const ErrorParam &value) noexcept
    requires(detail::CopyConstructibleObject<E>)
    : m_storage(), m_status(ResultStatus::Failure)
{
    ::new (static_cast<void *>(&m_storage)) ErrorStorage(value);
}

/** @brief Creates an error result holding a moved error payload. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(FailureTag, ErrorParam &&value) noexcept
    requires(detail::MoveConstructibleObject<E>)
    : m_storage(), m_status(ResultStatus::Failure)
{
    ::new (static_cast<void *>(&m_storage))
        ErrorStorage(static_cast<ErrorType &&>(value));
}

/** @brief Creates an error result holding an error reference. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr Result<T, E>::Result(FailureTag, ErrorRefParam value) noexcept
    requires(base::traits::IsReference<E>)
    : m_storage(), m_status(ResultStatus::Failure)
{
    ::new (static_cast<void *>(&m_storage))
        ErrorStorage(__builtin_addressof(value));
}

/** @brief Destroys the active object payload, if any, and becomes empty. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr void Result<T, E>::destroy_active() noexcept
{
    // Destroy the active non-void object payload.
    if (m_status == ResultStatus::Success) {
        if constexpr (! base::traits::IsVoid<T>
                      && ! base::traits::IsReference<T>) {
            m_storage.value.~ValueStorage();
        }
    } else if (m_status == ResultStatus::Failure) {
        if constexpr (! base::traits::IsVoid<E>
                      && ! base::traits::IsReference<E>) {
            m_storage.error.~ErrorStorage();
        }
    }

    // Mark the result empty.
    m_status = ResultStatus::NoValue;
}

/** @brief Copy constructs the active state and payload of another result. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr void Result<T, E>::copy_from(const Result &other) noexcept
{
    // Copy the payload matching the source state.
    if (other.m_status == ResultStatus::Success) {
        if constexpr (base::traits::IsVoid<T>) {
            m_status = ResultStatus::Success;
        } else if constexpr (base::traits::IsReference<T>) {
            ::new (static_cast<void *>(&m_storage))
                ValueStorage(other.m_storage.value);
            m_status = ResultStatus::Success;
        } else {
            ::new (static_cast<void *>(&m_storage))
                ValueStorage(other.m_storage.value);
            m_status = ResultStatus::Success;
        }
    } else if (other.m_status == ResultStatus::Failure) {
        if constexpr (base::traits::IsVoid<E>) {
            m_status = ResultStatus::Failure;
        } else if constexpr (base::traits::IsReference<E>) {
            ::new (static_cast<void *>(&m_storage))
                ErrorStorage(other.m_storage.error);
            m_status = ResultStatus::Failure;
        } else {
            ::new (static_cast<void *>(&m_storage))
                ErrorStorage(other.m_storage.error);
            m_status = ResultStatus::Failure;
        }
    } else {
        m_status = ResultStatus::NoValue;
    }
}

/** @brief Move constructs the active state and payload of another result. */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
constexpr void Result<T, E>::move_from(Result &other) noexcept
{
    // Move or copy the payload matching the source state.
    if (other.m_status == ResultStatus::Success) {
        if constexpr (base::traits::IsVoid<T>) {
            m_status = ResultStatus::Success;
        } else if constexpr (base::traits::IsReference<T>) {
            ::new (static_cast<void *>(&m_storage))
                ValueStorage(other.m_storage.value);
            m_status = ResultStatus::Success;
        } else {
            ::new (static_cast<void *>(&m_storage))
                ValueStorage(static_cast<ValueType &&>(other.m_storage.value));
            m_status = ResultStatus::Success;
        }
    } else if (other.m_status == ResultStatus::Failure) {
        if constexpr (base::traits::IsVoid<E>) {
            m_status = ResultStatus::Failure;
        } else if constexpr (base::traits::IsReference<E>) {
            ::new (static_cast<void *>(&m_storage))
                ErrorStorage(other.m_storage.error);
            m_status = ResultStatus::Failure;
        } else {
            ::new (static_cast<void *>(&m_storage))
                ErrorStorage(static_cast<ErrorType &&>(other.m_storage.error));
            m_status = ResultStatus::Failure;
        }
    } else {
        m_status = ResultStatus::NoValue;
    }
}

} // namespace base::misc
