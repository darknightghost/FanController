#pragma once

#include <base/types/types.h>

#include <base/collection/span.h>
#include <base/collection/string_view.h>

#include <base/io/stream.h>

namespace base::collection {

/**
 * @brief   An owning linear byte buffer with a capacity and a used length.
 *
 * @note    Implements `OutputStream`: `write` appends up to the remaining
 *          capacity and returns the accepted count, and `flush` is always true.
 */
class LinearBuffer : public base::io::OutputStream {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty buffer with no storage.
     */
    LinearBuffer() noexcept;
    /**
     * @brief       Creates an empty buffer with `buffer_size` bytes of storage.
     *
     * @param[in]   buffer_size Capacity in bytes.
     */
    explicit LinearBuffer(base::types::U32 buffer_size) noexcept;
    /**
     * @brief       Copies the source's storage and used length.
     *
     * @param[in]   other   Buffer to copy.
     */
    LinearBuffer(const LinearBuffer &other) noexcept;
    /**
     * @brief           Steals the source's storage and leaves it empty.
     *
     * @param[in, out]  other   Buffer to move from.
     */
    LinearBuffer(LinearBuffer &&other) noexcept;
    /**
     * @brief   Frees the owned storage.
     */
    ~LinearBuffer() noexcept;
    /**
     * @brief       Copies the source's storage and used length.
     *
     * @param[in]   other   Buffer to copy.
     *
     * @return      A reference to this buffer.
     */
    LinearBuffer &operator=(const LinearBuffer &other) noexcept;
    /**
     * @brief           Frees this storage, then steals the source's storage.
     *
     * @param[in, out]  other   Buffer to move from; left empty.
     *
     * @return          A reference to this buffer.
     */
    LinearBuffer &operator=(LinearBuffer &&other) noexcept;

    // Storage resizing.
    /**
     * @brief       Changes the capacity.
     *
     * @note        With `copy`, the first `min(old data_size, buffer_size)`
     *              bytes survive and `data_size` clamps to the new capacity;
     *              without it the new storage is zeroed and `data_size` becomes
     *              0.
     *
     * @param[in]   buffer_size New capacity in bytes.
     * @param[in]   copy        Preserve the existing prefix.
     */
    void resize_buffer(base::types::U32 buffer_size, bool copy) noexcept;
    /**
     * @brief       Changes the used length inside the capacity.
     *
     * @note        `data_size` must not exceed `buffer_size()`.
     *
     * @param[in]   data_size   New used length in bytes.
     */
    void resize_data(base::types::U32 data_size) noexcept;

    // Output stream.
    /**
     * @brief       Appends one byte when room remains.
     *
     * @param[in]   value   Byte to append.
     *
     * @return      1 when accepted, 0 when full.
     */
    base::types::Size write(base::types::Byte value) noexcept override;
    /**
     * @brief       Appends as many bytes as fit.
     *
     * @param[in]   bytes   Bytes to append.
     *
     * @return      Accepted byte count.
     */
    base::types::Size
        write(Span<const base::types::Byte> bytes) noexcept override;
    /**
     * @brief   Reports that no commit is pending.
     *
     * @return  Always true.
     */
    bool flush() noexcept override;

    // Queries.
    /**
     * @brief   Returns the mutable storage start.
     *
     * @return  Pointer to storage, possibly null when capacity is zero.
     */
    base::types::Byte *data() noexcept;
    /**
     * @brief   Returns the const storage start.
     *
     * @return  Pointer to storage, possibly null when capacity is zero.
     */
    [[nodiscard]] const base::types::Byte *data() const noexcept;
    /**
     * @brief   Returns the capacity.
     *
     * @return  Capacity in bytes.
     */
    [[nodiscard]] base::types::U32 buffer_size() const noexcept;
    /**
     * @brief   Returns the used length.
     *
     * @return  Used length in bytes.
     */
    [[nodiscard]] base::types::U32 data_size() const noexcept;
    /**
     * @brief   Reports whether the used length is zero.
     *
     * @return  True when `data_size()` is zero.
     */
    [[nodiscard]] bool empty() const noexcept;

