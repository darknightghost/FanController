#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::misc {

/**
 * @brief   Tag type selecting the disengaged state of an `Optional`.
 */
struct NullOptTag {
    explicit NullOptTag() = default;    ///< Creates the tag.
};

inline constexpr NullOptTag nullopt {}; ///< Disengaged-state tag value.

/**
 * @brief   Tag type selecting in-place construction of an `Optional`.
 */
struct InPlaceTag {
    explicit InPlaceTag() = default;    ///< Creates the tag.
};

inline constexpr InPlaceTag in_place {};    ///< In-place construction tag.

namespace detail {

/**
 * @brief   Whether a type can be stored as an optional value.
 *
 * @tparam  Payload Candidate value type; object types except arrays.
 */
template<typename Payload>
concept OptionalValue
    = base::traits::IsObject<Payload> && ! base::traits::IsArray<Payload>;

/**
 * @brief   Whether an optional value can be copy constructed.
 *
 * @tparam  Payload Candidate value type.
 */
template<typename Payload>
concept CopyConstructibleOptional
    = OptionalValue<Payload>
      && requires(const Payload &item) { Payload(item); };

/**
 * @brief   Whether an optional value can be move constructed.
 *
 * @tparam  Payload Candidate value type.
 */
template<typename Payload>
concept MoveConstructibleOptional
    = OptionalValue<Payload>
      && requires(Payload &item) { Payload(static_cast<Payload &&>(item)); };

/**
 * @brief   Whether a type can be constructed from argument types.
 *
 * @tparam  Type Type to construct.
 * @tparam  Args Constructor argument types.
 */
template<typename Type, typename... Args>
concept ConstructibleWith = __is_constructible(Type, Args...);

} // namespace detail

/**
 * @brief   An optional value that is either disengaged or holds a value.
 *
 * The default constructed object is disengaged. A value is stored in place and
 * destroyed when the optional is reset, destroyed or overwritten. Copy and
 * move construction and assignment rebuild the stored value with the matching
 * constructor after destroying any previous value; value assignment never
 * requires the stored type to be assignable.
 *
 * @note    Accessing `value()`, `operator*` or `operator->` while disengaged
 *          is a caller defect and traps. Copy and move operations are available
 *          only when every object value they can encounter is copy or move
 *          constructible.
 *
 * @tparam  T Stored value type; an object type other than an array.
 */
template<typename T>
    requires detail::OptionalValue<T>
class Optional {
  public:
    // Lifetime.
    /**
     * @brief   Creates a disengaged optional.
     */
    constexpr Optional() noexcept;
    /**
     * @brief   Creates a disengaged optional.
     */
    constexpr Optional(NullOptTag) noexcept;
    /**
     * @brief       Creates an optional holding a copied value.
     *
     * @note        Available only when `T` is copy constructible.
     *
     * @param[in]   value   Value to copy.
     */
    constexpr Optional(const T &value) noexcept
        requires detail::CopyConstructibleOptional<T>;
    /**
     * @brief           Creates an optional holding a moved value.
     *
     * @note            Available only when `T` is move constructible.
     *
     * @param[in, out]  value   Value to move from.
     */
    constexpr Optional(T &&value) noexcept
        requires detail::MoveConstructibleOptional<T>;
    /**
     * @brief       Constructs a value in place from arguments.
     *
     * @tparam      Args    Argument types forwarded to `T`.
     *
     * @param[in]   tag     In-place construction tag.
     * @param[in]   args    Arguments forwarded to the `T` constructor.
     */
    template<typename... Args>
        requires detail::ConstructibleWith<T, Args...>
    constexpr explicit Optional(InPlaceTag, Args &&...args) noexcept;
    /**
     * @brief       Copies the engaged state and value.
     *
     * @note        Available only when `T` is copy constructible.
     *
     * @param[in]   other   Optional to copy.
     */
    constexpr Optional(const Optional &other) noexcept
        requires detail::CopyConstructibleOptional<T>;
    /**
     * @brief           Moves the engaged state and value and leaves the source
     *                  valid.
     *
     * @note            An engaged value is move constructed into this
     *                  optional; the source stays engaged with its moved-from
     *                  value. Available only when `T` is move constructible.
     *
     * @param[in, out]  other   Optional to move from.
     */
    constexpr Optional(Optional &&other) noexcept
        requires detail::MoveConstructibleOptional<T>;
    /**
     * @brief   Destroys the stored value, if any.
     */
    constexpr ~Optional() noexcept;

    /**
     * @brief       Replaces this optional with a copy of another.
     *
     * @note        Destroys any stored value, then copy constructs the source
     *              value when the source is engaged. Self-assignment does
     *              nothing.
     *
     * @param[in]   other   Optional to copy.
     *
     * @return      A reference to this optional.
     */
    constexpr Optional &operator=(const Optional &other) noexcept
        requires detail::CopyConstructibleOptional<T>;
    /**
     * @brief           Replaces this optional with another's engaged state.
     *
     * @note            Destroys any stored value, then move constructs the
     *                  source value when the source is engaged. Self-assignment
     *                  does nothing; the source stays engaged with its
     *                  moved-from value.
     *
     * @param[in, out]  other   Optional to move from.
     *
     * @return          A reference to this optional.
     */
    constexpr Optional &operator=(Optional &&other) noexcept
        requires detail::MoveConstructibleOptional<T>;
    /**
     * @brief   Becomes disengaged and destroys any stored value.
     *
     * @return  A reference to this optional.
     */
    constexpr Optional &operator=(NullOptTag) noexcept;
    /**
     * @brief       Assigns a value by rebuilding the stored value.
     *
     * @note        Self-assignment through the stored value does nothing.
     *
     * @param[in]   value   Value to copy.
     *
     * @return      A reference to this optional.
     */
    constexpr Optional &operator=(const T &value) noexcept
        requires detail::CopyConstructibleOptional<T>;
    /**
     * @brief           Assigns a value by rebuilding the stored value.
     *
     * @note            Self-assignment through the stored value does nothing.
     *
     * @param[in, out]  value   Value to move from.
     *
     * @return          A reference to this optional.
     */
    constexpr Optional &operator=(T &&value) noexcept
        requires detail::MoveConstructibleOptional<T>;

