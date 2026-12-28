#pragma once

#include <base/collection/span.h>
#include <base/collection/string_view.h>
#include <base/memory/shared_ptr.h>
#include <base/memory/unique_ptr.h>
#include <base/misc/flags.h>
#include <base/result/result.h>
#include <base/types/types.h>

namespace flashrom {

/// Erase unit in bytes.
inline constexpr base::types::Size PAGE_SIZE = 1024;
/// Program unit in bytes.
inline constexpr base::types::Size WORD_SIZE = 4;

/**
 * @brief   The reason a mapped read failed.
 */
enum class Error : base::types::U8 {
    OutOfRange, ///< The virtual range leaves the storage region.
};

/**
 * @brief       Returns the read error's qualified name.
 *
 * @param[in]   value   Read error value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Error value) noexcept;

/**
 * @brief   Error flags raised by one FMC request.
 */
enum class StatusFlag : base::types::U8 {
    ProgramError = 1u << 0, ///< `PGERR` was raised during the call.
    ProtectError = 1u << 1, ///< `WPERR` was raised during the call.
};
DECLARE_FLAGS(StatusFlag);

/**
 * @brief   Read access to the recorder region.
 *
 * @note    The reader is immutable and lock-free; `init()` creates it once and
 *          every caller works on a `SharedPtr` copy. Reads need no FMC
 *          operation.
 */
class Reader {
  public:
    /**
     * @brief       Maps a region range as flash bytes.
     *
     * @note        The span aliases the flash array and copies nothing; a later
     *              program of the same bytes changes what the span shows.
     *
     * @param[in]   address Virtual byte address inside the region.
     * @param[in]   size    Bytes to view; `address + size` stays inside the
     *                      region.
     *
     * @return      The mapped bytes, or `Error::OutOfRange`.
     */
    [[nodiscard]] base::result::
        Result<base::collection::Span<const base::types::Byte>, Error>
        read(base::types::U32 address, base::types::Size size) const noexcept;
};

/**
 * @brief   The single writer of the region.
 *
 * @note    One instance at a time, created only by `flashrom::writer()`; the
 *          object holds the FMC unlocked for its lifetime. Holding the writer
 *          is the write permission of the region.
 */
class Writer {
  public:
    // Lifetime.
    /** @brief Writer cannot be copied. */
    Writer(const Writer &) = delete;
    /** @brief Writer cannot be copy-assigned. */
    Writer &operator=(const Writer &) = delete;
    /** @brief Writer cannot be moved. */
    Writer(Writer &&) = delete;
    /** @brief Writer cannot be move-assigned. */
    Writer &operator=(Writer &&) = delete;

    /**
     * @brief   Relocks the FMC.
     */
    ~Writer() noexcept;

    // Storage operations.
    /**
     * @brief       Erases one page.
     *
     * @note        Blocks until the operation completes; the core is frozen
     *              meanwhile. A range or alignment violation ends in
     *              `platform::reboot_abnormal()` before the FMC is commanded.
     *              The caller feeds the watchdog immediately after every return
     *              (Section 2.12.4).
     *
     * @param[in]   page_address    Virtual address inside the page; 1 KB
     *                              aligned.
     *
     * @return      The error flags the erase raised.
     */
    StatusFlags erase(base::types::U32 page_address) noexcept;

    /**
     * @brief       Programs bytes into erased flash.
     *
     * @note        Blocks per word; the core is frozen during each word. A
     *              range or alignment violation ends in
     *              `platform::reboot_abnormal()` before the FMC is commanded. A
     *              word-aligned start programs 32-bit words; a `4n + 2` span
     *              ends with one 16-bit halfword. The caller feeds the watchdog
     *              immediately after every return (Section 2.12.4).
     *
     * @param[in]   address Virtual address, 2-byte aligned.
     * @param[in]   bytes   Bytes to program; none when empty.
     *
     * @return      The error flags the program raised.
     */
    StatusFlags
        write(base::types::U32                                address,
              base::collection::Span<const base::types::Byte> bytes) noexcept;

  private:
    /** @brief Grants `writer()` access to the private constructor. */
    friend base::memory::UniquePtr<Writer> writer() noexcept;

    /**
     * @brief   Creates the writer while the FMC is locked.
     *
     * @note    Only `writer()` calls it; the acquisition unlocks the FMC and
     *          the object relocks it on destruction. A wrong region base or
     *          size is a build defect.
     */
    Writer() noexcept;
};

/**
 * @brief       Initializes the region and the FMC state.
 *
 * @note        Startup only, before the first `recorder` access. Unlocks the
 *              FMC, writes `FMC_WSEN` back with `BPEN` set and `WSEN`
 *              unchanged, relocks the FMC, creates the reader and publishes the
 *              region size. Registers no interrupt. The region base and size
 *              must match the generated configuration; a wrong pair is a build
 *              defect.
 *
 * @param[in]   base_address    Physical start of the region.
 * @param[in]   size            Region size in bytes.
 */
void init(base::types::U32 base_address, base::types::Size size) noexcept;

/**
 * @brief   Reports the region size.
 *
 * @return  Usable storage in bytes at virtual address 0.
 */
base::types::Size storage_size() noexcept;

/**
 * @brief   Returns the reader.
 *
 * @note    Task context only.
 *
 * @return  The reader created by `init`.
 */
base::memory::SharedPtr<const Reader> reader() noexcept;

/**
 * @brief   Returns the writer.
 *
 * @note    Acquisition masks interrupts, writes the two unlock keys, verifies
 *          that `LK` is clear and returns with the mask restored. A second
 *          acquisition while one writer is alive returns an empty pointer.
 *          Holding the writer while doing unrelated work is a caller defect.
 *
 * @return  The single writer, or an empty pointer while one is alive.
 */
base::memory::UniquePtr<Writer> writer() noexcept;

} // namespace flashrom
