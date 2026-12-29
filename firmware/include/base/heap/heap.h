#pragma once

#include <base/types/types.h>

namespace base::heap {

/**
 * @brief   Returns the allocated heap bytes.
 *
 * @note    The heap is initialized lazily by the first
 *          `base::memory::allocate()` call; before that call this returns zero.
 *
 * @return  Currently allocated bytes in the base heap arena.
 */
base::types::Size used_bytes() noexcept;

/**
 * @brief   Returns the heap arena size.
 *
 * @note    Reports the configured arena size without initializing the heap.
 *
 * @return  Total bytes available in the base heap arena.
 */
base::types::Size total_bytes() noexcept;

} // namespace base::heap
