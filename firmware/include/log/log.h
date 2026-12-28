#pragma once

#include <base/collection/buffer.h>
#include <base/collection/string_view.h>
#include <base/format/format.h>
#include <base/io/stream.h>
#include <base/traits/type_traits.h>
#include <base/types/types.h>

#include <clock/clock.h>

/// Message buffer capacity, bytes.
inline constexpr base::types::U32 LOG_TEXT_CAPACITY = 512;
/// Registered output-stream slots.
inline constexpr base::types::U32 LOG_DEVICE_CAPACITY = 4;

/**
 * @brief   Severity of one log entry.
 */
enum class LogLevel : base::types::U8 {
    Error,      ///< Severe fault or protective action.
    Warning,    ///< Degraded condition that still runs.
    Info,       ///< State transition, result or request.
    Debug,      ///< Development detail.
};

/**
 * @brief       Returns the log level's qualified name.
 *
 * @param[in]   value   Log level value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(LogLevel value) noexcept;

/**
 * @brief   One transient log record.
 *
 * @note    The message is one line of at most `LOG_TEXT_CAPACITY` bytes in a
 *          `base::collection::LinearBuffer` with capacity `LOG_TEXT_CAPACITY`
 *          and a used length; no terminator is stored. The record lives in the
 *          module's fixed workspace, whose buffer is reserved by `log::init()`,
 *          and is not retained after the call returns.
 */
struct LogEntry {
    // Entry metadata.
    clock::SteadyClock::TimePoint time;     ///< Uptime, milliseconds.
    base::types::U32              sequence; ///< 32-bit call counter; wraps.
    LogLevel                      level;    ///< Entry severity.
    base::collection::StringView  module;   ///< Source namespace's module
                                            ///< token.

    // Message text.
    base::collection::LinearBuffer text;    ///< Message bytes, capacity
                                            ///< `LOG_TEXT_CAPACITY`.
};

namespace log {

/**
 * @brief   Reserves the fixed log message workspace once at startup.
 *
 * @note    Startup only, in task context before any log call or device
 *          registration; allocates `LOG_TEXT_CAPACITY` bytes once. The buffer
 *          capacity never changes afterwards, so no log call allocates.
 */
void init() noexcept;

/**
 * @brief   RAII handle owning one device registration.
 */
class DeviceHandle {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty handle that owns no registration.
     */
    DeviceHandle() noexcept;

    /**
     * @brief   Copying is deleted because one registration has one owner.
     */
    DeviceHandle(const DeviceHandle &) = delete;

    /**
     * @brief   Copy assignment is deleted because one registration has one
     *          owner.
     */
    DeviceHandle &operator=(const DeviceHandle &) = delete;

    /**
     * @brief           Transfers the registration and leaves the source empty.
     *
     * @param[in, out]  other   Handle to move from.
     */
    DeviceHandle(DeviceHandle &&other) noexcept;

    /**
     * @brief           Unregisters this slot, then takes the source's slot.
     *
     * @note            Task context only.
     *
     * @param[in, out]  other   Handle to move from; left empty.
     *
     * @return          A reference to this handle.
     */
    DeviceHandle &operator=(DeviceHandle &&other) noexcept;

    /**
     * @brief   Unregisters the device if this handle still owns a slot.
     *
     * @note    Task context only.
     */
    ~DeviceHandle() noexcept;

    // Registration state.
    /**
     * @brief   Reports whether this handle owns a registration.
     *
     * @return  True while a slot is registered; false when empty or moved from.
     */
    [[nodiscard]] bool registered() const noexcept;
};

/**
 * @brief           Registers an output stream for live rows.
 *
 * @note            Task context only; the stream must outlive the returned
 *                  handle and be a nonblocking `base::io::OutputStream` that
 *                  does not block, allocate, call `log`, change a registration
 *                  or retain written memory. Each matching row is formatted
 *                  into the stream with `base::format::format_to`, then
 *                  `flush()` is called to mark its end; a short write or failed
 *                  flush drops the whole row for this stream only without
 *                  retry, queue, partial output or blocking; the stream owns
 *                  how an incomplete row is discarded (Section 2.17). When
 *                  `LOG_DEVICE_CAPACITY` slots are occupied, returns an empty
 *                  handle and registers nothing.
 *
 * @param[in, out]  device          Stream receiving each matching row.
 * @param[in]       minimum_level   Lowest severity received, inclusive.
 *
 * @return          Move-only handle that unregisters the stream on destruction.
 */
DeviceHandle register_device(base::io::OutputStream &device,
                             LogLevel                minimum_level) noexcept;

/**
 * @brief       Submits one diagnostic line at the given level and module.
 *
 * @note        Task context only; never called from an ISR, the CPU fault
 *              routine or the 1 ms paths, and only after `log::init()`. Never
 *              allocates or blocks. Uses the fixed module workspace and one
 *              bounded critical section (Section 2.17). Every call consumes one
 *              sequence value even when no device receives the row. CR, LF and
 *              NUL in the message become spaces; output longer than
 *              `LOG_TEXT_CAPACITY` bytes is truncated. A registered stream that
 *              cannot accept the complete formatted row drops that row for that
 *              stream only, with no partial output, retry or queue. `module`
 *              must remain valid for the call and is normally the caller
 *              namespace's `LOG_MODULE_NAME`.
 *
 * @param[in]   level   Severity of the entry.
 * @param[in]   module  Source namespace's module token.
 * @param[in]   text    Single-line message.
 */
void write(LogLevel                     level,
           base::collection::StringView module,
           base::collection::StringView text) noexcept;

/**
 * @brief       Formats one message with `base` formatting and submits it.
 *
 * @note        Same context, delivery and message-length rules as `write`.
 *
 * @tparam      Args Argument types accepted by the format string.
 *
 * @param[in]   level   Severity of the entry.
 * @param[in]   module  Source namespace's module token.
 * @param[in]   format  Compile-time-checked `base::format::FormatString`.
 * @param[in]   args    Arguments formatted into the message.
 */
template<typename... Args>
    requires((! base::traits::IsVoid<base::traits::RemoveCvref<Args>>) && ...)
void writef(LogLevel                     level,
            base::collection::StringView module,
            base::format::FormatString<
                typename base::traits::TypeIdentity<Args>::Type...> format,
            Args &&...args) noexcept;

} // namespace log
