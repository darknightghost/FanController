#pragma once

#include <base/misc/optional.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/placement_new.h>

namespace base::misc {

/** @brief Creates a disengaged optional. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional() noexcept : m_storage(), m_engaged(false)
{}

/** @brief Creates a disengaged optional. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional(NullOptTag) noexcept :
    m_storage(), m_engaged(false)
{}

/** @brief Creates an optional holding a copied value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional(const T &value) noexcept
    requires detail::CopyConstructibleOptional<T>
    : m_storage(), m_engaged(false)
{
    construct_value(value);
}

/** @brief Creates an optional holding a moved value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional(T &&value) noexcept
    requires detail::MoveConstructibleOptional<T>
    : m_storage(), m_engaged(false)
{
    construct_value(static_cast<T &&>(value));
}

/** @brief Constructs a value in place from arguments. */
template<typename T>
    requires detail::OptionalValue<T>
template<typename... Args>
    requires detail::ConstructibleWith<T, Args...>
constexpr Optional<T>::Optional(InPlaceTag, Args &&...args) noexcept :
    m_storage(), m_engaged(false)
{
    construct_value(static_cast<Args &&>(args)...);
}

/** @brief Copies the engaged state and value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional(const Optional &other) noexcept
    requires detail::CopyConstructibleOptional<T>
    : m_storage(), m_engaged(false)
{
    if (other.m_engaged) {
        construct_value(other.m_storage.value);
    }
}

/** @brief Moves the engaged state and value and leaves the source valid. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::Optional(Optional &&other) noexcept
    requires detail::MoveConstructibleOptional<T>
    : m_storage(), m_engaged(false)
{
    if (other.m_engaged) {
        construct_value(static_cast<T &&>(other.m_storage.value));
    }
}

/** @brief Destroys the stored value, if any. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::~Optional() noexcept
{
    destroy_value();
}

/** @brief Replaces this optional with a copy of another. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T> &Optional<T>::operator=(const Optional &other) noexcept
    requires detail::CopyConstructibleOptional<T>
{
    // Guard self-assignment.
    if (this == &other) {
        return *this;
    }

    // Drop the current value, then copy the source when engaged.
    reset();
    if (other.m_engaged) {
        construct_value(other.m_storage.value);
    }
    return *this;
}

/** @brief Replaces this optional with another's engaged state. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T> &Optional<T>::operator=(Optional &&other) noexcept
    requires detail::MoveConstructibleOptional<T>
{
    // Guard self-assignment.
    if (this == &other) {
        return *this;
    }

    // Drop the current value, then move the source when engaged.
    reset();
    if (other.m_engaged) {
        construct_value(static_cast<T &&>(other.m_storage.value));
    }
    return *this;
}

/** @brief Becomes disengaged and destroys any stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T> &Optional<T>::operator=(NullOptTag) noexcept
{
    reset();
    return *this;
}

/** @brief Assigns a value by rebuilding the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T> &Optional<T>::operator=(const T &value) noexcept
    requires detail::CopyConstructibleOptional<T>
{
    // Ignore assignment from an alias of the stored value.
    if (m_engaged
        && __builtin_addressof(value) == __builtin_addressof(m_storage.value)) {
        return *this;
    }

    // Destroy the old value and construct the replacement.
    reset();
    construct_value(value);
    return *this;
}

/** @brief Assigns a value by rebuilding the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T> &Optional<T>::operator=(T &&value) noexcept
    requires detail::MoveConstructibleOptional<T>
{
    // Ignore assignment from an alias of the stored value.
    if (m_engaged
        && __builtin_addressof(value) == __builtin_addressof(m_storage.value)) {
        return *this;
    }

    // Destroy the old value and construct the replacement.
    reset();
    construct_value(static_cast<T &&>(value));
    return *this;
}

/** @brief Destroys any stored value and constructs a new one in place. */
template<typename T>
    requires detail::OptionalValue<T>
template<typename... Args>
    requires detail::ConstructibleWith<T, Args...>
constexpr T &Optional<T>::emplace(Args &&...args) noexcept
{
    // Destroy any old value before constructing in place.
    reset();
    return construct_value(static_cast<Args &&>(args)...);
}

/** @brief Destroys any stored value and becomes disengaged. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr void Optional<T>::reset() noexcept
{
    destroy_value();
}

/** @brief Reports whether a value is stored. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr bool Optional<T>::has_value() const noexcept
{
    return m_engaged;
}

/** @brief Reports whether a value is stored. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr Optional<T>::operator bool() const noexcept
{
    return m_engaged;
}

/** @brief Returns the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr T &Optional<T>::value() & noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return m_storage.value;
}

/** @brief Returns the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr const T &Optional<T>::value() const & noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return m_storage.value;
}

/** @brief Returns the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr T &&Optional<T>::value() && noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return static_cast<T &&>(m_storage.value);
}

/** @brief Returns the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr const T &&Optional<T>::value() const && noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return static_cast<const T &&>(m_storage.value);
}

/** @brief Returns the stored value, or a fallback when disengaged. */
template<typename T>
    requires detail::OptionalValue<T>
template<typename U>
    requires(detail::CopyConstructibleOptional<T>
             && detail::ConstructibleWith<T, U &&>)
constexpr T Optional<T>::value_or(U &&default_value) const & noexcept
{
    // Copy the stored value when engaged, otherwise the fallback.
    if (m_engaged) {
        return T(m_storage.value);
    }
    return T(static_cast<U &&>(default_value));
}

/** @brief Returns the stored value, or a fallback when disengaged. */
template<typename T>
    requires detail::OptionalValue<T>
template<typename U>
    requires(detail::MoveConstructibleOptional<T>
             && detail::ConstructibleWith<T, U &&>)
constexpr T Optional<T>::value_or(U &&default_value) && noexcept
{
    // Move the stored value when engaged, otherwise the fallback.
    if (m_engaged) {
        return T(static_cast<T &&>(m_storage.value));
    }
    return T(static_cast<U &&>(default_value));
}

/** @brief Returns the stored value without checking engagement. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr T &Optional<T>::operator*() & noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return m_storage.value;
}

/** @brief Returns the stored value without checking engagement. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr const T &Optional<T>::operator*() const & noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return m_storage.value;
}

/** @brief Returns the stored value without checking engagement. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr T &&Optional<T>::operator*() && noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return static_cast<T &&>(m_storage.value);
}

/** @brief Returns the stored value without checking engagement. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr const T &&Optional<T>::operator*() const && noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return static_cast<const T &&>(m_storage.value);
}

/** @brief Returns a pointer to the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr T *Optional<T>::operator->() noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return __builtin_addressof(m_storage.value);
}

/** @brief Returns a pointer to the stored value. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr const T *Optional<T>::operator->() const noexcept
{
    // Reject access through a disengaged optional.
    if (! m_engaged) {
        base::diagnostics::abort();
    }
    return __builtin_addressof(m_storage.value);
}

/** @brief Destroys the stored value, if any, and becomes disengaged. */
template<typename T>
    requires detail::OptionalValue<T>
constexpr void Optional<T>::destroy_value() noexcept
{
    if (m_engaged) {
        // Destroy the value before clearing the engaged flag.
        m_storage.value.~T();
        m_engaged = false;
    }
}

/** @brief Constructs a value in place into disengaged storage. */
template<typename T>
    requires detail::OptionalValue<T>
template<typename... Args>
    requires detail::ConstructibleWith<T, Args...>
constexpr T &Optional<T>::construct_value(Args &&...args) noexcept
{
    // Construct the value in the storage slot.
    ::new (static_cast<void *>(&m_storage)) T(static_cast<Args &&>(args)...);

    // Mark the optional engaged and return the new value.
    m_engaged = true;
    return m_storage.value;
}

} // namespace base::misc
