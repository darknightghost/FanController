#pragma once

#include <base/collection/string_view.h> // NOLINT(misc-header-include-cycle)

namespace base::collection {

/** @brief Reports whether the view is empty. */
constexpr bool StringView::empty() const noexcept
{
    return m_size == 0;
}

/** @brief Returns one viewed character. */
constexpr char StringView::operator[](base::types::U32 index) const noexcept
{
    return m_data[index];
}

/** @brief Returns a subview starting at `offset`. */
constexpr StringView StringView::substr(base::types::U32 offset,
                                        base::types::U32 count) const noexcept
{
    return StringView(m_data + offset, count);
}

/** @brief Compares size and character bytes. */
constexpr bool StringView::operator==(StringView other) const noexcept
{
    // Reject views of different lengths.
    if (m_size != other.m_size) {
        return false;
    }

    // Compare character bytes.
    for (base::types::U32 index = 0; index < m_size; ++index) {
        if (m_data[index] != other.m_data[index]) {
            return false;
        }
    }
    return true;
}

} // namespace base::collection
