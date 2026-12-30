#pragma once

#include <base/math/math.h> // NOLINT(misc-header-include-cycle)

namespace base::math {

namespace detail {

/**
 * @brief       Returns the unsigned magnitude of an integer.
 *
 * @tparam      T Integer type of the value.
 *
 * @param[in]   value   Integer to measure.
 *
 * @return      Unsigned 64-bit magnitude of `value`.
 */
template<Integer T>
constexpr base::types::U64 magnitude(T value) noexcept
{
    if constexpr (SignedInteger<T>) {
        if (value < 0) {
            return base::types::U64 {0} - static_cast<base::types::U64>(value);
        }
    }
    return static_cast<base::types::U64>(value);
}

/**
 * @brief       Reports whether an integer is negative.
 *
 * @tparam      T Integer type of the value.
 *
 * @param[in]   value   Value to inspect.
 *
 * @return      True for a negative value; always false for unsigned types.
 */
template<Integer T>
constexpr bool is_negative(T value) noexcept
{
    if constexpr (SignedInteger<T>) {
        return value < 0;
    } else {
        static_cast<void>(value);
        return false;
    }
}

/**
 * @brief       Reconstructs a signed or unsigned integer from its magnitude.
 *
 * @tparam      T Integer result type.
 *
 * @param[in]   magnitude_value Unsigned magnitude of the result.
 * @param[in]   negative        Whether the result is negative.
 *
 * @return      Value of type `T` with the requested magnitude and sign.
 */
template<Integer T>
constexpr T from_magnitude(base::types::U64 magnitude_value,
                           bool             negative) noexcept
{
    const base::types::U64 bits
        = negative ? base::types::U64 {0} - magnitude_value : magnitude_value;
    return static_cast<T>(bits);
}

} // namespace detail

/** @brief Returns the smallest of two or more values. */
template<typename T, typename... Rest>
    requires Scalar<T> && (sizeof...(Rest) > 0)
             && (base::traits::IsSame<T, Rest> && ...)
constexpr T min(T first, Rest... rest) noexcept
{
    ((first = rest < first ? rest : first), ...);
    return first;
}

/** @brief Returns the largest of two or more values. */
template<typename T, typename... Rest>
    requires Scalar<T> && (sizeof...(Rest) > 0)
             && (base::traits::IsSame<T, Rest> && ...)
constexpr T max(T first, Rest... rest) noexcept
{
    ((first = rest > first ? rest : first), ...);
    return first;
}

/** @brief Limits a value to a closed range. */
template<typename T>
    requires Scalar<T>
constexpr T clamp(T value, T low, T high) noexcept
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

/** @brief Returns the unsigned magnitude of the difference of two integers. */
template<typename T>
    requires Integer<T>
constexpr detail::UnsignedOf<T> abs_diff(T lhs, T rhs) noexcept
{
    using Unsigned = detail::UnsignedOf<T>;

    if (lhs >= rhs) {
        return static_cast<Unsigned>(lhs) - static_cast<Unsigned>(rhs);
    }
    return static_cast<Unsigned>(rhs) - static_cast<Unsigned>(lhs);
}

/** @brief Returns the absolute value of a float. */
constexpr base::types::F32 abs(base::types::F32 value) noexcept
{
    return value < 0.0F ? -value : value;
}

/** @brief Moves a value toward a target by at most one step. */
template<typename T>
    requires Scalar<T>
constexpr T step_towards(T current, T target, T max_step) noexcept
{
    // Move upward without crossing the target.
    if (current < target) {
        if constexpr (Integer<T>) {
            using Unsigned = detail::UnsignedOf<T>;
            if (abs_diff(target, current) <= static_cast<Unsigned>(max_step)) {
                return target;
            }
        } else {
            if (target - current <= max_step) {
                return target;
            }
        }
        return current + max_step;
    }

    // Move downward without crossing the target.
    if (current > target) {
        if constexpr (Integer<T>) {
            using Unsigned = detail::UnsignedOf<T>;
            if (abs_diff(current, target) <= static_cast<Unsigned>(max_step)) {
                return target;
            }
        } else {
            if (current - target <= max_step) {
                return target;
            }
        }
        return current - max_step;
    }

    return current;
}

/** @brief Divides two integers and rounds to the nearest integer. */
template<typename T>
    requires ScaledInteger<T>
constexpr T div_round(T numerator, T denominator) noexcept
{
    return mul_div_round(numerator, static_cast<T>(1), denominator);
}

/** @brief Multiplies two integers, divides by a third and rounds. */
template<typename T>
    requires ScaledInteger<T>
constexpr T mul_div_round(T lhs, T rhs, T divisor) noexcept
{
    // Compute the rounded magnitude in 64 bits.
    const base::types::U64 lhs_magnitude     = detail::magnitude(lhs);
    const base::types::U64 rhs_magnitude     = detail::magnitude(rhs);
    const base::types::U64 divisor_magnitude = detail::magnitude(divisor);
    const base::types::U64 product           = lhs_magnitude * rhs_magnitude;
    const base::types::U64 quotient          = product / divisor_magnitude;
    const base::types::U64 remainder         = product % divisor_magnitude;
    const base::types::U64 rounded
        = remainder >= divisor_magnitude - remainder ? quotient + 1 : quotient;

    // Restore the product sign.
    const bool negative = detail::is_negative(lhs) != detail::is_negative(rhs);
    return detail::from_magnitude<T>(rounded, negative);
}

/** @brief Multiplies two integers and rounds after a right shift. */
template<typename T>
    requires ScaledInteger<T>
constexpr T mul_shift_round(T value, T factor, base::types::U8 shift) noexcept
{
    // Compute the rounded magnitude in 64 bits.
    const base::types::U32 shift_count = shift;
    const base::types::U64 product
        = detail::magnitude(value) * detail::magnitude(factor);
    const base::types::U64 quotient = product >> shift_count;
    const base::types::U64 mask
        = (base::types::U64 {1} << shift_count) - base::types::U64 {1};
    const base::types::U64 remainder = product & mask;
    const base::types::U64 half = base::types::U64 {1} << (shift_count - 1U);
    const base::types::U64 rounded
        = quotient
          + (remainder >= half ? base::types::U64 {1} : base::types::U64 {0});

    // Restore the product sign.
    const bool negative
        = detail::is_negative(value) != detail::is_negative(factor);
    return detail::from_magnitude<T>(rounded, negative);
}

/** @brief Scales an integer by a Q8 fixed-point factor. */
template<typename T>
    requires ScaledInteger<T>
constexpr T mul_q8(T value, T factor) noexcept
{
    return mul_shift_round(value, factor, base::types::U8 {8});
}

/** @brief Scales an integer by a Q16 fixed-point factor. */
template<typename T>
    requires ScaledInteger<T>
constexpr T mul_q16(T value, T factor) noexcept
{
    return mul_shift_round(value, factor, base::types::U8 {16});
}

/** @brief Returns a quiet float NaN. */
constexpr base::types::F32 quiet_nan() noexcept
{
    return __builtin_bit_cast(base::types::F32, 0x7FC00000U);
}

/** @brief Reports whether a float is NaN. */
constexpr bool is_nan(base::types::F32 value) noexcept
{
    return value != value;
}

/** @brief Rounds a float to the nearest signed integer. */
template<typename T>
    requires SignedInteger<T>
constexpr T round_to_integer(base::types::F32 value) noexcept
{
    // Truncate toward zero and measure the remaining fraction.
    const auto             truncated = static_cast<base::types::S64>(value);
    const base::types::F32 fraction
        = value - static_cast<base::types::F32>(truncated);

    // Round away from zero when the fraction reaches one half.
    base::types::S64 rounded = truncated;
    if (fraction >= 0.5F) {
        rounded = truncated + 1;
    } else if (fraction <= -0.5F) {
        rounded = truncated - 1;
    }
    return static_cast<T>(rounded);
}

/** @brief Computes the exponential of a float without a math library. */
constexpr base::types::F32 exp(base::types::F32 value) noexcept
{
    // Handle NaN and values outside the normal result range.
    if (value != value) {
        return value;
    }
    constexpr base::types::F32 max_input     = 88.722839F;
    constexpr base::types::F32 min_input     = -87.336544F;
    constexpr base::types::U32 infinity_bits = 0x7F800000U;
    if (value > max_input) {
        return __builtin_bit_cast(base::types::F32, infinity_bits);
    }
    if (value < min_input) {
        return 0.0F;
    }

    // Reduce to r = value - exponent * ln(2), |r| <= ln(2) / 2.
    // NOLINTNEXTLINE(modernize-use-std-numbers)
    constexpr base::types::F32 inv_ln2 = 1.4426950408889634F;
    // NOLINTNEXTLINE(modernize-use-std-numbers)
    constexpr base::types::F32 ln2_hi = 0.693145751953125F;
    constexpr base::types::F32 ln2_lo = 1.4286068203094172e-6F;
    const base::types::F32     scaled
        = (value * inv_ln2) + (value >= 0.0F ? 0.5F : -0.5F);
    const auto exponent = static_cast<base::types::S32>(scaled);
    if (exponent > 127) {
        return __builtin_bit_cast(base::types::F32, infinity_bits);
    }
    if (exponent < -126) {
        return 0.0F;
    }
    const auto             factor = static_cast<base::types::F32>(exponent);
    const base::types::F32 reduced
        = (value - (factor * ln2_hi)) - (factor * ln2_lo);

    // Evaluate exp(r) with a sixth-order Taylor polynomial.
    constexpr base::types::F32 c2         = 0.5F;
    constexpr base::types::F32 c3         = 1.0F / 6.0F;
    constexpr base::types::F32 c4         = 1.0F / 24.0F;
    constexpr base::types::F32 c5         = 1.0F / 120.0F;
    constexpr base::types::F32 c6         = 1.0F / 720.0F;
    base::types::F32           polynomial = c6;
    polynomial                            = c5 + (reduced * polynomial);
    polynomial                            = c4 + (reduced * polynomial);
    polynomial                            = c3 + (reduced * polynomial);
    polynomial                            = c2 + (reduced * polynomial);
    polynomial                            = 1.0F + (reduced * polynomial);
    polynomial                            = 1.0F + (reduced * polynomial);

    // Scale by 2^exponent through the IEEE binary32 exponent field.
    const base::types::U32 scale_bits
        = static_cast<base::types::U32>(exponent + 127) << 23U;
    const auto scale = __builtin_bit_cast(base::types::F32, scale_bits);
    return scale * polynomial;
}

} // namespace base::math
