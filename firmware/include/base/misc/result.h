#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::misc {

/**
 * @brief   State of a `Result`.
 */
enum class ResultStatus : base::types::U8 {
    NoValue,    ///< No payload is held.
    Success,    ///< Success payload is held.
    Failure,    ///< Error payload is held.
};

namespace detail {

/**
 * @brief   Whether one payload type can be stored in a `Result`.
 *
 * @note    Void payloads hold no storage. A reference payload is stored as a
 *          pointer; candidates must be object types, references or `void`, and
 *          arrays and functions by value are rejected.
 *
 * @tparam  Payload Candidate success or error payload type.
 */
template<typename Payload>
concept PayloadType
    = base::traits::IsVoid<Payload> || base::traits::IsReference<Payload>
      || (base::traits::IsObject<Payload> && ! base::traits::IsArray<Payload>);

/**
 * @brief   Whether a payload is a non-array object type.
 *
 * @tparam  Payload Candidate payload type.
 */
template<typename Payload>
concept StoredObject
    = base::traits::IsObject<Payload> && ! base::traits::IsArray<Payload>;

/**
 * @brief   Whether an object payload can be copy constructed.
 *
 * @tparam  Payload Candidate object payload type.
 */
template<typename Payload>
concept CopyConstructibleObject
    = StoredObject<Payload>
      && requires(const base::traits::RemoveReference<Payload> &item) {
             static_cast<base::traits::RemoveReference<Payload>>(item);
         };

/**
 * @brief   Whether an object payload can be move constructed.
 *
 * @note    A copy constructor accepting `const Payload &` also satisfies the
 *          expression for a copy-only payload without a deleted move.
 *
 * @tparam  Payload Candidate object payload type.
 */
template<typename Payload>
concept MoveConstructibleObject
    = StoredObject<Payload>
      && requires(base::traits::RemoveReference<Payload> &item) {
             static_cast<base::traits::RemoveReference<Payload>>(
                 static_cast<base::traits::RemoveReference<Payload> &&>(item));
         };

/**
 * @brief   Whether a result payload can be copied.
 *
 * @note    Void and reference payloads copy trivially.
 *
 * @tparam  Payload Candidate payload type.
 */
template<typename Payload>
concept CopyablePayload
    = base::traits::IsVoid<Payload> || base::traits::IsReference<Payload>
      || CopyConstructibleObject<Payload>;

/**
 * @brief   Whether a result payload can be moved.
 *
 * @note    Void and reference payloads move trivially.
 *
 * @tparam  Payload Candidate payload type.
 */
template<typename Payload>
concept MoveablePayload
    = base::traits::IsVoid<Payload> || base::traits::IsReference<Payload>
      || MoveConstructibleObject<Payload>;

/**
 * @brief   Storage member type for one result payload.
 *
 * @tparam  Payload Stored payload type.
 */
template<typename Payload>
struct StorageOf {
    using Type = Payload;   ///< Object payload stored in place.
};

/**
 * @brief   Pointer storage member for a reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct StorageOf<Value &> {
    using Type = Value *;   ///< Pointer to the referent.
};

/**
 * @brief   Pointer storage member for an rvalue-reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct StorageOf<Value &&> {
    using Type = Value *;   ///< Pointer to the referent.
};

/**
 * @brief   Empty placeholder used when a side holds no object storage.
 */
struct EmptyStorage {};

/**
 * @brief   Selects the union member type for one payload.
 *
 * @tparam  Payload Stored payload type.
 */
template<typename Payload>
struct StorageMember {
    using Type = typename StorageOf<Payload>::Type; ///< Member type.
};

/**
 * @brief   Selects an empty member for a void payload.
 *
 * @tparam  Payload Stored payload type; specialized for `void`.
 */
template<>
struct StorageMember<void> {
    using Type = EmptyStorage;  ///< Empty member.
};

/**
 * @brief   Selects the object parameter type for one payload.
 *
 * @note    Reference and void payloads select an empty placeholder so the
 *          object overloads remain well-formed but disabled by constraints.
 *
 * @tparam  Payload Stored payload type.
 */
template<typename Payload>
struct ObjectParameter {
    using Type = Payload;   ///< Payload copied or moved into storage.
};

/**
 * @brief   Empty parameter placeholder for a void payload.
 *
 * @tparam  Payload Stored payload type; specialized for `void`.
 */
template<>
struct ObjectParameter<void> {
    using Type = EmptyStorage;  ///< Empty placeholder.
};

/**
 * @brief   Empty parameter placeholder for an lvalue-reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct ObjectParameter<Value &> {
    using Type = EmptyStorage;  ///< Empty placeholder.
};

/**
 * @brief   Empty parameter placeholder for an rvalue-reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct ObjectParameter<Value &&> {
    using Type = EmptyStorage;  ///< Empty placeholder.
};

/**
 * @brief   Selects the reference parameter type for one payload.
 *
 * @tparam  Payload Stored payload type.
 */
template<typename Payload>
struct ReferenceParameter {
    using Type = EmptyStorage;  ///< Empty placeholder for non-references.
};

/**
 * @brief   Reference parameter type for an lvalue-reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct ReferenceParameter<Value &> {
    using Type = Value &;   ///< Lvalue-reference parameter.
};

/**
 * @brief   Reference parameter type for an rvalue-reference payload.
 *
 * @tparam  Value Referenced object or function type.
 */
template<typename Value>
struct ReferenceParameter<Value &&> {
    using Type = Value &&;  ///< Rvalue-reference parameter.
};

/**
 * @brief   Return types of the payload accessors.
 *
 * @tparam  Payload Stored payload type.
 */
template<typename Payload>
struct AccessOf {
    using Value      = Payload &;       ///< Mutable access type.
    using ConstValue = const Payload &; ///< Const access type.
};

/**
 * @brief   Void access types for a void payload.
 *
 * @tparam  Payload Stored payload type; specialized for `void`.
 */
template<>
struct AccessOf<void> {
    using Value      = void;    ///< Void access type.
    using ConstValue = void;    ///< Void const access type.
};

/**
 * @brief   Access types for a reference payload.
 *
 * @tparam  Referent Referenced object or function type.
 */
template<typename Referent>
struct AccessOf<Referent &> {
    using Value      = Referent &;          ///< Mutable access to the referent.
    using ConstValue = const Referent &;    ///< Const access to the referent.
};

/**
 * @brief   Access types for an rvalue-reference payload.
 *
 * @tparam  Referent Referenced object or function type.
 */
template<typename Referent>
struct AccessOf<Referent &&> {
    using Value      = Referent &;          ///< Mutable access to the referent.
    using ConstValue = const Referent &;    ///< Const access to the referent.
};

} // namespace detail

