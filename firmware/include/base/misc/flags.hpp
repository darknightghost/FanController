#pragma once

#include <base/misc/flags.h> // NOLINT(misc-header-include-cycle)

namespace base::misc {

/** @brief Creates an empty mask with every flag clear. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum>::Flags() noexcept : m_value(0)
{
    // Keep the wrapper layout-compatible with its underlying enumeration.
    static_assert(sizeof(Flags) == sizeof(Enum),
                  "Flags layout must match its flag enumeration");
    static_assert(alignof(Flags) == alignof(Enum),
                  "Flags alignment must match its flag enumeration");
    static_assert(base::traits::IsTriviallyCopyable<Flags>,
                  "Flags must stay trivially copyable");
    static_assert(__is_standard_layout(Flags),
                  "Flags must stay standard-layout");
}

/** @brief Creates a mask holding one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum>::Flags(Enum flag) noexcept :
    m_value(static_cast<Underlying>(flag))
{}

/** @brief Replaces the mask with one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator=(Enum flag) noexcept
{
    m_value = static_cast<Underlying>(flag);
    return *this;
}

/** @brief Returns the raw stored bit mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr auto Flags<Enum>::mask() const noexcept -> Underlying
{
    return m_value;
}

/** @brief Returns the raw stored bit mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr auto Flags<Enum>::to_integer() const noexcept -> Underlying
{
    return m_value;
}

/** @brief Reports whether every bit of `flag` is set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr bool Flags<Enum>::test(Enum flag) const noexcept
{
    const Underlying bits = static_cast<Underlying>(flag);
    return static_cast<Underlying>(m_value & bits) == bits;
}

/** @brief Reports whether every bit of `flags` is set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr bool Flags<Enum>::test(Flags flags) const noexcept
{
    return static_cast<Underlying>(m_value & flags.m_value) == flags.m_value;
}

/** @brief Builds a mask from a raw underlying integer value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr auto Flags<Enum>::from_integer(Underlying value) noexcept -> Flags
{
    Flags result;
    result.m_value = value;
    return result;
}

/** @brief Clears every bit in the mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr void Flags<Enum>::clear() noexcept
{
    m_value = 0;
}

/** @brief Sets every bit of `flag`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr void Flags<Enum>::set(Enum flag) noexcept
{
    m_value = static_cast<Underlying>(m_value | static_cast<Underlying>(flag));
}

/** @brief Sets every bit of `flags`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr void Flags<Enum>::set(Flags flags) noexcept
{
    m_value = static_cast<Underlying>(m_value | flags.m_value);
}

/** @brief Clears every bit of `flag`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr void Flags<Enum>::clear(Enum flag) noexcept
{
    const Underlying bits = static_cast<Underlying>(flag);
    m_value = static_cast<Underlying>(m_value & static_cast<Underlying>(~bits));
}

/** @brief Clears every bit of `flags`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr void Flags<Enum>::clear(Flags flags) noexcept
{
    m_value = static_cast<Underlying>(
        m_value & static_cast<Underlying>(~flags.m_value));
}

/** @brief ORs `flags` into this mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator|=(Flags flags) noexcept
{
    m_value = static_cast<Underlying>(m_value | flags.m_value);
    return *this;
}

/** @brief ORs `flag` into this mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator|=(Enum flag) noexcept
{
    m_value = static_cast<Underlying>(m_value | static_cast<Underlying>(flag));
    return *this;
}

/** @brief ANDs this mask with `flags`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator&=(Flags flags) noexcept
{
    m_value = static_cast<Underlying>(m_value & flags.m_value);
    return *this;
}

/** @brief ANDs this mask with `flag`. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator&=(Enum flag) noexcept
{
    m_value = static_cast<Underlying>(m_value & static_cast<Underlying>(flag));
    return *this;
}

/** @brief XORs `flags` into this mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator^=(Flags flags) noexcept
{
    m_value = static_cast<Underlying>(m_value ^ flags.m_value);
    return *this;
}

/** @brief XORs `flag` into this mask. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
constexpr Flags<Enum> &Flags<Enum>::operator^=(Enum flag) noexcept
{
    m_value = static_cast<Underlying>(m_value ^ static_cast<Underlying>(flag));
    return *this;
}

} // namespace base::misc

/** @brief Bitwise OR of two flag sets. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(base::misc::Flags<Enum> lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(
        static_cast<Underlying>(lhs.to_integer() | rhs.to_integer()));
}

/** @brief Bitwise OR of a flag set and one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(base::misc::Flags<Enum> lhs, Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        lhs.to_integer() | static_cast<Underlying>(rhs)));
}

/** @brief Bitwise OR of one flag value and a flag set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator|(Enum lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) | rhs.to_integer()));
}

/** @brief Bitwise OR of two flag values. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator|(Enum lhs,
                                                          Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) | static_cast<Underlying>(rhs)));
}

/** @brief Bitwise AND of two flag sets. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(base::misc::Flags<Enum> lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(
        static_cast<Underlying>(lhs.to_integer() & rhs.to_integer()));
}

/** @brief Bitwise AND of a flag set and one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(base::misc::Flags<Enum> lhs, Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        lhs.to_integer() & static_cast<Underlying>(rhs)));
}

/** @brief Bitwise AND of one flag value and a flag set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator&(Enum lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) & rhs.to_integer()));
}

/** @brief Bitwise AND of two flag values. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator&(Enum lhs,
                                                          Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) & static_cast<Underlying>(rhs)));
}

/** @brief Bitwise XOR of two flag sets. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(base::misc::Flags<Enum> lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(
        static_cast<Underlying>(lhs.to_integer() ^ rhs.to_integer()));
}

/** @brief Bitwise XOR of a flag set and one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(base::misc::Flags<Enum> lhs, Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        lhs.to_integer() ^ static_cast<Underlying>(rhs)));
}

/** @brief Bitwise XOR of one flag value and a flag set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator^(Enum lhs, base::misc::Flags<Enum> rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) ^ rhs.to_integer()));
}

/** @brief Bitwise XOR of two flag values. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator^(Enum lhs,
                                                          Enum rhs) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(
        static_cast<Underlying>(lhs) ^ static_cast<Underlying>(rhs)));
}

/** @brief Bitwise complement of a flag set. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum>
    operator~(base::misc::Flags<Enum> value) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(static_cast<Underlying>(~value.to_integer()));
}

/** @brief Bitwise complement of one flag value. */
template<typename Enum>
    requires base::traits::IsFlagType<Enum>
[[nodiscard]] constexpr base::misc::Flags<Enum> operator~(Enum value) noexcept
{
    using Mask       = base::misc::Flags<Enum>;
    using Underlying = typename Mask::Underlying;
    return Mask::from_integer(
        static_cast<Underlying>(~static_cast<Underlying>(value)));
}
