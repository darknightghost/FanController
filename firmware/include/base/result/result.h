#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::result {

/**
 * @brief   The outcome of an operation that fails with a typed reason.
 *
 * The held payload is copied or moved with the result, and a reference
 * payload is stored as a pointer through a partial specialization, so a
 * reference result still copies, moves and assigns.
 *
 * @note    Construction from a payload and reading the alternative that is not
 *          held are settled at the implementation review.
 *
 * @tparam  T Success payload type.
 * @tparam  E Error payload type.
 */
template<typename T, typename E>
    requires(! base::traits::IsVoid<T> && ! base::traits::IsVoid<E>)
class Result {
  public:
    // Lifetime.
    /**
     * @brief       Copies the held alternative.
     *
     * @param[in]   other   Result to copy.
     */
    Result(const Result &other) noexcept;
    /**
     * @brief           Moves the held alternative and leaves the source valid.
     *
     * @param[in, out]  other   Result to move from.
     */
    Result(Result &&other) noexcept;
    /**
     * @brief       Copies the held alternative over this result.
     *
     * @param[in]   other   Result to copy.
     *
     * @return      A reference to this result.
     */
    Result &operator=(const Result &other) noexcept;
    /**
     * @brief           Moves the held alternative over this result.
     *
     * @param[in, out]  other   Result to move from.
     *
     * @return          A reference to this result.
     */
    Result &operator=(Result &&other) noexcept;
    /**
     * @brief   Releases the held alternative.
     */
    ~Result() noexcept;

    // State and payload access.
    /**
     * @brief   Reports whether the success payload is held.
     *
     * @return  True when `value()` is valid.
     */
    [[nodiscard]] constexpr bool has_value() const noexcept;
    /**
     * @brief   Returns the success payload.
     *
     * @note    The success payload must be held.
     *
     * @return  Mutable reference to the success payload.
     */
    constexpr T &value() noexcept;
    /**
     * @brief   Returns the success payload.
     *
     * @note    The success payload must be held.
     *
     * @return  Const reference to the success payload.
     */
    constexpr const T &value() const noexcept;
    /**
     * @brief   Returns the error payload.
     *
     * @note    The error payload must be held.
     *
     * @return  Copy of the error payload.
     */
    constexpr E error() const noexcept;
};

} // namespace base::result
