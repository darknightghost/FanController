#pragma once

#include <base/traits/type_traits.h>

namespace base::misc {

/**
 * @brief   Bit mask over one enumeration marked by `DECLARE_FLAGS`.
 *
 * @note    The layout matches the enumeration and its underlying integer
 *          (Section 1.2.2); multi-byte flag enumerators declare their target
 *          byte order in the enumerator initializers, and `Flags` never
 *          reapplies an endian conversion. Construction from and assignment
 *          from one enumeration value are implicit.
 *
 * @tparam  Enum Flag enumeration marked by `DECLARE_FLAGS`.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
class Flags {
  public:
    using Underlying = base::traits::UnderlyingType<Enum>;  ///< Bit mask type.

    // Lifetime.
    /**
     * @brief   Creates an empty mask with every flag clear.
     */
    constexpr Flags() noexcept;
    /**
     * @brief       Creates a mask holding one flag value.
     *
     * @param[in]   flag    Single flag to store.
     */
    constexpr Flags(Enum flag) noexcept;
    /**
     * @brief       Replaces the mask with one flag value.
     *
     * @param[in]   flag    Single flag to store.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator=(Enum flag) noexcept;

    // Inspection.
    /**
     * @brief   Returns the raw stored bit mask.
     *
     * @return  Stored mask as the enumeration's underlying integer type.
     */
    [[nodiscard]] constexpr Underlying mask() const noexcept;
    /**
     * @brief   Returns the raw stored bit mask.
     *
     * @return  Stored mask as the enumeration's underlying integer type.
     */
    [[nodiscard]] constexpr Underlying to_integer() const noexcept;
    /**
     * @brief       Reports whether every bit of `flag` is set.
     *
     * @param[in]   flag    Flag value to test.
     *
     * @return      True when all bits of `flag` are present.
     */
    [[nodiscard]] constexpr bool test(Enum flag) const noexcept;
    /**
     * @brief       Reports whether every bit of `flags` is set.
     *
     * @param[in]   flags   Mask to test.
     *
     * @return      True when all bits of `flags` are present.
     */
    [[nodiscard]] constexpr bool test(Flags flags) const noexcept;
    /**
     * @brief       Builds a mask from a raw underlying integer value.
     *
     * @param[in]   value   Raw bit mask in the enumeration's storage order.
     *
     * @return      Mask holding `value`.
     */
    [[nodiscard]] static constexpr Flags
        from_integer(Underlying value) noexcept;

    // Mutation.
    /**
     * @brief   Clears every bit in the mask.
     */
    constexpr void clear() noexcept;
    /**
     * @brief       Sets every bit of `flag`.
     *
     * @param[in]   flag    Flag value to set.
     */
    constexpr void set(Enum flag) noexcept;
    /**
     * @brief       Sets every bit of `flags`.
     *
     * @param[in]   flags   Mask to OR in.
     */
    constexpr void set(Flags flags) noexcept;
    /**
     * @brief       Clears every bit of `flag`.
     *
     * @param[in]   flag    Flag value to clear.
     */
    constexpr void clear(Enum flag) noexcept;
    /**
     * @brief       Clears every bit of `flags`.
     *
     * @param[in]   flags   Mask whose bits are removed.
     */
    constexpr void clear(Flags flags) noexcept;

    // Compound assignment.
    /**
     * @brief       ORs `flags` into this mask.
     *
     * @param[in]   flags   Mask to OR in.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator|=(Flags flags) noexcept;
    /**
     * @brief       ORs `flag` into this mask.
     *
     * @param[in]   flag    Flag value to OR in.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator|=(Enum flag) noexcept;
    /**
     * @brief       ANDs this mask with `flags`.
     *
     * @param[in]   flags   Mask to keep.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator&=(Flags flags) noexcept;
    /**
     * @brief       ANDs this mask with `flag`.
     *
     * @param[in]   flag    Flag value to keep.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator&=(Enum flag) noexcept;
    /**
     * @brief       XORs `flags` into this mask.
     *
     * @param[in]   flags   Mask to XOR in.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator^=(Flags flags) noexcept;
    /**
     * @brief       XORs `flag` into this mask.
     *
     * @param[in]   flag    Flag value to XOR in.
     *
     * @return      A reference to this mask.
     */
    constexpr Flags &operator^=(Enum flag) noexcept;

  private:
    Underlying m_value; ///< Raw stored bit mask.
};

} // namespace base::misc

namespace base::traits::detail {

/**
 * @brief   Selects the underlying type of one flag set.
 *
 * @tparam  Enum Flag enumeration type of the set.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
struct UnderlyingTypeSelector<base::misc::Flags<Enum>> {
    using Type = typename base::misc::Flags<Enum>::Underlying;  ///< Mask type.
};

} // namespace base::traits::detail

/**
 * @brief       Bitwise OR of two flag sets.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the bits of both operands.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(base::misc::Flags<Enum> lhs,
              base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise OR of a flag set and one flag value.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the bits of both operands.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(base::misc::Flags<Enum> lhs, Enum rhs) noexcept;

/**
 * @brief       Bitwise OR of one flag value and a flag set.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the bits of both operands.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(Enum lhs, base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise OR of two flag values.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the bits of both operands.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator|(Enum lhs,
                                                          Enum rhs) noexcept;

/**
 * @brief       Bitwise AND of two flag sets.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the common bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(base::misc::Flags<Enum> lhs,
              base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise AND of a flag set and one flag value.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the common bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(base::misc::Flags<Enum> lhs, Enum rhs) noexcept;

/**
 * @brief       Bitwise AND of one flag value and a flag set.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the common bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(Enum lhs, base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise AND of two flag values.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the common bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator&(Enum lhs,
                                                          Enum rhs) noexcept;

/**
 * @brief       Bitwise XOR of two flag sets.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the differing bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(base::misc::Flags<Enum> lhs,
              base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise XOR of a flag set and one flag value.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left mask.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the differing bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(base::misc::Flags<Enum> lhs, Enum rhs) noexcept;

/**
 * @brief       Bitwise XOR of one flag value and a flag set.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right mask.
 *
 * @return      Mask containing the differing bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(Enum lhs, base::misc::Flags<Enum> rhs) noexcept;

/**
 * @brief       Bitwise XOR of two flag values.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   lhs Left flag value.
 * @param[in]   rhs Right flag value.
 *
 * @return      Mask containing the differing bits.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator^(Enum lhs,
                                                          Enum rhs) noexcept;

/**
 * @brief       Bitwise complement of a flag set.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   value   Mask to complement.
 *
 * @return      Mask with every bit inverted within the underlying width.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator~(base::misc::Flags<Enum> value) noexcept;

/**
 * @brief       Bitwise complement of one flag value.
 *
 * @tparam      Enum Flag enumeration type.
 *
 * @param[in]   value   Flag value to complement.
 *
 * @return      Mask with every bit inverted within the underlying width.
 */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator~(Enum value) noexcept;

/**
 * @brief       Marks an enumeration as a flag type and aliases its flag set.
 *
 * @note        Invoked at namespace scope in the enumeration's own namespace;
 *              `Enum` must be a plain identifier. The alias appends `s` to the
 *              enumeration name, and the marker overload is found by
 *              argument-dependent lookup for `base::traits::IsFlagType`.
 *
 * @param[in]   Enum    Enumeration type to mark.
 */
#define DECLARE_FLAGS(Enum)                                      \
    inline constexpr void base_flag_type_tag(Enum *) noexcept {} \
    using Enum##s = ::base::misc::Flags<Enum>

#include <base/misc/flags.hpp>
