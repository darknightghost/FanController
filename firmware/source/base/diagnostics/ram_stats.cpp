#include <base/diagnostics/ram_stats.h>

#include <base/diagnostics/abort.h>
#include <base/heap/heap.h>
#include <base/types/types.h>

// Linker-provided memory bounds.
extern "C" {
extern base::types::U8 __sram_start[]; ///< SRAM region start.
extern base::types::U8 __sram_end[];   ///< SRAM region end.
extern base::types::U8 __data_start[]; ///< Initialized data start.
extern base::types::U8 __data_end[];   ///< Initialized data end.
extern base::types::U8 __bss_start[];  ///< Zero-initialized data start.
extern base::types::U8 __bss_end[];    ///< Zero-initialized data end.
}

namespace {

using base::types::Size;
using base::types::U32;
using base::types::U8;
using base::types::UintPtr;

constexpr U32  STACK_PAINT_WORD     = 0xCCCCCCCCU; ///< Stack paint pattern.
constexpr Size STACK_RANGE_CAPACITY = 16;          ///< Registered range
                                                   ///< capacity.
constexpr Size WORD_BYTES           = 4;           ///< Stack scan word size.

/**
 * @brief   One registered thread stack range.
 */
struct StackRange {
    U8  *low;  ///< Lowest address in the stack range.
    Size size; ///< Range size, bytes.
};

StackRange stack_ranges[STACK_RANGE_CAPACITY] {}; ///< Registered stack
                                                  ///< ranges.
Size       stack_range_count = 0;                 ///< Number of registered
                                                  ///< ranges.

/**
 * @brief       Returns a pointer as an unsigned address.
 *
 * @param[in]   pointer Pointer to convert.
 *
 * @return      Integer address value.
 */
UintPtr address_of(const void *pointer) noexcept
{
    return reinterpret_cast<UintPtr>(pointer);
}

/**
 * @brief       Computes one stack range's high-water mark.
 *
 * @param[in]   range   Registered stack range.
 *
 * @return      Peak used bytes in the range.
 */
U32 stack_peak_of(const StackRange &range) noexcept
{
    auto const *const words = reinterpret_cast<const U32 *>(range.low);
    Size const        count = range.size / WORD_BYTES;

    // Find the first word whose paint pattern was overwritten.
    Size first_used = count;
    for (Size index = 0; index < count; ++index) {
        if (words[index] != STACK_PAINT_WORD) {
            first_used = index;
            break;
        }
    }

    // Used bytes run from the first overwritten word to the range end.
    return static_cast<U32>((count - first_used) * WORD_BYTES);
}

} // namespace

namespace base::diagnostics {

/**
 * @brief   Recomputes the current RAM usage snapshot.
 */
RamStats ram_stats() noexcept
{
    // Read linker and runtime counters.
    UintPtr const data_start = address_of(__data_start);
    UintPtr const data_end   = address_of(__data_end);
    UintPtr const bss_start  = address_of(__bss_start);
    UintPtr const bss_end    = address_of(__bss_end);
    UintPtr const sram_start = address_of(__sram_start);
    UintPtr const sram_end   = address_of(__sram_end);
    if ((data_end < data_start) || (bss_end < bss_start)
        || (sram_end < sram_start)) {
        base::diagnostics::abort();
    }

    U32 const static_size
        = static_cast<U32>((data_end - data_start) + (bss_end - bss_start));
    U32 const total      = static_cast<U32>(sram_end - sram_start);
    U32 const heap_used  = static_cast<U32>(base::heap::used_bytes());
    U32 const heap_total = static_cast<U32>(base::heap::total_bytes());

    // Scan registered stack high-water marks.
    U32 stack_peak = 0;
    for (Size index = 0; index < stack_range_count; ++index) {
        stack_peak += stack_peak_of(stack_ranges[index]);
    }

    // Publish the collected usage values.
    RamStats stats {};
    stats.used        = static_size + heap_used;
    stats.total       = total;
    stats.static_size = static_size;
    stats.heap_used   = heap_used;
    stats.heap_total  = heap_total;
    stats.stack_peak  = stack_peak;
    return stats;
}

/**
 * @brief   Registers one stack range for high-water scanning.
 */
void register_stack(void *low_address, Size size) noexcept
{
    // Validate arguments, word alignment, and pool capacity.
    if ((low_address == nullptr) || (size == 0)
        || ((address_of(low_address) % WORD_BYTES) != 0)
        || ((size % WORD_BYTES) != 0)
        || (stack_range_count >= STACK_RANGE_CAPACITY)) {
        base::diagnostics::abort();
    }

    // Reject wraparound and overlap with an existing range.
    UintPtr const low = address_of(low_address);
    if (low > (static_cast<UintPtr>(-1) - size)) {
        base::diagnostics::abort();
    }
    UintPtr const high = low + size;
    for (Size index = 0; index < stack_range_count; ++index) {
        UintPtr const other_low  = address_of(stack_ranges[index].low);
        UintPtr const other_high = other_low + stack_ranges[index].size;
        if ((low < other_high) && (other_low < high)) {
            base::diagnostics::abort();
        }
    }

    // Store the new range.
    StackRange &range = stack_ranges[stack_range_count];
    range.low         = static_cast<U8 *>(low_address);
    range.size        = size;
    ++stack_range_count;
}

} // namespace base::diagnostics
