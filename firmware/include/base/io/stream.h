#pragma once

#include <base/types/types.h>

#include <base/collection/span.h>

#include <base/event/event.h>

namespace base::io {

/**
 * @brief   Event posted when an input stream has data to read.
 */
enum class InputEvent : base::types::U16 {
    ReadReady,  ///< At least one byte can be read or a line is complete.
};

/**
 * @brief   Event posted when an output stream can accept data.
 */
enum class OutputEvent : base::types::U16 {
    WriteReady, ///< The stream has room for at least one byte.
};

/**
 * @brief   Nonblocking byte input interface.
 *
 * @note    Every method returns immediately; no method blocks or waits for
 *          data. A caller that gets no progress waits for readiness on an
 *          `AsyncInputStream` before retrying.
 */
class InputStream {
  public:
    /**
     * @brief   Reports the next byte without consuming it.
     *
     * @return  The next byte as 0-255, or -1 when no byte is available.
     */
    virtual base::types::S32 peek() noexcept = 0;
    /**
     * @brief   Consumes one byte.
     *
     * @return  The byte as 0-255, or -1 when no byte is available.
     */
    virtual base::types::S32 read_byte() noexcept = 0;
    /**
     * @brief           Copies available bytes into `out`.
     *
     * @param[in, out]  out Destination; the first `return` bytes are written.
     *
     * @return          Copied byte count, or 0 when no byte is available.
     */
    virtual base::types::Size
        read(base::collection::Span<base::types::Byte> out) noexcept = 0;
    /**
     * @brief           Reads one line from the stream without waiting.
     *
     * @note            Returns 0 with nothing consumed when no complete line is
     *                  available and `out` is not full. When a line terminator
     *                  is reached, the bytes before it are copied, the
     *                  terminator (CRLF or lone LF) is consumed and stripped,
     *                  and the copied count is returned; the remainder stays in
     *                  the stream. When `out` fills before a terminator, the
     *                  copied count is returned immediately and the remainder
     *                  stays; the caller must read it with further calls. A
     *                  complete empty line consumes its terminator and returns
     *                  0.
     *
     * @param[in, out]  out Destination for the line bytes, without terminator.
     *
     * @return          Copied byte count, or 0 when no complete line is
     *                  available and the span is not full.
     */
    virtual base::types::S32
        read_line(base::collection::Span<base::types::Byte> out) noexcept = 0;
};

/**
 * @brief   Nonblocking byte output interface.
 *
 * @note    Every method returns immediately; no method blocks or waits for
 *          room. Partial writes are allowed, and a caller that cannot make
 *          progress waits for readiness on an `AsyncOutputStream` before
 *          retrying.
 */
class OutputStream {
  public:
    /**
     * @brief       Writes one byte when the stream has room.
     *
     * @param[in]   value   Byte to append.
     *
     * @return      1 when accepted, 0 when the stream has no room.
     */
    virtual base::types::Size write(base::types::Byte value) noexcept = 0;
    /**
     * @brief       Appends as many bytes as the stream accepts.
     *
     * @param[in]   bytes   Bytes to append.
     *
     * @return      Accepted byte count, from 0 through `bytes.size()`.
     */
    virtual base::types::Size
        write(base::collection::Span<const base::types::Byte> bytes) noexcept
        = 0;
    /**
     * @brief   Attempts to commit buffered output.
     *
     * @note    The stream defines its commit granularity; no method blocks or
     *          waits. When commit cannot finish, buffered bytes are retained
     *          for a later call.
     *
     * @return  True when no buffered output remains, false when buffered output
     *          remains for a later attempt.
     */
    virtual bool flush() noexcept = 0;
};

/**
 * @brief   Nonblocking input stream with readiness notification.
 */
class AsyncInputStream :
    public InputStream,
    public base::event::IWatched<InputEvent> {};

/**
 * @brief   Nonblocking output stream with readiness notification.
 */
class AsyncOutputStream :
    public OutputStream,
    public base::event::IWatched<OutputEvent> {};

} // namespace base::io
