#include <base/diagnostics/abort.h>
#include <base/traits/type_traits.h>

#include <base/types/types.h>

static_assert(base::traits::IsSame<base::types::Size, decltype(sizeof(0))>,
              "base::types::Size must match the compiler size type");

#if defined(__GNUC__) && ! defined(__clang__)
    // Prevent GCC from folding the byte loops back into calls to these helpers.
    #define BASE_RUNTIME_LOOP_ATTRIBUTE \
        __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
    #define BASE_RUNTIME_LOOP_ATTRIBUTE
#endif

/**
 * @brief       Fills one memory range with a byte value.
 *
 * @param[out]  destination First byte of the range.
 * @param[in]   value       Byte value written to every byte.
 * @param[in]   count       Number of bytes to write.
 *
 * @return      `destination`.
 */
extern "C" BASE_RUNTIME_LOOP_ATTRIBUTE void *
    memset(void *destination, int value, base::types::Size count) noexcept
{
    auto               *out  = static_cast<unsigned char *>(destination);
    unsigned char const byte = static_cast<unsigned char>(value);
    for (base::types::Size index = 0U; index < count; ++index) {
        out[index] = byte;
    }
    return destination;
}

/**
 * @brief       Copies a non-overlapping memory range.
 *
 * @note        The caller must ensure the two ranges do not overlap.
 *
 * @param[out]  destination First byte of the destination range.
 * @param[in]   source      First byte of the source range.
 * @param[in]   count       Number of bytes to copy.
 *
 * @return      `destination`.
 */
extern "C" BASE_RUNTIME_LOOP_ATTRIBUTE void *memcpy(
    void *destination, const void *source, base::types::Size count) noexcept
{
    auto       *out = static_cast<unsigned char *>(destination);
    auto const *in  = static_cast<const unsigned char *>(source);
    for (base::types::Size index = 0U; index < count; ++index) {
        out[index] = in[index];
    }
    return destination;
}

/**
 * @brief       Copies a possibly overlapping memory range.
 *
 * @param[out]  destination First byte of the destination range.
 * @param[in]   source      First byte of the source range.
 * @param[in]   count       Number of bytes to copy.
 *
 * @return      `destination`.
 */
extern "C" BASE_RUNTIME_LOOP_ATTRIBUTE void *memmove(
    void *destination, const void *source, base::types::Size count) noexcept
{
    auto                      *out = static_cast<unsigned char *>(destination);
    auto const                *in  = static_cast<const unsigned char *>(source);
    base::types::UintPtr const out_address
        = reinterpret_cast<base::types::UintPtr>(destination);
    base::types::UintPtr const in_address
        = reinterpret_cast<base::types::UintPtr>(source);

    // Copy forwards when the destination lies before the source.
    if (out_address < in_address) {
        for (base::types::Size index = 0U; index < count; ++index) {
            out[index] = in[index];
        }
    } else if (out_address > in_address) {
        // Copy backwards so overlapping bytes are not overwritten early.
        for (base::types::Size index = count; index > 0U; --index) {
            out[index - 1U] = in[index - 1U];
        }
    }
    return destination;
}

/**
 * @brief       Compares two memory ranges lexicographically.
 *
 * @param[in]   left    First range.
 * @param[in]   right   Second range.
 * @param[in]   count   Number of bytes to compare.
 *
 * @return      Zero when equal, otherwise the signed first-byte difference.
 */
extern "C" BASE_RUNTIME_LOOP_ATTRIBUTE int memcmp(
    const void *left, const void *right, base::types::Size count) noexcept
{
    auto const *left_bytes  = static_cast<const unsigned char *>(left);
    auto const *right_bytes = static_cast<const unsigned char *>(right);
    for (base::types::Size index = 0U; index < count; ++index) {
        if (left_bytes[index] != right_bytes[index]) {
            return static_cast<int>(left_bytes[index])
                   - static_cast<int>(right_bytes[index]);
        }
    }
    return 0;
}

/**
 * @brief   Traps when a pure virtual call reaches an abstract interface.
 */
extern "C" [[noreturn]] void __cxa_pure_virtual() noexcept
{
    base::diagnostics::abort();
}

#undef BASE_RUNTIME_LOOP_ATTRIBUTE
