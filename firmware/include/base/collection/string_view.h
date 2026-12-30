#pragma once

#include <base/types/types.h>

namespace base::collection {

/**
 * @brief   A non-owning view of `char` text.
 */
class StringView {
  public:
    // Construction.
    /**
     * @brief   Creates an empty view.
     */
    constexpr StringView() noexcept : m_data(nullptr), m_size(0) {}
    /**
     * @brief       Views `size` characters starting at `data`.
     *
     * @note        When `size` is non-zero, `data` must point to that many
     *              characters.
     *
     * @param[in]   data    Start of the viewed text.
     * @param[in]   size    Character count.
     */
    constexpr StringView(const char *data, base::types::U32 size) noexcept :
        m_data(data), m_size(size)
    {}
    /**
     * @brief       Views a string literal without its terminating null.
     *
     * @tparam      Size Size of the literal array including its terminator.
     *
     * @param[in]   text    String literal to view.
     */
    template<base::types::U32 Size>
    constexpr StringView(const char (&text)[Size]) noexcept :
        m_data(text), m_size(Size - 1)
    {}

    // Queries and indexing.
    /**
     * @brief   Returns the start of the viewed text.
     *
     * @return  Stored pointer, possibly null when empty.
     */
    [[nodiscard]] constexpr const char *data() const noexcept
    {
        return m_data;
    }
    /**
     * @brief   Returns the character count.
     *
     * @return  Number of viewed characters.
     */
    [[nodiscard]] constexpr base::types::U32 size() const noexcept
    {
        return m_size;
    }
    /**
     * @brief   Reports whether the view is empty.
     *
     * @return  True when `size()` is zero.
     */
    [[nodiscard]] constexpr bool empty() const noexcept;
    /**
     * @brief       Returns one viewed character.
     *
     * @note        `index` must be below `size()`.
     *
     * @param[in]   index   Zero-based character index.
     *
     * @return      The selected character.
     */
    constexpr char operator[](base::types::U32 index) const noexcept;
    /**
     * @brief       Returns a subview starting at `offset`.
     *
     * @note        `offset + count` stays inside the view.
     *
     * @param[in]   offset  Start offset in characters.
     * @param[in]   count   Number of characters to view.
     *
     * @return      Subview of `count` characters.
     */
    [[nodiscard]] constexpr StringView
        substr(base::types::U32 offset, base::types::U32 count) const noexcept;

    // Comparison.
    /**
     * @brief       Compares size and character bytes.
     *
     * @param[in]   other   View to compare with.
     *
     * @return      True when both views have equal size and bytes.
     */
    constexpr bool operator==(StringView other) const noexcept;

  private:
    // View bounds.
    const char      *m_data;    ///< Start of the viewed text; null when empty.
    base::types::U32 m_size;    ///< Number of viewed characters.
};

} // namespace base::collection

#include <base/collection/string_view.hpp>