    // Conversions.
    /**
     * @brief   Views the used bytes as mutable memory.
     *
     * @return  Span over the first `data_size()` bytes.
     */
    operator Span<base::types::Byte>() noexcept;
    /**
     * @brief   Views the used bytes as const memory.
     *
     * @return  Span over the first `data_size()` bytes.
     */
    operator Span<const base::types::Byte>() const noexcept;

  private:
    // Storage and bounds.
    base::types::Byte *m_data;          ///< Owned storage; null when zero
                                        ///< capacity.
    base::types::U32   m_buffer_size;   ///< Capacity in bytes.
    base::types::U32   m_data_size;     ///< Used bytes.
};

/**
 * @brief   Owns `char` text over a `LinearBuffer`; the capacity is fixed per
 *          allocation.
 */
class String {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty string with no storage.
     */
    String() noexcept;
    /**
     * @brief       Creates an empty string with `capacity` bytes of storage.
     *
     * @param[in]   capacity    Storage capacity in characters.
     */
    explicit String(base::types::U32 capacity) noexcept;
    /**
     * @brief       Creates a string holding a copy of `text`.
     *
     * @param[in]   text    Text to copy.
     */
    explicit String(StringView text) noexcept;
    /**
     * @brief       Copies the source's capacity and text.
     *
     * @param[in]   other   String to copy.
     */
    String(const String &other) noexcept;
    /**
     * @brief           Steals the source's storage and leaves it empty.
     *
     * @param[in, out]  other   String to move from.
     */
    String(String &&other) noexcept;
    /**
     * @brief   Frees the owned storage.
     */
    ~String() noexcept;
    /**
     * @brief       Copies the source's capacity and text.
     *
     * @param[in]   other   String to copy.
     *
     * @return      A reference to this string.
     */
    String &operator=(const String &other) noexcept;
    /**
     * @brief           Frees this storage, then steals the source's storage.
     *
     * @param[in, out]  other   String to move from; left empty.
     *
     * @return          A reference to this string.
     */
    String &operator=(String &&other) noexcept;

    // Text assignment.
    /**
     * @brief       Replaces the whole text with `text`.
     *
     * @note        `text.size()` must not exceed `capacity()`.
     *
     * @param[in]   text    Text to copy.
     *
     * @return      A reference to this string.
     */
    String &operator=(StringView text) noexcept;

    // Storage management.
    /**
     * @brief       Changes the capacity.
     *
     * @note        With `copy`, the existing prefix that fits survives; without
     *              it the used length becomes 0.
     *
     * @param[in]   capacity    New capacity in characters.
     * @param[in]   copy        Preserve the existing prefix.
     */
    void resize_buffer(base::types::U32 capacity, bool copy) noexcept;
    /**
     * @brief   Sets the used length to zero.
     */
    void clear() noexcept;

    // Appending.
    /**
     * @brief       Appends one character.
     *
     * @note        The result must fit the current capacity.
     *
     * @param[in]   value   Character to append.
     */
    void append(char value) noexcept;
    /**
     * @brief       Appends a text view.
     *
     * @note        The result must fit the current capacity.
     *
     * @param[in]   text    Text to append.
     */
    void append(StringView text) noexcept;

    // Queries.
    /**
     * @brief   Returns the text start.
     *
     * @return  Pointer to stored characters.
     */
    [[nodiscard]] const char *data() const noexcept;
    /**
     * @brief   Returns the used length.
     *
     * @return  Used character count.
     */
    [[nodiscard]] base::types::U32 size() const noexcept;
    /**
     * @brief   Returns the storage capacity.
     *
     * @return  Capacity in characters.
     */
    [[nodiscard]] base::types::U32 capacity() const noexcept;
    /**
     * @brief   Reports whether the used length is zero.
     *
     * @return  True when `size()` is zero.
     */
    [[nodiscard]] bool empty() const noexcept;

