#include <base/sync/spinlock.h>

#include <base/memory/allocator.h>
#include <base/memory/placement_new.h>

#include <base/diagnostics/abort.h>
#include <base/heap/heap.h>
#include <base/types/types.h>

#include <3rdparty/tinyalloc/tinyalloc.h>

// Linker-provided SRAM arena bounds.
extern "C" {
extern base::types::U8 __heap_arena_start[]; ///< Heap arena start.
extern base::types::U8 __heap_arena_end[];   ///< Heap arena end.
}

namespace {

using base::types::Size;
using base::types::U32;
using base::types::U8;
using base::types::UintPtr;

constexpr Size HEAP_ALIGNMENT        = 8;           ///< Alignment, bytes.
constexpr Size HEAP_SPLIT_THRESHOLD  = 16;          ///< Min split size, bytes.
constexpr Size TINYALLOC_HEAP_BYTES  = 16;          ///< Pool header, bytes.
constexpr Size TINYALLOC_BLOCK_BYTES = 12;          ///< Block header, bytes.
constexpr U32  ALLOC_MAGIC           = 0x5A11C0DEU; ///< Live-block marker.

/**
 * @brief   Header stored immediately before every payload block.
 */
struct alignas(8) AllocHeader {
    Size size;  ///< Requested payload bytes.
    U32  magic; ///< Live-block marker.
};

// The header size must preserve the payload alignment.
static_assert(sizeof(AllocHeader) == 8);
static_assert(alignof(AllocHeader) == HEAP_ALIGNMENT);

/**
 * @brief   Aligned bounds of the linker-provided heap arena.
 */
struct ArenaRange {
    UintPtr start; ///< First 8-byte aligned address in the arena.
    UintPtr end;   ///< First address after the aligned arena.
};

base::sync::SpinLock heap_lock;                ///< Serializes tinyalloc access.
bool                 heap_initialized = false; ///< True after `ta_init()`.
Size                 heap_used_bytes  = 0;     ///< Requested payload bytes.

/**
 * @brief   Returns the aligned arena bounds, trapping on a broken layout.
 *
 * @return  Aligned arena start and end addresses.
 */
ArenaRange arena_range() noexcept
{
    // Reject inverted bounds and unalignable arena starts.
    UintPtr const raw_start = reinterpret_cast<UintPtr>(__heap_arena_start);
    UintPtr const raw_end   = reinterpret_cast<UintPtr>(__heap_arena_end);
    if (raw_end < raw_start) {
        base::diagnostics::abort();
    }
    if (raw_start > (static_cast<UintPtr>(-1) - (HEAP_ALIGNMENT - 1))) {
        base::diagnostics::abort();
    }

    // Round the arena inward to the heap alignment.
    UintPtr const start
        = (raw_start + (HEAP_ALIGNMENT - 1)) & ~(HEAP_ALIGNMENT - 1);
    UintPtr const end = raw_end & ~(HEAP_ALIGNMENT - 1);
    if (end < start) {
        base::diagnostics::abort();
    }
    return {start, end};
}

/**
 * @brief       Checks that a tinyalloc allocation request cannot wrap.
 *
 * @param[in]   bytes   Payload byte count.
 *
 * @return      Safe non-zero tinyalloc request size.
 */
Size checked_request(Size bytes) noexcept
{
    // Map an empty request to one byte so tinyalloc never sees zero.
    Size const payload = (bytes == 0) ? 1 : bytes;

    // Reserve room for the header and worst-case alignment padding.
    Size const limit
        = static_cast<Size>(-1) - sizeof(AllocHeader) - (HEAP_ALIGNMENT - 1);
    if (payload > limit) {
        base::diagnostics::abort();
    }
    return payload;
}

/**
 * @brief   Lazily initializes tinyalloc over the linker arena.
 *
 * @note    The caller must hold `heap_lock`.
 */
void initialize_heap() noexcept
{
    // Validate that the arena can hold tinyalloc metadata and two blocks.
    ArenaRange const arena = arena_range();
    Size const       bytes = arena.end - arena.start;
    if (bytes < (TINYALLOC_HEAP_BYTES
                 + 2 * (TINYALLOC_BLOCK_BYTES + HEAP_SPLIT_THRESHOLD))) {
        base::diagnostics::abort();
    }

    // Each metadata block must leave at least one minimum split block of data.
    Size blocks = (bytes - TINYALLOC_HEAP_BYTES)
                  / (TINYALLOC_BLOCK_BYTES + HEAP_SPLIT_THRESHOLD);
    // Keep the data start aligned to the heap alignment.
    blocks &= ~static_cast<Size>(1U);
    if (blocks < 2) {
        base::diagnostics::abort();
    }

    // Initialize tinyalloc and mark the heap ready.
    void const *const start_addr = reinterpret_cast<void const *>(arena.start);
    void const *const end_addr   = reinterpret_cast<void const *>(arena.end);
    if (! ta_init(start_addr, end_addr, static_cast<size_t>(blocks),
                  static_cast<size_t>(HEAP_SPLIT_THRESHOLD),
                  static_cast<size_t>(HEAP_ALIGNMENT))) {
        base::diagnostics::abort();
    }
    heap_initialized = true;
}

/**
 * @brief       Validates and returns the header before a payload pointer.
 *
 * @param[in]   memory  Payload pointer.
 *
 * @return      Pointer to the block header.
 */
AllocHeader *block_header(void *memory) noexcept
{
    auto *const bytes = static_cast<U8 *>(memory);
    auto *const header
        = reinterpret_cast<AllocHeader *>(bytes - sizeof(AllocHeader));
    if (header->magic != ALLOC_MAGIC) {
        base::diagnostics::abort();
    }
    return header;
}

/**
 * @brief       Validates and returns the header before a const payload pointer.
 *
 * @param[in]   memory  Payload pointer.
 *
 * @return      Pointer to the block header.
 */
const AllocHeader *block_header(const void *memory) noexcept
{
    auto const *const bytes = static_cast<const U8 *>(memory);
    auto const *const header
        = reinterpret_cast<const AllocHeader *>(bytes - sizeof(AllocHeader));
    if (header->magic != ALLOC_MAGIC) {
        base::diagnostics::abort();
    }
    return header;
}

} // namespace

