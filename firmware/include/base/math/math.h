#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::math {

/**
 * @brief   Whether `T` is a fixed-width signed integer type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept SignedInteger
    = base::traits::IsSame<base::traits::RemoveCv<T>, base::types::S8>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::S16>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::S32>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::S64>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::IntPtr>;

/**
 * @brief   Whether `T` is a fixed-width unsigned integer type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept UnsignedInteger
    = base::traits::IsSame<base::traits::RemoveCv<T>, base::types::U8>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::U16>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::U32>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::U64>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::UintPtr>;

/**
 * @brief   Whether `T` is a fixed-width integer type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept Integer = SignedInteger<T> || UnsignedInteger<T>;

/**
 * @brief   Whether `T` is a scalar arithmetic type supported by this module.
 *
 * @note    `F64`, `bool`, character types and enumerations are excluded.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept Scalar
    = Integer<T>
      || base::traits::IsSame<base::traits::RemoveCv<T>, base::types::F32>;

/**
 * @brief   Whether `T` is an integer that fits in a 64-bit widening step.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept ScaledInteger = Integer<T> && (sizeof(T) <= sizeof(base::types::U32));

namespace detail {

/**
 * @brief   Selects the unsigned integer type of the same width as `T`.
 *
 * @tparam  T Integer type to map.
 */
template<typename T>
using UnsignedOf = base::traits::Conditional<
    UnsignedInteger<T>,
    T,
    base::traits::Conditional<
        base::traits::IsSame<T, base::types::S8>,
        base::types::U8,
        base::traits::Conditional<
            base::traits::IsSame<T, base::types::S16>,
            base::types::U16,
            base::traits::Conditional<
                base::traits::IsSame<T, base::types::S32>,
                base::types::U32,
                base::traits::Conditional<
                    base::traits::IsSame<T, base::types::S64>,
                    base::types::U64,
                    base::types::UintPtr>>>>>;

} // namespace detail

/**
 * @brief       Returns the smallest of two or more values.
 *
 * @note        At least two arguments are required and all arguments must have
 *              the same type as `T`; ties keep the earliest argument.
 *              Floating-point arguments must not be NaN.
 *
 * @tparam      T Scalar argument and result type.
 * @tparam      Rest Additional argument types, each equal to `T`.
 *
 * @param[in]   first   First value to compare.
 * @param[in]   rest    Additional values to compare, one or more.
 *
 * @return      The smallest argument.
 */
template<typename T, typename... Rest>
    requires Scalar<T> && (sizeof...(Rest) > 0)
             && (base::traits::IsSame<T, Rest> && ...)
[[nodiscard]] constexpr T min(T first, Rest... rest) noexcept;

/**
 * @brief       Returns the largest of two or more values.
 *
 * @note        At least two arguments are required and all arguments must have
 *              the same type as `T`; ties keep the earliest argument.
 *              Floating-point arguments must not be NaN.
 *
 * @tparam      T Scalar argument and result type.
 * @tparam      Rest Additional argument types, each equal to `T`.
 *
 * @param[in]   first   First value to compare.
 * @param[in]   rest    Additional values to compare, one or more.
 *
 * @return      The largest argument.
 */
template<typename T, typename... Rest>
    requires Scalar<T> && (sizeof...(Rest) > 0)
             && (base::traits::IsSame<T, Rest> && ...)
[[nodiscard]] constexpr T max(T first, Rest... rest) noexcept;

/**
 * @brief       Limits a value to a closed range.
 *
 * @note        `low <= high` is required. Floating-point arguments must not be
 *              NaN.
 *
 * @tparam      T Scalar value type.
 *
 * @param[in]   value   Value to limit.
 * @param[in]   low     Lower bound of the range.
 * @param[in]   high    Upper bound of the range.
 *
 * @return      `value` limited to `[low, high]`.
 */
template<typename T>
    requires Scalar<T>
[[nodiscard]] constexpr T clamp(T value, T low, T high) noexcept;

/**
 * @brief       Returns the unsigned magnitude of the difference of two
 *              integers.
 *
 * @note        Both operands must have the same type. The result covers the
 *              full range of the operand type without signed overflow.
 *
 * @tparam      T Signed or unsigned integer operand type.
 *
 * @param[in]   lhs First value.
 * @param[in]   rhs Second value.
 *
 * @return      `|lhs - rhs|` as the same-width unsigned type.
 */
template<typename T>
    requires Integer<T>
[[nodiscard]] constexpr detail::UnsignedOf<T> abs_diff(T lhs, T rhs) noexcept;

/**
 * @brief       Returns the absolute value of a float.
 *
 * @param[in]   value   Value to take the magnitude of.
 *
 * @return      Absolute value; NaN passes through as NaN.
 */
[[nodiscard]] constexpr base::types::F32 abs(base::types::F32 value) noexcept;

