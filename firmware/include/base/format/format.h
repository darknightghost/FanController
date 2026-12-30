#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

#include <base/collection/span.h>

#include <base/io/stream.h>

namespace base::format {

/**
 * @brief   The compile-time-checked C++20 format string; string literals only.
 *
 * @tparam  Args Argument types accepted by the format string.
 */
template<typename... Args>
    requires((! base::traits::IsVoid<base::traits::RemoveCvref<Args>>) && ...)
class FormatString {
  public:
    /**
     * @brief       Validates a string literal against `Formatter` at compile
     *              time.
     *
     * @tparam      Size Size of the literal array including its terminator.
     *
     * @param[in]   text    Format string literal.
     */
    template<base::types::U32 Size>
    consteval FormatString(const char (&text)[Size]) noexcept;
    /**
     * @brief   Returns the format text start.
     *
     * @return  Pointer to the stored literal.
     */
    [[nodiscard]] constexpr const char *data() const noexcept;
    /**
     * @brief   Returns the format text length.
     *
     * @return  Character count, excluding the terminating null.
     */
    [[nodiscard]] constexpr base::types::U32 size() const noexcept;

  private:
    // Literal storage.
    const char      *m_data;    ///< Stored format string literal.
    base::types::U32 m_size;    ///< Literal character count, excluding the
                                ///< null.
};

/**
 * @brief   The specifier parser and renderer of one supported type.
 *
 * The primary is declared only. Each specialization provides
 * `constexpr void parse(Span<const char> spec)` and
 * `bool write(OutputStream& out, const T& value) const`; `write` returns
 * false as soon as the stream accepts fewer bytes than requested.
 *
 * @tparam  T Type handled by the formatter.
 */
template<typename T>
struct Formatter;

/**
 * @brief           Formats one validated format expansion into an output
 *                  stream.
 *
 * @note            Expands through a fold expression into nonblocking `write`
 *                  calls. Stops at the first short write: no retry, rollback or
 *                  allocation. Returns true when the stream accepted every
 *                  byte.
 *
 * @tparam          Args Argument types accepted by the format string.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       format  Compile-time-checked format string.
 * @param[in]       args    Arguments to format.
 *
 * @return          True when every formatted byte was accepted, false after a
 *                  short write.
 */
template<typename... Args>
bool format_to(
    base::io::OutputStream                                          &out,
    FormatString<typename base::traits::TypeIdentity<Args>::Type...> fmt,
    Args &&...args) noexcept;

} // namespace base::format

#include <base/format/format.hpp>