namespace base::memory {

/**
 * @brief   Allocates one block from the base heap wrapper.
 */
void *allocate(Size bytes) noexcept
{
    // Size the request and serialize heap access.
    Size const                      payload = checked_request(bytes);
    Size const                      request = sizeof(AllocHeader) + payload;
    base::sync::SpinLockGuard const guard(heap_lock);
    if (! heap_initialized) {
        initialize_heap();
    }

    // Allocate the header and payload from tinyalloc.
    void *const raw = ta_alloc(static_cast<size_t>(request));
    if (raw == nullptr) {
        base::diagnostics::abort();
    }

    // Write the header and publish the payload pointer and usage count.
    auto *const header = ::new (raw) AllocHeader;
    header->size       = bytes;
    header->magic      = ALLOC_MAGIC;
    heap_used_bytes += bytes;
    return static_cast<U8 *>(raw) + sizeof(AllocHeader);
}

/**
 * @brief   Releases one block allocated by `allocate()`.
 */
void deallocate(void *memory) noexcept
{
    // Treat null as a no-op.
    if (memory == nullptr) {
        return;
    }

    // Validate the block header while serializing heap access.
    base::sync::SpinLockGuard const guard(heap_lock);
    AllocHeader *const              header = block_header(memory);
    Size const                      bytes  = header->size;
    header->magic                          = 0;

    // Return the block to tinyalloc and update usage.
    if (! ta_free(header)) {
        base::diagnostics::abort();
    }
    heap_used_bytes -= bytes;
}

namespace detail {

/**
 * @brief   Returns the requested payload size of one allocator block.
 */
Size allocation_size(const void *memory) noexcept
{
    if (memory == nullptr) {
        base::diagnostics::abort();
    }
    return block_header(memory)->size;
}

} // namespace detail

} // namespace base::memory

namespace base::heap {

/**
 * @brief   Returns the allocated heap bytes.
 */
Size used_bytes() noexcept
{
    base::sync::SpinLockGuard const guard(heap_lock);
    return heap_initialized ? heap_used_bytes : 0;
}

/**
 * @brief   Returns the heap arena size.
 */
Size total_bytes() noexcept
{
    ArenaRange const arena = arena_range();
    return arena.end - arena.start;
}

} // namespace base::heap
