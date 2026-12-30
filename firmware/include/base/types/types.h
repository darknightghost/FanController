#pragma once

#include <base/traits/type_traits.h>

namespace base::types {

using U8      = __UINT8_TYPE__;     ///< 8-bit unsigned integer.
using U16     = __UINT16_TYPE__;    ///< 16-bit unsigned integer.
using U32     = __UINT32_TYPE__;    ///< 32-bit unsigned integer.
using U64     = __UINT64_TYPE__;    ///< 64-bit unsigned integer.
using S8      = __INT8_TYPE__;      ///< 8-bit signed integer.
using S16     = __INT16_TYPE__;     ///< 16-bit signed integer.
using S32     = __INT32_TYPE__;     ///< 32-bit signed integer.
using S64     = __INT64_TYPE__;     ///< 64-bit signed integer.
using UintPtr = __UINTPTR_TYPE__;   ///< Pointer-sized unsigned integer.
using IntPtr  = __INTPTR_TYPE__;    ///< Pointer-sized signed integer.
using F32     = float;              ///< IEEE binary32 floating point.
using F64     = double;             ///< IEEE binary64 floating point.

static_assert(sizeof(F32) == 4, "F32 must be 32 bits");
static_assert(sizeof(F64) == 8, "F64 must be 64 bits");

/**
 * @brief   A distinct byte type, the `std::byte` equivalent; bitwise and shift
 *          operations only.
 */
enum class Byte : unsigned char {};

/**
 * @brief       Bitwise OR of two bytes.
 *
 * @param[in]   lhs Left byte.
 * @param[in]   rhs Right byte.
 *
 * @return      The byte containing the bitwise OR.
 */
constexpr Byte operator|(Byte lhs, Byte rhs) noexcept;

/**
 * @brief       Bitwise AND of two bytes.
 *
 * @param[in]   lhs Left byte.
 * @param[in]   rhs Right byte.
 *
 * @return      The byte containing the bitwise AND.
 */
constexpr Byte operator&(Byte lhs, Byte rhs) noexcept;

/**
 * @brief       Bitwise XOR of two bytes.
 *
 * @param[in]   lhs Left byte.
 * @param[in]   rhs Right byte.
 *
 * @return      The byte containing the bitwise XOR.
 */
constexpr Byte operator^(Byte lhs, Byte rhs) noexcept;

/**
 * @brief       Bitwise complement of a byte.
 *
 * @param[in]   value   Byte to complement.
 *
 * @return      The complemented byte.
 */
constexpr Byte operator~(Byte value) noexcept;

/**
 * @brief       Shifts a byte left.
 *
 * @param[in]   value   Byte to shift.
 * @param[in]   shift   Shift count in bits.
 *
 * @return      The shifted byte.
 */
constexpr Byte operator<<(Byte value, U32 shift) noexcept;

/**
 * @brief       Shifts a byte right.
 *
 * @param[in]   value   Byte to shift.
 * @param[in]   shift   Shift count in bits.
 *
 * @return      The shifted byte.
 */
constexpr Byte operator>>(Byte value, U32 shift) noexcept;

/**
 * @brief           Bitwise OR assignment of one byte into another.
 *
 * @param[in, out]  lhs Target byte.
 * @param[in]       rhs Byte to OR in.
 *
 * @return          A reference to `lhs`.
 */
constexpr Byte &operator|=(Byte &lhs, Byte rhs) noexcept;

/**
 * @brief           Bitwise AND assignment of one byte into another.
 *
 * @param[in, out]  lhs Target byte.
 * @param[in]       rhs Byte to AND in.
 *
 * @return          A reference to `lhs`.
 */
constexpr Byte &operator&=(Byte &lhs, Byte rhs) noexcept;

/**
 * @brief           Bitwise XOR assignment of one byte into another.
 *
 * @param[in, out]  lhs Target byte.
 * @param[in]       rhs Byte to XOR in.
 *
 * @return          A reference to `lhs`.
 */
constexpr Byte &operator^=(Byte &lhs, Byte rhs) noexcept;

/**
 * @brief           Left-shift assignment of a byte.
 *
 * @param[in, out]  value   Byte to shift.
 * @param[in]       shift   Shift count in bits.
 *
 * @return          A reference to `value`.
 */
constexpr Byte &operator<<=(Byte &value, U32 shift) noexcept;

/**
 * @brief           Right-shift assignment of a byte.
 *
 * @param[in, out]  value   Byte to shift.
 * @param[in]       shift   Shift count in bits.
 *
 * @return          A reference to `value`.
 */
constexpr Byte &operator>>=(Byte &value, U32 shift) noexcept;

/**
 * @brief       Converts a byte to an integer type.
 *
 * @tparam      To Destination integer type.
 *
 * @param[in]   value   Byte to convert.
 *
 * @return      The byte value converted to `To`.
 */
template<typename To>
    requires base::traits::IsIntegral<To>
constexpr To to_integer(Byte value) noexcept;

using Size = UintPtr;   ///< Bytes or elements; a plain alias like `size_t`.

} // namespace base::types

#include <base/types/types.hpp>