/**
 * @brief   The tri-state outcome of an operation that can fail.
 *
 * A result is empty, holds a success payload or holds an error payload. The
 * default constructor creates an empty result; `make_success()` and
 * `make_error()` create the two active states. Object payloads are stored in
 * place; when the template parameter is a reference type, the payload is
 * stored as a pointer and copying or moving the result copies the pointer.
 * Copy and move construction and assignment rebuild the active payload with
 * the corresponding constructor after destroying any previous payload.
 *
 * @note    Reading the success accessor unless the status is `Success`, or the
 *          error accessor unless the status is `Failure`, is a caller defect
 *          and traps. A reference payload stores a pointer; the referent must
 *          outlive every access. Copy and move operations are available only
 *          when every object payload they can encounter is copy or move
 *          constructible.
 *
 * @tparam  T Success payload type, an object type, a reference or `void`.
 * @tparam  E Error payload type, an object type, a reference or `void`.
 */
template<typename T, typename E>
    requires(detail::PayloadType<T> && detail::PayloadType<E>)
class Result {
  private:
    using ValueType     = base::traits::RemoveReference<T>;
    using ErrorType     = base::traits::RemoveReference<E>;
    using ValueStorage  = typename detail::StorageMember<T>::Type;
    using ErrorStorage  = typename detail::StorageMember<E>::Type;
    using ValueParam    = typename detail::ObjectParameter<T>::Type;
    using ErrorParam    = typename detail::ObjectParameter<E>::Type;
    using ValueRefParam = typename detail::ReferenceParameter<T>::Type;
    using ErrorRefParam = typename detail::ReferenceParameter<E>::Type;
    using ValueRef      = typename detail::AccessOf<T>::Value;
    using ConstValueRef = typename detail::AccessOf<T>::ConstValue;
    using ErrorRef      = typename detail::AccessOf<E>::Value;
    using ConstErrorRef = typename detail::AccessOf<E>::ConstValue;

    /**
     * @brief   Tag selecting construction of a success result.
     */
    struct SuccessTag {};
    /**
     * @brief   Tag selecting construction of an error result.
     */
    struct FailureTag {};

