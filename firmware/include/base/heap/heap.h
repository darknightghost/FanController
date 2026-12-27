#pragma once

#include <base/types/types.h>

namespace base::heap {

/**
 * @brief   Returns the allocated heap bytes.
 *
 * @return  Currently allocated bytes in the base heap arena.
 */
base::types::Size used_bytes() noexcept;

/**
 * @brief   Returns the heap arena size.
 *
 * @return  Total bytes available in the base heap arena.
 */
base::types::Size total_bytes() noexcept;

} // namespace base::heap
