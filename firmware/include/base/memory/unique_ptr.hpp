#pragma once

#include <base/memory/unique_ptr.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/allocator.h>
#include <base/memory/placement_new.h>
#include <base/traits/type_traits.h>
#include <base/types/types.h>

namespace base::memory {

namespace detail {

/**
 * @brief   Extracts the element type from an unbounded array type.
 *
 * @tparam  T Array type.
 */
template<typename T>
struct ArrayElement;

/**
 * @brief   Extracts the element type from `Element[]`.
 *
 * @tparam  T Element type.
 */
template<typename T>
struct ArrayElement<T[]> {
    using Type = T; ///< Element type.
};

} // namespace detail

/** @brief Creates an empty pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T>::UniquePtr() noexcept : m_pointer(nullptr)
{}

/** @brief Takes ownership of `pointer`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T>::UniquePtr(T *pointer) noexcept : m_pointer(pointer)
{}

/** @brief Transfers ownership and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T>::UniquePtr(UniquePtr &&other) noexcept : m_pointer(other.m_pointer)
{
    // Clear the moved-from pointer.
    other.m_pointer = nullptr;
}

/** @brief Releases this object, then takes the source's object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T> &UniquePtr<T>::operator=(UniquePtr &&other) noexcept
{
    // Release the current object and steal the source pointer.
    if (this != &other) {
        reset(other.m_pointer);
        other.m_pointer = nullptr;
    }
    return *this;
}

/** @brief Releases the owned object when non-null. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T>::~UniquePtr() noexcept
{
    reset();
}

/** @brief Returns the owned pointer without releasing it. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *UniquePtr<T>::get() const noexcept
{
    return m_pointer;
}

/** @brief Gives up ownership. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *UniquePtr<T>::release() noexcept
{
    // Clear the member before returning the previous pointer.
    T *const pointer = m_pointer;
    m_pointer        = nullptr;
    return pointer;
}

/** @brief Releases the owned object and optionally takes a new one. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void UniquePtr<T>::reset(T *pointer) noexcept
{
    // Destroy and release the previously owned object.
    if (m_pointer != nullptr) {
        m_pointer->~T();
        base::memory::deallocate(m_pointer);
    }

    // Store the replacement pointer.
    m_pointer = pointer;
}

/** @brief Dereferences the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T &UniquePtr<T>::operator*() const noexcept
{
    return *m_pointer;
}

/** @brief Accesses a member of the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *UniquePtr<T>::operator->() const noexcept
{
    return m_pointer;
}

/** @brief Reports whether an object is owned. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T>::operator bool() const noexcept
{
    return m_pointer != nullptr;
}

/** @brief Creates an empty pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]>::UniquePtr() noexcept : m_pointer(nullptr)
{}

/** @brief Takes ownership of an array. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]>::UniquePtr(T *pointer) noexcept : m_pointer(pointer)
{}

/** @brief Transfers ownership and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]>::UniquePtr(UniquePtr &&other) noexcept :
    m_pointer(other.m_pointer)
{
    // Clear the moved-from pointer.
    other.m_pointer = nullptr;
}

/** @brief Releases this array, then takes the source's array. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]> &UniquePtr<T[]>::operator=(UniquePtr &&other) noexcept
{
    // Release the current array and steal the source pointer.
    if (this != &other) {
        reset(other.m_pointer);
        other.m_pointer = nullptr;
    }
    return *this;
}

/** @brief Releases the owned array when non-null. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]>::~UniquePtr() noexcept
{
    reset();
}

/** @brief Returns the owned array pointer without releasing it. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *UniquePtr<T[]>::get() const noexcept
{
    return m_pointer;
}

/** @brief Gives up ownership. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *UniquePtr<T[]>::release() noexcept
{
    // Clear the member before returning the previous pointer.
    T *const pointer = m_pointer;
    m_pointer        = nullptr;
    return pointer;
}

/** @brief Releases the owned array and optionally takes a new one. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void UniquePtr<T[]>::reset(T *pointer) noexcept
{
    // Destroy the previously owned elements and release storage.
    if (m_pointer != nullptr) {
        // Recover the element count from the allocation header.
        base::types::Size const bytes
            = base::memory::detail::allocation_size(m_pointer);
        if ((bytes % sizeof(T)) != 0) {
            base::diagnostics::abort();
        }
        base::types::Size const count = bytes / sizeof(T);

        // Destroy elements in reverse construction order.
        for (base::types::Size index = count; index > 0; --index) {
            m_pointer[index - 1].~T();
        }
        base::memory::deallocate(m_pointer);
    }

    // Store the replacement array.
    m_pointer = pointer;
}

/** @brief Accesses one element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T &UniquePtr<T[]>::operator[](base::types::U32 index) const noexcept
{
    return m_pointer[index];
}

/** @brief Reports whether an array is owned. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
UniquePtr<T[]>::operator bool() const noexcept
{
    return m_pointer != nullptr;
}

/** @brief Allocates and constructs one object managed by `UniquePtr`. */
template<typename T, typename... Args>
    requires(! base::traits::IsVoid<T> && ! base::traits::IsArray<T>
             && requires(Args &&...args) { T(static_cast<Args &&>(args)...); })
UniquePtr<T> make_unique(Args &&...args) noexcept
{
    // Allocate storage and construct the object in place.
    void *const memory = base::memory::allocate(sizeof(T));
    T *const    object = ::new (memory) T(static_cast<Args &&>(args)...);

    // Hand ownership to the result.
    return UniquePtr<T>(object);
}

/** @brief Allocates one array managed by `UniquePtr`. */
template<typename T>
    requires base::traits::IsArray<T>
UniquePtr<T> make_unique(base::types::Size count) noexcept
{
    using Element = typename detail::ArrayElement<T>::Type;

    // Treat zero as empty and reject a count whose byte size overflows.
    if (count == 0) {
        return UniquePtr<T>();
    }
    if (count > (static_cast<base::types::Size>(-1) / sizeof(Element))) {
        base::diagnostics::abort();
    }

    // Allocate storage and value-initialize every element.
    base::types::Size const bytes
        = count * static_cast<base::types::Size>(sizeof(Element));
    auto *const memory = static_cast<Element *>(base::memory::allocate(bytes));
    for (base::types::Size index = 0; index < count; ++index) {
        ::new (static_cast<void *>(memory + index)) Element();
    }

    // Hand ownership to the result.
    return UniquePtr<T>(memory);
}

} // namespace base::memory
