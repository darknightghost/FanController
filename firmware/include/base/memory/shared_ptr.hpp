#pragma once

#include <base/memory/shared_ptr.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/allocator.h>
#include <base/memory/placement_new.h>
#include <base/traits/type_traits.h>
#include <base/types/types.h>

namespace base::memory::detail {

/**
 * @brief   Shared ownership control block with atomic reference counts.
 *
 * The strong count owns the object and the implicit weak count; the weak count
 * keeps the control block and its allocation alive.
 */
class ControlBlock {
  public:
    // Lifetime.
    /**
     * @brief       Adds one strong reference.
     *
     * @note        The caller must already hold a strong reference.
     *
     * @param[in]   control Control block to retain.
     */
    static void retain_strong(ControlBlock *control) noexcept
    {
        __atomic_fetch_add(&control->strong, 1U, __ATOMIC_ACQ_REL);
    }

    /**
     * @brief       Tries to add one strong reference.
     *
     * @param[in]   control Control block to lock.
     *
     * @return      True when the object was still alive.
     */
    static bool try_add_strong(ControlBlock *control) noexcept
    {
        base::types::U32 expected
            = __atomic_load_n(&control->strong, __ATOMIC_ACQUIRE);
        while (expected != 0U) {
            if (__atomic_compare_exchange_n(
                    &control->strong, &expected, expected + 1U, false,
                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief       Drops one strong reference.
     *
     * @param[in]   control Control block to release.
     */
    static void release_strong(ControlBlock *control) noexcept
    {
        if (__atomic_sub_fetch(&control->strong, 1U, __ATOMIC_ACQ_REL) == 0U) {
            control->destroy(control->object);
            release_weak(control);
        }
    }

    /**
     * @brief       Adds one weak reference.
     *
     * @param[in]   control Control block to retain.
     */
    static void retain_weak(ControlBlock *control) noexcept
    {
        __atomic_fetch_add(&control->weak, 1U, __ATOMIC_RELAXED);
    }

    /**
     * @brief       Drops one weak reference and the allocation at zero.
     *
     * @param[in]   control Control block to release.
     */
    static void release_weak(ControlBlock *control) noexcept
    {
        if (__atomic_sub_fetch(&control->weak, 1U, __ATOMIC_ACQ_REL) == 0U) {
            base::memory::deallocate(control->allocation);
        }
    }

    // Shared state.
    base::types::U32 strong;            ///< Strong reference count.
    base::types::U32 weak;              ///< Weak reference count including
                                        ///< implicit one.
    void            *object;            ///< Pointed-to object address.
    void (*destroy)(void *) noexcept;   ///< Destroys the object.
    void *allocation;                   ///< Allocation block base address.
};

/**
 * @brief   Control block and aligned storage for one `make_shared` object.
 *
 * @tparam  T Constructed object type.
 */
template<typename T>
struct SharedStorage {
    ControlBlock control;                               ///< Shared control
                                                        ///< block.
    alignas(T) base::types::Byte storage[sizeof(T)];    ///< Object storage.
};

/**
 * @brief       Destroys one object in place.
 *
 * @tparam      T Object type.
 *
 * @param[in]   object  Object address to destroy.
 */
template<typename T>
void destroy_shared_object(void *object) noexcept
{
    static_cast<T *>(object)->~T();
}

} // namespace base::memory::detail

namespace base::memory {

/** @brief Creates an empty weak pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::WeakPtr() noexcept : m_control(nullptr)
{}

/** @brief Binds an existing control block and retains one weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::WeakPtr(detail::ControlBlock *control) noexcept : m_control(control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_weak(m_control);
    }
}

/** @brief Creates a weak reference to the object owned by `other`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::WeakPtr(const SharedPtr<T> &other) noexcept :
    m_control(other.m_control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_weak(m_control);
    }
}

/** @brief Copies the weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::WeakPtr(const WeakPtr &other) noexcept : m_control(other.m_control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_weak(m_control);
    }
}

/** @brief Converts a weak pointer to a compatible type. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
template<typename U>
    requires base::traits::IsConvertible<U *, T *>
WeakPtr<T>::WeakPtr(const WeakPtr<U> &other) noexcept :
    m_control(other.m_control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_weak(m_control);
    }
}

/** @brief Transfers the weak reference and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::WeakPtr(WeakPtr &&other) noexcept : m_control(other.m_control)
{
    // Clear the moved-from pointer.
    other.m_control = nullptr;
}

/** @brief Releases this weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T>::~WeakPtr() noexcept
{
    reset();
}

/** @brief Copies the weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T> &WeakPtr<T>::operator=(const WeakPtr &other) noexcept
{
    if (this != &other) {
        // Retain the new control block before releasing the old one.
        detail::ControlBlock *const old = m_control;
        m_control                       = other.m_control;
        if (m_control != nullptr) {
            detail::ControlBlock::retain_weak(m_control);
        }

        // Release the previously observed control block.
        if (old != nullptr) {
            detail::ControlBlock::release_weak(old);
        }
    }
    return *this;
}

/** @brief Transfers the weak reference and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T> &WeakPtr<T>::operator=(WeakPtr &&other) noexcept
{
    // Release this reference and steal the source pointer.
    if (this != &other) {
        reset();
        m_control       = other.m_control;
        other.m_control = nullptr;
    }
    return *this;
}

/** @brief Attempts to obtain a strong reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T> WeakPtr<T>::lock() const noexcept
{
    // Return empty when no strong reference can be acquired.
    if ((m_control == nullptr)
        || ! detail::ControlBlock::try_add_strong(m_control)) {
        return SharedPtr<T>();
    }

    // Wrap the live object with the acquired strong reference.
    return SharedPtr<T>(static_cast<T *>(m_control->object), m_control);
}

/** @brief Reports whether the object has been released. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool WeakPtr<T>::expired() const noexcept
{
    return (m_control == nullptr)
           || (__atomic_load_n(&m_control->strong, __ATOMIC_ACQUIRE) == 0U);
}

/** @brief Releases the weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void WeakPtr<T>::reset() noexcept
{
    // Clear the member before releasing the control block.
    if (m_control != nullptr) {
        detail::ControlBlock *const old = m_control;
        m_control                       = nullptr;
        detail::ControlBlock::release_weak(old);
    }
}

/** @brief Creates an empty pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::SharedPtr() noexcept : m_pointer(nullptr), m_control(nullptr)
{}

/** @brief Shares ownership with `other`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::SharedPtr(const SharedPtr &other) noexcept :
    m_pointer(other.m_pointer), m_control(other.m_control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_strong(m_control);
    }
}

/** @brief Shares ownership from a convertible pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
template<typename U>
    requires base::traits::IsConvertible<U *, T *>
SharedPtr<T>::SharedPtr(const SharedPtr<U> &other) noexcept :
    m_pointer(static_cast<T *>(other.m_pointer)), m_control(other.m_control)
{
    if (m_control != nullptr) {
        detail::ControlBlock::retain_strong(m_control);
    }
}

/** @brief Transfers ownership and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::SharedPtr(SharedPtr &&other) noexcept :
    m_pointer(other.m_pointer), m_control(other.m_control)
{
    // Clear the moved-from members.
    other.m_pointer = nullptr;
    other.m_control = nullptr;
}

/** @brief Releases this reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::~SharedPtr() noexcept
{
    reset();
}

/** @brief Shares ownership with `other`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T> &SharedPtr<T>::operator=(const SharedPtr &other) noexcept
{
    if (this != &other) {
        // Retain the new block before releasing the old one.
        detail::ControlBlock *const new_control = other.m_control;
        if (new_control != nullptr) {
            detail::ControlBlock::retain_strong(new_control);
        }

        // Switch members and drop the previous strong reference.
        detail::ControlBlock *const old_control = m_control;
        m_pointer                               = other.m_pointer;
        m_control                               = new_control;
        if (old_control != nullptr) {
            detail::ControlBlock::release_strong(old_control);
        }
    }
    return *this;
}

/** @brief Transfers ownership, releasing this reference first. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T> &SharedPtr<T>::operator=(SharedPtr &&other) noexcept
{
    // Release this reference and steal the source members.
    if (this != &other) {
        reset();
        m_pointer       = other.m_pointer;
        m_control       = other.m_control;
        other.m_pointer = nullptr;
        other.m_control = nullptr;
    }
    return *this;
}

/** @brief Returns the owned pointer. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *SharedPtr<T>::get() const noexcept
{
    return m_pointer;
}

/** @brief Dereferences the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T &SharedPtr<T>::operator*() const noexcept
{
    return *m_pointer;
}

/** @brief Accesses a member of the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *SharedPtr<T>::operator->() const noexcept
{
    return m_pointer;
}

/** @brief Reports whether an object is owned. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::operator bool() const noexcept
{
    return m_pointer != nullptr;
}

/** @brief Releases the held reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void SharedPtr<T>::reset() noexcept
{
    // Clear the members before releasing the control block.
    if (m_control != nullptr) {
        detail::ControlBlock *const old = m_control;
        m_pointer                       = nullptr;
        m_control                       = nullptr;
        detail::ControlBlock::release_strong(old);
    }
}

/** @brief Binds a new object and control block. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T>::SharedPtr(T *pointer, detail::ControlBlock *control) noexcept :
    m_pointer(pointer), m_control(control)
{}

/** @brief Creates a base with no owner binding. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T>::EnableSharedFromThis() noexcept : m_weak()
{}

/** @brief Copies the base without sharing the source's owner. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T>::EnableSharedFromThis(
    const EnableSharedFromThis &) noexcept : m_weak()
{}

/** @brief Moves the base without sharing the source's owner. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T>::EnableSharedFromThis(EnableSharedFromThis &&) noexcept
    : m_weak()
{}

/** @brief Leaves this object's owner binding unchanged. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T> &
    EnableSharedFromThis<T>::operator=(const EnableSharedFromThis &) noexcept
{
    return *this;
}

/** @brief Leaves this object's owner binding unchanged. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T> &
    EnableSharedFromThis<T>::operator=(EnableSharedFromThis &&) noexcept
{
    return *this;
}

/** @brief Releases the internal weak reference. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
EnableSharedFromThis<T>::~EnableSharedFromThis() noexcept = default;

/** @brief Recovers a strong reference to the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<T> EnableSharedFromThis<T>::shared_from_this() noexcept
{
    // Acquire a strong reference and trap when the object is not owned.
    SharedPtr<T> owner = m_weak.lock();
    if (! owner) {
        base::diagnostics::abort();
    }

    // Return the recovered strong reference.
    return owner;
}

/** @brief Recovers a strong reference to the owned object as const. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
SharedPtr<const T> EnableSharedFromThis<T>::shared_from_this() const noexcept
{
    // Acquire a strong reference and trap when the object is not owned.
    SharedPtr<T> const owner = m_weak.lock();
    if (! owner) {
        base::diagnostics::abort();
    }

    // Return the recovered const strong reference.
    return SharedPtr<const T>(owner);
}

/** @brief Returns a weak reference to the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<T> EnableSharedFromThis<T>::weak_from_this() noexcept
{
    return m_weak;
}

/** @brief Returns a const weak reference to the owned object. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
WeakPtr<const T> EnableSharedFromThis<T>::weak_from_this() const noexcept
{
    return WeakPtr<const T>(m_weak);
}

/** @brief Allocates and constructs one object managed by `SharedPtr`. */
template<typename T, typename... Args>
    requires(! base::traits::IsVoid<T> && ! base::traits::IsArray<T>
             && requires(Args &&...args) { T(static_cast<Args &&>(args)...); })
SharedPtr<T> make_shared(Args &&...args) noexcept
{
    using Object  = base::traits::RemoveCv<T>;
    using Storage = detail::SharedStorage<Object>;

    // Allocate storage for the control block and object.
    void *const raw     = base::memory::allocate(sizeof(Storage));
    auto *const storage = ::new (raw) Storage;

    // Construct the object inside the aligned storage.
    auto *const object = ::new (static_cast<void *>(storage->storage))
        Object(static_cast<Args &&>(args)...);

    // Initialize the control block counts and callbacks.
    storage->control.strong     = 1U;
    storage->control.weak       = 1U;
    storage->control.object     = static_cast<void *>(object);
    storage->control.destroy    = &detail::destroy_shared_object<Object>;
    storage->control.allocation = storage;

    // Bind the internal weak reference when the base is inherited.
    if constexpr (base::traits::IsConvertible<Object *,
                                              EnableSharedFromThis<Object> *>) {
        static_cast<EnableSharedFromThis<Object> *>(object)->m_weak
            = WeakPtr<Object>(&storage->control);
    }

    // Return ownership of the constructed object.
    return SharedPtr<T>(static_cast<T *>(object), &storage->control);
}

} // namespace base::memory
