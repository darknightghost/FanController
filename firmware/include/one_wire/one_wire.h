#pragma once

#include <base/collection/span.h>
#include <base/collection/string_view.h>
#include <base/event/event.h>
#include <base/memory/shared_ptr.h>
#include <base/types/types.h>

#include <platform/platform.h>

namespace one_wire {

/// 1-wire bit-timing clock, Hz.
inline constexpr base::types::U32 WIRE_HZ = 1'000'000;
/// TIMER16 prescaler, timer clocks minus one.
inline constexpr base::types::U32 TIMER16_PSC
    = platform::CLK.timer16_hz / WIRE_HZ - 1;

static_assert(platform::CLK.timer16_hz % WIRE_HZ == 0);
static_assert(TIMER16_PSC <= 0xFFFF);

/**
 * @brief   Events posted by one bus.
 */
enum class Event : base::types::U16 {
    ResetDone,  ///< The reset cycle finished and sampled `Presence`.
    WriteDone,  ///< The write ended; the request slot is free.
    ReadDone,   ///< The byte span is filled; the request slot is free.
    SearchDone, ///< The search ended with the written count.
};

/**
 * @brief       Returns the bus event's qualified name.
 *
 * @param[in]   value   Bus event value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Event value) noexcept;

/**
 * @brief   Result of a reset/presence cycle.
 */
enum class Presence : base::types::U8 {
    Absent,     ///< No device answered the reset pulse.
    Present,    ///< At least one device answered.
    StuckLow,   ///< The line stayed low after release; the pin was restarted.
};

/**
 * @brief       Returns the presence result's qualified name.
 *
 * @param[in]   value   Presence result value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Presence value) noexcept;

/**
 * @brief   Selects the bus.
 */
enum class Which : base::types::U8 {
    Ctrl,   ///< Control-point bus on PB5.
    Env,    ///< Ambient bus on PB6.
};

/**
 * @brief       Returns the bus selection's qualified name.
 *
 * @param[in]   value   Bus selection value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Which value) noexcept;

/**
 * @brief   One device's 64-bit ROM code.
 */
struct RomId {
    base::types::U64
        value;  ///< Family code in the low byte, CRC8 in the top byte.
};

/**
 * @brief       Called when one reset/presence cycle completes.
 *
 * @note        Runs in the consuming task's dispatch context with the watcher
 *              lock released; must not block (Section 1.3.1).
 *
 * @param[in]   presence    Presence sampled by the reset cycle.
 */
using ResetDoneCallback = base::event::EventCallback<Presence>;

/**
 * @brief   Called when an asynchronous byte write completes.
 *
 * @note    Runs in the consuming task's dispatch context with the watcher lock
 *          released; must not block (Section 1.3.1).
 */
using WriteDoneCallback = base::event::EventCallback<>;

/**
 * @brief   Called when an asynchronous byte read completes.
 *
 * @note    Runs in the consuming task's dispatch context with the watcher lock
 *          released; must not block (Section 1.3.1).
 */
using ReadDoneCallback = base::event::EventCallback<>;

/**
 * @brief       Called when a ROM search completes.
 *
 * @note        Runs in the consuming task's dispatch context with the watcher
 *              lock released; must not block (Section 1.3.1).
 *
 * @param[in]   count   Number of ROM IDs written to the caller's array.
 */
using SearchDoneCallback = base::event::EventCallback<base::types::U8>;

/**
 * @brief   The service interface of one 1-wire bus.
 */
class Bus : public base::event::IWatched<Event> {
  public:
    // Lifetime.
    /**
     * @brief       Creates the interface of one bus.
     *
     * @note        Only `init` calls it; the pins and the time base are already
     *              configured then.
     *
     * @param[in]   which   Bus served by this interface.
     */
    explicit Bus(Which which) noexcept;
    /**
     * @brief   Releases the interface.
     *
     * @note    Posts the provider's `Released` event when the last copy dies.
     */
    ~Bus() noexcept;

    // Bus transactions.
    /**
     * @brief   Starts a reset/presence cycle.
     *
     * @note    Posts `ResetDone` with the sampled presence.
     *
     * @return  False while the bus holds a request; nothing starts then.
     */
    bool reset() noexcept;
    /**
     * @brief       Starts an asynchronous byte write.
     *
     * @note        Posts `WriteDone` after the last slot; `bytes` must stay
     *              valid until then, the request stores the span, not the data.
     *
     * @param[in]   bytes   One or more bytes, each sent least-significant bit
     *                      first.
     *
     * @return      False while the bus holds a request.
     */
    bool write_bytes(
        base::collection::Span<const base::types::Byte> bytes) noexcept;
    /**
     * @brief       Starts an asynchronous byte read.
     *
     * @note        Posts `ReadDone` after the last slot; `out` must stay valid
     *              until then.
     *
     * @param[out]  out Destination for one or more sampled bytes.
     *
     * @return      False while the bus holds a request.
     */
    bool read_bytes(base::collection::Span<base::types::Byte> out) noexcept;
    /**
     * @brief       Starts a ROM search.
     *
     * @note        Posts `SearchDone` with the number of IDs written; `out`
     *              must stay valid until then; the search stops at `out.size()`
     *              devices or on the first invalid slot.
     *
     * @param[out]  out Destination for the found ROM IDs.
     *
     * @return      False while the bus holds a request.
     */
    bool search(base::collection::Span<RomId> out) noexcept;

    // Cancellation.
    /**
     * @brief   Cancels any operation in flight and returns the bus to idle
     *          high.
     *
     * @note    Task context only. Abandons the active request, releases the
     *          line high, clears the request slot and posts no completion for
     *          the cancelled operation; a late hardware completion is ignored.
     *          Idempotent when the bus is already idle. A completion already
     *          queued before the call is discarded by the cancelling consumer's
     *          abandonment state.
     */
    void cancel() noexcept;
};

/**
 * @brief       Returns the interface of one bus.
 *
 * @note        Task context only; `init` has created both.
 *
 * @param[in]   which   Bus to fetch.
 *
 * @return      A copy of the interface.
 */
base::memory::SharedPtr<Bus> get_bus(Which which) noexcept;

/**
 * @brief   Initializes both buses.
 *
 * @note    Init phase only; opens the pins, starts TIMER16.
 */
void init() noexcept;

} // namespace one_wire

/**
 * @brief   Maps `one_wire::Event::ResetDone` to its callback type.
 */
template<>
struct base::event::EventCallbackRegister<one_wire::Event::ResetDone> {
    using Type = one_wire::ResetDoneCallback;   ///< Reset completion callback.
};

/**
 * @brief   Maps `one_wire::Event::SearchDone` to its callback type.
 */
template<>
struct base::event::EventCallbackRegister<one_wire::Event::SearchDone> {
    using Type = one_wire::SearchDoneCallback;  ///< Search completion callback.
};