  public:
    // Lifetime.
    /**
     * @brief   Creates an empty result.
     */
    constexpr Result() noexcept;
    /**
     * @brief       Copies the active state and payload.
     *
     * @param[in]   other   Result to copy.
     */
    constexpr Result(const Result &other) noexcept
        requires(detail::CopyablePayload<T> && detail::CopyablePayload<E>);
    /**
     * @brief           Moves the active state and payload and leaves the
     *                  source valid.
     *
     * @note            An active object payload is move constructed into this
     *                  result; the source keeps its status and its moved-from
     *                  payload.
     *
     * @param[in, out]  other   Result to move from.
     */
    constexpr Result(Result &&other) noexcept
        requires(detail::MoveablePayload<T> && detail::MoveablePayload<E>);
    /**
     * @brief       Replaces this result with a copy of another.
     *
     * @note        Destroys the currently held object payload, if any, then
     *              copy constructs the source's active payload. Self-assignment
     *              does nothing.
     *
     * @param[in]   other   Result to copy.
     *
     * @return      A reference to this result.
     */
    constexpr Result &operator=(const Result &other) noexcept
        requires(detail::CopyablePayload<T> && detail::CopyablePayload<E>);
    /**
     * @brief           Replaces this result with the active state of another.
     *
     * @note            Destroys the currently held object payload, if any, then
     *                  move constructs the source's active payload. Self-
     *                  assignment does nothing; the source keeps its status and
     *                  its moved-from payload.
     *
     * @param[in, out]  other   Result to move from.
     *
     * @return          A reference to this result.
     */
    constexpr Result &operator=(Result &&other) noexcept
        requires(detail::MoveablePayload<T> && detail::MoveablePayload<E>);
    /**
     * @brief   Destroys the active object payload, if any.
     */
    constexpr ~Result() noexcept;

    // Payload construction.
    /**
     * @brief   Creates a success result carrying no payload.
     *
     * @note    Available only when `T` is `void`.
     *
     * @return  Result in the `Success` state.
     */
    [[nodiscard]] static constexpr Result make_success() noexcept
        requires(base::traits::IsVoid<T>);
    /**
     * @brief       Creates a success result holding a copied object payload.
     *
     * @note        Available only when `T` is an object type and copy
     *              constructible.
     *
     * @param[in]   value   Success payload to copy.
     *
     * @return      Result carrying the copied payload.
     */
    [[nodiscard]] static constexpr Result
        make_success(const ValueParam &value) noexcept
        requires(detail::CopyConstructibleObject<T>);
    /**
     * @brief           Creates a success result holding a moved object payload.
     *
     * @note            Available only when `T` is an object type and move
     *                  constructible.
     *
     * @param[in, out]  value   Success payload to move from.
     *
     * @return          Result carrying the moved payload.
     */
    [[nodiscard]] static constexpr Result
        make_success(ValueParam &&value) noexcept
        requires(detail::MoveConstructibleObject<T>);
    /**
     * @brief       Creates a success result holding a reference payload.
     *
     * @note        Available only when `T` is a reference type; the result
     *              stores a pointer to the referent.
     *
     * @param[in]   value   Success referent.
     *
     * @return      Result holding a pointer to the referent.
     */
    [[nodiscard]] static constexpr Result
        make_success(ValueRefParam value) noexcept
        requires(base::traits::IsReference<T>);
    /**
     * @brief   Creates an error result carrying no payload.
     *
     * @note    Available only when `E` is `void`.
     *
     * @return  Result in the `Failure` state.
     */
    [[nodiscard]] static constexpr Result make_error() noexcept
        requires(base::traits::IsVoid<E>);
    /**
     * @brief       Creates an error result holding a copied error payload.
     *
     * @note        Available only when `E` is an object type and copy
     *              constructible.
     *
     * @param[in]   value   Error payload to copy.
     *
     * @return      Result carrying the copied error payload.
     */
    [[nodiscard]] static constexpr Result
        make_error(const ErrorParam &value) noexcept
        requires(detail::CopyConstructibleObject<E>);
    /**
     * @brief           Creates an error result holding a moved error payload.
     *
     * @note            Available only when `E` is an object type and move
     *                  constructible.
     *
     * @param[in, out]  value   Error payload to move from.
     *
     * @return          Result carrying the moved error payload.
     */
    [[nodiscard]] static constexpr Result
        make_error(ErrorParam &&value) noexcept
        requires(detail::MoveConstructibleObject<E>);
    /**
     * @brief       Creates an error result holding an error reference.
     *
     * @note        Available only when `E` is a reference type; the result
     *              stores a pointer to the referent.
     *
     * @param[in]   value   Error referent.
     *
     * @return      Result holding a pointer to the referent.
     */
    [[nodiscard]] static constexpr Result
        make_error(ErrorRefParam value) noexcept
        requires(base::traits::IsReference<E>);

