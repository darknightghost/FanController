#pragma once

#include <base/collection/span.h> // NOLINT(misc-header-include-cycle)

namespace base::collection {

/** @brief Creates an empty view. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr Span<T>::Span() noexcept : m_data(nullptr), m_size(0)
{}

/** @brief Views `size` elements starting at `data`. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr Span<T>::Span(T *data, base::types::Size size) noexcept :
    m_data(data), m_size(size)
{}

/** @brief Returns the start of the viewed range. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr T *Span<T>::data() const noexcept
{
    return m_data;
}

/** @brief Returns the element count. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr base::types::Size Span<T>::size() const noexcept
{
    return m_size;
}

/** @brief Reports whether the view has no elements. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr bool Span<T>::empty() const noexcept
{
    return m_size == 0;
}

/** @brief Returns one viewed element. */
template<typename T>
    requires(! base::traits::IsVoid<T>
             && base::traits::IsObject<base::traits::RemoveCv<T>>)
constexpr T &Span<T>::operator[](base::types::U32 index) const noexcept
{
    return m_data[index];
}

} // namespace base::collection
