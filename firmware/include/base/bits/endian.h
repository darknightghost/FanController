#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::bits {

namespace detail {

/**
 * @brief   Whether `T` has an underlying integer selected by `UnderlyingType`.
 *
 * @tparam  T Candidate value type.
 */
template<typename T>
concept HasUnderlyingType = requires {
    typename base::traits::UnderlyingType<base::traits::RemoveCv<T>>;
};

/**
 * @brief   Whether `T` is a non-bool 1/2/4/8-byte integral value.
 *
 * @tparam  T Candidate value type.
 */
template<typename T>
concept IntegralEndianValue
    = base::traits::IsIntegral<T>
      && ! base::traits::IsSame<base::traits::RemoveCv<T>, bool>
      && (sizeof(base::traits::RemoveCv<T>) == 1
          || sizeof(base::traits::RemoveCv<T>) == 2
          || sizeof(base::traits::RemoveCv<T>) == 4
          || sizeof(base::traits::RemoveCv<T>) == 8);

/**
 * @brief   Whether `T` is a trivially copyable value whose selected
 *          underlying integer is a non-bool 1/2/4/8-byte integral.
 *
 * @note    Covers enumerations and `base::misc::Flags` flag sets whose
 *          underlying integer type is selected by `UnderlyingType`.
 *
 * @tparam  T Candidate value type.
 */
template<typename T>
concept UnderlyingEndianValue
    = HasUnderlyingType<T>
      && base::traits::IsTriviallyCopyable<base::traits::RemoveCv<T>>
      && ! base::traits::IsSame<
          base::traits::UnderlyingType<base::traits::RemoveCv<T>>,
          bool>
      && sizeof(base::traits::RemoveCv<T>)
             == sizeof(base::traits::UnderlyingType<base::traits::RemoveCv<T>>)
      && (sizeof(base::traits::RemoveCv<T>) == 1
          || sizeof(base::traits::RemoveCv<T>) == 2
          || sizeof(base::traits::RemoveCv<T>) == 4
          || sizeof(base::traits::RemoveCv<T>) == 8);

} // namespace detail

/**
 * @brief   Whether `T` is a value type supported by the endian helpers.
 *
 * @note    Accepted values are non-bool integrals and enumeration or flag-set
 *          values whose underlying type is a non-bool integral, one, two,
 *          four or eight bytes wide. `bool` and bool-underlying types are
 *          excluded because their object representation is not a 1/2/4/8-byte
 *          integer representation; enumerations and flag sets keep their type
 *          through the conversion.
 *
 * @tparam  T Candidate value type.
 */
template<typename T>
concept EndianValue
    = detail::IntegralEndianValue<T> || detail::UnderlyingEndianValue<T>;

/**
 * @brief       Converts a native-order value to little-endian representation.
 *
 * @note        The native byte order is the compiled target's byte order,
 *              selected at compile time from `__BYTE_ORDER__`; the destination
 *              order is the explicit little-endian protocol/storage/register
 *              representation, never the native order. On a little-endian
 *              target the value is returned unchanged; on a big-endian target
 *              it is byte-swapped. The function is `constexpr` and emits no
 *              library call or runtime branch.
 *
 * @tparam      T Integer, enumeration or flag-set value type, one of 1, 2, 4
 *              or 8 bytes.
 *
 * @param[in]   value   Native-order value.
 *
 * @return      Native-order value whose object bytes encode `value`
 *              little-endian.
 */
template<typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T to_little_endian(T value) noexcept;

/**
 * @brief       Converts a native-order value to big-endian representation.
 *
 * @note        The native byte order is the compiled target's byte order,
 *              selected at compile time from `__BYTE_ORDER__`; the destination
 *              order is the explicit big-endian protocol/storage/register
 *              representation, never the native order. On a big-endian target
 *              the value is returned unchanged; on a little-endian target it
 *              is byte-swapped. The function is `constexpr` and emits no
 *              library call or runtime branch.
 *
 * @tparam      T Integer, enumeration or flag-set value type, one of 1, 2, 4
 *              or 8 bytes.
 *
 * @param[in]   value   Native-order value.
 *
 * @return      Native-order value whose object bytes encode `value`
 *              big-endian.
 */
template<typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T to_big_endian(T value) noexcept;

/**
 * @brief       Converts a little-endian representation to a native value.
 *
 * @note        The source is an explicit little-endian
 *              protocol/storage/register representation; the result is in the
 *              compiled target's native byte order, selected at compile time
 *              from `__BYTE_ORDER__`. On a little-endian target the value is
 *              returned unchanged; on a big-endian target it is byte-swapped.
 *              The function is `constexpr` and emits no library call or
 *              runtime branch.
 *
 * @tparam      T Integer, enumeration or flag-set value type, one of 1, 2, 4
 *              or 8 bytes.
 *
 * @param[in]   value   Little-endian representation held in a value of the
 *                      same type.
 *
 * @return      Native-order value.
 */
template<typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T from_little_endian(T value) noexcept;

/**
 * @brief       Converts a big-endian representation to a native value.
 *
 * @note        The source is an explicit big-endian
 *              protocol/storage/register representation; the result is in the
 *              compiled target's native byte order, selected at compile time
 *              from `__BYTE_ORDER__`. On a big-endian target the value is
 *              returned unchanged; on a little-endian target it is
 *              byte-swapped. The function is `constexpr` and emits no library
 *              call or runtime branch.
 *
 * @tparam      T Integer, enumeration or flag-set value type, one of 1, 2, 4
 *              or 8 bytes.
 *
 * @param[in]   value   Big-endian representation held in a value of the same
 *                      type.
 *
 * @return      Native-order value.
 */
template<typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T from_big_endian(T value) noexcept;

} // namespace base::bits

#include <base/bits/endian.hpp>
