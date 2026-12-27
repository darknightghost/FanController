#pragma once

#include <base/collection/buffer.h>
#include <base/collection/string_view.h>
#include <base/event/event.h>
#include <base/memory/shared_ptr.h>
#include <base/types/types.h>

namespace uart {

/// Console UART baud rate, bit/s.
inline constexpr base::types::U32 CONSOLE_BAUD = 115'200;

/**
 * @brief   Events posted by one port.
 */
enum class Event : base::types::U16 {
    RxData, ///< The Tty RX ring holds new bytes.
    TxDone, ///< The wire is idle; a sent segment is ready to reclaim.
};

/**
 * @brief       Returns the UART event's qualified name.
 *
 * @param[in]   value   UART event value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Event value) noexcept;

/**
 * @brief   Selects the console.
 */
enum class Which : base::types::U8 {
    Usart0, ///< Control console on PA9/PA10.
    Usart1, ///< Auxiliary console on PA2/PA3.
};

/**
 * @brief       Returns the console port's qualified name.
 *
 * @param[in]   value   Console port value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Which value) noexcept;

/**
 * @brief   Move-only handle for one contiguous TX ring segment.
 *
 * @note    Tty reserves the range in its TX ring and passes the handle to the
 *          port; the port returns it unchanged through `take_sent()` as the
 *          release credential, and Tty frees that range only after the wire is
 *          idle.
 */
class TxSegment {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty handle owning no ring range.
     */
    TxSegment() noexcept;
    TxSegment(const TxSegment &)            = delete;
    TxSegment &operator=(const TxSegment &) = delete;
    /**
     * @brief       Transfers the handle to a new object.
     *
     * @note        Leaves `other` empty.
     *
     * @param[out]  other   Handle to move from.
     */
    TxSegment(TxSegment &&other) noexcept;
    /**
     * @brief       Transfers the handle into this object.
     *
     * @note        Releases this object's current handle before taking
     *              `other`'s and leaves `other` empty.
     *
     * @param[out]  other   Handle to move from.
     *
     * @return      Reference to this handle.
     */
    TxSegment &operator=(TxSegment &&other) noexcept;
    /**
     * @brief   Releases the handle without freeing its ring range.
     *
     * @note    Tty frees the range after reclaim or wire idle.
     */
    ~TxSegment() noexcept;

    // Inspection.
    /**
     * @brief   Returns the segment start in the TX ring.
     *
     * @return  Start of the segment bytes, or null when empty.
     */
    [[nodiscard]] base::types::Byte *data() const noexcept;
    /**
     * @brief   Returns the segment length.
     *
     * @return  Segment length in bytes; 0 when empty, otherwise 1 to 65535.
     */
    [[nodiscard]] base::types::U32 size() const noexcept;
    /**
     * @brief   Tests whether the handle owns a segment.
     *
     * @return  True when the handle is non-empty.
     */
    explicit operator bool() const noexcept;
};

/**
 * @brief   Low-level service of one console port.
 */
class Port : public base::event::IWatched<Event> {
  public:
    // Lifetime.
    /**
     * @brief           Creates the port and enables it.
     *
     * @note            Programs the RX DMA channel from the staging buffer into
     *                  `rx_ring` and enables the USART.
     *
     * @param[in]       which   Console served by this port.
     * @param[in, out]  rx_ring Tty-owned ring receiving copied RX bytes.
     */
    Port(Which which, base::collection::RingBuffer &rx_ring) noexcept;
    /**
     * @brief   Disables the port and releases its transport resources.
     *
     * @note    Runs on the last release: masks interrupts, disables the DMA
     *          channels and USART transfers, clears pending flags and frees the
     *          staging buffer and any held segment handle.
     */
    ~Port() noexcept;

    // Transmission.
    /**
     * @brief       Starts one TX ring segment on the wire.
     *
     * @note        One segment at a time; no queue. The port owns the handle
     *              until `take_sent()` returns it. A segment still waiting in
     *              the sent slot is returned through `take_sent()` and
     *              overwritten only after that. The TX channel's interrupt
     *              stays disabled and the USART `TC` interrupt moves the handle
     *              to the sent slot.
     *
     * @param[in]   segment Contiguous ring range to transmit; 1 to 65535 bytes.
     *
     * @return      False when a segment is in flight; the handle is not moved
     *              then.
     */
    bool send(TxSegment &&segment) noexcept;
    /**
     * @brief   Reclaims the completed segment handle.
     *
     * @note    Called from the `TxDone` callback.
     *
     * @return  The completed handle, or an empty one when none waits.
     */
    TxSegment take_sent() noexcept;
    /**
     * @brief   Reports the transmitter state.
     *
     * @return  True when no segment is in flight and the wire is idle.
     */
    [[nodiscard]] bool tx_idle() const noexcept;
};

/**
 * @brief   Returns a weak-handle copy of the live USART0 port.
 *
 * @note    Task context only; returns an empty handle when no port is alive.
 *          Does not create or enable the port; `console::Tty` does that.
 *
 * @return  Copy of the live port handle, or empty.
 */
base::memory::SharedPtr<Port> usart0() noexcept;

/**
 * @brief   Returns a weak-handle copy of the live USART1 port.
 *
 * @note    Task context only; returns an empty handle when no port is alive.
 *          Does not create or enable the port; `console::Tty` does that.
 *
 * @return  Copy of the live port handle, or empty.
 */
base::memory::SharedPtr<Port> usart1() noexcept;

/**
 * @brief   Initializes the USART and DMA resources.
 *
 * @note    Init phase only. Configures both USARTs, their DMA0 channels and
 *          pins and registers the interrupt resources without enabling either
 *          port or creating it.
 */
void init() noexcept;

} // namespace uart
