#pragma once

#include <base/format/format.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>

#include <base/traits/type_traits.h>

#include <base/types/types.h>

#include <base/collection/buffer.h>
#include <base/collection/span.h>
#include <base/collection/string_view.h>

#include <base/io/stream.h>

namespace base::format::detail {

/**
 * @brief   Parsed replacement-field format specifier.
 */
struct FormatSpec {
    // Presentation options.
    char fill                  = ' ';   ///< Padding character.
    char align                 = 0;     ///< Alignment character; 0 when absent.
    bool explicit_align        = false; ///< True when align was written.
    bool zero                  = false; ///< True when the `0` option is set.
    bool has_precision         = false; ///< True when precision was written.
    char type                  = 0;     ///< Conversion character; 0 when
                                        ///< absent.
    base::types::U32 width     = 0U;    ///< Minimum field width; columns.
    base::types::U32 precision = 0U;    ///< Precision; characters or numeric.
};

/**
 * @brief       Reports whether a character is an alignment option.
 *
 * @param[in]   value   Character to classify.
 *
 * @return      True for `'<'`, `'>'` and `'^'`.
 */
constexpr bool is_align_char(char value) noexcept
{
    return value == '<' || value == '>' || value == '^';
}

/**
 * @brief       Reports whether a character is an ASCII decimal digit.
 *
 * @param[in]   value   Character to classify.
 *
 * @return      True for `'0'` through `'9'`.
 */
constexpr bool is_digit_char(char value) noexcept
{
    return value >= '0' && value <= '9';
}

/**
 * @brief           Parses one unsigned decimal field and advances the cursor.
 *
 * @param[in]       spec        Specifier text to parse.
 * @param[in, out]  position    Scan position; advanced past the digits.
 *
 * @return          Parsed unsigned value.
 */
constexpr base::types::U32
    parse_unsigned(base::collection::Span<const char> spec,
                   base::types::U32                  &position) noexcept
{
    base::types::U32 value = 0U;
    while (position < spec.size() && is_digit_char(spec[position])) {
        base::types::U32 const digit
            = static_cast<base::types::U32>(spec[position] - '0');
        base::types::U32 const limit = static_cast<base::types::U32>(-1);
        // Reject a digit that would overflow the accumulator.
        if (value > (limit - digit) / 10U) {
            base::diagnostics::abort();
        }
        value = value * 10U + digit;
        ++position;
    }
    return value;
}

/**
 * @brief       Parses one format specifier according to the base grammar.
 *
 * @param[in]   spec    Specifier text after the colon.
 *
 * @return      Parsed presentation options.
 */
constexpr FormatSpec
    parse_spec(base::collection::Span<const char> spec) noexcept
{
    FormatSpec             parsed {};
    base::types::U32       position = 0U;
    base::types::U32 const size     = spec.size();

    // Parse the optional fill-and-alignment prefix.
    if (size >= 2U && is_align_char(spec[1])) {
        parsed.fill = spec[0];
        if (parsed.fill == '{' || parsed.fill == '}') {
            base::diagnostics::abort();
        }
        parsed.align          = spec[1];
        parsed.explicit_align = true;
        position              = 2U;
    } else if (position < size && is_align_char(spec[position])) {
        parsed.align          = spec[position];
        parsed.explicit_align = true;
        ++position;
    }

    // Parse the zero flag and minimum width.
    if (position < size && spec[position] == '0') {
        parsed.zero = true;
        ++position;
    }

    if (position < size && is_digit_char(spec[position])) {
        parsed.width = parse_unsigned(spec, position);
    }

    // Parse the optional precision after a dot.
    if (position < size && spec[position] == '.') {
        ++position;
        if (position >= size || ! is_digit_char(spec[position])) {
            base::diagnostics::abort();
        }
        parsed.has_precision = true;
        parsed.precision     = parse_unsigned(spec, position);
    }

    // Parse the trailing conversion character.
    if (position < size) {
        parsed.type = spec[position];
        ++position;
        if (position != size) {
            base::diagnostics::abort();
        }
    }
    return parsed;
}

/**
 * @brief       Validates one integer field specifier.
 *
 * @param[in]   spec    Parsed specifier to validate.
 */
constexpr void validate_integer_spec(const FormatSpec &spec) noexcept
{
    if (spec.has_precision) {
        base::diagnostics::abort();
    }
    if (spec.type != 0 && spec.type != 'd' && spec.type != 'x'
        && spec.type != 'X' && spec.type != 'b' && spec.type != 'o'
        && spec.type != 'c') {
        base::diagnostics::abort();
    }
    if (spec.zero && spec.type == 'c') {
        base::diagnostics::abort();
    }
}

/**
 * @brief       Validates one string field specifier.
 *
 * @param[in]   spec    Parsed specifier to validate.
 */
constexpr void validate_string_spec(const FormatSpec &spec) noexcept
{
    if (spec.zero || (spec.type != 0 && spec.type != 's')) {
        base::diagnostics::abort();
    }
}

/**
 * @brief       Validates one pointer field specifier.
 *
 * @param[in]   spec    Parsed specifier to validate.
 */
constexpr void validate_pointer_spec(const FormatSpec &spec) noexcept
{
    if (spec.has_precision || spec.type != 0) {
        base::diagnostics::abort();
    }
}

/**
 * @brief       Validates one enumeration field specifier.
 *
 * @param[in]   spec    Parsed specifier to validate.
 */
constexpr void validate_enum_spec(const FormatSpec &spec) noexcept
{
    if (spec.zero || spec.has_precision || spec.type != 0) {
        base::diagnostics::abort();
    }
}

/**
 * @brief           Writes one character to the output stream.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       value   Character to write.
 *
 * @return          True when the stream accepted the byte.
 */
inline bool write_char(base::io::OutputStream &out, char value) noexcept
{
    return out.write(static_cast<base::types::Byte>(
               static_cast<base::types::U8>(value)))
           == 1U;
}

/**
 * @brief           Writes a contiguous text chunk to the output stream.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       data    Text bytes to write.
 * @param[in]       size    Number of text bytes.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_bytes(base::io::OutputStream &out,
                        const char             *data,
                        base::types::U32        size) noexcept
{
    if (size == 0U) {
        return true;
    }
    auto const *const bytes = reinterpret_cast<const base::types::Byte *>(data);
    return out.write(
               base::collection::Span<const base::types::Byte>(bytes, size))
           == size;
}

/**
 * @brief           Writes a repeated padding character.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       value   Padding character.
 * @param[in]       count   Number of repetitions.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_repeat(base::io::OutputStream &out,
                         char                    value,
                         base::types::U32        count) noexcept
{
    if (count == 0U) {
        return true;
    }

    // Stream repeated chunks from a small stack buffer.
    char buffer[16U];
    for (base::types::U32 index = 0U; index < 16U; ++index) {
        buffer[index] = value;
    }
    while (count > 0U) {
        base::types::U32 const chunk = (count < 16U) ? count : 16U;
        if (! write_bytes(out, buffer, chunk)) {
            return false;
        }
        count -= chunk;
    }
    return true;
}

/**
 * @brief           Writes one padded replacement-field presentation.
 *
 * @param[in, out]  out                 Destination stream.
 * @param[in]       spec                Parsed field options.
 * @param[in]       default_align       Alignment used when `spec` omits it.
 * @param[in]       prefix              Sign or base prefix text, or null.
 * @param[in]       prefix_size         Prefix byte count.
 * @param[in]       body                Formatted value text.
 * @param[in]       body_size           Value text byte count.
 * @param[in]       zero_after_prefix   Place zero padding after the prefix.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_field(base::io::OutputStream &out,
                        const FormatSpec       &spec,
                        char                    default_align,
                        const char             *prefix,
                        base::types::U32        prefix_size,
                        const char             *body,
                        base::types::U32        body_size,
                        bool                    zero_after_prefix) noexcept
{
    char const align    = spec.explicit_align ? spec.align : default_align;
    char       fill     = spec.fill;
    bool       zero_pad = false;
    if (spec.zero && ! spec.explicit_align) {
        fill     = '0';
        zero_pad = true;
    }

    base::types::U32 const total_size = prefix_size + body_size;
    base::types::U32 const padding
        = (spec.width > total_size) ? (spec.width - total_size) : 0U;

    // Left alignment: content first, then padding.
    if (align == '<') {
        if (! write_bytes(out, prefix, prefix_size)
            || ! write_bytes(out, body, body_size)
            || ! write_repeat(out, fill, padding)) {
            return false;
        }
        return true;
    }

    // Centered alignment: split padding around the content.
    if (align == '^') {
        base::types::U32 const left_padding  = padding / 2U;
        base::types::U32 const right_padding = padding - left_padding;
        if (! write_repeat(out, fill, left_padding)
            || ! write_bytes(out, prefix, prefix_size)
            || ! write_bytes(out, body, body_size)
            || ! write_repeat(out, fill, right_padding)) {
            return false;
        }
        return true;
    }

    // Zero padding after a sign or base prefix.
    if (zero_pad && zero_after_prefix) {
        if (! write_bytes(out, prefix, prefix_size)
            || ! write_repeat(out, '0', padding)
            || ! write_bytes(out, body, body_size)) {
            return false;
        }
        return true;
    }

    // Right alignment: padding first, then content.
    if (! write_repeat(out, fill, padding)
        || ! write_bytes(out, prefix, prefix_size)
        || ! write_bytes(out, body, body_size)) {
        return false;
    }
    return true;
}

/**
 * @brief           Writes one text presentation with truncation and padding.
 *
 * @param[in, out]  out             Destination stream.
 * @param[in]       spec            Parsed field options.
 * @param[in]       text            Text to write.
 * @param[in]       size            Text byte count.
 * @param[in]       default_align   Alignment used when `spec` omits it.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_text_field(base::io::OutputStream &out,
                             const FormatSpec       &spec,
                             const char             *text,
                             base::types::U32        size,
                             char default_align = '<') noexcept
{
    base::types::U32 length = size;
    if (spec.has_precision && length > spec.precision) {
        length = spec.precision;
    }
    return write_field(out, spec, default_align, nullptr, 0U, text, length,
                       false);
}

/**
 * @brief           Writes an unsigned digit sequence in the selected base.
 *
 * @param[in, out]  out                 Destination stream.
 * @param[in]       spec                Parsed field options.
 * @param[in]       magnitude           Unsigned magnitude to format.
 * @param[in]       base                Numeric base.
 * @param[in]       upper               Use uppercase hexadecimal digits.
 * @param[in]       negative            Prefix the digits with a minus sign.
 * @param[in]       default_align       Alignment used when `spec` omits it.
 * @param[in]       zero_after_prefix   Place zero padding after the prefix.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_unsigned_body(base::io::OutputStream &out,
                                const FormatSpec       &spec,
                                base::types::U64        magnitude,
                                base::types::U32        base,
                                bool                    upper,
                                bool                    negative,
                                char                    default_align,
                                bool zero_after_prefix) noexcept
{
    char constexpr LOWER[]   = "0123456789abcdef";
    char constexpr UPPER[]   = "0123456789ABCDEF";
    char const *const digits = upper ? UPPER : LOWER;

    // Build digits backwards into a stack buffer.
    char  buffer[65U];
    char *cursor = buffer + 65U;
    do {
        *--cursor = digits[magnitude % base];
        magnitude /= base;
    } while (magnitude != 0U);

    base::types::U32 const length
        = static_cast<base::types::U32>((buffer + 65U) - cursor);
    const char *const      prefix      = negative ? "-" : nullptr;
    base::types::U32 const prefix_size = negative ? 1U : 0U;
    return write_field(out, spec, default_align, prefix, prefix_size, cursor,
                       length, zero_after_prefix);
}

/**
 * @brief           Formats one integral value according to its parsed
 *                  specifier.
 *
 * @tparam          T Integral value type.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       spec    Parsed field options.
 * @param[in]       value   Value to format.
 *
 * @return          True when every byte was accepted.
 */
template<typename T>
inline bool write_integer(base::io::OutputStream &out,
                          const FormatSpec       &spec,
                          T                       value) noexcept
{
    // Reduce the value to a sign and unsigned magnitude.
    bool             negative  = false;
    base::types::U64 magnitude = 0U;
    if constexpr (static_cast<T>(-1) < static_cast<T>(0)) {
        if (value < static_cast<T>(0)) {
            negative                   = true;
            base::types::U64 const raw = static_cast<base::types::U64>(
                static_cast<base::types::S64>(value));
            magnitude = static_cast<base::types::U64>(0U) - raw;
        } else {
            magnitude = static_cast<base::types::U64>(value);
        }
    } else {
        magnitude = static_cast<base::types::U64>(value);
    }

    // Character conversion writes one byte as text.
    char const type = (spec.type == 0) ? 'd' : spec.type;
    if (type == 'c') {
        if (negative || magnitude > 255U) {
            base::diagnostics::abort();
        }
        char const character
            = static_cast<char>(static_cast<base::types::U8>(magnitude));
        return write_text_field(out, spec, &character, 1U);
    }

    // Select the numeric base and digit case.
    base::types::U32 base  = 10U;
    bool             upper = false;
    if (type == 'x') {
        base = 16U;
    } else if (type == 'X') {
        base  = 16U;
        upper = true;
    } else if (type == 'b') {
        base = 2U;
    } else if (type == 'o') {
        base = 8U;
    }
    return write_unsigned_body(out, spec, magnitude, base, upper, negative, '>',
                               true);
}

/**
 * @brief           Writes one pointer address in the canonical format.
 *
 * @param[in, out]  out                 Destination stream.
 * @param[in]       spec                Parsed field options.
 * @param[in]       address             Address value to format.
 * @param[in]       dereference_prefix  Prefix with `*` before `0x`.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_address(base::io::OutputStream &out,
                          const FormatSpec       &spec,
                          base::types::UintPtr    address,
                          bool                    dereference_prefix) noexcept
{
    // Emit eight lowercase hexadecimal digits.
    char constexpr HEX[] = "0123456789abcdef";
    char                   digits[8U];
    base::types::U32 const low = static_cast<base::types::U32>(address);
    for (base::types::U32 index = 0U; index < 8U; ++index) {
        digits[index] = HEX[(low >> ((7U - index) * 4U)) & 0xFU];
    }
    if (dereference_prefix) {
        return write_field(out, spec, '>', "*0x", 3U, digits, 8U, true);
    }
    return write_field(out, spec, '>', "0x", 2U, digits, 8U, true);
}

/**
 * @brief           Writes one C string, or the null address for a null pointer.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in]       spec    Parsed field options.
 * @param[in]       text    C string to write, or null.
 *
 * @return          True when every byte was accepted.
 */
inline bool write_c_string(base::io::OutputStream &out,
                           const FormatSpec       &spec,
                           const char             *text) noexcept
{
    if (text == nullptr) {
        // Render a null pointer as its canonical address.
        char constexpr NULL_ADDRESS[] = "0x00000000";
        FormatSpec null_spec          = spec;
        null_spec.has_precision       = false;
        return write_text_field(out, null_spec, NULL_ADDRESS, 10U);
    }

    // Measure the text up to its terminator or precision limit.
    base::types::U32 length = 0U;
    if (spec.has_precision) {
        while (length < spec.precision && text[length] != '\0') {
            ++length;
        }
    } else {
        while (text[length] != '\0') {
            ++length;
        }
    }
    return write_text_field(out, spec, text, length);
}

} // namespace base::format::detail

