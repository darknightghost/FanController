#pragma once

#include <base/chrono/chrono.h>

namespace watchdog {

/// Maximum task wait interval and heartbeat period; 500 ms.
inline constexpr base::chrono::Milliseconds HEARTBEAT_INTERVAL
    = base::chrono::Milliseconds(500);

/**
 * @brief   Clears the watchdog state and configures FWDGT without starting it.
 *
 * @note    Boot context once after the startup gate and module initialization,
 *          before start(). Programs prescaler `/32` and reload `2499` and
 *          leaves the counter stopped until start(). Requires option bytes that
 *          leave FWDGT in software-start mode rather than hardware auto-start.
 */
void init() noexcept;

/**
 * @brief   Stamps every non-idle worker slot and starts FWDGT with an initial
 *          reload.
 *
 * @note    Boot context once, with interrupts masked, after init(), the startup
 *          gate, module initialization and task registration, and immediately
 *          before schedule::start_tasks(). Writes `0xCCCC` and immediately
 *          `0xAAAA`, so the first interval uses the configured reload.
 */
void start() noexcept;

/**
 * @brief   Updates the calling worker's freshness slot and reloads FWDGT when
 *          every slot is fresh.
 *
 * @note    Task context of a monitored task or a callback dispatched in that
 *          task; an ISR, idle or boot context, or an unregistered task is a
 *          caller defect. Before start() it writes no hardware. In Running mode
 *          it first checks every existing slot timestamp, including the
 *          caller's previous one, against the 1 s freshness window measured on
 *          the paused SteadyClock, then permanently latches failure and
 *          withholds the reload if any slot is stale; otherwise it stamps the
 *          caller and writes `0xAAAA`. Call after every timed wait return and
 *          immediately after every `flashrom::Writer` erase or write return,
 *          including retries and failures. In PreReboot mode it writes `0xAAAA`
 *          directly, ignoring slots and the failure latch.
 */
void feed() noexcept;

/**
 * @brief   One-way enters PreReboot and reloads FWDGT directly.
 *
 * @note    Called only by main after `schedule::idle_task()` returns with all
 *          tasks retired and interrupts masked. Ignores every slot and the
 *          failure latch and writes `0xAAAA`. No API returns to Running; later
 *          feed() calls in PreReboot are direct hardware reloads until reset.
 */
void prereboot() noexcept;

} // namespace watchdog
