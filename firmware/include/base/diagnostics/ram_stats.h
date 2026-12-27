#pragma once

#include <base/types/types.h>

namespace base::diagnostics {

/**
 * @brief   RAM usage counters.
 */
struct RamStats {
    // Memory totals.
    base::types::U32 used;  ///< Static bytes plus allocated heap bytes.
    base::types::U32 total; ///< SRAM size in bytes.

    // Region breakdown.
    base::types::U32 static_size;   ///< `.data` and `.bss` bytes.
    base::types::U32 heap_used;     ///< Allocated heap bytes.
    base::types::U32 heap_total;    ///< Heap arena bytes.
    base::types::U32 stack_peak;    ///< Sum of stack high-water marks, bytes.
};

/**
 * @brief   Recomputes the current RAM usage snapshot.
 *
 * @note    The stack peak scans the stack ranges registered with
 *          `register_stack()`; a scan may be slightly stale while an ISR uses
 *          the interrupt stack.
 *
 * @return  Current RAM usage counters.
 */
RamStats ram_stats() noexcept;

/**
 * @brief       Registers one stack range for high-water scanning.
 *
 * @note        Startup only, before the range is first scanned. Each range is
 *              painted with a known pattern before use; the
 *              low-address-to-high-address range must not overlap another
 *              registered range.
 *
 * @param[in]   low_address Lowest address of the stack range.
 * @param[in]   size        Stack size in bytes.
 */
void register_stack(void *low_address, base::types::Size size) noexcept;

} // namespace base::diagnostics