    // State and payload access.
    /**
     * @brief   Returns the current result state.
     *
     * @return  Empty, success or failure state.
     */
    [[nodiscard]] constexpr ResultStatus status() const noexcept;
    /**
     * @brief   Reports whether the result holds a success payload.
     *
     * @return  True only in the `Success` state.
     */
    [[nodiscard]] constexpr explicit operator bool() const noexcept;
    /**
     * @brief   Returns the success payload or referent.
     *
     * @note    Traps unless the status is `Success`.
     *
     * @return  Mutable reference to the success payload or `void`.
     */
    constexpr ValueRef success() noexcept;
    /**
     * @brief   Returns the success payload or referent.
     *
     * @note    Traps unless the status is `Success`.
     *
     * @return  Const reference to the success payload or `void`.
     */
    constexpr ConstValueRef success() const noexcept;
    /**
     * @brief   Returns the error payload or referent.
     *
     * @note    Traps unless the status is `Failure`.
     *
     * @return  Mutable reference to the error payload or `void`.
     */
    constexpr ErrorRef error() noexcept;
    /**
     * @brief   Returns the error payload or referent.
     *
     * @note    Traps unless the status is `Failure`.
     *
     * @return  Const reference to the error payload or `void`.
     */
    constexpr ConstErrorRef error() const noexcept;

  private:
    /**
     * @brief   Creates a void success result.
     */
    constexpr Result(SuccessTag) noexcept
        requires(base::traits::IsVoid<T>);
    /**
     * @brief       Creates a success result holding a copied object payload.
     *
     * @param[in]   value   Payload to copy.
     */
    constexpr Result(SuccessTag, const ValueParam &value) noexcept
        requires(detail::CopyConstructibleObject<T>);
    /**
     * @brief           Creates a success result holding a moved object
     *                  payload.
     *
     * @param[in, out]  value   Payload to move from.
     */
    constexpr Result(SuccessTag, ValueParam &&value) noexcept
        requires(detail::MoveConstructibleObject<T>);
    /**
     * @brief       Creates a success result holding a reference payload.
     *
     * @param[in]   value   Referent to store.
     */
    constexpr Result(SuccessTag, ValueRefParam value) noexcept
        requires(base::traits::IsReference<T>);
    /**
     * @brief   Creates a void error result.
     */
    constexpr Result(FailureTag) noexcept
        requires(base::traits::IsVoid<E>);
    /**
     * @brief       Creates an error result holding a copied error payload.
     *
     * @param[in]   value   Error payload to copy.
     */
    constexpr Result(FailureTag, const ErrorParam &value) noexcept
        requires(detail::CopyConstructibleObject<E>);
    /**
     * @brief           Creates an error result holding a moved error payload.
     *
     * @param[in, out]  value   Error payload to move from.
     */
    constexpr Result(FailureTag, ErrorParam &&value) noexcept
        requires(detail::MoveConstructibleObject<E>);
    /**
     * @brief       Creates an error result holding an error reference.
     *
     * @param[in]   value   Error referent to store.
     */
    constexpr Result(FailureTag, ErrorRefParam value) noexcept
        requires(base::traits::IsReference<E>);

    // Active-state helpers.
    /**
     * @brief   Destroys the active object payload, if any, and becomes empty.
     */
    constexpr void destroy_active() noexcept;
    /**
     * @brief       Copy constructs the active state and payload of another
     *              result.
     *
     * @note        This result must be empty.
     *
     * @param[in]   other   Result to copy.
     */
    constexpr void copy_from(const Result &other) noexcept;
    /**
     * @brief           Move constructs the active state and payload of another
     *                  result.
     *
     * @note            This result must be empty.
     *
     * @param[in, out]  other   Result to move from.
     */
    constexpr void move_from(Result &other) noexcept;

    /**
     * @brief   Union storage for the active success or error payload.
     */
    union Storage {
        ValueStorage value; ///< Success payload or pointer to referent.
        ErrorStorage error; ///< Error payload or pointer to referent.

        constexpr Storage() noexcept {}
        constexpr ~Storage() noexcept {}
    };

    // Held state.
    Storage      m_storage; ///< Active payload storage.
    ResultStatus m_status;  ///< Current result state.
};

} // namespace base::misc

#include <base/misc/result.hpp>
