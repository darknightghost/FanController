#pragma once

#include <base/collection/span.h>
#include <base/collection/string_view.h>
#include <base/event/watcher.h>
#include <base/io/stream.h>
#include <base/types/types.h>

#include <uart/uart.h>

namespace console {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME = "console";

/**
 * @brief   Console UART selection for command and log framing.
 */
enum class ConsolePort : base::types::U8 {
    Usart0, ///< USART0 console port.
    Usart1, ///< USART1 console port.
};

/**
 * @brief       Returns the console port's qualified name.
 *
 * @param[in]   value   Console port value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(ConsolePort value) noexcept;

/**
 * @brief   Console output stream with TX line checksum controls.
 *
 * @note    Nonblocking `base::io::AsyncOutputStream` whose `write` methods
 *          append to a pending whole-line workspace and whose `flush()`
 *          atomically copies that complete pending line into the Tty committed
 *          TX ring only when the ring has room for every byte; otherwise
 *          `flush()` returns false and retains the complete pending line, with
 *          no byte in the ring (Section 2.3.1). Written bytes feed a
 *          CRC-32/ISO-HDLC accumulator for the current pending line while
 *          tracking is enabled; commit or `discard_line()` resets it. Normal
 *          callers wait for `WriteReady` and retry; only the `log` framing view
 *          calls `flush()` once and `discard_line()` when it fails.
 */
class OutputStream : public base::io::AsyncOutputStream {
  public:
    // Line writing.
    /**
     * @brief       Appends one byte to the pending line workspace.
     *
     * @note        Nonblocking; never commits the line or touches the TX ring.
     *
     * @param[in]   value   Byte to append.
     *
     * @return      1 when accepted, 0 when the pending workspace is full.
     */
    base::types::Size write(base::types::Byte value) noexcept override;
    /**
     * @brief       Appends as many bytes as the pending workspace accepts.
     *
     * @note        Nonblocking; never commits the line or touches the TX ring.
     *
     * @param[in]   bytes   Bytes to append.
     *
     * @return      Accepted byte count, from 0 through `bytes.size()`.
     */
    base::types::Size write(base::collection::Span<const base::types::Byte>
                                bytes) noexcept override;

    // Line commit and discard.
    /**
     * @brief   Atomically commits the complete pending line to the TX ring.
     *
     * @note    Copies the line into the committed TX ring only when the ring
     *          has room for every byte.
     *
     * @return  True when the whole pending line was committed, clearing it and
     *          resetting its CRC; false when the ring cannot hold the whole
     *          line, with the complete pending line retained for retry.
     */
    bool flush() noexcept override;
    /**
     * @brief   Clears the pending line workspace without committing.
     *
     * @note    Resets the pending line length and CRC; no byte enters the TX
     *          ring.
     */
    void discard_line() noexcept;

    // Line checksum.
    /**
     * @brief   Reports whether line CRC tracking is on.
     *
     * @return  True when written bytes feed the CRC accumulator.
     */
    [[nodiscard]] bool checksum_enabled() const noexcept;
    /**
     * @brief       Turns line CRC tracking on or off.
     *
     * @note        Set before the first byte of a line; the accumulator is not
     *              recomputed.
     *
     * @param[in]   enabled Track or stop tracking.
     */
    void set_checksum_enabled(bool enabled) noexcept;
    /**
     * @brief   Appends the checksum suffix when tracking is on.
     *
     * @note    Appends `#` and the eight uppercase hexadecimal digits of the
     *          CRC-32 over the current line's bytes; the suffix is not covered.
     *          Tracking off does nothing.
     */
    void append_checksum() noexcept;

    // Transmitter status.
    /**
     * @brief   Reports whether all committed output has left the UART.
     *
     * @return  True when no committed bytes remain in the ring, no segment is
     *          in flight and the wire is idle.
     */
    [[nodiscard]] bool tx_idle() const noexcept;
};

/**
 * @brief   Taskless owner of one console's UART, rings, streams and echo.
 *
 * @note    The executor reserves two module-static storage slots, each aligned
 *          and sized for `Tty`, with no constructed object initially. The
 *          system_task constructs and initializes both Tty objects by placement
 *          new in those slots after the startup self-test using the watchers
 *          registered by the parked terminal tasks; both parked terminal tasks
 *          wait until the system_task reports that both Ttys are initialized
 *          and then releases them, handing ownership of each Tty to its
 *          terminal task. Before that release neither terminal touches either
 *          slot or opens a port. The Tty registers the port's `RxData` and
 *          `TxDone` callbacks on its watcher, so callbacks and ordinary stream
 *          calls run in the owning terminal task's context. The owning terminal
 *          task explicitly calls the destructor of its constructed Tty exactly
 *          once during normal shutdown; the static storage is not freed, the
 *          system_task never destroys a Tty, no destructor runs for an
 *          unconstructed slot, and abnormal reset runs none. A `log` framing
 *          view writes the TX ring from the logging caller's context under the
 *          log critical section; ring updates reachable from more than one
 *          context use short scheduler critical sections. It owns both the
 *          provisionally 1152 B committed TX ring and the provisionally 1152 B
 *          pending line workspace; echo commits bytes directly into the TX
 *          ring, bypassing the pending line workspace and dropping bytes when
 *          the ring is full. The Tty input stream carries raw input bytes;
 *          `read_line` consumes and strips CRLF or lone LF, and returns 0 with
 *          nothing consumed when no complete line is available and the span is
 *          not full. Echo is enabled by default and echoes subsequent input
 *          bytes with Linux terminal behavior, bypassing line CRC.
 */
class Tty {
  public:
    // Lifetime.
    /**
     * @brief           Creates the Tty and its port on the given watcher.
     *
     * @param[in]       which   Console served by this Tty.
     * @param[in, out]  watcher Terminal task watcher for port callbacks.
     */
    Tty(uart::Which which, base::event::Watcher &watcher) noexcept;
    /**
     * @brief   Unregisters watch handles, then releases port and rings.
     */
    ~Tty() noexcept;

    // Copy and move bans.
    /** @brief Tty cannot be copied. */
    Tty(const Tty &) = delete;
    /** @brief Tty cannot be copy-assigned. */
    Tty &operator=(const Tty &) = delete;
    /** @brief Tty cannot be moved. */
    Tty(Tty &&) = delete;
    /** @brief Tty cannot be move-assigned. */
    Tty &operator=(Tty &&) = delete;

    // Stream access.
    /**
     * @brief   Returns the nonblocking input stream.
     *
     * @return  Input stream over the Tty RX ring.
     */
    base::io::AsyncInputStream &input() noexcept;
    /**
     * @brief   Returns the console output stream.
     *
     * @return  Output stream over the pending whole-line workspace and TX ring.
     */
    OutputStream &output() noexcept;

    // Echo control.
    /**
     * @brief   Reports the echo switch.
     *
     * @return  True when subsequent input bytes are echoed.
     */
    [[nodiscard]] bool echo_enabled() const noexcept;
    /**
     * @brief       Changes the echo switch for subsequent input bytes.
     *
     * @param[in]   enabled Enable or disable echo.
     */
    void set_echo_enabled(bool enabled) noexcept;
};

} // namespace console
