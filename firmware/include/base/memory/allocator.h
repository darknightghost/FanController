#pragma once

#include <base/types/types.h>

namespace base::memory {

/**
 * @brief       Allocates one block from the base heap wrapper.
 *
 * @note        The firmware heap is budgeted and allocation exhaustion is a
 *              defect, so this function never returns null. The returned block
 *              is aligned for any firmware object. Serializes access
 *              internally. The first call lazily initializes the heap arena.
 *              Must run in boot or task context, never in an ISR or a
 *              critical section.
 *
 * @param[in]   bytes   Requested block size in bytes.
 *
 * @return      Non-null pointer to the allocated block.
 */
void *allocate(base::types::Size bytes) noexcept;

/**
 * @brief       Releases one block allocated by `allocate()`.
 *
 * @note        `memory` must be a block returned by `allocate()` that has not
 *              been released; null is ignored.
 *
 * @param[in]   memory  Block to release, or null.
 */
void deallocate(void *memory) noexcept;

namespace detail {

/**
 * @brief       Returns the requested payload size of one allocator block.
 *
 * @note        `memory` must be a live block returned by `allocate()`.
 *
 * @param[in]   memory  Non-null block to inspect.
 *
 * @return      Payload size requested when the block was allocated, bytes.
 */
base::types::Size allocation_size(const void *memory) noexcept;

} // namespace detail

} // namespace base::memory
