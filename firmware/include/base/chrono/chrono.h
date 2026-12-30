#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::chrono {

/**
 * @brief   One tick of a `Duration` equals `Num/Den` seconds.
 *
 * @tparam  Num Ratio numerator.
 * @tparam  Den Ratio denominator.
 */
template<base::types::S64 Num, base::types::S64 Den>
struct Ratio {
    // Ratio terms.
    static constexpr base::types::S64 NUM = Num;    ///< Ratio numerator.
    static constexpr base::types::S64 DEN = Den;    ///< Ratio denominator.
};

using Second = Ratio<1, 1>;         ///< A tick of one second.
using Milli  = Ratio<1, 1000>;      ///< A tick of one millisecond.
using Micro  = Ratio<1, 1000000>;   ///< A tick of one microsecond.

/**
 * @brief   Whether `Period` is a ratio tag with `NUM` and `DEN` members.
 *
 * @tparam  Period Candidate ratio tag.
 */
template<typename Period>
concept ChronoPeriod = requires {
    Period::NUM;
    Period::DEN;
};

/**
 * @brief   Whether `Rep` is an integral tick-count type.
 *
 * @tparam  Rep Candidate count type.
 */
template<typename Rep>
concept ChronoRep = base::traits::IsIntegral<Rep>;

/**
 * @brief   Whether `Duration` is a chrono duration-like value type.
 *
 * @tparam  Duration Candidate duration type.
 */
template<typename Duration>
concept ChronoDuration
    = requires(const Duration &duration) { duration.count(); };

/**
 * @brief   A count of ticks with the tick length in the type.
 *
 * @tparam  Rep Integral count type.
 * @tparam  Period Ratio tag giving the length of one tick in seconds.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
class Duration {
  public:
    // Lifetime.
    /**
     * @brief   Creates a zero duration.
     */
    constexpr Duration() = default;
    /**
     * @brief       Creates a duration from a raw tick count.
     *
     * @param[in]   count   Tick count.
     */
    constexpr explicit Duration(Rep count) : m_count(count) {}

    // Observation.
    /**
     * @brief   Returns the raw tick count.
     *
     * @return  The stored tick count.
     */
    [[nodiscard]] constexpr Rep count() const
    {
        return m_count;
    }

  private:
    Rep m_count {}; ///< Raw tick count.
};

/**
 * @brief       Adds two durations of one type.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      Sum of the tick counts.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator+(Duration<Rep, Period> lhs,
                                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Subtracts two durations of one type.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      Difference of the tick counts.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator-(Duration<Rep, Period> lhs,
                                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Negates a duration.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the duration.
 *
 * @param[in]   value   Duration to negate.
 *
 * @return      Negated tick count.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator-(Duration<Rep, Period> value) noexcept;

/**
 * @brief       Multiplies a duration by a scalar.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the duration.
 *
 * @param[in]   value   Duration to scale.
 * @param[in]   factor  Scalar multiplier.
 *
 * @return      Scaled duration.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator*(Duration<Rep, Period> value,
                                          Rep factor) noexcept;

/**
 * @brief       Multiplies a scalar by a duration.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the duration.
 *
 * @param[in]   factor  Scalar multiplier.
 * @param[in]   value   Duration to scale.
 *
 * @return      Scaled duration.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator*(Rep                   factor,
                                          Duration<Rep, Period> value) noexcept;

/**
 * @brief       Divides a duration by a scalar.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the duration.
 *
 * @param[in]   value   Duration to divide.
 * @param[in]   divisor Scalar divisor; must be non-zero.
 *
 * @return      Divided duration.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> operator/(Duration<Rep, Period> value,
                                          Rep divisor) noexcept;

/**
 * @brief           Adds one duration into another.
 *
 * @tparam          Rep Integral count type.
 * @tparam          Period Ratio tag of the durations.
 *
 * @param[in, out]  lhs Target duration.
 * @param[in]       rhs Duration to add.
 *
 * @return          A reference to `lhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator+=(Duration<Rep, Period> &lhs,
                                            Duration<Rep, Period> rhs) noexcept;

/**
 * @brief           Subtracts one duration from another.
 *
 * @tparam          Rep Integral count type.
 * @tparam          Period Ratio tag of the durations.
 *
 * @param[in, out]  lhs Target duration.
 * @param[in]       rhs Duration to subtract.
 *
 * @return          A reference to `lhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator-=(Duration<Rep, Period> &lhs,
                                            Duration<Rep, Period> rhs) noexcept;

/**
 * @brief           Scales one duration in place.
 *
 * @tparam          Rep Integral count type.
 * @tparam          Period Ratio tag of the duration.
 *
 * @param[in, out]  lhs     Target duration.
 * @param[in]       factor  Scalar multiplier.
 *
 * @return          A reference to `lhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator*=(Duration<Rep, Period> &lhs,
                                            Rep factor) noexcept;

/**
 * @brief           Divides one duration in place.
 *
 * @tparam          Rep Integral count type.
 * @tparam          Period Ratio tag of the duration.
 *
 * @param[in, out]  lhs     Target duration.
 * @param[in]       divisor Scalar divisor; must be non-zero.
 *
 * @return          A reference to `lhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr Duration<Rep, Period> &operator/=(Duration<Rep, Period> &lhs,
                                            Rep divisor) noexcept;

/**
 * @brief       Compares two durations for equality.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when tick counts are equal.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator==(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Compares two durations for inequality.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when tick counts differ.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator!=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Orders two durations.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when `lhs` is shorter than `rhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator<(Duration<Rep, Period> lhs,
                         Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Orders two durations.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when `lhs` is no longer than `rhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator<=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Orders two durations.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when `lhs` is longer than `rhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator>(Duration<Rep, Period> lhs,
                         Duration<Rep, Period> rhs) noexcept;

/**
 * @brief       Orders two durations.
 *
 * @tparam      Rep Integral count type.
 * @tparam      Period Ratio tag of the durations.
 *
 * @param[in]   lhs Left duration.
 * @param[in]   rhs Right duration.
 *
 * @return      True when `lhs` is no shorter than `rhs`.
 */
