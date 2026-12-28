#pragma once

#include <base/collection/string_view.h>
#include <base/event/event.h>
#include <base/event/watcher.h>
#include <base/memory/shared_ptr.h>
#include <base/misc/flags.h>
#include <base/types/types.h>

#include <one_wire/one_wire.h>

namespace sensors {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME = "sensors";

/**
 * @brief   Status of one temperature sensor group.
 */
enum class SensorGroupStatus : base::types::U8 {
    Ok,         ///< Consensus reading is healthy.
    Warning,    ///< Consensus degraded but a reading is still available.
    Severe,     ///< No usable consensus reading.
};

/**
 * @brief       Returns the sensor group status's qualified name.
 *
 * @param[in]   value   Sensor group status value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView
    to_text(SensorGroupStatus value) noexcept;

/**
 * @brief   Publication flags of one completed sensor cycle.
 */
enum class PublicationFlag : base::types::U8 {
    HasValue         = 1u << 0, ///< The last cycle published a value.
    ConsensusWarning = 1u << 1, ///< Consensus degradation caused the warning.
};
DECLARE_FLAGS(PublicationFlag);

/**
 * @brief   Published state of one temperature sensor group.
 *
 * @note    `status` is the result of the last completed cycle. `average` is
 *          meaningful only when `flags` contains `PublicationFlag::HasValue`.
 */
struct SensorGroupReading {
    // Reading status.
    SensorGroupStatus status;   ///< Status of the last completed cycle.
    base::types::S16  average;  ///< Filtered temperature, 1/16 degC; valid only
                                ///< when `HasValue` is set.

    // Device counts.
    base::types::U8 valid_count;    ///< Valid sensors in the last cycle, 0 to
                                    ///< 3.
    base::types::U8 total_count;    ///< Detected sensors in the group, 0 to 8.

    // Publication flags.
    PublicationFlags flags; ///< Publication outcomes of the last cycle.
};

/**
 * @brief   Events posted by one temperature reader.
 */
enum class Event : base::types::U16 {
    ReadingDone,    ///< The cycle finished with a value and status.
};

/**
 * @brief       Returns the reader event's qualified name.
 *
 * @param[in]   value   Reader event value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Event value) noexcept;

/**
 * @brief   Operating mode of one temperature reader.
 */
enum class Mode : base::types::U8 {
    Normal, ///< Scheduled cycle with filter and error/publication side effects.
    Direct, ///< One-shot factory read with no filter, error or status effects.
};

/**
 * @brief       Returns the reader mode's qualified name.
 *
 * @param[in]   value   Reader mode value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Mode value) noexcept;

/**
 * @brief       Called when one sensor cycle completes.
 *
 * @note        Runs in the consuming task's dispatch context with the watcher
 *              lock released; must not block (Section 1.3.1).
 *
 * @param[in]   value   Filtered temperature in degC; NaN when the cycle
 *                      published no value.
 * @param[in]   status  Consensus status of the completed cycle.
 */
using ReadingDoneCallback
    = base::event::EventCallback<base::types::F32, SensorGroupStatus>;

/**
 * @brief   The temperature reader of one DS18B20 group.
 *
 * Runs entirely in the task context that owns the reader and advances through
 * the bus completion events and a one-shot conversion deadline watch armed
 * after `Convert T`; it owns no task, no shared interface object and no
 * cadence - the `temperature_control` module decides when a normal cycle
 * starts (Section 2.9), and the `system_task` task creates a fresh `Direct`
 * reader for the factory read (Section 2.15). The constructor registers the
 * bus callbacks with the task's watcher as lambdas capturing `this`, and
 * every completed cycle posts `ReadingDone` through `IWatched`
 * (Section 2.5.3).
 */
class TemperatureReader : public base::event::IWatched<Event> {
  public:
    // Lifetime.
    /**
     * @brief       Creates the reader of one group and registers its callbacks.
     *
     * @note        Called by the temperature entry for `Normal` readers, with
     *              the task's watcher and the bus it fetched from
     *              `one_wire::get_bus` when the task began, or by the
     *              `system_task` task for fresh `Direct` readers; the reader
     *              keeps the watcher reference to arm its conversion deadline
     *              watches, so the watcher must outlive it.
     *
     * @param[in]   watcher Watcher of the owning task.
     * @param[in]   which   Group served by this reader.
     * @param[in]   bus     Bus of the group; the reader keeps the copy.
     * @param[in]   mode    Normal cycle or side-effect-free factory read.
     */
    TemperatureReader(base::event::Watcher                  &watcher,
                      one_wire::Which                        which,
                      base::memory::SharedPtr<one_wire::Bus> bus,
                      Mode                                   mode) noexcept;

    // Cycle control.
    /**
     * @brief   Starts one cycle with a ROM search.
     *
     * @note    The reader then advances only through its bus completion
     *          callbacks and the conversion deadline watch it arms after the
     *          `Convert T` write. A `Direct` reader produces one cycle and uses
     *          the same consensus rule without filter, failure counters,
     *          `error_status`, log, status snapshot or `cycle_count` updates.
     *
     * @return  False while the previous cycle is still running.
     */
    bool read() noexcept;

    /**
     * @brief   Interrupts and abandons the cycle in flight.
     *
     * @note    Task context only; cancels the conversion deadline and the bus
     *          request through `one_wire::Bus::cancel()`, clears the reader
     *          state and ignores any queued completion. No `ReadingDone` is
     *          posted and no filter, consensus, failure counter,
     *          `error_status`, status snapshot or `cycle_count` update occurs.
     *          Idempotent when no cycle is in flight.
     */
    void cancel() noexcept;

    /**
     * @brief   Reports whether a cycle is in flight.
     *
     * @return  True while a cycle is in flight.
     */
    [[nodiscard]] bool busy() const noexcept;

    // Last cycle inspection.
    /**
     * @brief   Returns the number of valid devices in the last cycle.
     *
     * @note    Meaningful after `ReadingDone` and until the next `read()`; read
     *          in the task that owns the reader (`temperature` for `Normal`,
     *          the `system_task` for a factory `Direct` reader).
     *
     * @return  Valid device count, 0 to 3.
     */
    [[nodiscard]] base::types::U8 valid_count() const noexcept;

    /**
     * @brief   Returns the number of enumerated devices in the last cycle.
     *
     * @note    Meaningful after `ReadingDone` and until the next `read()`; read
     *          in the task that owns the reader.
     *
     * @return  Enumerated device count, 0 to 8.
     */
    [[nodiscard]] base::types::U8 total_count() const noexcept;

    /**
     * @brief   Reports whether the last cycle's `Warning` came from consensus
     *          degradation.
     *
     * @note    Meaningful after `ReadingDone` and until the next `read()`; read
     *          in the task that owns the reader. True for consensus
     *          degradation, false for `Ok` or a `Warning` caused only by extra
     *          devices; when both apply, true wins.
     *
     * @return  True when consensus degradation contributed to the status.
     */
    [[nodiscard]] bool consensus_warning() const noexcept;
};

} // namespace sensors

/**
 * @brief   Maps `sensors::Event::ReadingDone` to its callback type.
 */
template<>
struct base::event::EventCallbackRegister<sensors::Event::ReadingDone> {
    using Type = sensors::ReadingDoneCallback;  ///< Cycle completion callback.
};