    // Modifiers.
    /**
     * @brief       Destroys any stored value and constructs a new one in place.
     *
     * @tparam      Args    Argument types forwarded to `T`.
     *
     * @param[in]   args    Arguments forwarded to the `T` constructor.
     *
     * @return      A reference to the stored value.
     */
    template<typename... Args>
        requires detail::ConstructibleWith<T, Args...>
    constexpr T &emplace(Args &&...args) noexcept;
    /**
     * @brief   Destroys any stored value and becomes disengaged.
     */
    constexpr void reset() noexcept;

    // Observers.
    /**
     * @brief   Reports whether a value is stored.
     *
     * @return  True when engaged.
     */
    [[nodiscard]] constexpr bool has_value() const noexcept;
    /**
     * @brief   Reports whether a value is stored.
     *
     * @return  True when engaged.
     */
    [[nodiscard]] constexpr explicit operator bool() const noexcept;
    /**
     * @brief   Returns the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Mutable reference to the stored value.
     */
    [[nodiscard]] constexpr T &value() & noexcept;
    /**
     * @brief   Returns the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Const reference to the stored value.
     */
    [[nodiscard]] constexpr const T &value() const & noexcept;
    /**
     * @brief   Returns the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Rvalue reference to the stored value.
     */
    [[nodiscard]] constexpr T &&value() && noexcept;
    /**
     * @brief   Returns the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Const rvalue reference to the stored value.
     */
    [[nodiscard]] constexpr const T &&value() const && noexcept;
    /**
     * @brief   Returns the stored value, or a fallback when disengaged.
     *
     * @tparam  U       Fallback type constructible into `T`.
     *
     * @param[in]       default_value   Fallback value.
     *
     * @return          Copy of the stored value or the fallback.
     */
    template<typename U>
        requires(detail::CopyConstructibleOptional<T>
                 && detail::ConstructibleWith<T, U &&>)
    [[nodiscard]] constexpr T value_or(U &&default_value) const & noexcept;
    /**
     * @brief   Returns the stored value, or a fallback when disengaged.
     *
     * @tparam  U       Fallback type constructible into `T`.
     *
     * @param[in]       default_value   Fallback value.
     *
     * @return          Moved stored value or the fallback.
     */
    template<typename U>
        requires(detail::MoveConstructibleOptional<T>
                 && detail::ConstructibleWith<T, U &&>)
    [[nodiscard]] constexpr T value_or(U &&default_value) && noexcept;
    /**
     * @brief   Returns the stored value without checking engagement.
     *
     * @note    Traps while disengaged.
     *
     * @return  Mutable reference to the stored value.
     */
    constexpr T &operator*() & noexcept;
    /**
     * @brief   Returns the stored value without checking engagement.
     *
     * @note    Traps while disengaged.
     *
     * @return  Const reference to the stored value.
     */
    constexpr const T &operator*() const & noexcept;
    /**
     * @brief   Returns the stored value without checking engagement.
     *
     * @note    Traps while disengaged.
     *
     * @return  Rvalue reference to the stored value.
     */
    constexpr T &&operator*() && noexcept;
    /**
     * @brief   Returns the stored value without checking engagement.
     *
     * @note    Traps while disengaged.
     *
     * @return  Const rvalue reference to the stored value.
     */
    constexpr const T &&operator*() const && noexcept;
    /**
     * @brief   Returns a pointer to the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Pointer to the stored value.
     */
    constexpr T *operator->() noexcept;
    /**
     * @brief   Returns a pointer to the stored value.
     *
     * @note    Traps while disengaged.
     *
     * @return  Const pointer to the stored value.
     */
    constexpr const T *operator->() const noexcept;

  private:
    // Value storage helpers.
    /**
     * @brief   Destroys the stored value, if any, and becomes disengaged.
     */
    constexpr void destroy_value() noexcept;
    /**
     * @brief       Constructs a value in place into disengaged storage.
     *
     * @tparam      Args    Argument types forwarded to `T`.
     *
     * @note        The optional must be disengaged.
     *
     * @param[in]   args    Arguments forwarded to the `T` constructor.
     *
     * @return      A reference to the constructed value.
     */
    template<typename... Args>
        requires detail::ConstructibleWith<T, Args...>
    constexpr T &construct_value(Args &&...args) noexcept;

    union Storage {
        T value;    ///< Stored value.

        constexpr Storage() noexcept {}
        constexpr ~Storage() noexcept {}
    };

    // Held state.
    Storage m_storage;  ///< Value storage.
    bool    m_engaged;  ///< Whether `m_storage.value` holds a value.
};

} // namespace base::misc

#include <base/misc/optional.hpp>