namespace base::format {

/** @brief Formatter for C text strings and null text pointers. */
template<>
struct Formatter<const char *> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one string specifier.
     *
     * @note        Traps on a malformed or non-string specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_string_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the text or null address.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Text pointer to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out,
               const char *const      &value) const noexcept
    {
        return detail::write_c_string(out, m_spec, value);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for non-owning string views. */
template<>
struct Formatter<base::collection::StringView> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one string specifier.
     *
     * @note        Traps on a malformed or non-string specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_string_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the viewed text.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   String view to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream             &out,
               const base::collection::StringView &value) const noexcept
    {
        return detail::write_text_field(out, m_spec, value.data(),
                                        value.size());
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for owning strings. */
template<>
struct Formatter<base::collection::String> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one string specifier.
     *
     * @note        Traps on a malformed or non-string specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_string_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the string's view.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   String to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream         &out,
               const base::collection::String &value) const noexcept
    {
        return detail::write_text_field(out, m_spec, value.data(),
                                        value.size());
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

namespace detail {

/**
 * @brief   Whether a pointee type has a complete formatter.
 *
 * @tparam  T Candidate pointee type.
 */
template<typename T>
concept HasFormatter
    = requires { sizeof(Formatter<base::traits::RemoveCv<T>>); };

} // namespace detail

/** @brief Formatter for object and void pointers. */
template<typename T>
    requires(base::traits::IsVoid<T> || base::traits::IsObject<T>)
struct Formatter<T *> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one pointer specifier.
     *
     * @note        Traps on a malformed or non-pointer specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_pointer_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the address and optionally dereferences the
     *                  pointee.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Pointer to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out, T *const &value) const noexcept
    {
        base::types::UintPtr const address
            = reinterpret_cast<base::types::UintPtr>(
                static_cast<const volatile void *>(value));

        // Prefix the address and append a formattable pointee value.
        if constexpr (! base::traits::IsVoid<T>
                      && detail::HasFormatter<base::traits::RemoveCv<T>>) {
            if (address != 0U) {
                if (! detail::write_address(out, m_spec, address, true)
                    || ! detail::write_char(out, '=')) {
                    return false;
                }
                using Pointee = base::traits::RemoveCv<T>;
                Formatter<Pointee> inner {};
                inner.parse(base::collection::Span<const char> {});
                if constexpr (__is_volatile(T)) {
                    Pointee const copy = *value;
                    return inner.write(out, copy);
                } else {
                    return inner.write(out, *value);
                }
            }
        }

        // Write the bare address otherwise.
        return detail::write_address(out, m_spec, address, false);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for the null pointer literal. */
template<>
struct Formatter<decltype(nullptr)> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one pointer specifier.
     *
     * @note        Traps on a malformed or non-pointer specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_pointer_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the null address.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Null pointer literal; ignored.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out,
               decltype(nullptr) const &) const noexcept
    {
        return detail::write_address(out, m_spec, 0U, false);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for boolean values. */
template<>
struct Formatter<bool> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one boolean specifier.
     *
     * @note        Traps on a malformed or unsupported specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);

        // Accept the text form or one of the integer conversions.
        if (parsed.has_precision || parsed.type == 's' || parsed.type == 0) {
            if (parsed.has_precision) {
                base::diagnostics::abort();
            }
            if ((parsed.type == 0 || parsed.type == 's') && parsed.zero) {
                base::diagnostics::abort();
            }
        } else if (parsed.type != 'd' && parsed.type != 'x'
                   && parsed.type != 'X' && parsed.type != 'b'
                   && parsed.type != 'o' && parsed.type != 'c') {
            base::diagnostics::abort();
        } else if (parsed.type == 'c' && parsed.zero) {
            base::diagnostics::abort();
        }
        m_spec = parsed;
    }
    /**
     * @brief           Writes the boolean text or numeric form.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Boolean value to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out, const bool &value) const noexcept
    {
        // Emit the default textual form.
        if (m_spec.type == 0 || m_spec.type == 's') {
            char const *const      text = value ? "true" : "false";
            base::types::U32 const size = value ? 4U : 5U;
            return detail::write_text_field(out, m_spec, text, size);
        }

        // Emit the selected numeric conversion.
        return detail::write_integer<base::types::U8>(out, m_spec,
                                                      value ? 1U : 0U);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for the plain `char` type. */