/**
 * @brief       Moves a value toward a target by at most one step.
 *
 * @note        `max_step` must be non-negative. Floating-point arguments must
 *              be finite.
 *
 * @tparam      T Scalar value type.
 *
 * @param[in]   current     Current value.
 * @param[in]   target      Target value.
 * @param[in]   max_step    Maximum distance to move toward `target`.
 *
 * @return      `target` when within `max_step`, otherwise `current` moved by
 *              `max_step` toward `target`.
 */
template<typename T>
    requires Scalar<T>
[[nodiscard]] constexpr T
    step_towards(T current, T target, T max_step) noexcept;

/**
 * @brief       Divides two integers and rounds to the nearest integer.
 *
 * @note        `denominator` must be positive and the rounded quotient must fit
 *              `T`. Ties round away from zero.
 *
 * @tparam      T Integer type of the quotient.
 *
 * @param[in]   numerator   Dividend.
 * @param[in]   denominator Positive divisor.
 *
 * @return      Rounded quotient.
 */
template<typename T>
    requires ScaledInteger<T>
[[nodiscard]] constexpr T div_round(T numerator, T denominator) noexcept;

/**
 * @brief       Multiplies two integers, divides by a third and rounds.
 *
 * @note        The product is formed in a 64-bit unsigned magnitude before
 *              division. `divisor` must be positive and the rounded result must
 *              fit `T`. Ties round away from zero.
 *
 * @tparam      T Integer type of operands and result, up to 32 bits.
 *
 * @param[in]   lhs     First factor.
 * @param[in]   rhs     Second factor.
 * @param[in]   divisor Positive divisor.
 *
 * @return      Rounded `lhs * rhs / divisor`.
 */
template<typename T>
    requires ScaledInteger<T>
[[nodiscard]] constexpr T mul_div_round(T lhs, T rhs, T divisor) noexcept;

/**
 * @brief       Multiplies two integers and rounds after a right shift.
 *
 * @note        The product is formed in a 64-bit unsigned magnitude before
 *              shifting. `shift` must be in `[1, 31]` and the rounded result
 *              must fit `T`. Ties round away from zero.
 *
 * @tparam      T Integer type of operands and result, up to 32 bits.
 *
 * @param[in]   value   Value to scale.
 * @param[in]   factor  Multiplicative factor.
 * @param[in]   shift   Number of fractional bits to remove.
 *
 * @return      Rounded `value * factor / 2^shift`.
 */
template<typename T>
    requires ScaledInteger<T>
[[nodiscard]] constexpr T
    mul_shift_round(T value, T factor, base::types::U8 shift) noexcept;

/**
 * @brief       Scales an integer by a Q8 fixed-point factor.
 *
 * @note        Equivalent to `mul_shift_round(value, factor, 8)`; the rounded
 *              result must fit `T`.
 *
 * @tparam      T Integer type of the value and result, up to 32 bits.
 *
 * @param[in]   value   Integer value to scale.
 * @param[in]   factor  Q8 factor with eight fractional bits.
 *
 * @return      Rounded `value * factor / 256`.
 */
template<typename T>
    requires ScaledInteger<T>
[[nodiscard]] constexpr T mul_q8(T value, T factor) noexcept;

/**
 * @brief       Scales an integer by a Q16 fixed-point factor.
 *
 * @note        Equivalent to `mul_shift_round(value, factor, 16)`; the rounded
 *              result must fit `T`.
 *
 * @tparam      T Integer type of the value and result, up to 32 bits.
 *
 * @param[in]   value   Integer value to scale.
 * @param[in]   factor  Q16 factor with sixteen fractional bits.
 *
 * @return      Rounded `value * factor / 65536`.
 */
template<typename T>
    requires ScaledInteger<T>
[[nodiscard]] constexpr T mul_q16(T value, T factor) noexcept;

/**
 * @brief   Returns a quiet float NaN.
 *
 * @return  Quiet IEEE binary32 NaN.
 */
[[nodiscard]] constexpr base::types::F32 quiet_nan() noexcept;

/**
 * @brief       Reports whether a float is NaN.
 *
 * @param[in]   value   Value to test.
 *
 * @return      True for a NaN, false otherwise.
 */
[[nodiscard]] constexpr bool is_nan(base::types::F32 value) noexcept;

/**
 * @brief       Rounds a float to the nearest signed integer.
 *
 * @note        `value` must be finite and the rounded result must fit `T`. Ties
 *              round away from zero.
 *
 * @tparam      T Signed integer result type.
 *
 * @param[in]   value   Value to round.
 *
 * @return      Nearest integer value as `T`.
 */
template<typename T>
    requires SignedInteger<T>
[[nodiscard]] constexpr T round_to_integer(base::types::F32 value) noexcept;

/**
 * @brief       Computes the exponential of a float without a math library.
 *
 * @note        Uses a reduced-range polynomial. In the normal binary32 range
 *              the relative error is below 1e-6. NaN returns NaN, values above
 *              the normal range return positive infinity and values below the
 *              normal range return zero.
 *
 * @param[in]   value   Exponent.
 *
 * @return      `e^value`.
 */
[[nodiscard]] constexpr base::types::F32 exp(base::types::F32 value) noexcept;

} // namespace base::math

#include <base/math/math.hpp>
