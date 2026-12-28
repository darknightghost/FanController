#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::memory {

namespace detail {

/**
 * @brief   Shared ownership control block type.
 *
 * @note    Defined with the smart-pointer implementation; counts are atomic and
 *          control blocks outlive strong copies while weak handles remain.
 */
class ControlBlock;

} // namespace detail

template<typename T>
    requires(! base::traits::IsVoid<T>)
class SharedPtr;

/**
 * @brief   Weak reference to an object owned by `SharedPtr`.
 *
 * @note    Keeps the control block alive without keeping the object alive;
 *          `lock()` is atomic and allocation-free.
 *
 * @tparam  T Referenced object type.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>)
class WeakPtr {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty weak pointer.
     */
    WeakPtr() noexcept;
    /**
     * @brief       Creates a weak reference to the object owned by `other`.
     *
     * @param[in]   other   Strong pointer to observe.
     */
    WeakPtr(const SharedPtr<T> &other) noexcept;
    /**
     * @brief       Copies the weak reference.
     *
     * @param[in]   other   Weak pointer to copy.
     */
    WeakPtr(const WeakPtr &other) noexcept;
    /**
     * @brief           Transfers the weak reference and leaves the source
     *                  empty.
     *
     * @param[in, out]  other   Weak pointer to move from.
     */
    WeakPtr(WeakPtr &&other) noexcept;
    /**
     * @brief   Releases this weak reference.
     */
    ~WeakPtr() noexcept;
    /**
     * @brief       Copies the weak reference.
     *
     * @param[in]   other   Weak pointer to copy.
     *
     * @return      A reference to this pointer.
     */
    WeakPtr &operator=(const WeakPtr &other) noexcept;
    /**
     * @brief           Transfers the weak reference and leaves the source
     *                  empty.
     *
     * @param[in, out]  other   Weak pointer to move from.
     *
     * @return          A reference to this pointer.
     */
    WeakPtr &operator=(WeakPtr &&other) noexcept;

    // Observation and release.
    /**
     * @brief   Attempts to obtain a strong reference.
     *
     * @note    Atomic and allocation-free.
     *
     * @return  Strong pointer when the object is still alive, otherwise empty.
     */
    SharedPtr<T> lock() const noexcept;
    /**
     * @brief   Reports whether the object has been released.
     *
     * @return  True when no strong reference keeps the object alive.
     */
    [[nodiscard]] bool expired() const noexcept;
    /**
     * @brief   Releases the weak reference.
     */
    void reset() noexcept;

  private:
    detail::ControlBlock *m_control;    ///< Control block; null when empty.
};

/**
 * @brief   Reference-counted owning pointer to one object.
 *
 * @note    Counts are atomic; the object is released when the last strong
 *          reference dies, while control blocks remain alive for `WeakPtr`
 *          handles. Allocation exhaustion is the `base` allocator defect.
 *
 * @tparam  T Owned object type.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>)
class SharedPtr {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty pointer.
     */
    SharedPtr() noexcept;
    /**
     * @brief       Shares ownership with `other`.
     *
     * @param[in]   other   Strong pointer to copy.
     */
    SharedPtr(const SharedPtr &other) noexcept;
    /**
     * @brief       Shares ownership from a convertible pointer.
     *
     * @tparam      U Source object type.
     *
     * @param[in]   other   Strong pointer to convert.
     */
    template<typename U>
        requires base::traits::IsConvertible<U *, T *>
    SharedPtr(const SharedPtr<U> &other) noexcept;
    /**
     * @brief           Transfers ownership and leaves the source empty.
     *
     * @param[in, out]  other   Strong pointer to move from.
     */
    SharedPtr(SharedPtr &&other) noexcept;
    /**
     * @brief   Releases this reference.
     */
    ~SharedPtr() noexcept;
    /**
     * @brief       Shares ownership with `other`, releasing this reference
     *              first.
     *
     * @param[in]   other   Strong pointer to copy.
     *
     * @return      A reference to this pointer.
     */
    SharedPtr &operator=(const SharedPtr &other) noexcept;
    /**
     * @brief           Transfers ownership, releasing this reference first.
     *
     * @param[in, out]  other   Strong pointer to move from; left empty.
     *
     * @return          A reference to this pointer.
     */
    SharedPtr &operator=(SharedPtr &&other) noexcept;

    // Object access.
    /**
     * @brief   Returns the owned pointer.
     *
     * @return  Owned pointer, or null when empty.
     */
    T *get() const noexcept;
    /**
     * @brief   Dereferences the owned object.
     *
     * @note    The pointer must be non-empty.
     *
     * @return  Reference to the owned object.
     */
    T &operator*() const noexcept;
    /**
     * @brief   Accesses a member of the owned object.
     *
     * @note    The pointer must be non-empty.
     *
     * @return  Pointer to the owned object.
     */
    T *operator->() const noexcept;
    /**
     * @brief   Reports whether an object is owned.
     *
     * @return  True when `get()` is non-null.
     */
    explicit operator bool() const noexcept;

    // Release.
    /**
     * @brief   Releases the held reference.
     */
    void reset() noexcept;

  private:
    template<typename U>
        requires(! base::traits::IsVoid<U>)
    friend class WeakPtr;
    template<typename U, typename... Args>
        requires(
            ! base::traits::IsVoid<U> && ! base::traits::IsArray<U>
            && requires(Args &&...args) { U(static_cast<Args &&>(args)...); })
    friend SharedPtr<U> make_shared(Args &&...args) noexcept;

    /**
     * @brief       Binds a new object and control block.
     *
     * @param[in]   pointer New owned pointer.
     * @param[in]   control New control block.
     */
    SharedPtr(T *pointer, detail::ControlBlock *control) noexcept;

    T                    *m_pointer;    ///< Owned pointer; null when empty.
    detail::ControlBlock *m_control;    ///< Control block; null when empty.
};

/**
 * @brief       Allocates and constructs one object managed by `SharedPtr`.
 *
 * @tparam      T Object type.
 * @tparam      Args Constructor argument types.
 *
 * @param[in]   args    Arguments forwarded to `T`.
 *
 * @return      Strong pointer to the new object.
 */
template<typename T, typename... Args>
    requires(! base::traits::IsVoid<T> && ! base::traits::IsArray<T>
             && requires(Args &&...args) { T(static_cast<Args &&>(args)...); })
SharedPtr<T> make_shared(Args &&...args) noexcept;

} // namespace base::memory