template<>
struct Formatter<char> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one character specifier.
     *
     * @note        Traps on a malformed or unsupported specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);

        // Accept the character or numeric conversions without precision.
        if (parsed.has_precision) {
            base::diagnostics::abort();
        }
        if (parsed.type != 0 && parsed.type != 'c' && parsed.type != 'd'
            && parsed.type != 'x' && parsed.type != 'X' && parsed.type != 'b'
            && parsed.type != 'o') {
            base::diagnostics::abort();
        }
        if ((parsed.type == 0 || parsed.type == 'c') && parsed.zero) {
            base::diagnostics::abort();
        }
        m_spec = parsed;
    }
    /**
     * @brief           Writes the character or its numeric code.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Character to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out, const char &value) const noexcept
    {
        // Emit the character text or its numeric code.
        if (m_spec.type == 0 || m_spec.type == 'c') {
            return detail::write_text_field(out, m_spec, &value, 1U);
        }
        return detail::write_integer<char>(out, m_spec, value);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

/** @brief Formatter for integral types other than `bool` and `char`. */
template<typename T>
    requires(base::traits::IsIntegral<T> && ! base::traits::IsSame<T, bool>
             && ! base::traits::IsSame<T, char>)
struct Formatter<T> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one integer specifier.
     *
     * @note        Traps on a malformed or non-integer specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_integer_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the integer in the selected conversion.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Integer value to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out, const T &value) const noexcept
    {
        return detail::write_integer<T>(out, m_spec, value);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

namespace detail {

/**
 * @brief   Whether an enum text result converts to a string view.
 *
 * @tparam  T Enum text result type.
 */
template<typename T>
concept ToTextResult
    = base::traits::IsConvertible<T, base::collection::StringView>;

/**
 * @brief   Whether ADL finds a convertible `to_text()` for an enumeration.
 *
 * @tparam  T Candidate enumeration type.
 */
template<typename T>
concept HasToText = base::traits::IsEnum<T> && requires(T value) {
    { to_text(value) } -> ToTextResult;
};

} // namespace detail

/** @brief Formatter for enumerations providing an ADL `to_text()`. */
template<typename T>
    requires(base::traits::IsEnum<T> && detail::HasToText<T>)
struct Formatter<T> {
    // Parsing and output.
    /**
     * @brief       Parses and validates one enumeration specifier.
     *
     * @note        Traps on a malformed or non-enumeration specifier.
     *
     * @param[in]   spec    Specifier text after the colon.
     */
    constexpr void parse(base::collection::Span<const char> spec) noexcept
    {
        detail::FormatSpec const parsed = detail::parse_spec(spec);
        detail::validate_enum_spec(parsed);
        m_spec = parsed;
    }
    /**
     * @brief           Writes the qualified name or decimal underlying value.
     *
     * @param[in, out]  out     Destination stream.
     * @param[in]       value   Enumeration value to format.
     *
     * @return          True when every byte was accepted.
     */
    bool write(base::io::OutputStream &out, const T &value) const noexcept
    {
        // Emit the textual name when available.
        base::collection::StringView const text = to_text(value);
        if (! text.empty()) {
            return detail::write_text_field(out, m_spec, text.data(),
                                            text.size());
        }

        // Reduce the underlying value to a sign and magnitude.
        using Underlying           = base::traits::UnderlyingType<T>;
        Underlying const raw       = static_cast<Underlying>(value);
        bool             negative  = false;
        base::types::U64 magnitude = 0U;
        if constexpr (static_cast<Underlying>(-1)
                      < static_cast<Underlying>(0)) {
            if (raw < static_cast<Underlying>(0)) {
                negative                    = true;
                base::types::U64 const bits = static_cast<base::types::U64>(
                    static_cast<base::types::S64>(raw));
                magnitude = static_cast<base::types::U64>(0U) - bits;
            } else {
                magnitude = static_cast<base::types::U64>(raw);
            }
        } else {
            magnitude = static_cast<base::types::U64>(raw);
        }

        // Emit the decimal value.
        return detail::write_unsigned_body(out, m_spec, magnitude, 10U, false,
                                           negative, '<', false);
    }

  private:
    detail::FormatSpec m_spec {};   ///< Parsed field options.
};

namespace detail {

/**
 * @brief   Compile-time validator for one format string and argument pack.
 *
 * @tparam  Args Argument types accepted by the validated format string.
 */
template<typename... Args>
struct FormatValidator;

/** @brief Validates a format text expecting no remaining arguments. */
template<>
struct FormatValidator<> {
    /**
     * @brief       Scans only literals and escaped braces.
     *
     * @note        Traps when an unpaired brace or an unexpected field appears.
     *
     * @param[in]   data        Format literal text.
     * @param[in]   size        Format literal character count.
     * @param[in]   position    First character to scan.
     */
    static consteval void run(const char      *data,
                              base::types::U32 size,
                              base::types::U32 position) noexcept
    {
        // Consume literal text and escaped braces; reject field syntax.
        while (position < size) {
            char const value = data[position];
            if (value == '{') {
                if (position + 1U < size && data[position + 1U] == '{') {
                    position += 2U;
                    continue;
                }
                base::diagnostics::abort();
            }
            if (value == '}') {
                if (position + 1U < size && data[position + 1U] == '}') {
                    position += 2U;
                    continue;
                }
                base::diagnostics::abort();
            }
            ++position;
        }
    }
};

/** @brief Validates a format text and its next argument type. */
template<typename First, typename... Rest>
struct FormatValidator<First, Rest...> {
    /**
     * @brief       Scans one field for `First`, then recurses on `Rest`.
     *
     * @note        Traps when a brace is unpaired, a nested `{` appears, or the
     *              specifier does not match `First`.
     *
     * @param[in]   data        Format literal text.
     * @param[in]   size        Format literal character count.
     * @param[in]   position    First character to scan.
     */
    static consteval void run(const char      *data,
                              base::types::U32 size,
                              base::types::U32 position) noexcept
    {
        // Scan literal text and escaped braces until a field.
        while (position < size) {
            char const value = data[position];
            if (value == '{') {
                if (position + 1U < size && data[position + 1U] == '{') {
                    position += 2U;
                    continue;
                }

                // Locate the matching closing brace.
                base::types::U32 const open  = position;
                base::types::U32       close = open + 1U;
                while (close < size && data[close] != '}') {
                    if (data[close] == '{') {
                        base::diagnostics::abort();
                    }
                    ++close;
                }
                if (close >= size) {
                    base::diagnostics::abort();
                }

                // Parse this field and validate the remaining tail.
                base::types::U32 spec_start = open + 1U;
                if (spec_start < close) {
                    if (data[spec_start] != ':') {
                        base::diagnostics::abort();
                    }
                    ++spec_start;
                }
                Formatter<base::traits::RemoveCvref<First>> formatter {};
                formatter.parse(base::collection::Span<const char>(
                    data + spec_start, close - spec_start));
                FormatValidator<Rest...>::run(data, size, close + 1U);
                return;
            }
            if (value == '}') {
                if (position + 1U < size && data[position + 1U] == '}') {
                    position += 2U;
                    continue;
                }
                base::diagnostics::abort();
            }
            ++position;
        }
        base::diagnostics::abort();
    }
};

/**
 * @brief   Position of the next runtime format field to process.
 */
struct FormatCursor {
    const char      *data;      ///< Format literal start.
    base::types::U32 size;      ///< Format literal character count.
    base::types::U32 position;  ///< Next character to scan.
};

/**
 * @brief           Writes one argument field and the literal text before it.
 *
 * @tparam          Arg Argument type.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in, out]  cursor  Runtime scan position.
 * @param[in]       arg     Argument to format.
 *
 * @return          True when every byte was accepted.
 */
template<typename Arg>
inline bool format_argument(base::io::OutputStream &out,
                            FormatCursor           &cursor,
                            Arg                   &&arg) noexcept
{
    using Value = base::traits::RemoveCvref<Arg>;

    // Scan literal text and escaped braces until the next field.
    while (cursor.position < cursor.size) {
        char const value = cursor.data[cursor.position];
        if (value == '{') {
            if (cursor.position + 1U < cursor.size
                && cursor.data[cursor.position + 1U] == '{') {
                if (! write_char(out, '{')) {
                    return false;
                }
                cursor.position += 2U;
                continue;
            }

            // Parse the field and write the argument.
            base::types::U32 const open  = cursor.position;
            base::types::U32       close = open + 1U;
            while (close < cursor.size && cursor.data[close] != '}') {
                ++close;
            }
            base::types::U32 spec_start = open + 1U;
            if (spec_start < close) {
                ++spec_start;
            }
            Formatter<Value> formatter {};
            formatter.parse(base::collection::Span<const char>(
                cursor.data + spec_start, close - spec_start));
            cursor.position = close + 1U;
            return formatter.write(out, arg);
        }
        if (value == '}') {
            if (! write_char(out, '}')) {
                return false;
            }
            cursor.position += 2U;
            continue;
        }

        // Copy a literal run up to the next brace.
        base::types::U32 const start = cursor.position;
        while (cursor.position < cursor.size) {
            char const current = cursor.data[cursor.position];
            if (current == '{' || current == '}') {
                break;
            }
            ++cursor.position;
        }
        if (! write_bytes(out, cursor.data + start, cursor.position - start)) {
            return false;
        }
    }
    base::diagnostics::abort();
}

/**
 * @brief           Writes the literal text after the last argument field.
 *
 * @param[in, out]  out     Destination stream.
 * @param[in, out]  cursor  Runtime scan position.
 *
 * @return          True when every byte was accepted.
 */
inline bool format_tail(base::io::OutputStream &out,
                        FormatCursor           &cursor) noexcept
{
    // Copy literal text and escaped braces until the end.
    while (cursor.position < cursor.size) {
        char const value = cursor.data[cursor.position];
        if (value == '{') {
            if (cursor.position + 1U < cursor.size
                && cursor.data[cursor.position + 1U] == '{') {
                if (! write_char(out, '{')) {
                    return false;
                }
                cursor.position += 2U;
                continue;
            }
            base::diagnostics::abort();
        }
        if (value == '}') {
            if (cursor.position + 1U < cursor.size
                && cursor.data[cursor.position + 1U] == '}') {
                if (! write_char(out, '}')) {
                    return false;
                }
                cursor.position += 2U;
                continue;
            }
            base::diagnostics::abort();
        }

        // Copy a literal run up to the next brace.
        base::types::U32 const start = cursor.position;
        while (cursor.position < cursor.size) {
            char const current = cursor.data[cursor.position];
            if (current == '{' || current == '}') {
                break;
            }
            ++cursor.position;
        }
        if (! write_bytes(out, cursor.data + start, cursor.position - start)) {
            return false;
        }
    }
    return true;
}

} // namespace detail

/** @brief Validates and stores the format literal. */
template<typename... Args>
    requires((! base::traits::IsVoid<base::traits::RemoveCvref<Args>>) && ...)
template<base::types::U32 Size>
consteval FormatString<Args...>::FormatString(const char (&text)[Size]) noexcept
    : m_data(text), m_size(static_cast<base::types::U32>(Size - 1U))
{
    // Validate every field against the argument pack.
    detail::FormatValidator<Args...>::run(text, m_size, 0U);
}

/** @brief Returns the validated format literal. */
template<typename... Args>
    requires((! base::traits::IsVoid<base::traits::RemoveCvref<Args>>) && ...)
constexpr const char *FormatString<Args...>::data() const noexcept
{
    return m_data;
}

/** @brief Returns the format literal character count. */
template<typename... Args>
    requires((! base::traits::IsVoid<base::traits::RemoveCvref<Args>>) && ...)
constexpr base::types::U32 FormatString<Args...>::size() const noexcept
{
    return m_size;
}

/** @brief Formats every argument and appends the trailing literal. */
template<typename... Args>
bool format_to(
    base::io::OutputStream                                          &out,
    FormatString<typename base::traits::TypeIdentity<Args>::Type...> fmt,
    Args &&...args) noexcept
{
    detail::FormatCursor cursor {fmt.data(), fmt.size(), 0U};
    bool                 ok = true;

    // Format each argument with its preceding literal.
    ((ok
      = ok && detail::format_argument(out, cursor, static_cast<Args &&>(args))),
     ...);

    // Append the literal text after the last field.
    if (ok) {
        ok = detail::format_tail(out, cursor);
    }
    return ok;
}

} // namespace base::format