    // Views.
    /**
     * @brief   Views the used text without allocating.
     *
     * @return  Non-owning view of the used characters.
     */
    [[nodiscard]] StringView view() const noexcept;

  private:
    LinearBuffer m_buffer;  ///< Owned text bytes and capacity.
};

/**
 * @brief   An owning wrap-around byte ring implementing both stream interfaces.
 *
 * @note    One writer and one reader context; ring updates shared across task
 *          contexts use a short scheduler critical section. `write` accepts up
 *          to the free space and returns the count; `flush` is always true.
 *          `read_line` follows the `InputStream` contract and leaves an
 *          overlong remainder in the ring.
 */
class RingBuffer : public base::io::InputStream, public base::io::OutputStream {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty ring with no storage.
     */
    RingBuffer() noexcept;
    /**
     * @brief       Creates an empty ring with `buffer_size` bytes of storage.
     *
     * @param[in]   buffer_size Capacity in bytes.
     */
    explicit RingBuffer(base::types::U32 buffer_size) noexcept;
    /**
     * @brief           Steals the source's storage and leaves it empty.
     *
     * @param[in, out]  other   Ring to move from.
     */
    RingBuffer(RingBuffer &&other) noexcept;
    /**
     * @brief   Frees the owned storage.
     */
    ~RingBuffer() noexcept;
    /**
     * @brief           Frees this storage, then steals the source's storage.
     *
     * @param[in, out]  other   Ring to move from; left empty.
     *
     * @return          A reference to this ring.
     */
    RingBuffer &operator=(RingBuffer &&other) noexcept;

    // Clearing.
    /**
     * @brief   Discards all stored bytes.
     */
    void clear() noexcept;

    // Queries.
    /**
     * @brief   Returns the storage capacity.
     *
     * @return  Capacity in bytes.
     */
    [[nodiscard]] base::types::U32 capacity() const noexcept;
    /**
     * @brief   Returns the stored byte count.
     *
     * @return  Used bytes.
     */
    [[nodiscard]] base::types::U32 used() const noexcept;
    /**
     * @brief   Returns the free byte count.
     *
     * @return  Free bytes.
     */
    [[nodiscard]] base::types::U32 free() const noexcept;

    // Input stream.
    /**
     * @brief   Reports the next byte without consuming it.
     *
     * @return  The next byte as 0-255, or -1 when empty.
     */
    base::types::S32 peek() noexcept override;
    /**
     * @brief   Consumes one byte.
     *
     * @return  The byte as 0-255, or -1 when empty.
     */
    base::types::S32 read_byte() noexcept override;
    /**
     * @brief           Copies available bytes into `out`.
     *
     * @param[in, out]  out Destination span.
     *
     * @return          Copied byte count.
     */
    base::types::Size read(Span<base::types::Byte> out) noexcept override;
    /**
     * @brief           Reads one line without waiting.
     *
     * @param[in, out]  out Destination span.
     *
     * @return          Copied byte count per the `InputStream` contract.
     */
    base::types::S32 read_line(Span<base::types::Byte> out) noexcept override;

    // Output stream.
    /**
     * @brief       Appends one byte when room remains.
     *
     * @param[in]   value   Byte to append.
     *
     * @return      1 when accepted, 0 when full.
     */
    base::types::Size write(base::types::Byte value) noexcept override;
    /**
     * @brief       Appends as many bytes as fit.
     *
     * @param[in]   bytes   Bytes to append.
     *
     * @return      Accepted byte count.
     */
    base::types::Size
        write(Span<const base::types::Byte> bytes) noexcept override;
    /**
     * @brief   Reports that no commit is pending.
     *
     * @return  Always true.
     */
    bool flush() noexcept override;

  private:
    // Storage and bounds.
    base::types::Byte *m_data;      ///< Owned storage; null when zero capacity.
    base::types::U32   m_capacity;  ///< Capacity in bytes.
    base::types::U32   m_read;      ///< Next read index.
    base::types::U32   m_write;     ///< Next write index.
    base::types::U32   m_used;      ///< Stored byte count.
};

} // namespace base::collection