template<typename Rep, typename Period>
    requires(ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr bool operator>=(Duration<Rep, Period> lhs,
                          Duration<Rep, Period> rhs) noexcept;

/**
 * @brief   An instant on a clock whose ticks are `Duration`.
 *
 * @tparam  Duration Duration type of the clock's ticks.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
class TimePoint {
  public:
    // Lifetime.
    /**
     * @brief   Creates an epoch instant.
     */
    constexpr TimePoint() = default;
    /**
     * @brief       Creates an instant from its duration since the epoch.
     *
     * @param[in]   since_epoch Duration since the epoch.
     */
    constexpr explicit TimePoint(Duration since_epoch) :
        m_since_epoch(since_epoch)
    {}

    // Observation.
    /**
     * @brief   Returns the duration since the epoch.
     *
     * @return  Stored duration.
     */
    [[nodiscard]] constexpr Duration time_since_epoch() const
    {
        return m_since_epoch;
    }

  private:
    Duration m_since_epoch {};  ///< Duration since the epoch.
};

using Seconds      = Duration<base::types::S64, Second>;    ///< Seconds.
using Milliseconds = Duration<base::types::S64, Milli>;     ///< Milliseconds.
using Microseconds = Duration<base::types::S64, Micro>;     ///< Microseconds.

/**
 * @brief       Adds a duration to an instant modulo 2^64 ticks.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   point   Instant to offset.
 * @param[in]   offset  Duration to add.
 *
 * @return      Shifted instant.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator+(TimePoint<Duration> point,
                                        Duration            offset) noexcept;

/**
 * @brief       Adds a duration to an instant modulo 2^64 ticks.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   offset  Duration to add.
 * @param[in]   point   Instant to offset.
 *
 * @return      Shifted instant.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator+(Duration            offset,
                                        TimePoint<Duration> point) noexcept;

/**
 * @brief       Subtracts a duration from an instant modulo 2^64 ticks.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   point   Instant to offset.
 * @param[in]   offset  Duration to subtract.
 *
 * @return      Shifted instant.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> operator-(TimePoint<Duration> point,
                                        Duration            offset) noexcept;

/**
 * @brief       Returns the wrapped duration between two instants.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      `lhs - rhs` modulo 2^64 ticks.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr Duration operator-(TimePoint<Duration> lhs,
                             TimePoint<Duration> rhs) noexcept;

/**
 * @brief           Adds a duration to an instant in place.
 *
 * @tparam          Duration Duration type of the clock.
 *
 * @param[in, out]  point   Instant to shift.
 * @param[in]       offset  Duration to add.
 *
 * @return          A reference to `point`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> &operator+=(TimePoint<Duration> &point,
                                          Duration             offset) noexcept;

/**
 * @brief           Subtracts a duration from an instant in place.
 *
 * @tparam          Duration Duration type of the clock.
 *
 * @param[in, out]  point   Instant to shift.
 * @param[in]       offset  Duration to subtract.
 *
 * @return          A reference to `point`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr TimePoint<Duration> &operator-=(TimePoint<Duration> &point,
                                          Duration             offset) noexcept;

/**
 * @brief       Compares two instants for equality.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when the epoch durations are equal.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator==(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Compares two instants for inequality.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when the epoch durations differ.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator!=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Orders two instants by the wrapped-difference test.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when `lhs` is earlier than `rhs`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator<(TimePoint<Duration> lhs,
                         TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Orders two instants by the wrapped-difference test.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when `lhs` is not later than `rhs`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator<=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Orders two instants by the wrapped-difference test.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when `lhs` is later than `rhs`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator>(TimePoint<Duration> lhs,
                         TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Orders two instants by the wrapped-difference test.
 *
 * @tparam      Duration Duration type of the clock.
 *
 * @param[in]   lhs Left instant.
 * @param[in]   rhs Right instant.
 *
 * @return      True when `lhs` is not earlier than `rhs`.
 */
template<typename Duration>
    requires ChronoDuration<Duration>
constexpr bool operator>=(TimePoint<Duration> lhs,
                          TimePoint<Duration> rhs) noexcept;

/**
 * @brief       Converts a duration to another unit with an exact integer scale.
 *
 * @tparam      To Destination duration type.
 * @tparam      Rep Integral count type of the source.
 * @tparam      Period Ratio tag of the source.
 *
 * @param[in]   from    Source duration.
 *
 * @return      Converted duration.
 */
template<typename To, typename Rep, typename Period>
    requires(ChronoDuration<To> && ChronoRep<Rep> && ChronoPeriod<Period>)
constexpr To duration_cast(Duration<Rep, Period> from);

} // namespace base::chrono

#include <base/chrono/chrono.hpp>
