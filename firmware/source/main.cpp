#include <base/sync/spinlock.h>

#include <base/chrono/chrono.h>

#include <board_config.h>

#include <platform/platform.h>

#include <clock/clock.h>

#include <gpio/gpio.h>

#include <flashrom/flashrom.h>

#include <schedule/schedule.h>

#include <timer/timer.h>

#include <log/log.h>

#include <uart/uart.h>

#include <watchdog/watchdog.h>

#include <led/led.h>

#include <one_wire/one_wire.h>

#include <recorder/recorder.h>

#include <fan_control/fan_control.h>

#include <temperature_control/temperature_control.h>

#include <executor/executor.h>

// Linker-provided section bounds use the toolchain-reserved names.
extern "C" {
extern void (*__init_array_start[])(); // NOLINT
extern void (*__init_array_end[])();   // NOLINT
extern void (*__fini_array_start[])(); // NOLINT
extern void (*__fini_array_end[])();   // NOLINT
}

namespace {

// POWER_LOW poll interval while the startup gate waits.
constexpr base::chrono::Milliseconds GATE_POLL_PERIOD(1);
// Continuous 24 V healthy time before releasing the cold gate; covers the
// R4/C4 charge time (Section 1.7).
constexpr base::chrono::Milliseconds GATE_CHARGE_TIME(100);
// READY toggle half-period while the startup gate waits.
constexpr base::chrono::Milliseconds READY_HALF_PERIOD(500);

/**
 * @brief   Waits until the 24 V rail stays healthy for the cold gate period.
 *
 * @note    Boot context after `led::init()` and `recorder::init()` and before
 *          the remaining peripherals are initialized; `recorder::init()` has
 *          already enabled and configured `POWER_LOW`. Polls `POWER_LOW` in
 *          1 ms `schedule::sleep_for()` steps, toggles READY every 500 ms while
 *          waiting, restarts the gate and READY toggle cycle when the input
 *          goes low, and restores READY `Blink` before returning.
 */
void wait_for_startup_gate() noexcept
{
    using clock::SteadyClock;

    SteadyClock::TimePoint high_since {};
    SteadyClock::TimePoint blink_since = SteadyClock::now();
    bool                   high_active = false;
    bool                   ready_on    = true;
    bool                   was_low     = true;

    led::set(led::Id::Ready, led::Pattern::On);

    while (true) {
        SteadyClock::TimePoint const now       = SteadyClock::now();
        bool const                   supply_ok = gpio::read_pin(POWER_LOW);

        // Restart the gate and READY toggle cycle when the input drops.
        if (! supply_ok) {
            high_active = false;
            if (! was_low) {
                blink_since = now;
                ready_on    = true;
                led::set(led::Id::Ready, led::Pattern::On);
            }
            was_low = true;
        } else {
            was_low = false;
            if (! high_active) {
                high_since  = now;
                high_active = true;
            }
            if ((now - high_since) >= GATE_CHARGE_TIME) {
                break;
            }
        }

        // Toggle READY at 1 Hz while waiting.
        if ((now - blink_since) >= READY_HALF_PERIOD) {
            ready_on    = ! ready_on;
            blink_since = now;
            led::set(led::Id::Ready,
                     ready_on ? led::Pattern::On : led::Pattern::Off);
        }

        schedule::sleep_for(GATE_POLL_PERIOD);
    }

    led::set(led::Id::Ready, led::Pattern::Blink);
}

} // namespace

/**
 * @brief   Power-on orchestration called by `platform::start`.
 *
 * @note    Runs in boot context on the idle stack; this is not the reset
 *          entry point. Returns only through the normal shutdown path ending
 *          in `platform::reboot()`.
 *
 * @return  Never returns.
 */
int main() // NOLINT(misc-use-internal-linkage)
{
    // Bring up the core clock, scheduler and log workspace.
    platform::init();
    clock::init();
    schedule::init();
    log::init();

    // Initialize status LEDs, recorder supervision and the cold startup gate.
    led::init();
    flashrom::init(board::RECORDER_BASE_ADDRESS, board::RECORDER_SIZE);
    recorder::init();
    wait_for_startup_gate();

    // Initialize the remaining drivers and module services.
    timer::init();
    uart::init();
    one_wire::init();
    fan_control::init();
    temperature_control::init();
    executor::init();
    watchdog::init();

    // Run global constructors before any worker thread starts.
    for (auto const *entry = __init_array_start; entry != __init_array_end;
         ++entry) {
        (*entry)();
    }

    // Start the watchdog and worker tasks, then run idle until shutdown.
    {
        base::sync::SpinLock            boot_lock;
        base::sync::SpinLockGuard const guard(boot_lock);
        watchdog::start();
        schedule::start_tasks();
    }
    schedule::idle_task();

    // Enter pre-reboot, run destructors and perform the terminal reboot.
    watchdog::prereboot();
    for (auto const *entry = __fini_array_end; entry != __fini_array_start;) {
        --entry;
        (*entry)();
    }
    watchdog::feed();
    platform::reboot();
}
