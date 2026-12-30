#pragma once

#include <base/chrono/chrono.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>

namespace base::chrono {

namespace detail {

/**
 * @brief       Adds two integral counts modulo 2^N.
 *
 * @tparam      Rep Integral count type.
 *
 * @param[in]   lhs Left count.
 * @param[in]   rhs Right count.
 *
 * @return      Wrapped sum.
 */
template<typename Rep>
constexpr Rep add_wrapped(Rep lhs, Rep rhs) noexcept
{
    return static_cast<Rep>(static_cast<unsigned long long>(lhs)
                            + static_cast<unsigned long long>(rhs));
}

/**
 * @brief       Subtracts two integral counts modulo 2^N.
 *
 * @tparam      Rep Integral count type.
 *
 * @param[in]   lhs Left count.
 * @param[in]   rhs Right count.
 *
 * @return      Wrapped difference.
 */
template<typename Rep>
constexpr Rep sub_wrapped(Rep lhs, Rep rhs) noexcept
{
    return static_cast<Rep>(static_cast<unsigned long long>(lhs)
                            - static_cast<unsigned long long>(rhs));
}

/**
 * @brief       Negates an integral count modulo 2^N.
 *
 * @tparam      Rep Integral count type.
 *
 * @param[in]   value   Count to negate.
 *
 * @return      Wrapped negation.
 */
template<typename Rep>
constexpr Rep neg_wrapped(Rep value) noexcept
{
    return static_cast<Rep>(0ULL - static_cast<unsigned long long>(value));
}

/**
 * @brief       Multiplies two integral counts modulo 2^N.
 *
 * @tparam      Rep Integral count type.
 *
 * @param[in]   value   Count to scale.
 * @param[in]   factor  Scale factor.
 *
 * @return      Wrapped product.
 */
template<typename Rep>
constexpr Rep mul_wrapped(Rep value, Rep factor) noexcept
{
    return static_cast<Rep>(static_cast<unsigned long long>(value)
                            * static_cast<unsigned long long>(factor));
}

/**
 * @brief       Divides an integral count, trapping on a zero divisor.
 *
 * @tparam      Rep Integral count type.
 *
 * @param[in]   value   Count to divide.
 * @param[in]   divisor Nonzero divisor.
 *
 * @return      Quotient, with negation wrapped for signed minimum values.
 */
template<typename Rep>
constexpr Rep div_checked(Rep value, Rep divisor) noexcept
{
    // Reject a zero divisor.
    if (divisor == static_cast<Rep>(0)) {
        base::diagnostics::abort();
    }

    // Negate through wrapped arithmetic so the minimum value cannot overflow.
    if constexpr (static_cast<Rep>(-1) < static_cast<Rep>(0)) {
        if (divisor == static_cast<Rep>(-1)) {
            return neg_wrapped(value);
        }
    }
    return static_cast<Rep>(value / divisor);
}

/** @brief Extracts the count and period types of a `Duration`. */
template<typename DurationType>
struct DurationTraits;

/** @brief Extracts the count and period types of a `Duration`. */
template<typename Rep, typename Period>
struct DurationTraits<Duration<Rep, Period>> {
    using RepType    = Rep;     ///< Duration tick-count type.
    using PeriodType = Period;  ///< Duration ratio tag type.
};

} // namespace detail

/** @brief Adds two durations of one type. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator+(Duration<Rep, Period> lhs,
                                          Duration<Rep, Period> rhs) noexcept
{
    return Duration<Rep, Period>(detail::add_wrapped(lhs.count(), rhs.count()));
}

/** @brief Subtracts two durations of one type. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator-(Duration<Rep, Period> lhs,
                                          Duration<Rep, Period> rhs) noexcept
{
    return Duration<Rep, Period>(detail::sub_wrapped(lhs.count(), rhs.count()));
}

/** @brief Negates a duration. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator-(Duration<Rep, Period> value) noexcept
{
    return Duration<Rep, Period>(detail::neg_wrapped(value.count()));
}

/** @brief Multiplies a duration by a scalar. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator*(Duration<Rep, Period> value,
                                          Rep                   factor) noexcept
{
    return Duration<Rep, Period>(detail::mul_wrapped(value.count(), factor));
}

/** @brief Multiplies a scalar by a duration. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator*(Rep                   factor,
                                          Duration<Rep, Period> value) noexcept
{
    return value * factor;
}

/** @brief Divides a duration by a scalar. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator/(Duration<Rep, Period> value,
                                          Rep divisor) noexcept
{
    return Duration<Rep, Period>(detail::div_checked(value.count(), divisor));
}

/** @brief Adds one duration into another. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator+=(Duration<Rep, Period> &lhs,
                                            Duration<Rep, Period>  rhs) noexcept
{
    lhs = lhs + rhs;
    return lhs;
}

/** @brief Subtracts one duration from another. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator-=(Duration<Rep, Period> &lhs,
                                            Duration<Rep, Period>  rhs) noexcept
{
    lhs = lhs - rhs;
    return lhs;
}

/** @brief Scales one duration in place. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator*=(Duration<Rep, Period> &lhs,
                                            Rep factor) noexcept
{
    lhs = lhs * factor;
    return lhs;
}

/** @brief Divides one duration in place. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator/=(Duration<Rep, Period> &lhs,
                                            Rep divisor) noexcept
{
    lhs = lhs / divisor;
    return lhs;
}

/** @brief Compares two durations for equality. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator==(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept
{
    return lhs.count() == rhs.count();
}

/** @brief Compares two durations for inequality. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator!=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept
{
    return ! (lhs == rhs);
}

/** @brief Orders two durations. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator<(Duration<Rep, Period> lhs,
                         Duration<Rep, Period> rhs) noexcept
{
    return lhs.count() < rhs.count();
}

/** @brief Orders two durations. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator<=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept
{
    return ! (rhs < lhs);
}

/** @brief Orders two durations. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator>(Duration<Rep, Period> lhs,
                         Duration<Rep, Period> rhs) noexcept
{
    return rhs < lhs;
}

/** @brief Orders two durations. */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator>=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept
{
    return ! (lhs < rhs);
}

/** @brief Adds a duration to an instant modulo 2^64 ticks. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator+(TimePoint<Duration> point,
                                        Duration            offset) noexcept
{
    return TimePoint<Duration>(point.time_since_epoch() + offset);
}

/** @brief Adds a duration to an instant modulo 2^64 ticks. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator+(Duration            offset,
                                        TimePoint<Duration> point) noexcept
{
    return point + offset;
}

/** @brief Subtracts a duration from an instant modulo 2^64 ticks. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator-(TimePoint<Duration> point,
                                        Duration            offset) noexcept
{
    return point + (-offset);
}

/** @brief Returns the wrapped duration between two instants. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr Duration operator-(TimePoint<Duration> lhs,
                             TimePoint<Duration> rhs) noexcept
{
    return lhs.time_since_epoch() - rhs.time_since_epoch();
}

/** @brief Adds a duration to an instant in place. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> &operator+=(TimePoint<Duration> &point,
                                          Duration             offset) noexcept
{
    point = point + offset;
    return point;
}

/** @brief Subtracts a duration from an instant in place. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> &operator-=(TimePoint<Duration> &point,
                                          Duration             offset) noexcept
{
    point = point - offset;
    return point;
}

/** @brief Compares two instants for equality. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator==(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept
{
    return lhs.time_since_epoch() == rhs.time_since_epoch();
}

/** @brief Compares two instants for inequality. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator!=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept
{
    return ! (lhs == rhs);
}

/** @brief Orders two instants by the wrapped-difference test. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator<(TimePoint<Duration> lhs,
                         TimePoint<Duration> rhs) noexcept
{
    return (rhs - lhs).count() > 0;
}

/** @brief Orders two instants by the wrapped-difference test. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator<=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept
{
    return (rhs - lhs).count() >= 0;
}

/** @brief Orders two instants by the wrapped-difference test. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator>(TimePoint<Duration> lhs,
                         TimePoint<Duration> rhs) noexcept
{
    return (lhs - rhs).count() > 0;
}

/** @brief Orders two instants by the wrapped-difference test. */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator>=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept
{
    return (lhs - rhs).count() >= 0;
}

/** @brief Converts a duration to another unit with an exact integer scale. */
template<typename To, typename Rep, typename Period>
    requires(ChronoDuration<To> && ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr To duration_cast(Duration<Rep, Period> from)
{
    using ToRep    = typename detail::DurationTraits<To>::RepType;
    using ToPeriod = typename detail::DurationTraits<To>::PeriodType;

    // Compute and validate the compile-time integer scale.
    constexpr base::types::S64 scale_numerator   = Period::NUM * ToPeriod::DEN;
    constexpr base::types::S64 scale_denominator = Period::DEN * ToPeriod::NUM;

    static_assert(scale_numerator > 0 && scale_denominator > 0,
                  "duration_cast requires positive period ratios");
    static_assert(scale_numerator % scale_denominator == 0,
                  "duration_cast requires an exact integer scale");

    constexpr base::types::S64 factor = scale_numerator / scale_denominator;

    // Multiply with overflow detection and convert the tick type.
    base::types::S64 product = 0;
    if (__builtin_mul_overflow(static_cast<base::types::S64>(from.count()),
                               factor, &product)) {
        base::diagnostics::abort();
    }
    return To(static_cast<ToRep>(product));
}

} // namespace base::chrono
