#pragma once

#include <base/types/types.h> // NOLINT(misc-header-include-cycle)

namespace base::types {

/** @brief Bitwise OR of two bytes. */
constexpr Byte operator|(Byte lhs, Byte rhs) noexcept
{
    return static_cast<Byte>(static_cast<unsigned char>(lhs)
                             | static_cast<unsigned char>(rhs));
}

/** @brief Bitwise AND of two bytes. */
constexpr Byte operator&(Byte lhs, Byte rhs) noexcept
{
    return static_cast<Byte>(static_cast<unsigned char>(lhs)
                             & static_cast<unsigned char>(rhs));
}

/** @brief Bitwise XOR of two bytes. */
constexpr Byte operator^(Byte lhs, Byte rhs) noexcept
{
    return static_cast<Byte>(static_cast<unsigned char>(lhs)
                             ^ static_cast<unsigned char>(rhs));
}

/** @brief Bitwise complement of a byte. */
constexpr Byte operator~(Byte value) noexcept
{
    return static_cast<Byte>(~static_cast<unsigned char>(value));
}

/** @brief Shifts a byte left. */
constexpr Byte operator<<(Byte value, U32 shift) noexcept
{
    return static_cast<Byte>(static_cast<unsigned char>(value) << shift);
}

/** @brief Shifts a byte right. */
constexpr Byte operator>>(Byte value, U32 shift) noexcept
{
    return static_cast<Byte>(static_cast<unsigned char>(value) >> shift);
}

/** @brief Bitwise OR assignment of one byte into another. */
constexpr Byte &operator|=(Byte &lhs, Byte rhs) noexcept
{
    lhs = lhs | rhs;
    return lhs;
}

/** @brief Bitwise AND assignment of one byte into another. */
constexpr Byte &operator&=(Byte &lhs, Byte rhs) noexcept
{
    lhs = lhs & rhs;
    return lhs;
}

/** @brief Bitwise XOR assignment of one byte into another. */
constexpr Byte &operator^=(Byte &lhs, Byte rhs) noexcept
{
    lhs = lhs ^ rhs;
    return lhs;
}

/** @brief Left-shift assignment of a byte. */
constexpr Byte &operator<<=(Byte &value, U32 shift) noexcept
{
    value = value << shift;
    return value;
}

/** @brief Right-shift assignment of a byte. */
constexpr Byte &operator>>=(Byte &value, U32 shift) noexcept
{
    value = value >> shift;
    return value;
}

/** @brief Converts a byte to an integer type. */
template<typename To>
    requires base::traits::IsIntegral<To>
constexpr To to_integer(Byte value) noexcept
{
    return static_cast<To>(static_cast<unsigned char>(value));
}

} // namespace base::types
