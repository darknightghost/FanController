#pragma once

#include <base/bits/endian.h> // NOLINT(misc-header-include-cycle)

namespace base::bits::detail {

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
inline constexpr bool NATIVE_IS_LITTLE_ENDIAN = true;   ///< Native is LE.
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
inline constexpr bool NATIVE_IS_LITTLE_ENDIAN = false;  ///< Native is BE.
#else
    #error "unsupported target byte order"
#endif

/**
 * @brief   Selects the unsigned integer type of one byte width.
 *
 * @tparam  Width Width in bytes; 1, 2, 4 or 8.
 */
template<base::types::Size Width>
struct UnsignedOfSize;

/** @brief One-byte unsigned type. */
template<>
struct UnsignedOfSize<1> {
    using Type = base::types::U8;   ///< One-byte unsigned integer.
};

/** @brief Two-byte unsigned type. */
template<>
struct UnsignedOfSize<2> {
    using Type = base::types::U16;  ///< Two-byte unsigned integer.
};

/** @brief Four-byte unsigned type. */
template<>
struct UnsignedOfSize<4> {
    using Type = base::types::U32;  ///< Four-byte unsigned integer.
};

/** @brief Eight-byte unsigned type. */
template<>
struct UnsignedOfSize<8> {
    using Type = base::types::U64;  ///< Eight-byte unsigned integer.
};

/** @brief Reverses the bytes of one supported value. */
template<typename T>
    requires EndianValue<T>
constexpr T byte_swap(T value) noexcept
{
    using U = typename UnsignedOfSize<sizeof(T)>::Type;
    if constexpr (sizeof(T) == 1) {
        return value;
    } else {
        const U raw = __builtin_bit_cast(U, value);
        if constexpr (sizeof(T) == 2) {
            const U result = __builtin_bswap16(raw);
            return __builtin_bit_cast(T, result);
        } else if constexpr (sizeof(T) == 4) {
            const U result = __builtin_bswap32(raw);
            return __builtin_bit_cast(T, result);
        } else {
            const U result = __builtin_bswap64(raw);
            return __builtin_bit_cast(T, result);
        }
    }
}

} // namespace base::bits::detail

namespace base::bits {

/** @brief Converts a native-order integer to little-endian representation. */
template<typename T>
    requires EndianValue<T>
constexpr T to_little_endian(T value) noexcept
{
    if constexpr (detail::NATIVE_IS_LITTLE_ENDIAN) {
        return value;
    } else {
        return detail::byte_swap(value);
    }
}

/** @brief Converts a native-order integer to big-endian representation. */
template<typename T>
    requires EndianValue<T>
constexpr T to_big_endian(T value) noexcept
{
    if constexpr (detail::NATIVE_IS_LITTLE_ENDIAN) {
        return detail::byte_swap(value);
    } else {
        return value;
    }
}

/** @brief Converts a little-endian representation to a native integer. */
template<typename T>
    requires EndianValue<T>
constexpr T from_little_endian(T value) noexcept
{
    if constexpr (detail::NATIVE_IS_LITTLE_ENDIAN) {
        return value;
    } else {
        return detail::byte_swap(value);
    }
}

/** @brief Converts a big-endian representation to a native integer. */
template<typename T>
    requires EndianValue<T>
constexpr T from_big_endian(T value) noexcept
{
    if constexpr (detail::NATIVE_IS_LITTLE_ENDIAN) {
        return detail::byte_swap(value);
    } else {
        return value;
    }
}

} // namespace base::bits
