#pragma once

namespace base::traits {

/**
 * @brief   Whether two types are the same type.
 *
 * @tparam  First First type to compare.
 * @tparam  Second Second type to compare.
 */
template<typename First, typename Second>
concept IsSame = __is_same(First, Second);

/**
 * @brief   Removes top-level const and volatile from a type.
 *
 * @tparam  T Type to transform.
 */
template<typename T>
using RemoveCv = __remove_cv(T);

/**
 * @brief   Whether `T` is an lvalue or rvalue reference type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsReference = __is_reference(T);

/**
 * @brief   Removes a reference qualifier from a type.
 *
 * @tparam  T Type to transform.
 */
template<typename T>
using RemoveReference = __remove_reference(T);

/**
 * @brief   Whether `T` is an lvalue reference type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsLValueReference = IsReference<T> && IsSame<T, RemoveReference<T> &>;

/**
 * @brief   Removes top-level cv qualifiers and any reference qualifier.
 *
 * @tparam  T Type to transform.
 */
template<typename T>
using RemoveCvref = __remove_cvref(T);

/**
 * @brief   Whether `T` is `bool` or a character or integer type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsIntegral
    = IsSame<RemoveCv<T>, bool> || IsSame<RemoveCv<T>, char>
      || IsSame<RemoveCv<T>, wchar_t> || IsSame<RemoveCv<T>, char8_t>
      || IsSame<RemoveCv<T>, char16_t> || IsSame<RemoveCv<T>, char32_t>
      || IsSame<RemoveCv<T>, __INT8_TYPE__>
      || IsSame<RemoveCv<T>, __UINT8_TYPE__>
      || IsSame<RemoveCv<T>, __INT16_TYPE__>
      || IsSame<RemoveCv<T>, __UINT16_TYPE__>
      || IsSame<RemoveCv<T>, __INT32_TYPE__>
      || IsSame<RemoveCv<T>, __UINT32_TYPE__>
      || IsSame<RemoveCv<T>, __INT64_TYPE__>
      || IsSame<RemoveCv<T>, __UINT64_TYPE__>
      || IsSame<RemoveCv<T>, __INTPTR_TYPE__>
      || IsSame<RemoveCv<T>, __UINTPTR_TYPE__>;

/**
 * @brief   Whether `T` is an object pointer type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsPointer = __is_pointer(T);

/**
 * @brief   Whether `T` is the null pointer type after removing cv qualifiers.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsNullPointer = IsSame<RemoveCv<T>, decltype(nullptr)>;

/**
 * @brief   Whether `T` is `void` after removing cv qualifiers.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsVoid = IsSame<RemoveCv<T>, void>;

/**
 * @brief   Whether `T` is an object type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsObject = __is_object(T);

/**
 * @brief   Whether `T` is a function type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsFunction = __is_function(T);

/**
 * @brief   Whether `T` is an array type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsArray = __is_array(T);

/**
 * @brief   Whether `T` is an enumeration type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsEnum = __is_enum(T);

namespace detail {

/**
 * @brief   Fallback marker probe for flag enumeration types.
 *
 * @note    Deleted so an unmarked enumeration fails the probe; `DECLARE_FLAGS`
 *          declares a matching overload in the enumeration's own namespace that
 *          argument-dependent lookup finds.
 *
 * @tparam  T Candidate enumeration type.
 */
template<typename T>
constexpr void base_flag_type_tag(T *) noexcept = delete;

/**
 * @brief   Whether argument-dependent lookup finds a flag-type marker for `T`.
 *
 * @tparam  T Candidate enumeration type.
 */
template<typename T>
concept HasFlagTypeTag = requires(T *value) { base_flag_type_tag(value); };

} // namespace detail

/**
 * @brief   Whether `T` is an enumeration marked by `DECLARE_FLAGS`.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsFlagType
    = IsEnum<RemoveCvref<T>> && detail::HasFlagTypeTag<RemoveCvref<T>>;

/**
 * @brief   Whether a value of `From` converts to `To`.
 *
 * @tparam  From Source type.
 * @tparam  To Destination type.
 */
template<typename From, typename To>
concept IsConvertible = __is_convertible(From, To);

/**
 * @brief   Whether `T` is a trivially copyable type.
 *
 * @tparam  T Type to classify.
 */
template<typename T>
concept IsTriviallyCopyable = __is_trivially_copyable(T);

namespace detail {

/**
 * @brief   Selects the underlying integer type of an enumeration or flag set.
 *
 * The primary is declared only; an enumeration uses the builtin underlying
 * type, and `base::misc::Flags` specializes the selector for its own
 * underlying type.
 *
 * @tparam  T Enumeration or flag-set type.
 */
template<typename T>
struct UnderlyingTypeSelector;

/**
 * @brief   Selects the builtin underlying type of an enumeration.
 *
 * @tparam  T Enumeration type.
 */
template<typename T>
    requires IsEnum<T>
struct UnderlyingTypeSelector<T> {
    using Type = __underlying_type(T);  ///< Builtin underlying integer type.
};

/**
 * @brief   Selects one of two types by a compile-time condition.
 *
 * @tparam  Condition Condition selecting the true type.
 * @tparam  TrueType Type selected when the condition is true.
 * @tparam  FalseType Type selected when the condition is false.
 */
template<bool Condition, typename TrueType, typename FalseType>
struct ConditionalSelector {
    using Type = TrueType;  ///< Selected type.
};

/**
 * @brief   Selects the false type when the condition is false.
 *
 * @tparam  TrueType Type selected when false; kept for interface symmetry.
 * @tparam  FalseType Type selected when the condition is false.
 */
template<typename TrueType, typename FalseType>
struct ConditionalSelector<false, TrueType, FalseType> {
    using Type = FalseType; ///< Selected type.
};

} // namespace detail

/**
 * @brief   Selects one of two types by a compile-time condition.
 *
 * @tparam  Condition Condition selecting the true type.
 * @tparam  TrueType Type selected when the condition is true.
 * @tparam  FalseType Type selected when the condition is false.
 */
template<bool Condition, typename TrueType, typename FalseType>
using Conditional =
    typename detail::ConditionalSelector<Condition, TrueType, FalseType>::Type;

/**
 * @brief   Names `T` unchanged through a nested alias.
 *
 * @tparam  T Type to pass through.
 */
template<typename T>
struct TypeIdentity {
    using Type = T; ///< The wrapped type.
};

/**
 * @brief   The underlying integer type of an enumeration or flag set.
 *
 * @tparam  T Enumeration or `base::misc::Flags<Enum>` type.
 */
template<typename T>
using UnderlyingType =
    typename detail::UnderlyingTypeSelector<RemoveCvref<T>>::Type;

} // namespace base::traits
