#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::collection {

/**
 * @brief   A non-owning view of a contiguous range; constness comes from `T`.
 *
 * @tparam  T Element type, possibly const-qualified.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
class Span {
  public:
    // Construction.
    /**
     * @brief   Creates an empty view.
     */
    constexpr Span() noexcept;
    /**
     * @brief       Views `size` elements starting at `data`.
     *
     * @note        When `size` is non-zero, `data` must point to that many
     *              elements.
     *
     * @param[in]   data    Start of the viewed range.
     * @param[in]   size    Element count.
     */
    constexpr Span(T *data, base::types::Size size) noexcept;

    // Element access and size.
    /**
     * @brief   Returns the start of the viewed range.
     *
     * @return  Stored pointer.
     */
    constexpr T *data() const noexcept;
    /**
     * @brief   Returns the element count.
     *
     * @return  Number of viewed elements.
     */
    [[nodiscard]] constexpr base::types::Size size() const noexcept;
    /**
     * @brief   Reports whether the view has no elements.
     *
     * @return  True when `size()` is zero.
     */
    [[nodiscard]] constexpr bool empty() const noexcept;
    /**
     * @brief       Returns one viewed element.
     *
     * @note        `index` must be below `size()`.
     *
     * @param[in]   index   Zero-based element index.
     *
     * @return      Reference to the selected element.
     */
    constexpr T &operator[](base::types::U32 index) const noexcept;

  private:
    T                *m_data;   ///< Start of the viewed range.
    base::types::Size m_size;   ///< Number of viewed elements.
};

} // namespace base::collection

#include <base/collection/span.hpp>
