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
 * @brief   Removes a reference qualifier from a type.
 *
 * @tparam  T Type to transform.
 */
template<typename T>
using RemoveReference = __remove_reference(T);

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

} // namespace base::traits
