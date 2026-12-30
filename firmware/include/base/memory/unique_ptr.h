#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::memory {

/**
 * @brief   Move-only owning pointer to one object or array.
 *
 * @note    The pointee is released through the `base` allocator; allocation
 *          exhaustion is the allocator defect. Copying is deleted and moving
 *          transfers ownership.
 *
 * @tparam  T Owned object type.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>)
class UniquePtr {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty pointer.
     */
    UniquePtr() noexcept;
    /**
     * @brief       Takes ownership of `pointer`.
     *
     * @note        `pointer` must come from the `base` allocator or be null.
     *
     * @param[in]   pointer Object to own.
     */
    explicit UniquePtr(T *pointer) noexcept;
    UniquePtr(const UniquePtr &)            = delete;
    UniquePtr &operator=(const UniquePtr &) = delete;
    /**
     * @brief           Transfers ownership and leaves the source empty.
     *
     * @param[in, out]  other   Pointer to move from.
     */
    UniquePtr(UniquePtr &&other) noexcept;
    /**
     * @brief           Releases this object, then takes the source's object.
     *
     * @param[in, out]  other   Pointer to move from; left empty.
     *
     * @return          A reference to this pointer.
     */
    UniquePtr &operator=(UniquePtr &&other) noexcept;
    /**
     * @brief   Releases the owned object when non-null.
     */
    ~UniquePtr() noexcept;

    // Ownership.
    /**
     * @brief   Returns the owned pointer without releasing it.
     *
     * @return  Owned pointer, or null when empty.
     */
    T *get() const noexcept;
    /**
     * @brief   Gives up ownership.
     *
     * @return  The previously owned pointer; this pointer becomes empty.
     */
    T *release() noexcept;
    /**
     * @brief       Releases the owned object and optionally takes a new one.
     *
     * @param[in]   pointer New object to own, or null.
     */
    void reset(T *pointer = nullptr) noexcept;

    // Object access.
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

  private:
    T *m_pointer;   ///< Owned object; null when empty.
};

/**
 * @brief   Move-only owning pointer to an array of objects.
 *
 * @note    The array is released through the `base` allocator; allocation
 *          exhaustion is the allocator defect. Copying is deleted and moving
 *          transfers ownership.
 *
 * @tparam  T Element type of the owned array.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>)
class UniquePtr<T[]> {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty pointer.
     */
    UniquePtr() noexcept;
    /**
     * @brief       Takes ownership of an array.
     *
     * @note        `pointer` must come from the `base` allocator or be null.
     *
     * @param[in]   pointer Array to own.
     */
    explicit UniquePtr(T *pointer) noexcept;
    UniquePtr(const UniquePtr &)            = delete;
    UniquePtr &operator=(const UniquePtr &) = delete;
    /**
     * @brief           Transfers ownership and leaves the source empty.
     *
     * @param[in, out]  other   Pointer to move from.
     */
    UniquePtr(UniquePtr &&other) noexcept;
    /**
     * @brief           Releases this array, then takes the source's array.
     *
     * @param[in, out]  other   Pointer to move from; left empty.
     *
     * @return          A reference to this pointer.
     */
    UniquePtr &operator=(UniquePtr &&other) noexcept;
    /**
     * @brief   Releases the owned array when non-null.
     */
    ~UniquePtr() noexcept;

    // Ownership.
    /**
     * @brief   Returns the owned array pointer without releasing it.
     *
     * @return  Owned array pointer, or null when empty.
     */
    [[nodiscard]] T *get() const noexcept;
    /**
     * @brief   Gives up ownership.
     *
     * @return  The previously owned array pointer; this pointer becomes empty.
     */
    T *release() noexcept;
    /**
     * @brief       Releases the owned array and optionally takes a new one.
     *
     * @param[in]   pointer New array to own, or null.
     */
    void reset(T *pointer = nullptr) noexcept;

    // Element access.
    /**
     * @brief       Accesses one element.
     *
     * @note        `index` must be within the owned array.
     *
     * @param[in]   index   Zero-based element index.
     *
     * @return      Reference to the selected element.
     */
    T &operator[](base::types::U32 index) const noexcept;
    /**
     * @brief   Reports whether an array is owned.
     *
     * @return  True when `get()` is non-null.
     */
    explicit operator bool() const noexcept;

  private:
    T *m_pointer;   ///< Owned array; null when empty.
};

/**
 * @brief       Allocates and constructs one object managed by `UniquePtr`.
 *
 * @tparam      T Object type.
 * @tparam      Args Constructor argument types.
 *
 * @param[in]   args    Arguments forwarded to `T`.
 *
 * @return      Owning pointer to the new object.
 */
template<typename T, typename... Args>
    requires(! base::traits::IsVoid<T> && ! base::traits::IsArray<T>
             && requires(Args &&...args) { T(static_cast<Args &&>(args)...); })
UniquePtr<T> make_unique(Args &&...args) noexcept;

/**
 * @brief       Allocates one array managed by `UniquePtr`.
 *
 * @tparam      T Array type, written as `Element[]`.
 *
 * @param[in]   count   Number of elements to allocate.
 *
 * @return      Owning pointer to the new array.
 */
template<typename T>
    requires base::traits::IsArray<T>
UniquePtr<T> make_unique(base::types::Size count) noexcept;

} // namespace base::memory

#include <base/memory/unique_ptr.hpp>
