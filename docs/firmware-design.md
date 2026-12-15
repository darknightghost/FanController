# Fan Controller Firmware - Design

**Status:** Draft v1.06 for review. This document does not approve implementation.
**Date:** 2026-12-15
**Target board:** `BoardController`, GD32F330CBT6
**Scope:** controller firmware only. Hardware changes are out of scope.
**Companion documents:** [requirements.md](requirements.md) contains the firmware requirements and system context; [hardware-design.md](hardware-design.md) describes the hardware.

## Decision tags

This document separates confirmed decisions from proposals and open items:

- **[C]** Confirmed in design review.
- **[P]** Proposed baseline. It is written down so it can be reviewed, but it is
  not approved yet.
- **[O]** Open. A decision or a hardware measurement is still required.

Descriptive text without a tag is context taken from the schematic, the MCU
documentation or the project instructions.

Section numbers refer to this document. A reference of the form
"requirements Section N" points into the requirements document.

## Contents

- [1. Architecture](#1-architecture)
- [2. Detailed design](#2-detailed-design)
- [3. State machines](#3-state-machines)
- [4. Interfaces and data structures](#4-interfaces-and-data-structures)
- [5. Resource and timing budget](#5-resource-and-timing-budget)
- [6. Open issues](#6-open-issues)
- [7. Change log](#7-change-log)
- [Appendix A. Console command reference](#appendix-a-console-command-reference)

---

## 1. Architecture

### 1.1 Layer model

```text
+--------------------------- application ----------------------------+
| controller: system state, temperature control, fault arbitration   |
| console | led | sensors | fan_control | recorder                   |
+---------------------------- services ------------------------------+
| schedule: tasks, tick entry, critical sections, CPU/stack stats    |
| log: leveled live forwarding to registered line devices            |
| error_status: active conditions and the errors command body        |
| base: containers, ring buffers, async wait, memory, RAM statistics |
+---------------------------- drivers -------------------------------+
| uart | one_wire | timer | gpio | flashrom | clock                  |
+---------------------------- platform ------------------------------+
| GD32F330 register definitions, startup, vector table, linker       |
+--------------------------------------------------------------------+
```

Dependency rules:

- Drivers do not call application code directly. Operations with latency post
  an event when they complete; immediate register accesses are synchronous
  calls.
- `fan_control` owns the fan-channel state and the per-fan speed loops.
- `controller` owns the temperature loop and the global fault/command
  arbitration.
- `recorder` owns the flash layout, the write sequencing and the undervoltage
  supervisor; `flashrom` only performs FMC operations.
- `console` reads published snapshots and submits write requests; it never
  touches hardware directly.
- `base` owns the asynchronous wait framework (`IWatched`/`Watcher`,
  including one-shot deadline watches), the
  minimal freestanding chrono (`Duration` and `TimePoint` templates with
  the `Seconds`, `Milliseconds` and `Microseconds` aliases), containers
  and ring buffers. `wait()` parks the calling task through a `WaitPort`
  interface declared in `base` and implemented by `schedule`, so a driver
  that raises events includes only `base`, never `schedule`.
- `schedule` keeps the CPU statistics and `base` keeps the RAM statistics;
  the consoles read both live instead of through a published snapshot.
- `base` has no hardware dependencies; the `WaitPort` implementation in
  `schedule` is its only path to the scheduler and the hardware.
- `clock` owns SysTick, the 64-bit tick counter and the tick-entry
  registration point, and publishes the time as `clock::SteadyClock`;
  `schedule` registers its entry during its `init` and reads
  `clock::SteadyClock::now()`, so the dependency stays one-way
  `schedule -> clock`. The wait and sleep interfaces take the minimal
  `base::chrono` value types, which own the wrapped-difference comparison,
  so `base` carries time values without knowing where they come from.
- Every module enables its own peripheral clock gates in its `init`; the clock
  plan and the frequency switch stay in `platform::init`, which opens no
  peripheral gate.
- `error_status` owns the current active warnings, protections and faults and
  the `errors` command body, including its field tokens and fixed messages.
  Owning modules set and clear their own entries at the state transition that
  owns the condition; `error_status` makes no fault decision, keeps no history
  and is never persisted. The console only parses the command and frames the
  response.
- `log` forwards leveled lines live to registered devices and keeps no
  history, ring or cache. Tasks log through it in their own context; drivers
  return status to the caller, which logs the event. Nothing in `log` is
  persisted. `log` and `error_status` do not call each other: updating an
  active condition does not log it and a log call never adds or clears an
  active condition.

### 1.2 Build and runtime environment

| Item | Decision |
| --- | --- |
| Language | C++26 for firmware; GNU as ARMv7E-M Thumb-2 for startup and low-level code; C only for third-party code such as tinyalloc |
| Compiler | `arm-none-eabi-g++` / `arm-none-eabi-gcc` 16.2.0 |
| CMake | CMake 4.5.1, cross-compiling with `CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY` |
| Board constants | `configure_file` generates `board_config.h` in the build tree; the crystal frequency and the pin, peripheral and count settings are the only inputs |
| C++ flags | `-std=c++26 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -fno-unwind-tables -fno-asynchronous-unwind-tables -fdata-sections -ffunction-sections` |
| Link | `-nostdlib`, own linker script, `-Wl,--gc-sections`, `-lgcc` |
| Libraries | No newlib, no libstdc++ headers or library, no libsupc++, no host STL |
| SDK | No CMSIS and no GD32 firmware library; pure register definitions in C++26 |
| Floating point | Hard-float ABI for the whole program: `-mfpu=fpv4-sp-d16 -mfloat-abi=hard`. The FPU is enabled at startup with lazy stacking, and only the sources listed in `FLOAT_ALLOWED_SOURCES` may execute floating-point instructions - the temperature code and the sensor cycle of the `control` task, and the console's output formatting; every other object stays integer (Section 1.2.1). [C] |

`firmware/CMakeLists.txt` is currently empty. The build system is part of the
implementation phase and requires owner approval, because the project rules
forbid adding a build system without confirmation. This document does not add
one. When it is added, `configure_file` substitutes the board variables
(`BOARD_HXTAL_HZ` and the pin, peripheral and count settings) into
`board_config.h` in the build tree, and the header is included as
`<board_config.h>`; the generated file is a build artifact and is never
committed.

The generated header is the single source of truth for the board: crystal
frequency, the pin of every signal, the peripheral instance and channel used
for each function, the fan and sensor counts, and the active polarity of the
discrete signals. The pin names used in this document (PA9, PB5, PF6 and so
on) describe the default build; source files read the generated names and do
not repeat a board fact.

Everything that follows from those inputs is computed at compile time, in the
same layered way as the clock tree:

| Generated input | Derived at compile time |
| --- | --- |
| Crystal frequency | PLL fields, bus and timer clocks, reloads, divisors, wait states (Section 2.1) |
| Pin per signal | GPIO port address, pin bit mask, pin number |
| Peripheral instance per function | Register base address, interrupt number |
| Timer channel per PWM | Compare register, alternate-function number |
| FG source per channel | EXTI line with its vector, or a timer input channel with its mode |
| Fan and sensor counts | Array sizes, loop bounds, compile-time count checks |
| Active polarity per discrete signal | Driver on/off constants |

```cpp
#include <board_config.h>

inline constexpr gpio::GPIOPin Fan1En  = gpio::GPIOPin::PB11;
inline constexpr Pwm           Fan1Pwm = pwm_channel(BOARD_FAN1_PWM);
inline constexpr FgSource      Fan1Fg  = fg_source(BOARD_FAN1_FG);

static_assert(board::FAN_COUNT == 5);
```

A source file includes `<board_config.h>` and builds on the derived
constants; a wrong, contradictory or missing board fact fails the build
instead of misconfiguring a pin at runtime.

tinyalloc is the only third-party allocator. It is compiled as C11, keeps its
upstream license notice, and is used only inside `base`: no other module
includes or calls it. The `base` wrapper must guard against the known edge
cases (zero heap blocks, multiplication overflow in `ta_calloc`) and
serialize access. Every other module allocates through `base` only, and the
control path must not allocate.

#### 1.2.1 Numeric formats and floating-point policy

The firmware does not spell the C standard integer and floating types.
`base` defines the short aliases `U8`, `U16`, `U32` and `U64` (unsigned),
`S8`, `S16`, `S32` and `S64` (signed), and `F32` and `F64` (IEEE binary32
and binary64), all in `namespace base`; every source uses these names. The
aliases are built from compiler types, not from library headers, as glibc
builds its typedefs: the integer aliases name GCC's exact-width predefined
types (`__UINT8_TYPE__` through `__INT64_TYPE__`), and `F32`/`F64` are the
builtin `float`/`double`. The pointer-sized aliases `UintPtr` and `IntPtr`
name GCC's `__UINTPTR_TYPE__` and `__INTPTR_TYPE__`, so they always match
`void*` in width; they are the integer form of an address, used whenever an
address is handled or printed as a number, and the pointer formatter
converts through `UintPtr`. `Size` is the plain alias
`using Size = UintPtr;` for the size of a range in bytes or elements, like
`size_t`. The image has no
standard library, so there is no
`std::byte`; `base` defines its equivalent from the same builtin,
`enum class Byte : unsigned char {};`, with the standard byte operations (the
bitwise and shift operators, conversion in with `static_cast<Byte>(value)`
and out with `base::to_integer<To>(value)`). `Byte` is therefore not an
`unsigned char` alias: it is a distinct type without arithmetic or implicit
conversions, so raw byte buffers use `Byte` and numeric fields use the
integer aliases, and the two mix only through an explicit conversion. A
defined enumeration does not receive `std::byte`'s permission to alias any
object; the design never views an object through `Byte`, it serializes
fields one by one. `bool` and the character types keep their standard
spelling. [C]

Records, telemetry and every interface between modules use integers, with
two exceptions that both stay inside one task: the sensor module hands each
group value to the temperature code of the same `control` task as `F32`
degC, because a missing value is NaN and has no integer form (Section
2.5.3), and the `console` task converts the integer snapshots to `F32` degC
locally when it formats output (Section 2.3.4). Only the `control` and
`console` tasks may hold `F32` values, and no float is stored in a shared
structure or passed across a task boundary.

| Quantity | Representation |
| --- | --- |
| Temperatures, thresholds, hysteresis | `S16`, 1/16 degC (LSB 0.0625 degC) |
| Sensor group reading inside the `control` task | `F32` degC; NaN when the completed cycle published no value |
| Fan target, measured and filtered RPM | `S32` RPM; tach period in microseconds, one TIMER14 count each |
| PWM duty | whole percent 0-100 at the interface, mapped inside `timer` to the compare value 0-3360; `ARR + 1` = 3360 = 100% |
| Temperature loop output `u`, aggressiveness | Q8, 1/256 percent and 1/256 of 1.0-2.0 in integer code; `F32` in the whitelisted control code; the published command is an integer percent |
| Filter states, PI(D) gains | Q16 signed 32-bit with a 32x32 to 64-bit product and rounding shift in integer code; the whitelisted control sources may keep them as `F32` |
| CPU usage | per-mille integer; the console prints one decimal from it |
| RAM statistics | bytes |
| Console text | formatted in the `console` task; a 1/16 degC snapshot converts to `F32` degC and prints four decimals exactly |

Floating-point rules: [C]

- Integer by default. Every source outside the whitelist uses integer
  arithmetic only; the temperature-algorithm and sensor sources of the
  `control` task and the output-formatting sources of the `console` task are
  the only code that may use floating point.
- The whitelist is the CMake variable `FLOAT_ALLOWED_SOURCES`, a list of
  translation units, initially the `firmware/source/sensors/` files, the
  `firmware/source/controller/` files that implement the sensor reading,
  consensus, filter and the temperature algorithm, and the
  `firmware/source/console/` files that format numeric output. It is per
  file, not per module, because the `controller` module also contains the
  `fault` task and the fault arbitration.
- The whole program uses the hard-float ABI: `-mfpu=fpv4-sp-d16
  -mfloat-abi=hard` for every C and C++ object; soft-float and hard-float
  objects must not be mixed. Single-precision arithmetic becomes inline VFP
  instructions and `F32` arguments pass in `s0`-`s15`.
- Startup enables the FPU before it calls `main`: `SCB->CPACR` gives full
  access to CP10/CP11, and `FPCCR.ASPEN` plus `FPCCR.LSPEN` are set. Hardware
  lazy stacking preserves the FPU state across exceptions. Code that never
  executes a VFP instruction never sets `FPCA`, so its exception frame stays
  32 bytes.
- Only `F32` is allowed. The `F64` type is banned everywhere: FPv4-SP has
  no double-precision hardware, and the soft-double runtime would also pull
  in a second calling convention.
- Whitelisted code must keep floating point out of interrupt handlers, the
  1 ms paths, the safety path (PA15 handling, EN/PWM cutoff, watchdog) and
  every other task. Values cross task and module interfaces as integers
  (1/16 degC, RPM, percent, Q8/Q16); the exceptions stay inside one task:
  the argument pack of the `sensors::Event::ReadingDone` event, and the
  console's local conversion of the integer snapshots for printing. Neither
  stores a float in shared state or hands one to another task.
- Compile-time `F32` arithmetic that folds to integers
  (`constexpr`/`consteval`) is unrestricted because it emits no code, also
  outside the whitelist.
- Enforcement: a post-build check disassembles every object with
  `arm-none-eabi-objdump -d`. An object not listed in
  `FLOAT_ALLOWED_SOURCES` fails on any VFP mnemonic; a whitelisted object
  fails on a `.f64` mnemonic or a `d`-register operand, which indicates the
  banned `F64` type. The same check runs `arm-none-eabi-nm -u` and fails on
  a soft single-precision helper anywhere (a source compiled with the wrong
  ABI) and on a double-precision helper (`__aeabi_d*`) in any object or in
  the linked image. LTO, which would hide the per-object attribution, is not
  used.
- Stack cost: interrupting a thread that has `FPCA` set reserves the 104-byte
  extended frame on that thread's stack. With lazy stacking and integer-only
  handlers the reserved 72-byte FP area is not written, so stack painting can
  under-report by up to 72 bytes; the `control` task's stack budget adds that
  margin (Section 1.3.3).

### 1.3 Scheduling and concurrency

- Scheduling is strictly preemptive priority-based: the highest-priority ready
  task always runs, and a running task is preempted as soon as a
  higher-priority task becomes ready. There is no time slicing. [C]
- SysTick runs at 1 ms and is the time base: the SysTick ISR increments the
  64-bit tick counter behind `clock::SteadyClock` and calls the scheduler's
  tick entry. Sleep loses nothing; an FMC stall pauses the count by
  decision, so deadlines expire late, never early (Section 2.1). [C]
- Each task has its own PSP stack; exceptions use MSP. PendSV performs the
  context switch; it is pended by the scheduler's tick entry and by every
  blocking path, and its priority 15 defers it until all handlers have
  drained.
- I/O with latency is asynchronous: the driver starts the operation and posts
  an event through `IWatched` when it completes, from its interrupt or its
  worker task; the consuming task sleeps in its `Watcher` until the event
  arrives. Operations that complete in the caller's context, such as a GPIO
  write, a timer compare update or a status read, are plain synchronous calls
  and do not use the watcher. Tasks do not poll peripherals; a timed step is
  a one-shot deadline watch on the task's `Watcher`, not a polling loop. [C]
- When no task is ready the scheduler runs the idle task. The idle task is
  the boot context: the orchestration in `main` continues in it, every module
  registers its worker task in its own `init`, and `schedule::start_tasks()`,
  called with interrupts masked, marks the registered set ready and pends the
  first switch; the unmask performs the atomic hand-over to the tasks.
  `main` then enters `schedule::idle_task()`, the WFI loop: each wake checks
  whether a normal shutdown has retired every task, and only then does the
  loop mask interrupts and return (Section 1.7). No check is needed around
  the WFI for task wake-ups: an interrupt that is already pending completes
  it immediately, and an interrupt taken before the WFI returns through the
  scheduler, which selects the woken task instead of resuming idle. [C]
- WFI enters Cortex-M4 Sleep mode; `SLEEPDEEP` stays 0. HCLK, the peripheral
  clocks and SysTick keep running, so the 1 ms tick and the PWM/FG timers
  stay live. The SysTick exception is enabled and unmasked in the idle path, so
  the 1 ms tick wakes the core from WFI; any other enabled interrupt can wake
  it too. Deep-sleep and standby are never entered: they stop the clocks and
  the time base, deep-sleep wakes only through EXTI, and their wakeup latency
  would delay every interrupt, including the undervoltage ISR. [C]
- The flash is not assumed readable while the FMC is busy. No interrupt can
  run during an FMC operation: a pending PA15 edge is serviced when the
  operation completes, and the 322 ms worst case stays inside the 2 s
  watchdog timeout and inside the 3.3 V hold-up (Section 2.11). [C]
- ISRs acknowledge hardware and post events. Deferred work runs in tasks.
- Critical sections are short and disable interrupts. They must not call flash,
  UART, 1-wire or the allocator.
- Parameter reads use RCU: the writer takes a write lock, builds an immutable
  snapshot, publishes it, and read-side critical sections disable preemption.
  On a single core the old snapshot can be reused immediately after the
  read-side section ends.
- Static allocation is the default. tinyalloc may back the `base` allocator for
  objects that cannot be statically sized, but only code inside `base` touches
  it. It is never used in ISRs or the fan fast path.
- Global dynamic constructors are allowed where an object needs them, for
  example a global smart pointer; the firmware still prefers constant
  initialization or `consteval`. The startup assembly copies `.data`, zeroes
  `.bss`, enables the FPU and calls `main` on the idle stack from the reset
  entry `start` (Section 1.7); `main` itself walks `.init_array` before any
  `init` call, so the table may be non-empty. Constructors run before every
  `init` and therefore use no peripheral driver and no scheduler service. On
  a normal shutdown `main` walks `.fini_array` in reverse order; the linker
  script keeps both tables.

#### 1.3.1 Asynchronous wait model

The wait model covers I/O with latency — 1-wire transactions, UART DMA
transfers and similar operations that must wait for hardware — and one-shot
deadlines: a task that needs a callback at a future point arms a deadline
watch on its watcher instead of polling. Register-level
accesses that complete immediately — a GPIO write, a timer compare update, a
peripheral status read — are ordinary synchronous driver calls; they never
take the watcher lock, allocate an entry or cause a context switch. Flash
program and erase are synchronous calls as well, because the core cannot run
during an FMC operation (Section 2.12). [C]

The wait side has a provider half and a consumer half:

| Half | Type | Role |
| --- | --- | --- |
| Provider | `IWatched<Event>` on `IWatchedImpl` | A service posts one of its event values |
| Consumer | `Watcher` | A task waits for any of its services, events, callbacks and deadlines |

Both halves live in `base`. `Watcher` crosses into the scheduler through the
`WaitPort` interface, which `schedule` implements: the port supplies the
interrupt-mask lock, the current millisecond point, and the blocking park and
wake operations; it is the only route from the wait framework to task
switching.

The event type is a 16-bit `enum class`, so every service owns a distinct,
type-checked set of events. Each value maps to a callback type through
`EventCallbackRegister<Event>`: the primary maps an event without arguments
to `EventCallback<>`, and a service specializes it once per event that
delivers data to name the callback alias it declares beside the event, such
as `one_wire::ResetDoneCallback`:

```cpp
namespace one_wire
{

/**
 * @brief Events posted by one bus.
 */
enum class Event : U16
{
    ResetDone,  ///< The reset cycle finished and sampled `Presence`.
    WriteDone,  ///< The write ended; the request slot is free.
    ReadDone,   ///< The byte span is filled; the request slot is free.
    SearchDone, ///< The search ended with the written count.
};

/**
 * @brief Called when one reset/presence cycle completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 *
 * @param[in] presence Presence sampled by the reset cycle.
 */
using ResetDoneCallback = base::EventCallback<Presence>;

} // namespace one_wire

template <>
struct base::EventCallbackRegister<one_wire::Event::ResetDone>
{
    using type = one_wire::ResetDoneCallback; ///< Reset completion callback.
};
```

Callbacks are type-erased movable functors: `base::EventCallback<Args...>`
stores any callable whose signature matches `Args...`, so a lambda captures
exactly the state its callback needs and reaches its owner without module-level
state and without a parameter reserved for it. Copying is deleted because the
stored callable owns one allocator block; moving transfers the block and
leaves the source empty. `Watcher::add<Event>()` takes the service and the
callable and returns a move-only RAII `WatchHandle`; its constraint checks the
callable against the argument pack of the event's registered callback type,
so a callable with the wrong arity or argument type fails the build:

```cpp
template <auto Event, typename F>
    requires IsEnum<decltype(Event)> &&
             MatchesEventCallback<Event, F>
WatchHandle add(IWatched<decltype(Event)>& service, F&& callback) noexcept;
```

`MatchesEventCallback<Event, F>` holds when `F` satisfies `CallableWith` for
the argument types of `EventCallbackRegister<Event>::type`. `IWatchedImpl` is
the non-template implementation that keeps the service's node table and the
post function; `IWatched<Event>` binds a service to its enumeration, so a
post, a registration or a callback alias that names a value of another
service's enumeration fails the build.

A timed callback is registered with `add_deadline()`, which takes an
absolute deadline on the same `base::chrono` millisecond point that
`wait_until()` accepts and a nullary callable; the callable carries no
payload because its state travels in its captures:

```cpp
template <typename F>
    requires CallableWith<F>
WatchHandle add_deadline(
    chrono::TimePoint<chrono::Milliseconds> deadline, F&& callback) noexcept;
```

The deadline watch is one-shot: once the deadline passes, its entry becomes
pending like an event and the callback runs from the next `dispatch()` in
the owning task, after which it cannot fire again. It returns the same
`WatchHandle`, and destroying the handle before the callback runs cancels
it. The `TemperatureReader` of Section 2.5 arms its 750 ms conversion wait
this way, so the control task never reads or advances the reader's
deadline. [C]

A service posts from its interrupt or worker path:

```cpp
void Port::on_rx_data()
{
    this->IWatched<Event>::set_event<Event::RxData>();
}
```

A value whose registered callback takes arguments posts them directly as a
parameter pack, `set_event<Event>(args...)`; every argument is trivially
copyable and the whole pack is at most 8 bytes, which covers a status enum, a
small index or an `F32` plus a status byte, and a failure reason travels as
its own event argument instead of a generic detail field. The node stores the
argument pack type-erased until the callback runs, and the callback type
reconstructs the arguments when `dispatch()` invokes it; a repeated post
replaces the stored pack, so coalescing keeps the latest. A value with no
arguments posts with no argument and `EventCallback<>` takes none; UART's two
events, `one_wire`'s `WriteDone` and `ReadDone`, and `fan_control`'s
`TestDone` use the empty pack.

A task owns one `Watcher`, registers any number of watched services, events
and callbacks, and waits for and dispatches them in its own context:

```cpp
base::SharedPtr<uart::Port> console = uart::usart0();
WatchHandle rx = watcher.add<uart::Event::RxData>(
    *console, [console] { on_rx(console); });
WatchHandle tx = watcher.add<uart::Event::TxDone>(
    *console, [&sent] { sent = true; });

while (running)
{
    watcher.wait();     // block until an entry is pending
    watcher.dispatch(); // run at most one callback, then return
}
```

`WatchHandle` owns the registration, and the watch entry owns the
`EventCallback` with its callable: destroying the handle removes the
registration and destroys the callback, so the captures must stay valid until
then and a callback may rely on them for the whole subscription. `wait()`
blocks the task that owns the watcher until an entry is pending, and
`dispatch()` runs at most one callback per call and returns without waiting;
the callback runs with the watcher lock released, so it may post events, take
other locks or register and remove watches, and it must not block the task.
There is no `std::function`: `EventCallback<Args...>` is the type-erased
functor itself, holding one `base` allocator block with the stored callable
and an invoke thunk, and only `add` and `add_deadline` allocate, once per
registration. `EventCallback` is move-only: moving transfers the block and
leaves the source empty, and calling an empty (default-constructed or
moved-from) callback does nothing. [C]

The same service may be registered by more than one watcher, and every watcher
that registered the fired event is woken. In the normal design a service is
watched by one task, so posting costs one index lookup and one list append.

#### 1.3.2 Watcher internals

A `Watcher` keeps three structures:

- A pending list of watch entries that are ready to run. A watch entry is one
  callback registration; it holds the move-only `EventCallback` with its
  stored callable and invoke thunk, its link into the pending list and either
  its event node or its deadline.
- A two-level index: watched service → event → the watch entries registered
  for that pair. Each `(service, event)` node carries a trigger flag, the
  stored type-erased argument pack and the count of its entries that are
  currently pending. `IWatchedImpl` keeps the service side of the index in an
  intrusive list, so posting needs no global search.
- A deadline-ordered list of armed deadline entries. Each entry holds the
  `TimePoint<Milliseconds>` it was created with, and the earliest deadline
  stays at the head.

`set_event<Event>(...)` takes the watcher lock, finds the service's node for
the value, stores the argument pack over any earlier one and returns while the
node's trigger flag is set: a repeated event coalesces into the notification
that is already pending, with the latest arguments. Otherwise it sets the flag,
appends every watch entry of the node to the pending list, wakes the owning
task through `WaitPort` and releases the lock. When the same service is
registered by more than one watcher, these steps run once per watcher.

`add_deadline` allocates one entry and inserts it into the deadline list in
deadline order; the entry fires once. The watcher reads the current
millisecond point through `WaitPort` and collects expired deadlines whenever
it takes the lock in `wait()`, `dispatch()` or a bounded wait: every armed
entry whose deadline has passed leaves the deadline list and joins the
pending list in deadline order, so a task that was busy when a deadline
passed runs the callback at its next dispatch. Expiry is a comparison under
the lock, not an interrupt callback.

`wait()` takes the lock, collects expired deadlines and returns at once when
the pending list is non-empty; otherwise it marks the task blocked and calls
`WaitPort::park()` in the same critical section, so a post from an interrupt
between the check and the park cannot be lost. With a deadline watch armed,
the park passes the earliest armed deadline to `WaitPort` as its wake limit,
the same path a bounded wait uses, so the scheduler's sleeper list wakes the
task when that deadline passes; with no deadline watch armed the park is
unbounded. The port implementation in `schedule` runs the next ready task or
switches to the idle task and its WFI loop; the task returns from `wait()`
once a post or an expired deadline has made an entry pending, after
collecting expired deadlines again. `wait()` runs no callback and consumes no
entry.

`dispatch()` takes the lock, collects expired deadlines and returns at once
when the pending list is empty; it never waits. Otherwise it takes the head
entry, clears its pending flag, unlinks it, clears the event node's trigger
flag when that was its last pending entry, releases the lock, reconstructs
the argument pack from the node for an event entry (a deadline entry has
none), invokes the entry's `EventCallback` with those arguments and returns. A dispatched deadline entry
is spent: it leaves every list, and its handle frees the block when
destroyed.

`wait_for(base::chrono::Milliseconds)` and
`wait_until(base::chrono::TimePoint<base::chrono::Milliseconds>)` are the
bounded forms: they block until an entry is pending or until the caller's
deadline in the `SteadyClock` domain passes, then return `WaitResult::Event`
or `WaitResult::Timeout`. An armed deadline watch that expires first makes
its entry pending, so the wait returns `WaitResult::Event`; only the caller's
own deadline running out with no pending entry returns `WaitResult::Timeout`.
The park's wake limit is the earlier of the caller's deadline and the
earliest armed watch deadline. `Milliseconds` is a signed 64-bit count of
1 ms ticks and `TimePoint<Milliseconds>` a count since the epoch; the wait
and sleep interfaces accept the duration and point of that unit only,
because the scheduler's granularity is the 1 ms tick and `base::chrono`
provides no lossy conversion, so a microsecond quantity cannot silently
become an early deadline. `base::chrono` orders points and tests expiry by
the wrapped difference, which stays correct across the counter wrap for any
pair less than 2^63 ms (about 3 x 10^8 years) apart, so no special case
exists. The relative form passes the duration and the absolute form the time
point through `WaitPort`; `schedule` computes `now() + duration` with the
same modular addition, and a zero duration means an immediate poll. A
deadline is not a sentinel: there is no `forever` value, and an unbounded
wait is `wait()`. A timed-out wait leaves any later event or deadline
pending for the next `wait()` or `dispatch()`, and a pending entry never
disappears before its callback runs, so the two steps cannot lose an event.
[P]

`schedule::sleep_for(clock::SteadyClock::Duration)` and
`schedule::sleep_until(clock::SteadyClock::TimePoint)` park the calling
task for time only: no watcher, no callback, and an already-expired deadline
returns immediately. Both bounded waits and sleeps, and a `wait()` while a
deadline watch is armed, join the scheduler's deadline-ordered sleeper list;
an unbounded `wait()` park does not. An event post wakes a watcher wait
immediately and unlinks its deadline; expiry is detected in the scheduler's
switch path, not in the tick ISR. [P]

The watcher lock is a short interrupt-disable critical section supplied by
`WaitPort`, because providers post from ISRs. The watcher never calls a
callback under the lock. Registrations are made during startup or from the
owning task; a handle is replaced or destroyed in the owning task, never
from inside its own running callback, because the callback block holds the
captures that callback is using. Each `EventCallback` owns one `base`
allocator block holding its callable and invoke thunk; `add` and
`add_deadline` create it and the handle's destruction frees it, so that
allocation stays out of ISRs and off the control path. The entry pool is sized at compile time; running out is a
configuration error. [P]

#### 1.3.3 CPU and RAM statistics

CPU usage is sampled by the scheduler in the tick entry that the SysTick ISR
calls every 1 ms with the raw `EXC_RETURN` captured at handler entry. A tick
counts as idle only when it interrupts thread mode while the idle task is the
current task and the idle loop has started; `EXC_RETURN` bit 2 tells thread
mode from a nested handler, so time spent in interrupt handlers counts as
busy, and until the idle loop starts every tick counts as busy, so the
statistic reads 100% throughout the boot sequence. The
scheduler keeps a sliding window of 1000 ticks and publishes `cpu_usage` in
per-mille, one tenth of a percent, for the consoles. [P]

RAM usage comes from link-time and runtime sources:

- `ram_static` is the `.data` plus `.bss` size from linker symbols. The heap
  arena is its own section and is excluded.
- `ram_heap_used` and `ram_heap_total` are the allocated bytes and the arena
  size tracked by the `base` allocator wrapper around tinyalloc.
- `ram_stack_peak` is the sum of the stack high-water marks of all task stacks
  and the MSP stack. Each stack is filled with a pattern when its task is
  created; the interrupt stack and the idle stack are painted by
  `platform::start` before interrupts are enabled, and the deepest untouched
  word is found by scanning on read; the sum is an upper bound because the
  peaks occur at different times. For a task that can use the FPU, the
  lazy-stacking reservation can hide up to 72 bytes from the scan; the
  `control` task's budget adds that margin (Section 1.2.1).
- `ram_used` is `ram_static + ram_heap_used`. The reserved stack area is part
  of `.bss` and is already counted there, so the peak is reported separately
  and is not added again.
- `ram_total` is the SRAM size from the linker, 16384 bytes on this part.

`schedule` owns the CPU sample and publishes it as
`schedule::cpu_usage_permille()`. `schedule` paints each task stack when the
task is created and registers every stack range with `base`: the MSP range, the
idle stack, which the boot context already occupies, and every task stack;
`base::ram_stats()` scans the registered ranges and returns all RAM fields as
one `RamStats`. Neither value is part of the published `SystemStatus` snapshot.

The console reads the statistics without a lock. The CPU value is a single
aligned word; the RAM values are recomputed from current counters and linker
constants when a read command formats its response, and a scan may be slightly
stale while an ISR is using the MSP stack. [P]

### 1.4 Interrupt model

| Source | ISR action | Deferred action |
| --- | --- | --- |
| PA15 EXTI, both edges | On low: force all EN high and PWM duty 0; set an atomic undervoltage flag; post event | Recorder debounces, owns the gate and blocks writes; fan and control stop |
| SysTick | Increment the 64-bit tick counter; call the scheduler tick entry with `EXC_RETURN` | Tick entry samples CPU usage and pends PendSV; the switch path wakes expired sleepers |
| PWM timers | No interrupt; the `fan` task writes compare values synchronously | Fan task handles ramps |
| FG edges, F1/F2/F3/F5 | Read the extended `TIMER14` timestamp and uptime, discard an interval whose uptime and `TIMER14` difference exceeds 5 ms (a core freeze), and update the channel's edge-period statistics | Fan task snapshots the statistics every 100 ms and runs the speed loop |
| FG counter, F4 | No interrupt; `TIMER2_CH0` counts pulses in hardware | Fan task samples the 16-bit counter every 100 ms, takes its modulo-65536 difference against `TIMER14` and rejects an implausible delta |
| TIMER14 update | Increments the wrap count of the 64-bit microsecond time | None; readers extend the 16-bit counter |
| USART0/1 IDLE, TC | On IDLE, copy the new RX bytes out of the DMA staging area and post `RxData`; on TC, move the sent line to the sent slot and post `TxDone` | Console task parses and formats |
| DMA0 ch2, ch4 | RX wrap copies the received block into the ring; the TX channels run with their interrupt disabled | Console task parses and formats |
| FWDGT | No interrupt; reset on timeout | Startup detects reset cause |

Interrupt priorities, 0 is the highest: [C]

| Priority | Interrupt |
| --- | --- |
| 0 | IRQ7 `EXTI4_15`: the PA15 undervoltage line first, then the F1 (EXTI7) and F2 (EXTI4) FG edges |
| 1 | SysTick |
| 3 | IRQ5 `EXTI0_1`: the F3 (EXTI0) and F5 (EXTI1) FG edges; TIMER14 (time-base wrap) |
| 4 | USART0/1 (`IDLE`, `TC`) and DMA0 channels 2 and 4 |
| 15 | PendSV, the lowest |

Priority 2 stays unused: the flash driver is synchronous and raises no FMC
interrupt (Section 2.12).

The part implements the upper four priority bits. `AIRCR.PRIGROUP` keeps its
reset value, which leaves all implemented bits in the preemption field, so the
ordering is strict with no subpriorities; each driver programs its IRQ
priority from a named constant in this table and priorities never change at
runtime. PA15 preempts every other handler; within its shared vector the
dispatcher checks line 15 before the two fan lines, and the fan edge handler
does only a timestamp read, freeze check and ring update with a bounded
duration, so an undervoltage edge never waits a measurable time for a fan
edge. The 1-wire bit critical sections raise `BASEPRI` for at most 100 us,
which leaves priority 0 unmasked and can delay only the priority 3 F3/F5
edges, whose period at 20000 RPM is at least 1.5 ms (OI-38). The `log`
format-and-deliver section uses the same priority-2 threshold and is bounded
by one 512-byte message row and at most four prompt device calls, leaving
PA15 and SysTick live (Section 2.17). PendSV is the lowest exception so a
context switch never preempts any handler.

The exception table is the part's native vector table, relocated to SRAM. [C]
`platform` defines it as an 84-entry array of handler pointers, aligned to 512
bytes (the table is 336 bytes and `VTOR` requires a power-of-two alignment),
and its `.data` image carries the default handlers. `platform::start` copies
`.data`, including the table, then writes `SCB->VTOR` with the SRAM base under
`DSB`/`ISB`, before any interrupt is enabled. The image still begins with a
flash table: the core fetches the reset stack pointer and entry address from
it, and a fault taken before the `VTOR` switch runs from the flash entries.

A driver registers its handler once during `init`:

```cpp
namespace platform
{

/**
 * @brief Virtual interrupt numbers of the registered sources.
 */
enum class Irq : U8
{
    Timer14, DmaUsart0, DmaUsart1,
    Usart0, Usart1, SysTick,
    Exti0, Exti1, Exti4, Exti7, Exti15,
};

/**
 * @brief An interrupt service routine.
 *
 * @note Runs in interrupt context with its source acknowledged; posts the
 * deferral through the owning service, never blocks (Section 1.3).
 */
using Isr = void (*)();

/**
 * @brief Registers the handler of one virtual interrupt.
 *
 * @note Init phase only.
 */
void register_isr(Irq irq, Isr isr) noexcept;

} // namespace platform
```

`Irq` is a closed set of virtual interrupt numbers, not raw NVIC numbers; a
value is added when a source appears. Each value carries a compile-time trait
with its NVIC vector, its optional EXTI line and its priority from the table
above. A dedicated vector receives the handler pointer directly, so the
hardware enters the driver handler with no indirection. A vector shared by
several sources is platform property: the native slot holds a platform
dispatcher, which reads `EXTI_PD`, acknowledges each pending line, checks line
15 (PA15) first and calls the registered second-level handler for the line.
Registering one slot twice is a fatal initialization error, and a
`static_assert` rejects sources of one vector that disagree on the priority,
so the F1/F2 edges cannot drift away from PA15's level 0. `register_isr`
programs the priority and enables the vector. The interface is register-only:
no allocation, no lock and no runtime priority change.

DMA is used only for the two USART consoles. PWM raises no interrupt and the
F4 `TIMER2` pulse counter raises none either; the FG edge handlers and the
TIMER14 wrap are the only timer-domain interrupts. No timer uses DMA.

Every device interrupt in the table posts its deferral through the owning
service's `IWatched` part; the task runs the work in a `Watcher` callback.
There is no second notification path from device interrupts to tasks. The
SysTick tick entry paces the scheduler deadlines; the PendSV switch path wakes
expired sleepers against `clock::SteadyClock::now()`. No ISR writes a log
entry, and neither does the CPU fault routine of Section 1.4.1; the owning
task logs the event after it wakes.

The PA15 ISR is the one exception among the maskable interrupts to the "ISR
only posts" rule because fan power must be cut before any task can run. It is
an ordinary flash-resident handler reached through the IRQ7 dispatcher. The
SRAM table does not change the freeze behavior: while an FMC erase or program
is in progress no code runs at all, because instruction fetch stalls whatever
the table location, so the edge stays pending and the handler runs
as soon as the operation completes, within one page erase plus the program
that follows it (322 ms worst case). Outside an FMC operation the delay is
the normal interrupt latency. Cutting the fans after the freeze is
acceptable: on a real power loss the fan bus collapses within a few
milliseconds and stops the fans by itself, and on a sag they run below spec
for at most one operation. The hardware-in-loop test confirms the timing and
the hold-up (Section 6). [C]

#### 1.4.1 CPU execution faults

CPU execution faults are fatal and never return to the interrupted code. They
do not post an event, and the `fault` task cannot recover them.

- The configurable fault handlers are enabled (`SCB->SHCSR` MEMFAULTENA,
  BUSFAULTENA and USGFAULTENA) by `platform::init()` at the start of `main`,
  before the first driver or task starts. Undefined instructions, memory
  access errors and similar synchronous faults trap to the precise UsageFault,
  MemManage or BusFault vector. Faults that cannot be attributed, and faults
  taken while a configurable handler is disabled, escalate to HardFault. [C]
- All four vectors branch to the abnormal reboot
  `platform::reboot_abnormal()` (Section 4). It masks interrupts
  (`CPSID i`), then reads `DHCSR.C_DEBUGEN`:
  - Debugger attached: execute `BKPT #0` in a loop. The debugger halts at the
    fault point. The handler does not modify the stacked exception frame or
    the write-1-to-clear status registers (`CFSR`, `HFSR`, `MMFAR`, `BFAR`),
    so the debugger can read the faulting PC, LR, xPSR and the exact cause.
    If the debugger resumes, the next `BKPT` stops it again; execution never
    continues past the fault.
  - No debugger: restore the pin states first — drive every output latch
    high and clear every GPIO port to its power-on configuration with
    register writes only, skipping any port whose clock gate in `RCU_AHBEN`
    is still closed, so the path is safe whatever modules have or have not
    configured their pins yet. Then
    write the retained marker, write `AIRCR` with `VECTKEY` and
    `SYSRESETREQ`, and spin. The MCU resets immediately and all fans turn
    off. This is a direct reset request, not a watchdog timeout. A fault that
    persists repeats this reset loop with the fans off after every reset.
- The abnormal reboot uses only core registers. It calls no driver,
  allocator, watcher, lock or console code and does not depend on the
  scheduler.
- `DBG_CTL0.FWDGT_HOLD` (bit 8) is set by `platform::init()` so FWDGT freezes
  while a debugger has the core halted; otherwise a debug session would be
  reset after the watchdog timeout. The bit resets only on power-on. [C]
- A fault reset sets the same software-reset flag as `reboot`, so the
  abnormal reboot leaves a retained-RAM marker before `SYSRESETREQ`: a magic
  word, its complement, `CFSR`, `HFSR` and the stacked PC, in a `.noinit`
  block outside `.bss`, completed with `DSB`. Startup reads it before anything
  can overwrite it, reports `reset_cause = fault` and the recorded status
  through `platform::reset_info()`, then clears the marker. The
  magic/complement pair cannot match power-on garbage. The debugger path
  writes no marker; the live core registers serve the debugger instead. [C]
- Both reboot kinds mask interrupts and restore the pin states before the
  reset; they differ in what runs first. The normal reboot is provided by
  the scheduler: `schedule::reboot()` (Sections 1.5 and 1.7) retires every
  task and `main` then runs the global destructors before the terminal
  `platform::reboot()` restores the pins and requests `SYSRESETREQ`; it is
  reported as `software`. The abnormal `platform::reboot_abnormal()` is
  register-only, runs from any context even before `platform::init()`,
  writes the marker with the given status and is reported as `fault`. The
  HXTAL timeout in `platform::init()` takes the abnormal path with zeroed
  status.

### 1.5 Task decomposition

This is a proposed baseline, not a frozen task list. Priorities are lower
number = higher priority. Stack sizes are deliberately omitted until the map
and stack-usage reports are available.

| Task | Priority | Wake sources | Responsibilities |
| --- | --- | --- | --- |
| `fault` | 1 | Runtime fault events, startup state changes | Runtime fault aggregation, system state machine, watchdog monitoring |
| `recorder` | 2 | Write requests, undervoltage events | Undervoltage supervisor (debounce, recovery gate, write blocking), block/cluster writes, recovery, parameter persistence |
| `one_wire` | 3 | Bus operation requests | Reset/presence, bit/byte timing and the ROM search on both buses; posts results as events; no DS18B20 protocol |
| `fan` | 4 | 100 ms timer, command changes | FG statistics snapshot and F4 counter sampling, fan channel state machines, per-fan speed loops, mandatory sequential anti-inrush ramps, self-test ramp/measure |
| `led` | 5 | 100 ms sleep | READY/FAULT blink patterns |
| `control` | 6 | Conversion deadline watch, `one_wire` completions, 30 s control timer, fault events, `test factory` request, console input, step timers | Sensor readings, temperature filter, adaptive outer loop, `Off`/`Percent`/`Full` request; DS18B20 sensor cycles (Section 2.5); self-test and factory test sequencing |
| `console` | 7 | USART IDLE, TC and DMA events | Line parsing, command execution, status formatting |
| `idle` | 8 | Always ready | Loop executing WFI only |

Every task except `idle` is registered by its owning module in that module's
`init`: `controller` registers `fault` and `control`, `recorder` registers
`recorder`, `one_wire` registers `one_wire`, `fan_control` registers `fan`,
`led` registers `led` and `console` registers `console`. A registration only
records the entry, priority and stack size; the task becomes ready only when
`schedule::start_tasks()` starts the registered set at the end of the boot
sequence (Section 1.7). `idle` is the boot context and is never registered.
Every worker task additionally watches the scheduler-owned exit service, so
a normal shutdown (Section 1.7) reaches it like a regular event. [C]

A task that serves other tasks retires only when nobody can call it any
more. Every task-serviced module creates its interface objects in its
`init`, keeps each in a module-private `base::SharedPtr` and hands out
copies through plain getters — `base::SharedPtr<fan_control::Tester> get_tester()`,
`base::SharedPtr<one_wire::Bus> get_bus(Which)` — and every operation
of the service is a member of the interface class. A consumer obtains the
pointers it needs when its task begins and keeps the copies as part of its
entry's state, so they are released when the entry returns.
Under shutdown the provider drops its private pointers and keeps
dispatching until every interface object it created has been destroyed;
the last release destroys the object, and its destructor posts the
provider's `Released` event. Only then does the provider perform its
shutdown action in its own context and return. A taskless service such as
`uart` has no provider to retire; the destructor of its last service object
performs the shutdown action directly (Section 2.3.1). Consumers acquire their
copies before any shutdown can start, so none can appear late and block a
provider indefinitely. The reference count is atomic; every release that
can destroy an object happens in a task context, because an interrupt
handler's temporary copy cannot be the last reference (Section 2.3.1).
Every call goes through a held copy, and no raw
pointer or reference to an interface object is kept, so a destroyed
interface object cannot be entered again: the ordering needs no liveness
flag, lock or extra arbitration, and a consumer that has dropped its
pointers is permanently done with the service. [C]

The CPU fault vectors are fatal and never post: with a debugger attached they
halt at the fault point, otherwise they reset the MCU (Section 1.4.1). All
other exceptions and interrupt events post to their owning task; the `fault`
task aggregates runtime faults and owns the system state machine. The PA15
EXTI is the exception among the interrupt sources: it cuts the fan enables
directly and posts to `recorder`, whose supervisor owns the recovery
gate. [C]

`control` is the core task: it runs the temperature algorithm and the test
sequences, and together with the `console` task it may execute
floating-point instructions - the console only for output formatting
(Section 1.2.1). The DS18B20 protocol runs there as well; the
`one_wire` task only moves bits and bytes, runs the ROM search and reports
completion, and the gaps between slots have no timing limit, so reusing the
caller's watcher costs nothing.

The `log` and `error_status` modules have no tasks of their own. A log call
runs in one bounded critical section: it stamps the entry in a fixed
module-private workspace and, when a matching device is registered, formats one
row there and offers it to each matching line device; with no matching device
it is dropped without formatting. The `console` provides its line device and
decides its own notification. An error-status update changes the fixed active
table under a short critical section, and the `console` task reads a snapshot
and obtains the `errors` row fields through `error_status::render`. No ISR and
no fault routine logs or updates error status.

The registered tasks have distinct priorities (Section 1.5), so the ready set
never holds two tasks of the same priority and no same-priority selection
policy exists. Should two tasks ever share a priority, the one that became
ready first runs first: the order is FIFO. [C]

While factory mode is active, normal temperature control and fan-fault
arbitration are suspended, but every upward fan output change still passes
through `fan_control`'s bottom-layer anti-inrush scheduler; the `fan` task
remains the only writer of the fan GPIOs. [P]

### 1.6 Module map

| Module | Responsibility | Depends on |
| --- | --- | --- |
| `platform` | Startup assembly, the native exception table in SRAM and `VTOR`, `.data`/`.bss`, FPU enable, the interrupt registration interface (`Irq`, `register_isr`) and the shared-vector dispatchers, the C-linkage power-on entry `platform::start`, the interrupt and idle stacks, `main` call; register definitions, the compile-time clock plan (`Clk`, `make_clocks`, `CPU_HZ`, wait-state table) and the switch in `platform::init` (fault enables, debug watchdog hold, HXTAL start with timeout, PLL, wait states, prescalers), the normal `platform::reboot` and the abnormal `platform::reboot_abnormal` shared by the fault vectors and startup failures, reset-cause decoding including the retained fault marker, CPU fault trapping (Section 1.4.1) | linker script, `base` types |
| `clock` | SysTick at 1 ms and its vector stub that captures `EXC_RETURN`, the 64-bit tick counter behind `SteadyClock`, the TIMER14 microsecond time base at 1 MHz with its wrap counter, the tick-entry registration point and `clock::SteadyClock` itself (the `Duration = Milliseconds` and `TimePoint = TimePoint<Duration>` aliases and a coherent `now()` in every context); no task, no PendSV, no peripheral gates | platform, base |
| `gpio` | Pin-level helper library with no pins of its own and no `init`: mode, output latch, alternate-function selection, EXTI line configuration (mask, edge, pending clear) | platform |
| `timer` | PWM (TIMER0/1/15) and the glitch-free handover of its own five pins (latch low, compare 0, then alternate function); the F4 pulse counter on TIMER2 with its own alternate-function input pin | platform, gpio |
| `uart` | USART0/1 and DMA0: two `Port` services over the wait framework, created by the getters through per-port weak handles and freed on the last release (the constructor enables, the destructor disables), pin and register setup, the RX staging copy and the TX ownership handoff; no task | platform, gpio, base, schedule |
| `one_wire` | Bit-banged 1-wire master; two `Bus` services over the wait framework, created by `init` and fetched through `get_bus(Which)`; owns the free-running TIMER16 at 1 MHz; the `one_wire` task executes reset/presence, bit/byte and search requests and posts completion events | gpio, platform, base, schedule |
| `sensors` | DS18B20 protocol: cycle sequencing, commands, CRC8, group consensus, the 30 s group filter; runs in the `control` task | one_wire, clock, log, base |
| `fan_control` | EN/PWM/FG channel driver with its own pin configuration (EN outputs and FG EXTI inputs), the four FG edge handlers (EXTI7/EXTI4/EXTI0/EXTI1) updating per-channel period statistics, F4 `TIMER2` counter sampling, freeze discard, per-fan speed loops, the bottom-layer anti-inrush scheduler for every upward PWM change, asynchronous `Tester`, global channel setters, the `set_parameters` runtime parameter input, learned-value read-modify-write, and the channel cut at task retirement | gpio, timer, clock, recorder, error_status, log, base, schedule |
| `led` | READY/FAULT patterns | gpio, schedule |
| `console` | Command parser, status formatting, response framing, write-lock client | uart, controller, recorder, error_status, log, base, schedule |
| `recorder` | Undervoltage supervisor; record/block/cluster/superblock layout, write and recovery | flashrom, error_status, log, base, schedule |
| `flashrom` | FMC ownership (`BPEN`, lock), the zero-based `Reader`/`Writer` over the recorder region, synchronous page erase and word programming with error status | platform, base |
| `controller` | System state, fault arbitration, temperature control, self-test and factory sequencing, parameter manager (staging, validation, published snapshot) | sensors, fan_control, recorder, led, error_status, log, base, schedule, clock |
| `schedule` | Scheduler core: task registration and `start_tasks`, task control blocks and stacks, ready selection, the exit service (`IWatched`), the normal reboot `schedule::reboot()` and task retirement, the idle task and its WFI loop with the shutdown return, tick entry, deadline-ordered sleeper list, `WaitPort` implementation and task sleep, critical sections, stack painting and CPU usage statistics | platform, clock, base |
| `error_status` | Current active warning, protection and fault table and the `errors` command body (field tokens, fixed messages, row rendering): fixed entries, set and clear by the owning modules, snapshot read-out; no history or persistence | schedule, base |
| `log` | Leveled live line forwarding: fixed transient entry and row workspace, base-formatted CSV row, registered line devices with RAII handles, level filtering; no cache or persistence | schedule, clock, base |
| `base` | The fixed-width type aliases (`U8`-`U64`, `S8`-`S64`, `UintPtr`, `IntPtr`, `Size`, `F32`, `F64`) and `Byte`, the freestanding equivalent of `std::byte` (a scoped enumeration over `unsigned char` with the standard bitwise and shift operators and `to_integer`; Section 1.2.1), the minimal freestanding chrono (`Duration`/`TimePoint` templates, the `Seconds`/`Milliseconds`/`Microseconds` aliases, exact `duration_cast`, wrapped-difference comparison), the async wait framework (`IWatched`/`Watcher`/`WaitPort`, `EventCallback` and `EventCallbackRegister`, including one-shot deadline watches), containers, ring buffers (`RingBuffer`), the linear byte buffer (`LinearBuffer` with a capacity and a used length and its `Span` views), the text types (`StringView`, a non-owning `char` view with a string-literal constructor and text equality, and `String`, which owns text over a `LinearBuffer`), the text sink (`Writer` over either buffer, with inline `Formatter` specializations, the `to_text` hook that formats enumerations and a literal-only `FormatString` checked at compile time), allocator wrapper, smart pointers (`SharedPtr` with atomic counts, `WeakPtr` with atomic `lock` and control blocks kept alive by the weak handles, `UniquePtr` in the move-only array form with a fixed allocator deleter), utility code, the freestanding type-trait subset that classifies template arguments, RAM statistics | 3rdparty/tinyalloc |
| `3rdparty/tinyalloc` | C11 heap allocator, used only inside `base` | none |

The wait framework lives in `base`: a service inherits `IWatched` and posts
from its interrupt or worker path, while its buffers, control blocks and
other state stay in the owning module. A task waits through
`Watcher::wait()` and runs one pending callback per `Watcher::dispatch()`;
the wait reaches `schedule` only through the `WaitPort` interface
(Section 1.3.2), so a driver that only raises events includes `base`
and never `schedule`, while a module that owns a worker task registers it in
its `init` and includes `schedule` as well (Section 1.5). Only services with
latency raise events; a register-level driver returns its result directly, and
`flashrom` returns directly as well because the core cannot run during an FMC
operation (Section 2.12).

Pin ownership: every module opens the pins of its own function in its
`init` — mode, output latch, alternate function, EXTI line — and `gpio`
provides the helpers without owning a pin or running an `init` of its own.
The output latch is written to its safe level before the pin becomes an
output, and no module writes EN low before its PWM channel holds the
intended duty (Section 2.2). [C]

The existing placeholder directories `shedule` and `start` should be
renamed to `schedule` and merged into `platform` before implementation. [P]

Header and source layout: [C]

- `firmware/include/<module>/*.h` contains public declarations: types,
  constants and function prototypes. It does not contain ordinary function
  bodies.
- `firmware/source/<module>/*.hpp` contains private declarations and the
  inline/template implementations that must be visible in a translation unit.
- `firmware/source/<module>/*.cpp` contains out-of-line implementations.
- Startup and low-level assembly lives in `.S` files under `source/platform`
  and the relevant low-level module.
- `firmware/source/main.cpp` is the power-on orchestration. It belongs to no
  module: it runs the global constructors, calls the module initializers in
  the order of Section 1.7, calls `schedule::start_tasks()` as the last boot
  step, enters `schedule::idle_task()` and, when a normal shutdown returns
  from it, walks `.fini_array` in reverse order and calls
  `platform::reboot()`.
- `base` and the third-party wrapper follow the same split.

This matches the project rule that declarations go in `.h` and implementations
go in `.hpp`/`.cpp`.

Code style follows the checked-in `.clang-format` and `.clang-tidy`; naming
and template constraints follow `AGENTS.md`: `snake_case`
functions/variables, `UpperCamelCase` types and concepts, `UpperCamelCase`
enum constants, `SCREAMING_SNAKE_CASE` constants/macros and `snake_case`
files, every template type parameter constrained with a concept, and a
complex concept declared separately at namespace scope. Every
public/internal function gets a Doxygen block with
`@brief`, `@param`, `@return` and `@note` where caller requirements (locking,
call order, pointer lifetime) or units need to be stated.

Initialization convention: a module's one-shot initialization function is
named `init` and lives in the module namespace, `<module>::init()`; `main`
calls them in the order of Section 1.7. A module without one-shot
configuration has no `init`. Each module enables the peripheral clock gates
it needs in its `init`, including the port gates of its own pins: `timer`
TIMER0/1/15 and TIMER2 plus its ports, `one_wire` TIMER16 and its port, `uart`
the USART and DMA gates plus its ports, `led` its port, `fan_control` the
ports of its EN and FG pins; a port gate shared by
several modules is enabled by each of them. The FMC needs no software gate:
`RCU_AHBEN.FMCSPEN` only gates the FMC clock in Sleep mode, and the FMC is
never accessed while the core sleeps. A
module that owns a worker task registers it in the same `init` through
`schedule::register_task(...)`; a registration only records the task
(Section 1.5). `platform::init` programs only the clock tree and opens no
peripheral gate. [C]

### 1.7 Startup sequence

1. Reset. All EN pins are high-Z and all PWM pins are high-Z. The P-FETs are
   off, but the fan PWM inputs are pulled to 100%.
2. The vector-table reset entry points directly at the C-linkage power-on
   entry `start`; there is no separate `Reset_Handler`. `start` is startup
   assembly in `source/platform/start.S` and keeps the initial MSP at the top
   of SRAM as the interrupt stack. It copies `.data`, which contains the
   initialized exception table, zeroes `.bss`, points `SCB->VTOR` at the SRAM
   table under `DSB`/`ISB`, enables the FPU (`SCB->CPACR` CP10/CP11 full
   access, `FPCCR.ASPEN|LSPEN`, then `DSB`/`ISB`) and paints the interrupt
   stack and the idle stack. Until it switches stacks it uses registers only,
   so the painting does not clobber a frame of its own. Its last steps point
   PSP at the 8-byte aligned top of the idle stack, switch thread mode to it
   (`CONTROL.SPSEL`) and call `main`. `main` runs on the idle stack from its
   first instruction; exceptions keep using MSP. Everything before `main` is
   assembly; whitelisted code may then execute VFP instructions; the check
   in Section 1.2.1 keeps every other source integer.
3. `main` runs the global constructors (the `.init_array` walk; the table
   can hold global objects such as smart pointers) and then the early
   sequence. `platform::init()` enables the configurable fault handlers and
   sets `DBG_CTL0.FWDGT_HOLD` so the watchdog freezes when a debugger halts
   the core (Section 1.4.1). It then starts HXTAL and takes the abnormal
   reboot when it does not stabilize within 20 ms (`BKPT` halt with a
   debugger attached, `SYSRESETREQ` otherwise), writes
   the flash wait-state table when the plan needs one, programs the PLL,
   switches the core to 84 MHz, waits for the switch and sets the AHB/APB
   prescalers (Section 2.1). The clock plan is compile time and no peripheral
   gate is opened. Then `clock::init()` programs SysTick from `CPU_HZ` and starts the
   1 ms tick. Then `schedule::init()` registers the tick entry and makes the
   boot context the idle task; no ready task exists yet, and between
   `clock::init()` and this registration the ISR counts only. Then
   `log::init()` reserves the fixed log workspace `base::LinearBuffer`s once
   (Section 2.17), so no later log call allocates. Many modules need scheduling
   for their blocking waits, so the rest of the boot sequence runs from this
   point with the scheduler up, in the same context and on the same stack.
   [C]
4. No central pin initialization: each module opens the pins of its own
   function in its `init`, writing the output latch to its safe level
   (EN high, PWM low, LED high) before the pin becomes an output. The fans
   stay unpowered through their EN pull-ups until the self-test commands
   them, and no module writes EN low before the PWM channel holds the
   intended duty (Section 2.2). [C]
5. Initialize the LEDs. READY starts blinking because the power state is not
   confirmed yet.
6. Initialize the undervoltage EXTI. The startup gate is polled from the boot
   sequence: it waits in 1 ms `schedule::sleep_for` steps, keeps toggling
   READY, and any low level of `POWER_LOW` restarts the gate.
   The `recorder` supervisor owns the gate once the recorder task runs. The
   time base has run since step 3. [P]
7. Startup gate: treat the board as undervoltage until `POWER_LOW` has been
   continuously high for the gate period. The undervoltage-recovery gate is
   `T_recover = T_charge + 500 ms`, about 600 ms [C]; the cold power-on gate
   is 600 ms proposed [P]. If it is low, keep all fans off and keep READY
   blinking. This is a blocking startup step: do not initialize the remaining
   peripherals or start the self-test before it passes.
8. Initialize the timers, UARTs, 1-wire buses and the flash driver. Each
   driver registers its interrupt handler through `platform::register_isr` in
   its `init`; the first registration of a shared EXTI vector installs the
   platform dispatcher. `flashrom::init` runs before the recorder and
   registers no interrupt (Section 2.12). The consoles are initialized at the
   driver level but the command service remains disabled.
9. Load the newest valid parameter record. If none is valid, use build
   defaults and raise a warning.
10. Mask interrupts (`PRIMASK`) and call `schedule::start_tasks()`: it
    paints the stacks of the registered tasks, marks the whole set ready and
    pends the first switch. Unmask; the pending PendSV is taken immediately,
    so no interrupt can observe or preempt a partially started task set.
    `main` then enters `schedule::idle_task()`, the WFI loop. It returns
    only after a normal shutdown has retired every task (the shutdown
    paragraph below). Until this step a pended switch selected the idle
    task itself and changed nothing.
11. The `control` task's first action starts the automatic power-on test by
    calling `Tester::test_all()`; all fans are off at that point. The test
    follows the sequential procedure in Section 2.8, and the console service
    stays disabled while it runs.
12. When the `TestDone` event arrives, complete startup: a pass or warning
    marks the system ready, a severe result enters `FaultFull` with the fans
    at `Full` and FAULT solid; enable the watchdog and make the consoles
    available. Until this point console input is discarded.
13. If undervoltage occurs at any point, abort the current operation, cut all
    fans, and return to the gate state after release. The 600 ms release wait
    satisfies the gate; do not wait twice. Do not resume the previous speed or
    the interrupted self-test.

After step 10 the boot orchestration is complete. The boot context has been
the idle task since step 3; the switch pended in step 10 lets the ready tasks
enter, and when idle is selected again the boot context resumes only to drop
into the idle loop (`WFI`, Section 1.3). `main` returns only through a
normal shutdown and never on its own.

A normal shutdown is provided by the scheduler; the `reboot` command is its
only software trigger. `schedule::reboot()` sets the shutdown state, posts
the exit service — a scheduler-owned `IWatched` that every task watches —
and wakes every sleeper with an immediate expiry, so no task waits out its
delay. It returns to its caller, and the calling task, like every other
task, acts on the shutdown at its next wait or loop check and returns from
its entry. A provider task does not retire while a consumer still holds an
interface pointer; it drops its own pointers and waits until every
interface object it created has been destroyed. The last release destroys
the object and its destructor posts the provider's `Released` event
(Section 1.5). `fan_control` cuts the fans at that point — after
`control` has returned and dropped its `Tester` pointer — by driving the
five EN latches high and the PWM latches low; the destroyed `Tester` is
the only route into the service, so no call can race the cut.
`schedule` retires each task
as it exits; when the last registered task has been retired, the idle loop
masks interrupts (`PRIMASK`) and returns from `schedule::idle_task()`.
`main` then walks
`.fini_array` in reverse order (the global destructors), and
`platform::reboot()` performs the terminal register work: every output
latch high, every port back to its power-on configuration,
`AIRCR.SYSRESETREQ`. The watchdog stays armed until the reset, so a task
that never exits cannot stall the shutdown.

### 1.8 Fault model and priority

| Priority | Condition | Fan command | READY | FAULT | Recovery |
| --- | --- | --- | --- | --- | --- |
| 1 | Undervoltage | `Off` (hardware path) | Blink | Shows other faults; off if none | `POWER_LOW` high for about 600 ms, then self-test |
| 2 | Factory test active (`test factory`) | Test steps drive outputs through the bottom-layer scheduler; fans off otherwise | Solid | Off during the test; solid after a failed or canceled test | `reboot`, watchdog reset or undervoltage |
| 3 | Severe non-fan fault: sensor group damaged | `Full` | Solid | Solid | Sensor: next valid complete read |
| 4 | Overtemperature | `Full` | Solid | Off; only other faults show | Temperature falls below `overheat_temp - 2 degC` |
| 5 | Self-test running | Tested channel detached from speed control with its fan fault cleared; the other four keep normal command and global `Full` | Solid | Existing non-fan fault pattern | Test completes, is canceled or aborts; completed rows stay committed |
| 6 | Fan-related severe fault: no FG, under-speed below 70% of the target (nominal in `Full`), full-speed test outside 100-20000 RPM, or self-test severe | `Full` for all five channels | Solid | Solid | Completed self-test result replaces the channel's fault; `test fan N` affects one channel, `test fan all` and the power-on test apply the same rule to each channel; a canceled test restores the pre-test fault |
| 7 | Normal temperature command | `Off` or `Percent(p)` | Solid | Warning blink if a warning exists | Warning clears on the next consistent read or successful test |

Fault details:

- A warning does not stop normal control. It only blinks FAULT. Each
  channel's fan fault keeps its exact reason in `FaultState.fan[i]`: no FG,
  under-speed, early aging, replacement, unstable speed or full-speed RPM
  outside 100-20000 RPM.
- A severe fault overrides a normal `Off` or `Percent` command with `Full`.
- Undervoltage overrides a fault-induced `Full` with `Off`.
- Fault state is retained while the cause is present. It clears only by the
  recovery rule above.
- A channel under test is detached from speed-control logic and its fan fault
  is cleared at test start; the other four channels keep normal temperature
  control and global `Full` arbitration. A completed result adjusts control
  parameters and determines the channel's new fault. Overtemperature and a
  severe non-fan fault abort the test with a canceled row for the fan in
  progress; completed rows stay committed and only they update fan faults.
  Canceling or aborting restores the in-progress channel's saved command and
  pre-test fault state. [C]
- A channel with no valid FG detection data has no fan fault by itself; a
  speed request is materialized as `Full` with status `DefaultFull` until the
  next setter call (Section 2.7.1).
- Overtemperature forces `Full` but does not light FAULT by itself; it is a
  protection condition, not a fault indication. [C]
- A factory test is not a fault while it runs: it suspends normal control and
  fan-fault arbitration, and only undervoltage overrides it. Every upward PWM
  change still passes the bottom-layer anti-inrush scheduler. A failed or
  canceled factory test after confirmation raises the severe `factory_test`
  fault and keeps the system in factory mode with fans off until reset. A
  `no` at the confirmation prompt changes nothing and raises no fault. [P]
- A sensor warning is not a severe fault. A sensor group is severe only after
  the consensus or missing-device rules in Section 2.5.
- A CPU execution fault is not a runtime fault state: the fatal handler halts
  for a debugger or resets the MCU before any task can run (Section 1.4.1).

---

## 2. Detailed design

### 2.1 Clock and time base

| Item | Value |
| --- | --- |
| HXTAL | 8 MHz, supplied by CMake through `configure_file` |
| PLL | 8 MHz / 2 x 21 = 84 MHz, from the platform clock plan |
| AHB | 84 MHz |
| APB1 | 42 MHz maximum |
| APB2 | 84 MHz |
| Timer clock | 84 MHz when the APB prescaler is greater than 1 and the timer clock doubler is active |
| SysTick | 1 ms = 84,000 core clocks |
| Uptime | `clock::SteadyClock` over a 64-bit SysTick tick count, 1 ms per serviced tick; Sleep loses nothing; an FMC stall pauses the count by decision |
| PWM | 25 kHz = 84 MHz / 3360; `PSC = 0`, `ARR = 3359` |
| FG time base | TIMER14 free-running at 1 MHz (`PSC = 83`), 16-bit, wraps every 65.536 ms; the update interrupt maintains the wrap count of the 64-bit microsecond time |
| FG sources | F1/F2/F3/F5 timestamp edges through EXTI7/EXTI4/EXTI0/EXTI1; F4 counts pulses on TIMER2_CH0 in external clock mode |
| 1-wire timer | TIMER16 free-running at 1 MHz (`PSC = 83`), 16-bit, wraps every 65.5 ms, no interrupt |
| Console | 115200 8N1 [C] |

The crystal frequency is a build input, not a source literal. CMake substitutes
`BOARD_HXTAL_HZ` (cache variable, default `8000000`) through `configure_file`
into the generated header `board_config.h`, which lives in the build tree, is
included as `<board_config.h>` and is never committed. Changing the crystal is
a CMake cache change and a rebuild; no source file is edited.

From that single input the clock tree is derived in layers, each layer a
compile-time constant computed from the layer above:

| Layer | Derived values |
| --- | --- |
| Crystal | `HXTAL_HZ` from the generated header |
| PLL and core | PLL divider, multiplier and register encoding; `CPU_HZ` |
| Bus clocks | AHB, APB1, APB2 and the timer clocks, within the 84/42 MHz limits |
| Peripherals | SysTick reload, PWM `ARR`, TIMER14 and TIMER16 prescalers, USART divisors, FMC wait states |

```cpp
// platform: the only clock plan
#include <board_config.h> // generated by CMake; defines HXTAL_HZ

inline constexpr U32 CPU_TARGET_HZ = 84'000'000;
inline constexpr Clocks   Clk = make_clocks(HXTAL_HZ, CPU_TARGET_HZ);
inline constexpr U32 CPU_HZ = Clk.cpu_hz;
inline constexpr U32 FMC_WAIT_STATES = flash_wait_states(CPU_HZ);

// each module derives its own values from the plan, in its own header
inline constexpr U32 SYSTICK_RELOAD = CPU_HZ / SYSTICK_HZ - 1;         // clock
inline constexpr U32 PWM_ARR        = Clk.timer0_hz / PWM_HZ - 1;      // timer
inline constexpr U32 TIMER14_PSC    = Clk.timer14_hz / TIME_US_HZ - 1; // clock
inline constexpr U32 TIMER16_PSC    = Clk.timer16_hz / WIRE_HZ - 1;    // 1-wire

static_assert(Clk.cpu_hz == CPU_TARGET_HZ);
static_assert(Clk.apb1_hz <= 42'000'000);
static_assert(CPU_HZ % SYSTICK_HZ == 0);
static_assert(Clk.timer0_hz % PWM_HZ == 0);
static_assert(Clk.timer14_hz % TIME_US_HZ == 0);
static_assert(Clk.timer16_hz % WIRE_HZ == 0);
static_assert(SYSTICK_RELOAD <= 0xFFFFFF);
static_assert(PWM_ARR <= 0xFFFF);
static_assert(TIMER14_PSC <= 0xFFFF);
static_assert(TIMER16_PSC <= 0xFFFF);
```

`HXTAL_HZ` comes from the generated header and `CPU_TARGET_HZ` is the only
core-clock literal in the source; the peripheral rates (`SYSTICK_HZ`,
`PWM_HZ`, `TIME_US_HZ`, `WIRE_HZ`, `CONSOLE_BAUD`) are named constants.
`make_clocks` selects the PLL fields and the bus prescalers, computes the
timer clocks and rejects an inexact or unsupported combination at compile
time. The plan lives in `platform`, which also owns the wait-state table and
the switch; each module derives its own reload, prescaler or divisor from
`platform::Clk` in its own header, so `clock` holds no frequency table. No
wait-state, divider or reload literal appears at the point of use.

The 84 MHz core clock is the 8 MHz HXTAL divided by 2 and multiplied by 21, so
its relative frequency error is the crystal's; the PLL adds no static
frequency error. The board crystal is X1, YXC `X32258MOB4SI` (YSX321SL series):
+/-10 ppm at 25 degC and +/-20 ppm over -40 to +85 degC. At 84 MHz this is
+/-840 Hz and +/-1.68 kHz; over a 60 us 1-wire slot the relative error is still
0.6-1.2 ns. The internal IRC8M is not used as the system clock, so the time
base has no RC drift. [C]

The uptime is a 64-bit SysTick tick counter behind `clock::SteadyClock`: the
ISR increments it and calls the scheduler tick entry. `SteadyClock` is the
module's only scheduler-facing time interface: its `Duration` is
`base::chrono::Milliseconds`
(signed 64-bit, 1 ms per count) and its `TimePoint` is
`base::chrono::TimePoint<base::chrono::Milliseconds>`, a count since the
epoch; `clock::init()` and `clock::set_tick_entry()` remain boot and
scheduler plumbing, not time queries. The microsecond aliases serve `one_wire`,
`fan_control` and the FG timestamp read of `clock`; the `SteadyClock`
interface stays millisecond-only and no microsecond value reaches the
scheduler.
Sleep loses nothing, because SysTick keeps running and wakes the
core every millisecond. An FMC erase or program freezes the core: the tick
cannot be serviced, one pending tick is taken at completion, and the frozen
interval is not counted. The uptime is therefore scheduler time that pauses
during an FMC operation; every deadline expires late by the frozen interval,
never early, so the physical minimum waits stay conservative (requirements
NFR-016). The lost time is bounded by one 322 ms operation and accumulates
only when the recorder writes. The epoch is the start of the tick in
`clock::init()`, a few milliseconds after reset; the long-term error outside
the frozen intervals is the crystal's +/-20 ppm. Sleep deadlines evaluate
against the same value. [C]

The counter is a plain modulo-2^64 counter and wraps after about 5.8 x 10^8
years. `base::chrono` keeps the millisecond epoch count in a signed 64-bit
field and computes point arithmetic and comparisons modulo 2^64, so a
comparison is the wrapped-difference test of Section 1.3.2 and the wrap
needs no handling by construction; no raw value is a special marker. The
`status` renderer and the log row formatter cast the epoch count to `U64` when
they print a timestamp; nothing else handles raw milliseconds. The value
lives as two `volatile U32` halves: the ISR increments the low word and
carries into the high word under a short PRIMASK section, so even a
priority-0 handler can
never observe the pair between the two stores, and readers sample high, low
and high again and retry when the high word changed — a normal tick leaves
the high word untouched, so the loop runs once except on the wrap tick.
`SteadyClock::now()` is therefore coherent in every context without
disabling interrupts. The tick entry receives the raw `EXC_RETURN` captured
by the two-instruction SysTick vector stub (`mov r0, lr; b`); the scheduler
tests bit 2. Until `schedule::init()` registers an entry, the ISR counts
only. [C]

Alongside the millisecond tick, TIMER14 free-runs at 1 MHz as the microsecond
witness of the fan measurement (Section 2.6). Its 16-bit counter wraps every
65.536 ms; the update interrupt maintains a wrap count, and a reader extends
the counter by sampling the wrap count, reading the counter and repeating
when the wrap count changed, then adding one when `UPIF` is still set because
the wrap has happened but its service has not run yet. The counter runs
through Sleep. During an FMC freeze the CPU cannot service the update, so
several wraps collapse into one pending flag: the increment across the freeze
comes out short by the missed wraps, the fan discard rule rejects the sample
that spans it, and later intervals are exact again. TIMER14 has no pin, no
DMA and no other user. [C]

Flash wait states are verified on the board: the datasheet claims zero wait at
84 MHz, but do not rely on that without checking the actual device. The
`WSCNT` field of `FMC_WS` takes effect only while `FMC_WSEN.WSEN` is 1, and
`WSEN` is a `FMC_KEY`-protected bit beside `BPEN`; at zero wait states both
stay at their reset values and `platform::init` writes neither. If the device
needs a wait state, `platform::init` opens the unlock window, sets `WSEN` and
`WSCNT` and relocks; only the table inside `flash_wait_states` and that window
change, no call site is touched. `platform::init` orders the write with
`DSB`/`ISB` before the core starts fetching at 84 MHz, so even the first
high-speed fetch already uses it. [O]

### 2.2 GPIO and safe states

The concrete ports and pins are board facts from `board_config.h`
(Section 1.2); the text below names the default build's signals.

Every module opens the pins of its own function in its `init` (Section 1.7);
`gpio` is a helper library, not a pin owner. Two rules make the pin states
safe:

- Within a module, write the output latch to its safe level before switching
  a pin to output mode: EN high (fans off), PWM low (0% duty), LED high
  (off). The latch can be written while the pin is still an input; the value
  appears when the pin becomes an output.
- No module writes EN low before its PWM channel is configured and its
  compare value holds the intended start duty.

The helper interface acts on exactly one pin per call; a caller that opens
several pins calls it once per pin. Both configuration functions are used
only while a module's `init` opens that module's pins; no runtime path
reconfigures a pin. [C]

```cpp
namespace gpio
{

/**
 * @brief One controller pin.
 */
enum class GPIOPin : U8
{
    // value = port code << 4 | pin index; port codes 0-5 stand for A-F
    PA0 = 0x00, ... PA15 = 0x0F,
    PB0 = 0x10, ... PB15 = 0x1F,
    PC13 = 0x2D, PC14 = 0x2E, PC15 = 0x2F,
    PF0 = 0x50, PF1 = 0x51, PF6 = 0x56, PF7 = 0x57,
};

/**
 * @brief Pin direction.
 */
enum class Mode    : U8 { Input, Output, Alternate, Analog };
/**
 * @brief Output driver type.
 */
enum class Output  : U8 { PushPull, OpenDrain };
/**
 * @brief Internal pull resistor.
 */
enum class Pull    : U8 { Floating, Up, Down };
/**
 * @brief EXTI edge selection.
 */
enum class Trigger : U8 { Rising, Falling, Both };

/**
 * @brief One pin's configuration.
 */
struct PinConfig
{
    Mode   mode;
    Output output = Output::PushPull; ///< Driver type.
    Pull   pull   = Pull::Floating;
    U8     af     = 0;                ///< AF number, `Mode::Alternate` only.
};

void configure_pin(GPIOPin pin, PinConfig config) noexcept;
void configure_pin_exti(GPIOPin pin, Trigger trigger) noexcept;
void write_pin(GPIOPin pin, bool level) noexcept;
void toggle_pin(GPIOPin pin) noexcept;
bool read_pin(GPIOPin pin) noexcept;

}
```

`PinConfig` carries the mode, the driver type used by output and alternate
modes, the pull and the AF number used by `Mode::Alternate`.
`configure_pin` writes those attributes of one pin and fixes the output speed
at the lowest setting, 2 MHz: the 25 kHz PWM outputs have a 40 us period, one
115200 baud UART bit lasts 8.7 us, the 1-wire slots are about 1 us wide with
their rising edges set by the 4.7 k pull-ups, the EN and LED outputs are
static, and the datasheet gives 44 ns rise and fall at 30 pF for this
setting, so no signal needs the 10 MHz or 50 MHz setting or the over-50 MHz
mode with I/O compensation. It never touches the output latch, so the caller
keeps the latch-before-mode rule above, and it enables no clock gate because
the port gates belong to the pin's owner (Section 1.7). `configure_pin_exti`
configures one pin's EXTI line: source selection, edge trigger, pending clear
and unmask; it enables the SYSCFG clock itself, the `RCU_APB2EN.CFGCMPEN`
system-configuration and comparator gate (idempotent, so every EXTI
user may call it), the pin must already be an input, and the call must run
after `platform::register_isr` (Section 1.4), so an unregistered second-level
slot never receives an edge. `write_pin` and `toggle_pin` are single
`BOP`/`BC`/`TG` register writes to the output latch and are safe in every
context; `read_pin` returns the pin level from `ISTAT`. The enumerators cover
the bonded pins of the LQFP48 package; the port code is also the `RCU_AHBEN`
offset (bit 17 + code) and the `SYSCFG_EXTISS` source value, and the low
nibble gives the pin index, bit mask and EXTI line. `board_config.h` assigns
each signal directly, `inline constexpr gpio::GPIOPin EN_F1 =
gpio::GPIOPin::PB11;` (Section 1.2). [C]

The reset state is safe without any firmware action: the EN pins are high-Z
and the external 10 k pull-ups hold the P-FET gates high, so the fans stay
unpowered, even though the floating PWM pins are pulled to what the fan
connector sees as 100% duty.

Per-function pin setup:

- EN outputs: push-pull, latched high, configured by the fan channel driver.
- PWM outputs: `timer::init` opens its own five pins. It latches them low as
  GPIO outputs, programs each channel in PWM mode 1 with compare 0 (the
  channel output is then inactive, so the pin is low for the whole period)
  and selects the timer alternate function only after that. The handover
  cannot glitch because the timer output is already low when the pin joins
  it. [C]
- FG inputs: F1/F2/F3/F5 as inputs with EXTI on the rising edge, configured
  by the fan channel driver; F4 as the TIMER2_CH0 alternate-function input,
  configured by `timer`. The external 10 k pull-ups define the idle level;
  an internal pull-up is optional. [P]
- PA15: input with EXTI on both edges, configured with the undervoltage
  supervisor (Section 2.11).
- 1-wire pins: open-drain outputs with the external 4.7 k pull-ups.

### 2.3 UART console

#### 2.3.1 Physical layer and service

- Two identical consoles: USART0 on PA9/PA10 and USART1 on PA2/PA3.
- 115200 8N1, no flow control. [C]
- The service shape is settled: `uart` has no task, and it exposes one
  `Port` service per console. `init` configures both USARTs and their DMA
  channels but enables neither port; the module keeps one empty
  `base::WeakPtr<Port>` per port. A getter locks its weak pointer and
  returns the port when one is alive, or constructs a `Port`, stores the
  weak copy and returns the new one when none is. The constructor enables
  the port and the destructor disables it, so the hardware is live exactly
  while at least one consumer holds a copy, and input arriving before the
  console service starts is never received. [C]

```cpp
namespace uart
{

/**
 * @brief Events posted by one port.
 */
enum class Event : U16
{
    RxData, ///< The RX ring holds new bytes.
    TxDone, ///< The line is out; its buffer waits in the sent slot.
};

/**
 * @brief Selects the console.
 */
enum class Which : U8
{
    Usart0, ///< Control console on PA9/PA10.
    Usart1, ///< Auxiliary console on PA2/PA3.
};

/**
 * @brief The service interface of one console port.
 */
class Port : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the port for one console and enables it.
     *
     * Programs the RX DMA channel from the staging buffer and enables the
     * USART.
     *
     * @param[in] which Console served by this port.
     */
    explicit Port(Which which) noexcept;
    /**
     * @brief Tears the port down.
     *
     * Tears the enables down under an interrupt mask; member destruction
     * frees a buffer still in flight in the releasing task.
     */
    ~Port() noexcept;

    /**
     * @brief Starts one line on the wire.
     *
     * @note One line at a time, no queue; the port owns the buffer until
     * `take_sent()`; a line still waiting in the sent slot is freed by the
     * next send.
     *
     * @param[in] line Line to send; `data_size` is the length, 1 to 65535
     * bytes.
     *
     * @return False when a line is in flight; the buffer is not moved then.
     */
    bool send(base::LinearBuffer&& line) noexcept;
    /**
     * @brief Reclaims the completed line's buffer.
     *
     * @note Called from the `TxDone` callback.
     *
     * @return The completed buffer, or an empty one when none waits.
     */
    base::LinearBuffer take_sent() noexcept;
    /**
     * @brief Moves received bytes out of the RX ring.
     *
     * @param[out] out Destination; filled up to its size.
     *
     * @return Bytes moved out of the RX ring, at most `out.size()`.
     */
    U16 receive(base::Span<Byte> out) noexcept;
    /**
     * @brief Reports the transmitter state.
     *
     * @return True when no line is in flight and the wire is idle.
     */
    bool tx_idle() const noexcept;
};

/**
 * @brief Returns the control console's interface.
 *
 * @note Task context only; creates the port when none is alive.
 *
 * @return A copy of the port interface.
 */
base::SharedPtr<Port> usart0() noexcept;
/**
 * @brief Returns the auxiliary console's interface.
 *
 * @note Task context only; creates the port when none is alive.
 *
 * @return A copy of the port interface.
 */
base::SharedPtr<Port> usart1() noexcept;

/**
 * @brief Initializes both consoles.
 *
 * @note Init phase only; configures both and enables neither.
 */
void init() noexcept;

} // namespace uart
```

- The module keeps no raw pointer; the two weak handles are its only
  references to the ports. In the normal run the console task holds both
  ports for its whole lifetime, so a port is created once at console start,
  outside the control path, and destroyed once at shutdown. The getters run
  in task context only; between tasks the check-and-create needs no lock
  because task context is never preempted by another task, and no interrupt
  calls a getter. Replacing a weak handle after construction runs under a
  short interrupt mask, so a handler observes either the old or the new
  handle, never a torn pair. [C]
- The interrupt handlers are free functions registered once by `init`; each
  handler `lock()`s its port's weak handle on every event. The control block
  behind the handle owns the port until the last strong reference is gone
  and stays allocated while the module's weak handle points at it, so
  `lock()` on a port that has already been destroyed merely reports empty.
  A failed lock clears the pending flags and drops the byte. `lock()` is
  atomic and allocation-free, and the handler releases its copy before
  returning; that copy can never be the last reference, because no task
  runs while the handler is active and the handlers do not nest. [C]
- The destructor runs in the task that releases the last copy, with
  interrupts masked: it disables both DMA channels, clears `IDLEIE`,
  `TCIE`, `DENT`, `DENR`, `REN`, `TEN` and `UEN`, and clears the pending
  flags. A line still in flight is cut; member destruction then frees the
  in-flight and the sent buffer in the same task, so a release needs no
  empty sent slot. Two caller rules remain: the `reboot` path flushes its
  response through `tx_idle()` before releasing, and a consumer declares
  its `WatchHandle`s after the port copies, so the handles are destroyed
  first and deregister before the port can die. [C]
- `send` takes the line by ownership: the port holds the
  `base::LinearBuffer` while the line is in flight and moves it into the
  sent slot when `TC` fires, without freeing anything in the handler.
  The submitting task reclaims it in its `TxDone` callback with
  `take_sent()`; a completed buffer that was not reclaimed is freed by the
  next `send`, so a forgotten reclaim cannot wedge the port. One line is in
  flight at a time, so a line cannot interleave with another writer's, and
  the sent slot is empty whenever a line is in flight, which is what lets
  the `TC` handler move instead of free. A deeper send queue is deliberately
  not kept: the single submitting task formats a line in microseconds
  against milliseconds of wire time, so a queue would only hold more heap
  and move the completion bookkeeping into the handler, while the wait for
  `TxDone` already services `RxData`. The move in `send` and the reclaim
  run under a short critical section; the disposals run outside it, because
  a critical section must not call the allocator. `receive` has the console
  task as its single consumer. All of these are task-context calls. [C]
- A port has exactly one submitting task, the console task: it submits,
  reclaims and is the only watcher that registers `TxDone`. The console
  task allocates one line `base::LinearBuffer` per port when it opens the
  port, with capacity for the longest line (about 224 B), and reuses it
  for every line: `resize_data(0)` starts a line, a `base::Writer` over
  the buffer appends the text and its `#CRC32` suffix, then `send` hands
  it over. Allocation
  exhaustion is a defect under the budgeted heap (Section 4), so the
  response path has no failure branch; the buffer is freed with the port.
  The factory prompt therefore cannot be written to the port by `control`
  (the factory bullet below). [C]
- RX: DMA0 writes the port's 32 B staging buffer in circular mode. The DMA
  wrap interrupt and the USART IDLE interrupt copy the new bytes into the
  port's 256 B `base::RingBuffer` and post `RxData`; watcher coalescing
  removes duplicate notifications.
  `IDLEC` and `TCC` are cleared through `USART_INTC`, so the CPU never reads
  `RDATA` and cannot steal a byte from the DMA. [C]
- TX: each line is one DMA run over the owned buffer on the port's TX
  channel, whose interrupt stays disabled. `send` clears the channel's
  transfer-complete flag and `TCC`, programs the memory address and count,
  orders the caller's stores to the buffer with `DSB`, sets `TCIE` and
  enables the channel. The USART `TC` interrupt then moves the buffer to
  the sent slot, clears `TCC` and `TCIE` and posts `TxDone`, so `TxDone`
  means the wire is idle, not merely that the DMA handed over the last
  byte. The longest line is about 220 B for a fully quoted 96-character
  echo behind the `FAILED` header. The `reboot` path flushes its response
  through `tx_idle()` and cannot race a coalesced event. [C]
- `init` opens its own pins with `gpio::configure_pin` (PA9/PA10 and PA2/PA3,
  alternate push-pull, AF1), enables USART0EN (`RCU_APB2EN` bit 14),
  USART1EN (`RCU_APB1EN` bit 17), `DMAEN` (`RCU_AHBEN` bit 0) and the `PAEN`
  gate, programs the 8N1 frame format and both baud divisors, configures the
  two DMA channel pairs (directions, widths, RX circular mode, RX higher
  priority) and registers `Usart0`, `Usart1`, `DmaUsart0` and `DmaUsart1` at
  priority 4; it enables neither USART and starts no transfer. The `Port`
  constructor programs the RX DMA channel from the staging buffer, clears
  the pending flags and sets `UEN`, `REN`, `TEN`, `DENT`, `DENR` and
  `IDLEIE`; the TX channel is armed per line by `send` and keeps its
  interrupt disabled. USART0 stays on APB2 (`RCU_CFG2.USART0SEL` keeps its
  reset value 00 and is never written) at 84 MHz; USART1 is on APB1 at
  42 MHz; both divisors are compile-time constants. USART0 keeps the default
  DMA channels 1 (TX) and 2 (RX) - the `SYSCFG` remap bits stay 0 - and
  USART1 uses channels 3 and 4. [C]
- Buffers: the 32 B staging window and the 256 B RX `base::RingBuffer`
  total 288 B per port; the ports are created through the `base` allocator
  on the first getter and freed on the last release, 576 B of heap while
  they are alive. The line is a `base::LinearBuffer` owned by the port, one
  per port and about 224 B, allocated with the port and reused line after
  line; the 512 B TX ring is gone (Section 5). [C]
- Factory prompts are the only unsolicited output. The single-submitter
  rule leaves no direct path from `control` to a port, so the prompt has to
  go through the console task; how that request is carried, and whether a
  reply frame must stay contiguous across a prompt, remain open. Prompt
  lines carry no checksum, so a host can tell them apart. [O]
- Input is line-based. A line ends with CRLF; a lone LF is also accepted for
  bench terminals. Lines are at most 96 characters excluding the terminator.
  Empty and whitespace-only lines are ignored and produce no response.
  Backspace deletes the last character; Ctrl-C clears the current line and
  cancels a running test. There is no command history and no line editing
  beyond backspace. [C]
- A command may optionally end with `#<CRC32>`, using the same checksum rule
  as responses; Section 2.3.2 defines the coverage and the rejection
  behavior. The plain command is the human form for terminal use; host
  software appends the checksum so corrupted input is rejected instead of
  executed. [C]
- Keywords, parameter names and subcommand words are case-insensitive. Tokens
  are separated by whitespace. [C]
- Outside factory mode and an active `log` stream, the firmware sends no
  prompt, boot banner, unsolicited line or broadcast; the host polls `status`
  for progress. In factory mode only, it prints one plain-text question on the
  control console for each active `factory_prompt` and, during the UART step,
  a fixed test string on the other console. Section 2.15 defines these lines.
  A `log` stream sends only the rows requested by its `log` command
  (Section 2.3.7). [C]
- The console service is unavailable until startup completes. The power-on
  self-test is part of startup and is not cancelable from a console. Input
  received before the console service starts is discarded and produces no
  response; the host retries later. A console-triggered test later is
  cancelable. [C]
- Write commands acquire one global write lock. A second writer waits in FIFO
  order, except during `test fan` or factory mode, where another writer is
  rejected with `E_BUSY`. The factory prompt answers `yes`, `no` and `abort` in
  Section 2.3.6 are the only writes accepted in factory mode. Read commands and
  console-local settings take no lock; they read an RCU snapshot or local
  state. [C]
- Fault handling and undervoltage status bypass the lock. A low-voltage event
  must never wait for a console command. Ctrl-C is a control character, not a
  command, and is accepted on both consoles without the lock. [C]
- `echo on` and `echo off` are per console and are not persisted. The default
  after reset is on. [C] With echo on, the console echoes printable input,
  backspace and the CRLF; with echo off, it echoes nothing. Local echo is
  separate from the header echo field, which always carries the command text.
  The response is sent in both cases. A host that needs a clean stream sends
  `echo off` first and ignores the echoed command before the first response
  header.

#### 2.3.2 Response framing

Every response uses CRLF line endings. Except for the terminating blank line,
every line ends with `#<CRC32>`, the CRC-32/ISO-HDLC of the exact bytes before
that final `#`. The shape is:

```text
OK,USART0,<echo>#<CRC32>
<column-name row>#<CRC32>
<data row 1>#<CRC32>
<data row 2>#<CRC32>
<empty line>
```

or, for a rejected command:

```text
FAILED,USART1,<echo>#<CRC32>
<code>,<message>#<CRC32>
<empty line>
```

Header rules:

- The status field is exactly `OK` or `FAILED`.
- The port field is exactly `USART0` or `USART1`.
- The echo field is the original input line with the optional command
  checksum suffix removed, encoded as an RFC4180 field. After the escaping is
  removed it is byte-for-byte identical to that input: the firmware does not
  trim whitespace, fold case or alter it in any way. A line with leading or
  trailing whitespace, a comma or a double quote is therefore quoted in the
  header.
- Header fields use the same RFC4180 quoting as body fields.
- The header CRC is CRC-32/ISO-HDLC over the exact bytes from the status field
  through the end of the echo field, excluding the final `#` and the CRC
  field. The CRC is eight uppercase hexadecimal digits with no `0x` prefix.
- A blank line terminates the response. A command that succeeds without data
  has only the header line and the terminating blank line.

Body rules:

- A CSV body starts with one column-name row that names the data fields. The
  checksum is not a CSV column; the column-name row ends with `#<CRC32>` like
  every data row, and its CRC covers the row text before the final `#`.
- Each data row ends with `#<CRC32>`; the CRC covers the exact bytes of that row
  before the final `#`, including any quoting. Strip the final `#<CRC32>`
  before parsing the CSV fields. The CRC format is the same as the header.
- Fields are RFC4180 quoted when they contain a comma, a double quote or
  leading/trailing whitespace. Embedded double quotes are doubled. Body values
  never contain CR or LF, so a parser can split the stream by lines.
- A `FAILED` body is exactly one `code,message#<CRC32>` row and has no
  column-name row. Codes are stable uppercase tokens such as `E_SYNTAX`,
  `E_UNKNOWN_COMMAND`, `E_ARGUMENT`, `E_RANGE`, `E_STATE`, `E_BUSY`,
  `E_CHECKSUM` and `E_STORAGE`. The message is human-readable English.
- A `help` body is plain text, not CSV. Each line is `<text>#<CRC32>`; the CRC
  covers the text before the final `#`. There is no column-name row.
- CRC-32 is the same ISO-HDLC variant as the recorder: reflected polynomial
  `0xEDB88320`, initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`. The check
  value for `123456789` is `0xCBF43926`.

Command checksum rules (optional):

- The plain command is the human form, typed at a terminal. The checksummed
  command is the machine form, sent by host software that wants corrupted
  input rejected before it is executed.
- A command may end with `#` and exactly eight hexadecimal digits, upper or
  lower case. That suffix is a command checksum. The CRC-32/ISO-HDLC input is
  the exact content before that `#`, byte for byte. After the line terminator
  is removed as framing, the firmware does not trim, fold case, unquote or
  otherwise modify the payload before calculating the CRC; any whitespace
  inside or before the command is part of the input.
- A matching checksum changes no other behavior. The echo carries the input
  without the checksum suffix, so the response to a checksummed command is
  identical to the response to the same command without a checksum, and the
  header CRC covers the echoed text. A malformed line can still contain `#`,
  so always parse the response checksum from the end of the line.
- A mismatch rejects the command with a `FAILED` header and the `E_CHECKSUM`
  code; the command is not executed and has no other effect.
- A `#` followed by a different number of hex digits is not a checksum. The
  line is parsed as a normal command and fails with the usual `E_SYNTAX` or
  `E_UNKNOWN_COMMAND` code.
- A command without a suffix remains valid. The checksum is an integrity
  option for hosts that want it, not a requirement.

Factory questions are the only unsolicited output. While factory mode is
active, the firmware prints a plain-text question ending in CRLF on the control
console, for example:

```text
FACTORY: READY LED on/off/blink done; reply yes or no
```

During the UART step it also prints a fixed test string on the console under
test. These lines are not framed responses, have no checksum and are not
commands. The answer to a question still uses the header/body framing above,
with the answer token as the echo and no body. [C]

Example, with the CRLF line endings omitted:

```text
OK,USART0,status#227AA677
key,value#72FF5A94
protocol,1#B72D4E05
state,Run#9603AFDB
<empty line>
```

```text
FAILED,USART1,bogus#F327D5F4
E_UNKNOWN_COMMAND,unknown command#BC42EC4D
<empty line>
```

The echo omits the command checksum, so a checksummed command gets the same
response as the plain command:

```text
OK,USART0,status#227AA677
key,value#72FF5A94
protocol,1#B72D4E05
state,Run#9603AFDB
<empty line>
```

A bad command checksum fails before the command runs:

```text
FAILED,USART1,update#EF416B7F
E_CHECKSUM,checksum mismatch#4D846279
<empty line>
```

#### 2.3.3 Command set

| Command | Syntax | Lock | Action |
| --- | --- | --- | --- |
| `set` | `set NAME VALUE` | W | Stage one parameter value; no effect on running control until `update` |
| `get` | `get {NAME...\|all}` | R | Print the named readable values or statistics, or the whole set listed in Section 2.3.4 |
| `discard` | `discard {NAME\|all}` | W | Drop the staged value of one parameter, or the whole staged set |
| `reset` | `reset {all\|NAME}` | W | Stage build defaults for all parameters or one parameter; `update` is required |
| `update` | `update` | W | Validate the staged set, write and verify a record, publish it and clear the staged set |
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | W | Run a self-test through the asynchronous `Tester` while the issuing console waits for the framed rows; every tested channel is detached from speed control and its fault cleared, and its completed result updates control parameters and its new fault; single-channel and `all` have the same per-channel effect |
| `test factory` | `test factory` | W | Start the interactive factory hardware test; its printed questions are answered with `yes`, `no` or `abort`, which are not commands; Section 2.15 |
| `test led` | `test led {ready\|fault} {on\|off\|blink\|untest}` | W | Force one front-panel LED for bench testing, or return it to automatic control; Section 2.10 |
| `reboot` | `reboot` | none | Turn all fans off, return the pins to their power-on state and reset the MCU |
| `version` | `version` | R | Print firmware version and build information |
| `status` | `status` | R | Print the system, settings, CPU and RAM statistics, temperature, fan, fault, test, factory and recorder state |
| `errors` | `errors` | R | Print the body owned by `error_status`: current active warnings, protections and faults only; Section 2.18 |
| `log` | `log {error\|warning\|info\|debug}` | R | Stream live rows at or above the given level on the issuing console; no replay; Section 2.17 |
| `help` | `help [COMMAND]` | R | Print the command overview, or the syntax of one command |
| `echo` | `echo {on\|off}` | local | Enable or disable local echo on this console |

`reboot` is accepted without the write lock because it cuts fan power itself.
It cancels a running test, waits for an in-flight FMC operation to finish
(the recorder task exits only after its blocking call returns), flushes the
response and starts the normal shutdown. [C]

Every command in this table may carry the optional `#<CRC32>` suffix defined
in Section 2.3.2; the syntaxes above omit it. [C]

The user parameter names are `name`, `nominal_rpm`, `max_rpm`,
`min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`. The
read-only names accepted only by `get` are `fan1_min_pwm` to
`fan5_min_pwm`, `fan1_min_pwm_learned` to
`fan5_min_pwm_learned`, `ctrl_temp`, `env_temp`, `fan1_rpm` to
`fan5_rpm`, `cpu_usage`, `ram_used` and `ram_total`. RPM
values are decimal integers. Temperature values are decimal degrees
Celsius, rounded to the nearest 1/16 degC; `get` prints four decimal places.
`name` is a single case-sensitive token of 1-16 visible ASCII characters
(`0x21`-`0x7E`) excluding `#`; a longer value, whitespace, `#` or a
non-printable byte is rejected as malformed. The empty name exists only as the
default and after `reset name`. An absolute range violation is rejected at
`set`; ordering and `max_rpm <= nominal_rpm` are checked at `update`. [P]

`test led` takes the LED name `ready` or `fault` and one action: `on`, `off`,
`blink` or `untest`. Any other name or action is rejected. Success has no body.
The command is rejected with `E_BUSY` while a self-test is running or in
factory mode, and with `E_STATE` during undervoltage. [P]

Appendix A consolidates the usage, success body and a CRC-valid example for
every command. Sections 2.3 and the module sections it references are
normative.

#### 2.3.4 Parameter commands

`get` returns a `name,value,staged` body. Each row holds the active value and
the staged value, or an empty staged field when none exists; live values never
have a staged field.
`get all` prints the seven user parameters in the order `name`, `nominal_rpm`,
`max_rpm`, `min_speed_percent`, `target_temp`, `stop_temp`, `overheat_temp`,
then the per-fan learned values in channel order, each followed by its learned
flag: `fan1_min_pwm`, `fan1_min_pwm_learned`, `fan2_min_pwm`,
`fan2_min_pwm_learned`, and so on through `fan5_min_pwm_learned`, then
`ctrl_temp`, `env_temp` and `fan1_rpm` to `fan5_rpm` in channel order, and
finally `cpu_usage`, `ram_used` and `ram_total`.
`get NAME...` prints the named values in the order given; user parameters,
each per-fan learned name and live values may be mixed. `all` cannot be
combined with names,
duplicate or unknown names are rejected, and `get` without an argument is an
error. `get` is a read command and uses a published snapshot without the write
lock. [P]

The parameter names and the commands that accept them:

| Name | `set` | `get` | `reset` | `discard` | Value |
| --- | --- | --- | --- | --- | --- |
| `name` | `yes` | `yes` | `yes` | `yes` | 1-16 visible ASCII characters, no `#`; empty only as default |
| `nominal_rpm` | `yes` | `yes` | `yes` | `yes` | 500-20000 RPM |
| `max_rpm` | `yes` | `yes` | `yes` | `yes` | 500 to `nominal_rpm` RPM |
| `min_speed_percent` | `yes` | `yes` | `yes` | `yes` | 0-100 percent of `max_rpm` |
| `target_temp` | `yes` | `yes` | `yes` | `yes` | -20 to 100 degC |
| `stop_temp` | `yes` | `yes` | `yes` | `yes` | -20 degC to `target_temp` |
| `overheat_temp` | `yes` | `yes` | `yes` | `yes` | `target_temp` to 125 degC |
| `fan1_min_pwm` to `fan5_min_pwm` | `no` | `yes` | `no` | `no` | 0-100 percent, per-fan learned and read-only |
| `fan1_min_pwm_learned` to `fan5_min_pwm_learned` | `no` | `yes` | `no` | `no` | `0` or `1`; whether that channel's `min_pwm` is learned |
| `ctrl_temp` | `no` | `yes` | `no` | `no` | CTRL average, degC, four decimal places, empty when invalid |
| `env_temp` | `no` | `yes` | `no` | `no` | ENV average, degC, four decimal places, empty when invalid |
| `fan1_rpm` to `fan5_rpm` | `no` | `yes` | `no` | `no` | Measured RPM, decimal |
| `cpu_usage` | `no` | `yes` | `no` | `no` | CPU busy percentage over the last 1 s, one decimal place |
| `ram_used` | `no` | `yes` | `no` | `no` | Used SRAM, bytes (Section 1.3.3) |
| `ram_total` | `no` | `yes` | `no` | `no` | SRAM size, bytes |
| `all` | `no` | `yes` | `yes` | `yes` | Keyword, not a parameter |

`set` takes exactly one user parameter and one value. `get` takes `all` or one
or more readable names. `reset` and `discard` take `all` or exactly one user
parameter. The read-only names `fan1_min_pwm` to `fan5_min_pwm`,
`fan1_min_pwm_learned` to `fan5_min_pwm_learned`, `ctrl_temp`,
`env_temp`, `fan1_rpm` to `fan5_rpm`, `cpu_usage`, `ram_used` and `ram_total`
are rejected by `set`, `reset` and `discard`; `all`
is rejected by `set`. Live rows always have an empty `staged` field. [P]

Parameter changes use this staged transaction:

- `set` checks the individual type and absolute range and never changes running
  control. It rejects unknown or read-only names (the per-fan learned names
  included), malformed values and out-of-range values.
  Success has no body. [C]
- `reset all` stages build defaults for all seven user parameters; `reset NAME`
  stages the build default for one. `reset` without an argument is an
  error, and a read-only name such as `fan1_min_pwm` or
  `fan1_min_pwm_learned` is rejected. Staged defaults do
  not take effect until `update`. Success has no body. [C]
- A successful `update` validates the whole staged set, passes the candidate
  to `recorder::set`, and the console calls `recorder::save` once; after the
  read-back succeeds the controller publishes the new snapshot. Success has no
  body. Failure returns `FAILED,E_RANGE` or `FAILED,E_STORAGE`, keeps the old
  active set and retains the staged set for a retry. [C]
- If no staged value differs from the active set, `update` writes nothing and
  clears the staged set. [C]
- `discard all` drops the whole staged set; `discard NAME` drops only that
  parameter's staged value. Neither changes the active set or running control.
  A named discard with no staged value returns `OK` with a `message` body row
  `no staged value#<CRC32>`. `discard` without an argument, a read-only name
  such as `fan1_min_pwm` or `fan1_min_pwm_learned`, and multiple names are
  errors. [P]
- Cross-parameter rules are checked at `update`, not at `set` or `reset`, so
  values can be staged in any order. The rules are `max_rpm <= nominal_rpm`,
  `stop_temp < target_temp < overheat_temp` and the 2 degC gaps in
  requirements Section 3.3. [C]
- The staged set is global to the controller, not per console. The write lock
  serializes access, and each stage, reset or discard publishes a new snapshot
  for lock-free `get`. [P]

#### 2.3.5 Self-test command

`test fan {1|2|3|4|5|all}` asks the controller to start a self-test through
the asynchronous `Tester`; the issuing console keeps its response open and the
write lock held until the test finishes. The response is:

1. The `OK` header.
2. The `fan,result,detail,rpm,start_pwm` column-name row, sent immediately.
3. One data row for each fan as that fan's result is committed.
4. The terminating blank line after `TestDone`.

`result` is `pass`, `warning`, `severe` or `canceled`. `detail` is `ok`,
`early_aging`, `replace`, `no_fg`, `unstable`, `out_of_range`, `undervoltage`
or `canceled`.
`rpm` is the measured stable speed, or 0 when none was obtained. `start_pwm` is
the first PWM duty that produced stable FG, or 0 when no stable FG was found;
a canceled or aborted row reports `rpm` 0 and the `start_pwm` found so far or
0. The column-name row is sent even if the test is canceled before the first
fan completes. [P]

While the command is running, the issuing console is logically blocked and its
write lock is held; the console task still services both UARTs, so the other
console remains responsive. The other console may use `get`, `status`,
`errors`, `log`, `version`, `help` and `echo`; another write command is
rejected with `FAILED,E_BUSY` instead of waiting behind the test. Ctrl-C on
either console requests cancellation through `Tester::cancel()`. A cancel
while a fan is in progress emits a `canceled` row for that fan and no rows for
untested fans; the tested channel's saved command is restored to its pre-test
or latest global-set request, its pre-test fault is restored, and its per-fan
learned values are unchanged. Overtemperature
or a severe non-fan fault aborts the active test the same way, with detail
`canceled`; undervoltage emits detail `undervoltage` if a fan is in progress.
Completed rows stay committed and only those rows update fan faults and their
own channel's learned values; the in-progress and untested channels keep their
previous learned values.
If the command cannot start because factory mode, a pending factory
confirmation, or another test is active, the header is
`FAILED` with `E_BUSY`; if undervoltage is active, it is `FAILED` with
`E_STATE`. [C]

Every completed test row replaces the tested channel's fan fault: a pass clears
it, a warning or severe sets its level and exact reason. A single-channel test
and each fan of `test fan all` use the same per-channel procedure and have the
same effect; every completed test row updates only that channel's learned
`min_pwm[i]` and `min_pwm_learned[i]` (Section 2.8.3). Completed rows in a
canceled or aborted test stay committed, including their learned update; the
in-progress channel's earlier learned values remain unchanged. The terminating blank line
is sent after `TestDone` and any parameter record write triggered by committed
rows complete, so the host can read the new per-fan values with
`get fan1_min_pwm` to `fan5_min_pwm` as soon as the response ends. The
power-on test is not a console command and does not produce a response body.
[P]

#### 2.3.6 Factory-test command

`test factory` starts the interactive factory hardware test and returns
immediately with an `OK` header and no body. The start command changes nothing;
after confirmation the test formats the recorder as described in Section
2.13.9. It is rejected with `E_BUSY` while a console `test fan` or another
factory test is active, and with `E_STATE` outside
`Run` or `FaultFull` or during undervoltage. The `control` task then enters
`Confirm` and sets `factory_step` to `confirm` and `factory_prompt` to
`confirm` in `status`.

While a prompt is pending, the printed question is answered with one bare
token, not a command:

- `yes`: accept the current prompt.
- `no`: reject the current prompt.
- `abort`: abort the factory test at any step.

The tokens are case-insensitive and are recognized before command parsing.
They accept the same optional `#<CRC32>` suffix as commands; the suffix is
stripped before matching and from the echo. Each answer returns an `OK` or
`FAILED` header and no body. An accepted answer clears `factory_prompt` to
`none` before the step advances. `yes` or `no` without an active prompt is
`FAILED,E_STATE`. `abort` outside factory mode is `FAILED,E_STATE`. For every
prompt, only the control console may answer; the `uart0` or `uart1` token names
the other console whose fixed test string is being checked. Any other console
may read `status`, `errors` and `log` but its answers are rejected with
`FAILED,E_BUSY`. `abort` and Ctrl-C are accepted on both consoles. Any other
input is parsed as a normal command and follows the factory-mode rules. This is
the only interactive question-and-answer sequence in the console. [P]

The factory prompt tokens and their answers are defined in Section 2.15. Each
prompt is printed as a plain-text line on the control console, and is also
published in `status` for polling.

#### 2.3.7 Read commands

`status` returns a `key,value` body. It is a complete snapshot: every active
setting, both sensor temperatures, the speed of all five fans, and the CPU and
RAM statistics are included.
All keys below are always present. A comma-separated key list or a `fanN` range
in the table produces one row per key, in the order shown. Values are decimal
unless stated otherwise.

| Key | Values |
| --- | --- |
| `protocol` | Protocol version, currently `1` |
| `state` | `SafeInit`, `PowerGate`, `Init`, `SelfTest`, `Run`, `FaultFull`, `Undervoltage` or `FactoryTest` |
| `uptime_ms` | Milliseconds since reset, 64-bit decimal |
| `reset_cause` | `power_on`, `software`, `watchdog`, `fault` or `other` |
| `cpu_usage` | CPU busy percentage over the last 1 s, one decimal place |
| `ram_used` | Used SRAM, bytes |
| `ram_total` | SRAM size, bytes |
| `ram_static` | `.data` + `.bss` bytes; heap arena excluded |
| `ram_heap_used` | Allocated heap bytes |
| `ram_heap_total` | Heap arena bytes |
| `ram_stack_peak` | Sum of stack high-water marks, bytes |
| `power_low` | `0` or `1`; 1 means the 24 V input is below the board threshold |
| `undervoltage` | `0` or `1`; the debounced undervoltage state |
| `staged` | `0` or `1`; a staged parameter set exists |
| `name` | Device name, possibly empty |
| `nominal_rpm` | Nameplate speed, decimal RPM |
| `max_rpm` | Normal-operation maximum, decimal RPM |
| `min_speed_percent` | Minimum target speed while modulating, percent of `max_rpm`, 0 to 100 |
| `target_temp` | Control target, degC, four decimal places |
| `stop_temp` | Stop threshold, degC, four decimal places |
| `overheat_temp` | Overheat threshold, degC, four decimal places |
| `fan1_min_pwm` to `fan5_min_pwm` | Per-fan learned minimum start PWM, 0 to 100 |
| `fan1_min_pwm_learned` to `fan5_min_pwm_learned` | `0` or `1`; whether that channel's `min_pwm` is learned |
| `test_active` | `0` or `1` |
| `test_kind` | `none`, `power_on` or `fan` |
| `test_state` | `idle`, `prepare`, `search`, `ramp`, `settle`, `measure`, `restore`, `done` or `canceled` |
| `test_current_fan` | `0` for none, otherwise `1` to `5` |
| `factory_step` | `idle`, `confirm`, `format`, `led`, `uart`, `fan`, `sensor`, `summary` or `aborted` |
| `factory_prompt` | `none` or the token from Section 2.15 |
| `factory_result` | `none`, `pass`, `fail` or `canceled` |
| `led_ready_test` | `auto`, `on`, `off` or `blink`; READY bench override |
| `led_fault_test` | `auto`, `on`, `off` or `blink`; FAULT bench override |
| `recorder_state` | `ready`, `empty`, `formatting` or `error` |
| `recorder_records` | Number of valid parameter records |
| `ctrl_temp` | CTRL group value, degC, four decimal places, or empty when the last cycle published no value |
| `ctrl_status` | `Ok`, `Warning` or `Severe` |
| `ctrl_valid` | Valid devices, 0 to 3 |
| `ctrl_total` | Enumerated devices, 0 to 8 |
| `env_temp` | ENV group value, degC, four decimal places, or empty when the last cycle published no value |
| `env_status` | `Ok`, `Warning` or `Severe` |
| `env_valid` | Valid devices, 0 to 3 |
| `env_total` | Enumerated devices, 0 to 8 |
| `fault_undervoltage`, `fault_sensor_ctrl`, `fault_sensor_env`, `fault_factory`, `fault_fan` | `none`, `warning` or `severe` |
| `fault_overtemperature` | `0` or `1` |
| `fan1_cmd` to `fan5_cmd` | Effective normalized command: `off`, `percent:<0-100>` or `full` |
| `fan1_pwm` to `fan5_pwm` | Applied duty from the bottom-layer scheduler, 0 to 100 |
| `fan1_rpm` to `fan5_rpm` | Measured RPM |
| `fan1_en` to `fan5_en` | `0` or `1`; 1 means the channel is enabled |
| `fan1_fg` to `fan5_fg` | `0` or `1`; 1 means FG edges are currently valid |
| `fan1_fault` to `fan5_fault` | `none`, `warning` or `severe` |
| `fan1_fault_reason` to `fan5_fault_reason` | `none`, `no_fg`, `under_speed`, `early_aging`, `replace`, `unstable` or `out_of_range` |

The settings keys report the active values; staged values are visible with
`get`.

`errors` prints the body owned by the `error_status` module (Section 2.18):
a `type,level,device,message` column-name row followed by one row per active
condition, and only the column-name row when none is active. It takes no
argument and no write lock. [C]

`log {error|warning|info|debug}` starts a live log stream on the issuing
console. The console registers its line device with minimum level equal to the
requested level (Section 2.17), prints the `time_ms,level,module,message`
column-name row, and emits one row for each matching log call while the
subscription is active. Nothing is replayed: entries logged before
registration or while no console is subscribed are lost. Levels are ordered
`error` > `warning` > `info` > `debug`. `time_ms` is the entry's uptime in
milliseconds; `module` is the logging namespace's own `LOG_MODULE_NAME`
token: `controller`, `fan_control`, `sensors`, `console` or `recorder`. An
invalid or missing level is `E_ARGUMENT`. The `log` module supplies a complete CSV row
without column-name row, checksum or CRLF; the console owns the device,
notification, stream framing, checksum, termination rule and line buffer, and
those console details are settled in the console review. The command takes no
write lock. Every reset clears the registration table and restarts the
sequence, and nothing is persisted; Section 2.17 defines the module. [P]

`version` returns a `key,value` body with `fw_version`, `build_date`,
`build_id` and `protocol` rows. [P]

`get`, `status`, `errors`, `log`, `version` and `help` take no write lock. [C]

`help` returns a plain-text body. With no argument it lists every command and
its syntax on one line each. `help COMMAND` prints the syntax, arguments and
effect of that command. A two-word command is written in full, for example
`help test fan`. An unknown topic returns `FAILED,E_UNKNOWN_COMMAND`. [P]

`echo on` and `echo off` change only the issuing console and are never
persisted; a reset returns both consoles to echo on. They do not take the
write lock and are available during a test or factory mode. [P]

`reboot` sends its `OK` header and flushes the UART, then calls
`schedule::reboot()`, the normal reboot entry. The scheduler posts its exit
service; every task — the issuing console included — returns from its entry
and retires only after the interface objects it created are gone, so
`fan_control` cuts the five channels when the `fan` task retires; `main`
runs the global destructors, and `platform::reboot()` drives every output
latch high so the EN pins turn the P-FETs off before anything floats,
clears `CTL0`, `CTL1` and `PUD` of every GPIO port so all pins return to
their power-on state, and requests `AIRCR.SYSRESETREQ`. Staged values are
discarded. The abnormal reboot (Section 1.4.1) is register-only and never
flushes the console. The command is available during a self-test or factory
test and cancels them. [C]

The command set has no manual fan override. `test fan` and `test factory` are
the only commands that command fan tests, and every fan output change still
passes through `fan_control`'s bottom-layer anti-inrush scheduler.

### 2.4 1-wire bus and DS18B20

`one_wire` is the bit-banged 1-wire master of both temperature buses. It moves
bits and bytes and runs the ROM search; the DS18B20 protocol above it - match
and skip ROM selection, `Convert T`, `Read Scratchpad` and CRC8 - runs in the
`control` task through the service's completion events (Section 2.4.2). [C]

#### 2.4.1 Bus timing

- Two independent buses: CTRL on PB5, ENV on PB6. Each has a 4.7 k pull-up to
  3.3 V on the main board. Both pins are open-drain outputs; while the module
  releases the line it keeps the output latch high, so the input register
  reads the level a device drives.
- Bit-banged 1-wire master. Timing is generated from the free-running TIMER16
  at 1 MHz: prescaler one less than the 84 MHz timer clock divided by 1 MHz,
  period 65536 counts, no interrupt, started once in `one_wire::init()` and
  never reset. Every delay is a compile-time `base::chrono::Microseconds`
  value scaled to the 1 MHz count and polled as a 16-bit unsigned difference;
  no single delay or bounded wait exceeds 1 ms, so the 65.5 ms wrap is never
  ambiguous inside one. The timer keeps counting through Sleep and through
  an FMC stall, but a stall corrupts the transaction in flight, which the
  protocol layer catches by CRC and retries. TIMER16
  belongs to `one_wire`; the `timer` module does not touch it. Do not use a
  timer channel for 1-wire delays; TIMER16 is the only timer assigned to
  that role. [C]
- Do not run a whole transaction with interrupts disabled. Protect only each
  timing-critical edge with a bounded critical section of at most 100 us: the
  write-0 low phase, the write-1 low phase, the read-slot low phase plus its
  sample point, and the release plus presence sample after a reset. The reset
  low phase of at least 480 us may be stretched by preemption; the DS18B20
  datasheet gives a minimum reset low time only. Between slots the bus idles
  high and preemption is harmless because 1-wire has no maximum inter-slot
  time. [C]
- The critical section raises BASEPRI to leave the priority-0 EXTI unmasked
  (PA15 and the F1/F2 fan edges), because undervoltage detection must not wait
  for bus timing. A short preemption is covered by the slot margins: each
  starts at least 7 us inside its limits, so a stretched write-1 low or read
  sample still ends below 15 us, a presence sample below 75 us and a write-0
  low below 120 us, and the write-0 recovery keeps at least 6 us. The measured
  PA15 latency and the stretched edges stay a bench verification (OI-38). [C]
- Slot constants, each placed away from both ends of its DS18B20 limit and
  verified on the bench (OI-38) [C]:

| Step | Value | DS18B20 limit |
| --- | --- | --- |
| Reset low | 600 us | at least 480 us |
| Release to stuck-low check | 8 us | no device drives low before 15 us |
| Release to presence sample | 68 us | low guaranteed during 60-75 us |
| Write-1 low | 8 us | 1-15 us |
| Write-0 low | 80 us | 60-120 us |
| Read low, sample after the falling edge | 3 us, 8 us | low at least 1 us, sample within 15 us |
| End of any slot after its falling edge | 90 us | slot 60-120 us, recovery at least 1 us |
| End of the presence cycle after release | 600 us | high time at least 480 us |

#### 2.4.2 Service

- The `one_wire` task performs the bus timing and the ROM search:
  reset/presence, bit and byte transfer, the 64-bit tree search, and posting
  completion events. Match/skip ROM selection, `Convert T`, `Read Scratchpad`
  and CRC8 are DS18B20 protocol steps that run in the `control` task through
  `Watcher` callbacks. The bus has no maximum inter-byte time, so the extra
  wakeup per byte transaction costs nothing. [C]
- `one_wire` is a task-serviced module (Section 1.5): `init` creates one `Bus`
  interface object per bus in a module-private `base::SharedPtr`, and
  `get_bus(Which)` hands out copies. The `sensors` layer in the `control` task
  obtains both when the task begins and keeps the copies; the interfaces die
  when it exits, their destructors post the provider's `Released` event, and
  the `one_wire` task retires after that. [C]

```cpp
namespace one_wire
{

/**
 * @brief Events posted by one bus.
 */
enum class Event : U16
{
    ResetDone,  ///< The reset cycle finished and sampled `Presence`.
    WriteDone,  ///< The write ended; the request slot is free.
    ReadDone,   ///< The byte span is filled; the request slot is free.
    SearchDone, ///< The search ended with the written count.
};

/**
 * @brief Result of a reset/presence cycle.
 */
enum class Presence : U8
{
    Absent,   ///< No device answered the reset pulse.
    Present,  ///< At least one device answered.
    StuckLow, ///< The line stayed low after release; the pin was restarted.
};

/**
 * @brief Selects the bus.
 */
enum class Which : U8
{
    Ctrl, ///< Control-point bus on PB5.
    Env,  ///< Ambient bus on PB6.
};

/**
 * @brief One device's 64-bit ROM code.
 */
struct RomId
{
    U64 value; ///< Family code in the low byte, CRC8 in the top byte.
};

/**
 * @brief Called when one reset/presence cycle completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 *
 * @param[in] presence Presence sampled by the reset cycle.
 */
using ResetDoneCallback = base::EventCallback<Presence>;

/**
 * @brief Called when an asynchronous byte write completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 */
using WriteDoneCallback = base::EventCallback<>;

/**
 * @brief Called when an asynchronous byte read completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 */
using ReadDoneCallback = base::EventCallback<>;

/**
 * @brief Called when a ROM search completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 *
 * @param[in] count Number of ROM IDs written to the caller's array.
 */
using SearchDoneCallback = base::EventCallback<U8>;

/**
 * @brief The service interface of one 1-wire bus.
 */
class Bus : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the interface of one bus.
     *
     * @note Only `init` calls it; the pins and the time base are already
     * configured then.
     *
     * @param[in] which Bus served by this interface.
     */
    explicit Bus(Which which) noexcept;
    /**
     * @brief Releases the interface.
     *
     * @note Posts the provider's `Released` event when the last copy dies.
     */
    ~Bus() noexcept;

    /**
     * @brief Starts a reset/presence cycle.
     *
     * @note Posts `ResetDone` with the sampled presence.
     *
     * @return False while the bus holds a request; nothing starts then.
     */
    bool reset() noexcept;
    /**
     * @brief Starts an asynchronous byte write.
     *
     * @note Posts `WriteDone` after the last slot; `bytes` must stay valid
     * until then, the request stores the span, not the data.
     *
     * @param[in] bytes One or more bytes, each sent least-significant bit
     * first.
     *
     * @return False while the bus holds a request.
     */
    bool write_bytes(base::Span<const Byte> bytes) noexcept;
    /**
     * @brief Starts an asynchronous byte read.
     *
     * @note Posts `ReadDone` after the last slot; `out` must stay valid
     * until then.
     *
     * @param[out] out Destination for one or more sampled bytes.
     *
     * @return False while the bus holds a request.
     */
    bool read_bytes(base::Span<Byte> out) noexcept;
    /**
     * @brief Starts a ROM search.
     *
     * @note Posts `SearchDone` with the number of IDs written; `out` must
     * stay valid until then; the search stops at `out.size()` devices or on
     * the first invalid slot.
     *
     * @param[out] out Destination for the found ROM IDs.
     *
     * @return False while the bus holds a request.
     */
    bool search(base::Span<RomId> out) noexcept;
};

/**
 * @brief Returns the interface of one bus.
 *
 * @note Task context only; `init` has created both.
 *
 * @param[in] which Bus to fetch.
 *
 * @return A copy of the interface.
 */
base::SharedPtr<Bus> get_bus(Which which) noexcept;

/**
 * @brief Initializes both buses.
 *
 * @note Init phase only; opens the pins, starts TIMER16.
 */
void init() noexcept;

} // namespace one_wire

/**
 * @brief Maps `one_wire::Event::ResetDone` to its callback type.
 */
template <>
struct base::EventCallbackRegister<one_wire::Event::ResetDone>
{
    using type = one_wire::ResetDoneCallback; ///< Reset completion callback.
};

/**
 * @brief Maps `one_wire::Event::SearchDone` to its callback type.
 */
template <>
struct base::EventCallbackRegister<one_wire::Event::SearchDone>
{
    using type = one_wire::SearchDoneCallback; ///< Search completion callback.
};
```

- Each event value maps to its callback signature: `ResetDone` delivers the
  `Presence`, `SearchDone` the written count, and `WriteDone` and `ReadDone`
  take no arguments through the primary template. Byte data and ROM IDs never
  travel through an event argument pack, whose bound is 8 bytes; a write
  reads the caller's span, a read fills it, a search fills the caller's ROM
  array, and the caller keeps that span alive until the completion event
  (Section 1.3.1). [C]
- One operation per bus is in flight. A submit method stores the operation and
  its argument in the bus's request slot and posts one module-private request
  event that the task watches; both run in the submitting task's context, and
  the task cannot run before that wake, so the slot needs no lock of its own.
  A submit returns false while the slot is occupied. On completion the task
  clears the slot and then posts, and no consumer can run between the two, so
  a consumer that sees the slot free always has the completion pending, and a
  consumer issues the next operation only after its completion callback ran.
  When both buses are pending, the task serves CTRL first; a byte is 720 us,
  a nine-byte scratchpad about 6.5 ms and a search under 200 ms, so the order
  is invisible to the sensor cycle. [C]
- Reset: after the polled low phase the task releases the line and covers the
  stuck-low check and the presence sample with one critical section. A line
  still low at the check is `Presence::StuckLow`: the task restores the pin's
  open-drain configuration and posts that result, and the sensor layer treats
  it as a bus failure, so the group is `Severe` until a later reset succeeds
  (Section 2.5). [C]
- A byte request executes eight slots per byte inside the task. Each slot's
  timing-critical edge is its own bounded critical section and the waits
  between edges are unmasked, because a preemption only stretches a slot and
  1-wire has no maximum inter-slot time. A read result is never an error: a
  shorted bus reads all zeros and an open bus all ones, and the protocol layer
  catches both through the CRC and the next reset (Section 2.5). [C]
- A search request runs the whole enumeration inside the task. Each pass
  begins with a reset; per bit position the task samples the value and its
  complement, writes the chosen direction and records the last divergence
  for the next pass, and the 64th position completes one ROM ID. The pass
  loop ends when a pass finds no new divergence, a reset reads stuck low, a
  read pair of two zeros appears, or `out` is full; `SearchDone` reports the
  number of IDs written, so three devices cost four passes. The reported IDs
  are unchecked: the sensor layer applies CRC8 to each and ignores a code
  that fails, which catches a pass stretched by an FMC stall like any other
  corruption. [C]
- A request in flight holds a strong copy of its bus, and the task clears both
  slots on shutdown before dropping its private pointers, so a consumer that
  exits in the middle of a protocol cannot pin the provider; the interfaces
  then die and their `Released` events retire the task (Section 1.5). [C]
- `init` opens PB5 and PB6 as open-drain outputs with the latch written high
  before the mode switch, enables the TIMER16 gate and the port gate,
  programs the 1 MHz prescaler, starts the counter free-running and registers
  the `one_wire` task at priority 3; it enables no interrupt. [C]

#### 2.4.3 DS18B20 protocol

- Standard 1-wire sequence: reset/presence, ROM search, match ROM, skip ROM,
  convert T, read scratchpad, CRC8.
- DS18B20Z devices are externally powered from 3.3 V. No parasite power and no
  strong pull-up are required.
- 12-bit conversion takes up to 750 ms. The `control` task starts a conversion,
  waits, then reads all enumerated devices.
- Enumerate ROM IDs at every sensor cycle, not only at startup, so a sensor
  can be replaced while the controller runs. Exactly three devices are used per
  group. If more than three respond, the three lowest ROM IDs are used and the
  extras raise a warning; if fewer than three respond, the group is severe. A
  search table for eight devices keeps the scan bounded. [C]
- The ROM search is one request (Section 2.4.2): a 64-bit pass is 192 slots,
  about 18 ms in the task including its reset cycle, and a bus with three
  devices needs four passes, so enumeration costs about 75 ms per bus in the
  roughly 1 s sensor cycle against the 750 ms conversion. The IDs arrive
  through the caller's array and the sensor layer applies the three-device
  rule and the CRC8 check. [C]
- A device that is replaced between cycles is picked up by the next search.
  The group reports severe while fewer than three devices respond and recovers
  on the next complete valid read. [C]

### 2.5 DS18B20 sensor module

`one_wire` moves bits and bytes; `sensors` is the DS18B20 protocol above it.
The module enumerates both groups, converts, reads the scratchpads, checks
CRC8, applies the pairwise consensus, filters the group value and posts it
as the `ReadingDone` event. It is taskless: its code and all bus traffic
run in the `control` task, which owns the watcher and obtained both buses
from `one_wire::get_bus` when the task began (Section 1.5). One
`TemperatureReader` object per group holds the protocol state; the control
entry owns both and gives each its watcher.

#### 2.5.1 Sensor cycle

- The module owns no timer and no period: the `control` code calls `read()`
  when it wants a cycle and receives the completed cycle as the
  `ReadingDone` event. When cycles run, how often and whether they run back
  to back is
  the `controller` module's scheduling decision, settled with the
  temperature control of Section 2.9; one cycle itself takes about 990 ms
  (below). [P]
- The cycle, both groups in parallel and CTRL first wherever the `one_wire`
  task picks between them:
  1. a ROM search on each bus (Section 2.4.2);
  2. a reset followed by the skip-ROM `Convert T` broadcast (`0xCC 0x44`)
     on each bus;
  3. a 750 ms wait from each group's `Convert T` write, ending at the later
     deadline;
  4. per bus and per used ROM ID: reset, match ROM (`0x55` and the eight ROM
     bytes), then the nine scratchpad bytes;
  5. consensus per group (Section 2.5.3) and publication.
- Budget with three devices per bus and the flash idle: searches about
  150 ms, `Convert T` about 5 ms, the wait 750 ms and six scratchpad
  transactions about 85 ms - about 990 ms per cycle. An FMC stall of up to
  322 ms (Section 2.12) or more than three devices per bus simply lengthens
  that one cycle. The bench measures the real cycle (OI-43). [P]
- A search stuck low, or a reset before `Convert T` that reads absent or
  stuck low, makes that group `Severe` for the cycle; the other group
  continues. A device that vanishes after its enumeration fails its
  scratchpad transaction, is retried once and then counts as a failed reading
  for the cycle; the consensus handles the shortfall and the third
  consecutive failure makes the group `Severe` (Section 2.5.3). [P]
- The cycle drives no output, so it can run through a self-test, a factory
  test and undervoltage with the readings live; keeping it running there is
  part of the same scheduling decision (Section 2.9). The factory sensor
  step waits for the next completed cycle and judges both groups from it
  instead of using a second code path. [P]
- Before the first completed cycle no `ReadingDone` has arrived, so the
  consumers' copies stay NaN and no status exists for that window; boot
  cannot raise a sensor fault before a group was ever read. [P]

#### 2.5.2 Commands, CRC8 and retries

- The module sends three DS18B20 command groups over `one_wire::Bus`: skip
  ROM (`0xCC`) with `Convert T` (`0x44`), match ROM (`0x55`) with the eight
  ROM bytes, and read scratchpad (`0xBE`) with nine read bytes. Bytes 0-1 of
  the scratchpad are the 12-bit temperature in 1/16 degC two's complement;
  all nine bytes are checked with the Dallas CRC8 (polynomial
  `x^8 + x^5 + x^4 + 1`, reflected `0x8C`). [P]
- A device whose scratchpad transaction fails or whose CRC8 does not match is
  read once more within the same cycle; only the second failure counts as a
  failed reading of that cycle. [C]
- The power-on scratchpad value of a DS18B20 is +85 degC. A device that
  resets between `Convert T` and its read returns that value without a CRC
  error. It is treated as a normal reading: against two plausible devices it
  is a 1 degC outlier and is excluded, and all three losing power together is
  not credible on the 3.3 V rail while the MCU keeps running. The case is
  accepted and noted, not screened for. [P]
- Failed cycles are counted per ROM ID and persist across cycles; a valid
  reading clears the counter. Because the counter is keyed by ROM ID, a
  replaced device starts at zero. [P]
- A search that enumerates more than three devices uses the three lowest ROM
  IDs; the extras are ignored and raise the group to `Warning` at least.
  Fewer than three enumerated devices make the group `Severe` at once. [C]

#### 2.5.3 Group consensus

The pairwise rule over the three used devices:

1. All three readings valid: compare every pair; a pair is consistent when
   the difference is at most 1 degC.
   - Three consistent pairs: average all three, `Ok`.
   - Exactly one consistent pair: the third device is the outlier; average the
     consistent pair, `Warning`.
   - Exactly two consistent pairs: the device common to both pairs is the
     median and the other two straddle it; use its value, `Warning`. This is
     the chain case.
   - No consistent pair: `Severe`.
2. Two valid readings: a consistent pair is averaged with `Warning`,
   otherwise `Severe`. [C]
3. One or zero valid readings: `Severe`. [C]
4. A device reaching its third consecutive failed cycle makes the whole group
   `Severe` (damaged) whatever the other readings say. [C]

The pairwise rule, the chain case and the two- and one-reading cases are
confirmed. One proposal remains, the rounding of the console copy: the
consensus average is exact in 1/48 degC steps, the `ReadingDone` argument
carries it in degrees, and the console snapshot stores it rounded to
1/16 degC. [P]

- A completed cycle posts `ReadingDone` through `IWatched` with the filtered
  value and status as its argument pack. `Ok` and `Warning` deliver a value;
  `Severe` delivers NaN, so the temperature loop holds and the console
  snapshot prints `ctrl_temp` and `env_temp` empty (`has_value` false,
  Section 4). The snapshot also carries the valid and total counts. The
  control code registers once through
  `watcher.add<sensors::Event::ReadingDone>(*reader, callback)`, where the
  callback takes `(base::F32, SensorGroupStatus)` and is a lambda capturing
  the temperature state it updates; the argument pack is five bytes, so it
  travels by value (Section 1.3.1). [C]
- The reader owns no task and therefore no watcher of its own: its
  constructor takes the `base::Watcher&` of the `control` task that creates
  it, keeps the reference for the deadline watches, and registers the four
  `one_wire` completion events of its bus with lambdas that capture `this`,
  so each callback reaches its own reader and neither a controller-side
  forwarder nor a shared group value is needed. The event handles and
  the live deadline handle are reader members, so a destroyed reader drops
  its subscriptions in one place, in the task where no callback can be
  running; the lambdas die with the handles before the reader's storage is
  released. [C]
- The 750 ms conversion wait is the reader's own one-shot deadline watch:
  when its `Convert T` write completes, the `WriteDone` callback arms a
  deadline 750 ms ahead through `add_deadline()` with a lambda capturing
  `this` and stores the handle over the previous, spent one; when the
  deadline passes, the control task's `dispatch()` runs the callback, which
  starts that group's scratchpad reads. Neither the wait nor the deadline
  state is visible to the control task, which only calls `read()` and
  dispatches `ReadingDone`; each group arms its own deadline, so the cycle's
  wait ends at the later one. The deadline callback never replaces its own
  handle: the next arming happens in the `WriteDone` callback of the next
  cycle or at reader destruction. [C]
- Filtering happens here: the delivered value is a 30 s exponential moving
  average over the actual interval between published values, so the loop
  sees the thermal lag rather than the 1/16 degC quantization. The first
  value initializes the filter; a cycle without a value leaves the state
  unchanged and delivers NaN (Section 2.9.1). [P]

```cpp
namespace sensors
{

inline constexpr base::StringView LOG_MODULE_NAME =
    "sensors"; ///< Log module token.

/**
 * @brief Events posted by one temperature reader.
 */
enum class Event : U16
{
    ReadingDone, ///< The cycle finished with a value and status.
};

/**
 * @brief Called when one sensor cycle completes.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1).
 *
 * @param[in] value Filtered temperature in degC; NaN when the cycle
 * published no value.
 * @param[in] status Consensus status of the completed cycle.
 */
using ReadingDoneCallback =
    base::EventCallback<base::F32, SensorGroupStatus>;

/**
 * @brief The temperature reader of one DS18B20 group.
 *
 * Runs entirely in the `control` task and advances through the bus completion
 * events and a one-shot conversion deadline watch armed after `Convert T`; it
 * owns no task, no shared interface object and no cadence - the `controller`
 * module decides when a cycle starts (Section 2.9). The constructor registers
 * the bus callbacks with the task's watcher as lambdas capturing `this`, and
 * every completed cycle posts `ReadingDone` through `IWatched`
 * (Section 2.5.3).
 */
class TemperatureReader : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the reader of one group and registers its callbacks.
     *
     * @note Called once, by the control entry, with the task's watcher and
     * the bus it fetched from `one_wire::get_bus` when the task began; the
     * reader keeps the watcher reference to arm its conversion deadline
     * watches, so the watcher must outlive it.
     *
     * @param[in] watcher Watcher of the owning `control` task.
     * @param[in] which Group served by this reader.
     * @param[in] bus Bus of the group; the reader keeps the copy.
     */
    TemperatureReader(base::Watcher& watcher, one_wire::Which which,
                      base::SharedPtr<one_wire::Bus> bus) noexcept;

    /**
     * @brief Starts one cycle with a ROM search.
     *
     * @note The reader then advances only through its bus completion
     * callbacks and the conversion deadline watch it arms after the
     * `Convert T` write.
     *
     * @return False while the previous cycle is still running.
     */
    bool read() noexcept;

    /**
     * @brief True while a cycle is in flight.
     */
    bool busy() const noexcept;
};

} // namespace sensors

/**
 * @brief Maps `sensors::Event::ReadingDone` to its callback type.
 */
template <>
struct base::EventCallbackRegister<sensors::Event::ReadingDone>
{
    using type = sensors::ReadingDoneCallback; ///< Cycle completion callback.
};
```

Recovery:

- A sensor group fault clears on the next valid complete read.
- A sensor warning clears on the next consistent read.
- ENV severe and CTRL severe both force `Full` through the fault layer. [C]

The overtemperature and stop thresholds use the CTRL group only. ENV high
increases the adaptive aggressiveness and can trigger its own severe fault, but
does not directly change `stop_temp` or `overheat_temp`. [C]

### 2.6 Fan channel driver

Low-level channel driver responsibilities:

- Configure EN as a push-pull output, latched high before the mode switch.
- The PWM pins belong to `timer`: `timer::init` latches them low as GPIO
  outputs, programs each channel in PWM mode 1 with compare 0 so the channel
  output is inactive and the pin low, then selects the timer alternate
  function. The handover is glitch-free because the timer output is already
  low when the pin joins it. [C]
- Configure the FG sources: an EXTI input on the rising edge for F1/F2/F3/F5
  (this driver), a TIMER2_CH0 alternate-function input for F4 (`timer`).
- Never use EN as a PWM signal.

PWM:

- 25 kHz, edge-aligned, 0-100% duty.
- The interface takes whole percent, 0-100, and the module maps it internally
  to the compare value: `compare = (percent * (ARR + 1) + 50) / 100` with
  `ARR = platform::Clk.timer0_hz / PWM_HZ - 1` (3359 at 84 MHz). 0 maps to 0
  (inactive all period) and 100 maps to `ARR + 1` = 3360, one past the last
  counter value, which keeps the output active for the whole period (true
  100%); 1% maps to 34. [C]
- `duty = compare / (ARR + 1)`, compare in 0..3360.
- Use the timer's shadow/preload register so a duty update takes effect at the
  next period boundary.
- TIMER0 CH0/CH3 require the advanced-timer main output enable (`POEN`).

FG:

- The MCU-side signal is inverted relative to the fan's open-collector FG, so
  a rising edge is the fan pulling FG low, one pulse. [C]
- Four channels use EXTI on that rising edge: F1 = EXTI7, F2 = EXTI4 (both in
  IRQ7), F3 = EXTI0 and F5 = EXTI1 (both in IRQ5). The handler reads the
  extended TIMER14 microsecond value and the uptime, computes the period
  against the previous edge, discards the interval when the uptime and
  TIMER14 differences disagree by more than 5 ms, and updates the channel's
  fixed four-period ring. At most one TIMER14 wrap fits between two edges
  (the shortest period is 1.5 ms at 20000 RPM, the longest 60 ms at
  500 RPM, both below 65.536 ms), so the extended value never misses a wrap
  inside a period. The `fan` task wakes on its own 100 ms timer and takes one
  coherent snapshot of each channel's statistics and valid-edge count under a
  short interrupt-mask critical section; no per-edge event is posted. [C]
- F4 is the only FG net that can clock a timer: TIMER2_CH0 runs in external
  clock mode 0 (`SMC = 111`, `TRGS = 101` CI0FE0, `CH0MS = 01`, input with
  filter) and counts pulses in hardware without any interrupt. Every 100 ms
  the `fan` task samples the 16-bit counter and `TIMER14` together, takes
  the modulo-65536 counter difference, and accumulates a sliding 1 s window.
  At 20000 RPM the delta is about 67 counts per 100 ms, so a delta above 100
  counts is an implausible glitch: the sample is discarded, the window is
  cleared and the counter reference is reset for the next sample. [C]
- The speed loop keeps an edge-channel period as
  `base::chrono::Microseconds`, one TIMER14 count per microsecond, and
  derives RPM from the four-period average. F4's 1 s window gives
  `RPM = 30 * delta_count * 1e6 / delta_us`, evaluated in 64 bits because
  the product exceeds 32.
  One count of quantization is 30 RPM at 1 s, so F4 cannot hold the 5 RPM
  deadband of the edge channels: its loop uses a 30 RPM hold floor
  (Section 2.7.2), and below about 6000 RPM its steady-state accuracy is
  coarser than 0.5% of the target. This is the accepted cost of hardware
  counting on the one pin with a timer input. [C]
- F4's pulse count and the TIMER14 window run in the same timer domain, so
  the ratio is correct whether the timers keep running while the core is
  frozen or stop with it.
- An edge channel compares the TIMER14 interval with the `SteadyClock`
  interval of the same edge sample. A mismatch above 5 ms means the core was
  frozen during the interval (premise OI-21): the ISR discards that period
  and resets its edge reference. A freeze whose duration lands within 5 ms
  above a whole number of TIMER14 wraps produces a small mismatch and a
  plausible-looking period; only bench data on the real erase and program
  durations can bound that case. [P]
- A channel with no valid pulse for `max(1 s, 5 * last period)` while
  commanded to run is stale, evaluated in `base::chrono::Microseconds`;
  during startup the grace period is `FAN_STARTUP_GRACE_MS`, a build
  configuration value of 3 s for the 120 mm fan and 5 s for the 150 mm fan
  [P]. For F4 the same rule reads a zero count over a full window. [P]
- Convert period to RPM with `RPM = 60 * f_FG / 2`, using the two pulses per
  revolution defined by the four-wire fan standard.

Safe state:

- EN high, PWM compare 0.
- On disable, set PWM to 0 and EN high. The order is not critical because the
  P-FET is off, but PWM 0 first avoids a latent 100% command.

### 2.7 Fan control layer

#### 2.7.1 Interface

The controller drives the fan layer through three global command setters,
`set_parameters` and one asynchronous tester service. There is no per-channel
interface object, no direct command setter and no telemetry getter; status and
telemetry reach the console through the controller snapshot. `fan_control`
keeps the parameter fields it uses in a module-local copy updated by
`set_parameters`, and applies its learned updates in place. For a learned
update it loads the recorder image with `recorder::load`, changes
`min_pwm[i]`/`min_pwm_learned[i]` in the loaded image, writes it with
`recorder::set`, and applies the same change to its copy; it never calls
`recorder::save` (Section 2.13.8).

```cpp
/**
 * @brief Requested fan operating mode.
 */
enum class FanMode : U8
{
    Off,     ///< Channel disabled: EN high, PWM 0.
    Percent, ///< Closed-loop speed percentage of `max_rpm`.
    Full,    ///< 100% PWM open loop, bypassing the speed loop.
};

/**
 * @brief One normalized fan mode request.
 *
 * @note `percent` is 0 for `Off`, 100 for `Full` and 0-100 for `Percent`;
 * every command stored or returned by `fan_control` is normalized.
 */
struct FanCommand
{
    FanMode mode;    ///< Requested operating mode.
    U8      percent; ///< 0-100 percent; meaningful only for `Percent`.
};

/**
 * @brief Reason attached to one channel's fan fault.
 */
enum class FanFaultReason : U8
{
    None,       ///< No active fault.
    NoFg,       ///< No tach feedback while the channel is commanded to run.
    UnderSpeed, ///< Running fan is below its target speed.
    EarlyAging, ///< Self-test early-aging warning.
    Replace,    ///< Self-test degradation or replacement warning/fault.
    Unstable,   ///< Self-test speed did not stabilize.
    OutOfRange, ///< Full-speed RPM outside the valid 100-20000 RPM range.
};

/**
 * @brief Level and reason of one channel's fan fault.
 */
struct FanFault
{
    FaultLevel     level;  ///< `None`, `Warning` or `Severe`.
    FanFaultReason reason; ///< Cause; `None` when no fault is active.
};

namespace fan_control
{

inline constexpr base::StringView LOG_MODULE_NAME =
    "fan_control"; ///< Log module token.

/**
 * @brief Outcome class of one tested fan.
 */
enum class TestResult : U8
{
    Pass,     ///< Healthy fan.
    Warning,  ///< Fan runs but is aging or degraded.
    Severe,   ///< Fan damaged or unable to run.
    Canceled, ///< Test stopped before this fan's result was committed.
};

/**
 * @brief Detail token accompanying one test result.
 */
enum class TestDetail : U8
{
    Ok,           ///< Healthy result.
    EarlyAging,   ///< 90% to below 95% of `nominal_rpm`.
    Replace,      ///< 70% to below 90%, or severe below 70% or start only at 100%.
    NoFg,         ///< No tach feedback appeared during the search.
    Unstable,     ///< Speed did not settle within the test limit.
    Undervoltage, ///< The test was aborted by undervoltage.
    Canceled,     ///< The test was canceled or aborted by another protection.
    OutOfRange,   ///< Full-speed RPM outside 100-20000 RPM.
};

/**
 * @brief Events posted by the tester.
 */
enum class Event : U16
{
    FanTested, ///< One fan's result row is ready.
    TestDone,  ///< All rows are posted and the test has restored the outputs.
};

/**
 * @brief Called when one fan's test step commits a result.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). A canceled or aborted fan reports
 * `rpm` 0 and the `start_pwm` found so far or 0.
 *
 * @param[in] fan Fan number, 1 to 5.
 * @param[in] result Outcome class of the fan.
 * @param[in] detail Detail of the outcome.
 * @param[in] rpm Stable measured speed, or 0 when none was obtained.
 * @param[in] start_pwm First PWM duty that produced stable FG, or 0 when none.
 */
using FanTestedCallback =
    base::EventCallback<U8, TestResult, TestDetail, U16, U8>;

/**
 * @brief Called when the whole test sequence has finished.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). Posted after the last
 * `FanTested` and after the tested channel's saved command has been restored
 * or committed; `busy()` is false once it is posted.
 */
using TestDoneCallback = base::EventCallback<>;

/**
 * @brief Per-channel outcome of a global setter call.
 */
enum class FanSetStatus : U8
{
    Applied,     ///< The requested command took effect.
    DefaultFull, ///< No detection data: a speed request was replaced by `Full`.
    FaultFull,   ///< A severe fan fault forces `Full` over the request.
    Off,         ///< A stop request took effect.
};

/**
 * @brief Effective command and outcome for one channel.
 */
struct FanSetResult
{
    FanCommand   command; ///< Effective normalized command.
    FanSetStatus status;  ///< Why that command resulted.
};

/**
 * @brief Effective command and outcome for all five channels.
 */
struct FanSetResults
{
    FanSetResult fan[board::FAN_COUNT]; ///< One result per fan, F1 to F5.
};

/**
 * @brief Service interface for asynchronous fan self-testing.
 *
 * @note Created by `init()` and handed to the controller through
 * `get_tester()`; calls come from the `control` task, events are posted from
 * the `fan` task. The last release retires the fan task and cuts the fans
 * (Sections 1.5 and 1.7).
 */
class Tester : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the service object.
     *
     * @note Only `init()` calls it; consumers receive a copy through
     * `get_tester()`.
     */
    Tester() noexcept;

    /**
     * @brief Releases the caller's reference.
     *
     * @note The last release posts the provider's `Released` event.
     */
    ~Tester() noexcept;

    /**
     * @brief Starts an asynchronous test of one fan.
     *
     * @note Returns immediately; completion arrives as `FanTested` and then
     * `TestDone` on `*this`. The caller must keep the tester alive and
     * dispatch until `TestDone`.
     *
     * @param[in] fan Fan number, 1 to 5.
     *
     * @return False when a test is already active or `fan` is out of range.
     */
    bool test_one(U8 fan) noexcept;

    /**
     * @brief Starts an asynchronous test of all five fans.
     *
     * @note Returns immediately; five `FanTested` rows arrive in fan order,
     * then `TestDone`.
     *
     * @return False when a test is already active.
     */
    bool test_all() noexcept;

    /**
     * @brief Requests cancellation of the active test.
     *
     * @note The fan in progress reports a `Canceled` row with `rpm` 0, the
     * saved commands are restored (Section 2.8.4), and `TestDone` follows.
     *
     * @return False when no test is active or cancellation is already pending.
     */
    bool cancel() noexcept;

    /**
     * @brief Reports whether a test sequence is active.
     *
     * @return True from an accepted `test_one`/`test_all` until `TestDone` is
     * posted.
     */
    bool busy() const noexcept;
};

/**
 * @brief Replaces the parameter values used by the fan layer.
 *
 * @note Controller context when the active set changes at boot, on a
 * successful `update` or on factory defaults; not called for learned updates
 * the fan layer makes itself. The copy is replaced atomically under a short
 * critical section and takes effect on the next fan task step.
 *
 * @param[in] parameters Validated current parameter set; the fan layer keeps
 * `nominal_rpm`, `max_rpm`, and the per-channel `min_pwm` and
 * `min_pwm_learned`.
 */
void set_parameters(const Parameters& parameters) noexcept;

/**
 * @brief Stops all fans.
 *
 * @note Updates all five stored commands and wakes the `fan` task.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_stop() noexcept;

/**
 * @brief Requests the same closed-loop speed on all fans.
 *
 * @note Values above 100 are clamped to 100. Updates all five stored
 * commands and wakes the `fan` task.
 *
 * @param[in] percent Target percentage of `max_rpm`, 0 to 100 after clamping.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_speed(U8 percent) noexcept;

/**
 * @brief Requests 100% PWM on all fans.
 *
 * @note Updates all five stored commands and wakes the `fan` task.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_full() noexcept;

/**
 * @brief Returns the tester interface.
 *
 * @note Task context only; `init()` has created it.
 *
 * @return A copy of the tester interface.
 */
base::SharedPtr<Tester> get_tester() noexcept;

/**
 * @brief Initializes the fan channels and creates the tester.
 *
 * @note Init phase only; opens EN, PWM handover and FG resources, registers
 * the fan task and the FG edge interrupts.
 */
void init() noexcept;

} // namespace fan_control

/**
 * @brief Maps `fan_control::Event::FanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FanTested>
{
    using type = fan_control::FanTestedCallback; ///< Fan result callback.
};
```

`TestDone` uses the primary `EventCallbackRegister`, which maps it to the
nullary `TestDoneCallback`. `FanTested` and `TestDone` are posted from the
`fan` task; the test steps take seconds, so the `control` task dispatches each
row before the next one is posted.

Setter and command semantics:

- `set_parameters` stores the fan-layer fields of the validated active set
  under a short critical section shared with the fan task's reads, so the fan
  task sees one consistent set on its next 100 ms cycle or test step. A
  self-test learned update changes the same copy in place (Section 2.8.3).
- `FanCommand` is normalized at every boundary: `Off` carries 0, `Full`
  carries 100 and `Percent` carries 0-100. `set_speed` clamps its argument to
  100.
- Each channel stores a requested command. Setters update all five requests
  under a short critical section and wake the `fan` task. The returned
  `FanSetResults` resolves each channel against the current fault and
  detection state; the `command` field is the effective normalized command.
- `Off` stops the channel: PWM 0 and EN high, with no FG supervision.
  `Percent(0)` keeps EN enabled with PWM 0 and raises no FG fault.
- Every `Percent(p)` with `p > 0` starts the fan; there is no extra restart
  threshold. Running and stopped duties clamp up to that channel's effective
  start floor: `min_pwm[i]` once `min_pwm_learned[i]` is true, or the
  conservative build value `FAN_DEFAULT_START_PWM` (50% [P]) while unlearned.
- A channel with no valid detection data (no valid FG measurement since boot)
  cannot take a speed request. A `Percent(p)` request, including `Percent(0)`,
  is replaced by `Full` and stored as `Full`, reported as
  `DefaultFull`; the channel stays `Full` until the next setter call, even if
  valid FG data arrives in between. `set_stop` still stores `Off` with status
  `Off`, and `set_full` stores `Full` with status `Applied`.
- A severe fan fault on any channel forces all five effective commands to
  `Full`. A request other than `Full` on any channel reports `FaultFull`,
  with effective command `Full`; a `set_full` request reports `Applied`.
- `Percent(100)` is a closed-loop target of `max_rpm`; `Full` drives 100% PWM
  open loop and may exceed `max_rpm`. The self-test also drives 100% PWM and
  may exceed `max_rpm`.
- During a self-test a global setter still updates the tested channel's saved
  command so a cancel or completion restores the latest request; the tested
  channel's result row resolves that saved normal command, while its actual
  output remains under test control until restore (Section 2.8). The other
  four channels apply their setters live under normal arbitration.

#### 2.7.2 Target and per-fan loop

The global target percentage is the same for all fans. Each fan has its own
measured RPM and its own applied PWM, because fan-to-fan variation and aging
are real. The target RPM is:

```text
target_rpm = percent * max_rpm / 100
```

Baseline per-fan loop, every 100 ms [P]:

```text
feedforward = 100 * target_rpm / nominal_rpm
error       = target_rpm - measured_rpm
pwm         = feedforward + Kp * error + Ki * integral
```

- `max_rpm` caps the normal-operation target. If `max_rpm` is below
  `nominal_rpm`, the 100% command asks for a speed below the fan's rated
  maximum, so the feedforward and the settled PWM are below 100%.
- `nominal_rpm` is the feedforward and health reference, not the normal target
  at 100% unless `max_rpm` equals it.
- `Full` bypasses this loop and drives 100% PWM through the bottom-layer
  staircase; FG is monitored only for damage.
- Clamp `pwm` to `[effective floor, 100]` while running.
- Starting holds the effective start floor (already set before EN goes low)
  and does not run PI until valid FG arrives within the startup grace; then
  it enters `Running` or `Full`. Entering `Percent` from `Starting` or from
  `Full` is bumpless: initialize the integral term so the PI output equals
  the currently applied duty at that moment; a downward change is then
  allowed immediately.
- During `Percent`, the PI output is a requested duty. Every upward change
  passes the bottom-layer scheduler of Section 2.7.4 at that scheduler's
  FG-feedback or FG-less rate; downward changes apply immediately. While an
  upward step is pending, freeze the integrator and anti-windup logic.
- Use the actual applied duty, not the PI-requested duty, for saturation
  anti-windup and the deadband hold. Freeze the integrator when the applied
  duty is saturated in the direction of the error.
- Filter `measured_rpm` before the loop uses it. An edge channel averages
  the last four valid periods from the ISR-maintained ring, so edge jitter and
  PWM quantization do not drive the loop; the F4 count window is a 1 s average
  by construction and needs no further filter. [P]
- Deadband hold: while `abs(error)` is at most 0.5% of `target_rpm` or 5 RPM,
  whichever is larger, hold the applied duty unchanged and freeze the
  integrator; the proportional term is not applied inside the deadband.
  Leave the hold when the error exceeds 1.0% of `target_rpm` or 10 RPM,
  whichever is larger, so the deadband has hysteresis. F4 adds its
  measurement floor: one count over the 1 s window is 30 RPM, so its hold
  band is `max(0.5% of target, 30 RPM)` and its exit band is
  `max(1.0% of target, 60 RPM)`, and below about 6000 RPM it settles only
  to within 30 RPM (Section 2.6). [P]
- Update applied duty in whole-percent steps; a computed change smaller than
  one percentage point is not submitted.
- At a constant target the loop converges to a fixed duty. The deadband stops
  noise-driven updates, and the integrator holds the difference between the
  feedforward estimate and the duty the fan actually needs. A periodic duty
  reversal is a tuning defect, not a normal limit. [C]
- If valid FG has not appeared within `FAN_STARTUP_GRACE_MS`, the channel is
  marked severe `NoFg`, and the effective `Full` command is reached through
  the scheduler's FG-less staircase because FG is unavailable (Section 2.7.4).
- The exact `Kp`/`Ki` values, deadband values and loop period are tuning
  parameters. [P]

#### 2.7.3 Start, stop and restart

1. `Off` or stopped channel -> `Percent(p > 0)` or `Full`:
   - The bottom layer staggers the channel starts one at a time and sets the
     start duty to the effective floor before pulling EN low.
   - `Starting` holds that duty until valid FG appears; it then enters
     `Running` (`Percent`) or `Full` with the bumpless handoff above.
   - No valid FG within the startup grace marks the channel severe `NoFg`;
     the effective `Full` is then reached by the FG-less staircase.
2. `Percent(0)`:
   - PWM 0, EN stays low.
   - No FG fault; channel is stopped and any later `Percent(p > 0)` starts it
     again through the same start path.
3. Running and the target falls below the effective floor:
   - Clamp to the effective floor while running.
   - If the target is 0, PWM 0; the fan may stop and any later positive
     request restarts without an extra threshold.
4. `Off`:
   - PWM 0, EN high, no FG supervision.
5. `Full`:
   - Requests 100% PWM open loop; the bottom-layer staircase applies the
     upward change and FG is monitored only for damage, never for speed
     feedback.
   - `Full` forced by overtemperature, a severe fault (including a channel
     with bad FG) or default-full follows the same bottom-layer order.

#### 2.7.4 Bottom-layer anti-inrush scheduler

Anti-inrush is the bottom layer of `fan_control`, below the speed loop, the
command handler and the self-test. Every upward PWM change of every channel
passes through one scheduler, including `Full`, default `Full`,
fault-induced `Full`, self-test search/ramp and restore from a test; it never
depends on FG being available. [C]

- One global scheduler owns all five channel targets and applied duties.
  Upward changes advance in round-robin order F1, F2, F3, F4, F5; starting
  from rest also staggers the initial enable/start duty one channel at a time
  instead of enabling several channels together.
- When FG is unavailable, invalid or unresponsive, the default is a fixed
  time staircase of 1 percentage point per second for each fan: 10 percentage
  points over 10 s. Every fan advances at that rate independently of the
  number of active channels; round-robin phasing keeps channel steps from
  coinciding. The scheduler never waits for FG, and this staircase covers a
  bad-FG channel, a channel completing its startup grace, fault or default
  `Full`, and every other upward path. [C]
- When FG is valid, the scheduler adapts acceleration at runtime from that
  channel's FG feedback. The size of the next upward step and the interval
  before it are selected from the measured speed response to the previous
  duty change: a prompt, settled response permits a larger step or a shorter
  interval, while a slow or still-changing response holds or reduces the next
  step. No fixed step size, fixed interval, acceleration table or per-mode
  profile is compiled in. [C]
- A channel with valid FG that shows no measurable speed response to a step
  within the feedback window falls back to the 1%-per-second staircase so an
  accelerating command never stalls on a frozen or disconnected tach. [P]
- Downward changes are applied immediately to all channels, are not
  sequenced and have no PWM slope limit; the TVS on each fan node absorbs
  the inductive kick. [C]
- A new command recomputes targets. A downward part applies immediately; the
  upward part resumes from the current applied duties without restarting an
  already-applied step. Multiple requests cannot bypass the scheduler.
- `Full` due to overtemperature or a severe fault uses the same sequential
  order and runtime FG-adaptive acceleration on each channel; without
  responsive FG it falls back to the 1%-per-second staircase. The sequential
  order is never skipped. [P]
- Self-test search, ramp and upward restore also pass this scheduler. While
  FG is absent the search uses the 1%-per-second staircase; once FG appears,
  the same runtime FG-adaptive scheduler governs every further upward step,
  including the self-test ramp to 100%. A single changing channel gets no
  separate hardcoded profile, and no upward step bypasses the scheduler. [C]
- The adaptive response law mapping FG feedback to the next step and interval,
  its stability and aggressiveness parameters, response thresholds and
  fallback window are starting points for bench tuning, not fixed rates or
  per-mode profiles. [O]

#### 2.7.5 FG loss and fan faults

- A channel commanded to run (`Percent > 0` or `Full`) is stale when no valid
  FG pulse arrives for `max(1 s, 5 * last period)`; for F4 the same rule reads
  a zero count over a full 1 s window. During the startup grace period, FG
  loss is ignored. While `Off` or `Percent(0)`, FG loss is not a fault. [P]
- A stale channel raises severe `NoFg`. A channel that fails to produce
  valid FG within its startup grace raises severe `NoFg` and the all-fan
  `Full` arbitration still reaches it through the FG-less staircase.
- Under-speed detection: with PWM at 100% and the target above the measured
  speed, wait until the filtered RPM has a peak-to-peak amplitude of at most
  2% of `max_rpm` over a 10 s window. There is no fixed timeout. If the RPM is
  still below 95% of the target, the channel reports `UnderSpeed` at warning
  level (70% to below 95%); below 70% it is severe. In `Full` the target is
  `nominal_rpm`. The 2% window is a design choice and may be tuned from bench
  data. [C]
- Each channel's fan fault is a `FanFault` level plus `FanFaultReason`.
  Self-test result mapping uses the same reason set: warning `EarlyAging` or
  `Replace`, severe `NoFg`, `Unstable`, `Replace` or `OutOfRange`
  (Section 2.8.4). A fan with no detection data is not itself a fault; its
  `DefaultFull` behavior is a setter status, not a fault level.
- Any severe fan fault puts all five channels' effective commands into
  `Full`, including the faulted channel. [C]
- Fan faults are tracked per channel. The aggregate fan fault is the worst
  level across the five channels, and any severe channel forces all fans to
  `Full` unless a higher-priority protection overrides it. A completed test
  replaces only the tested channel's fault; the other channels keep their
  faults. [P]
- A channel's fan fault is cleared when its self-test starts while the channel
  is detached from speed control; the completed result determines its new
  fault. A canceled or aborted test restores the pre-test fault. [C]

### 2.8 Self-test

#### 2.8.1 Trigger and scope

- Automatic at power-on, after the startup gate; it tests all five fans. [C]
- Console command `test fan {1|2|3|4|5|all}` during normal operation. `all`
  tests all five; a single number tests that channel. The console request
  reaches the `control` task, which starts the asynchronous
  `Tester::test_all()` or `Tester::test_one(fan)`; the command blocks the
  issuing console and emits one row per `FanTested` event as each fan
  completes. [C]
- `fan_control` does not decide when a self-test starts: the `control` task
  owns the timing, calls the tester when the system is idle for it, and
  receives `FanTested` and `TestDone`. The tester itself is the asynchronous
  service that drives the test sequence in the `fan` task. [C]
- A single-channel test and an all-channel test have the same per-channel
  effect: every channel tested is detached from speed-control logic, its fan
  fault cleared, tested, and then its completed result adjusts control
  parameters and determines its new fault. `test fan all` simply repeats this
  procedure for F1 to F5 sequentially. [C]
- Tests run sequentially: the next fan is tested after the previous fan has
  reached a stable speed and has been measured. [C]
- A console-triggered test is cancelable with Ctrl-C on either console. The
  power-on test is not cancelable from a console because the console is not
  available yet. [P]
- Undervoltage aborts the test immediately. Overtemperature or a severe
  non-fan fault also aborts a running test. Completed fan rows and their
  fault updates stay committed; the fan in progress emits a `Canceled` row,
  with detail `Undervoltage` for undervoltage or `Canceled` for the other
  aborts, and restores its pre-test fault. [C]
- Starting a self-test clears both `test led` overrides, so the LEDs show the
  automatic patterns while the test runs. [C]
- `test factory` is a separate factory mode (Section 2.15). It does not run
  this self-test and the two cannot run at the same time. [C]
- The channel under test is detached from speed-control logic and has its fan
  fault cleared so a replaced fan can be verified. The other four channels
  keep the live temperature and fan-fault arbitration, including global `Full`
  from a severe channel or from overtemperature. Non-fan severe faults and
  overtemperature remain above the test and abort it. A completed test result
  replaces the tested channel's fault with its new result, and an incomplete
  test restores the pre-test fault. [C]

#### 2.8.2 Per-fan procedure

For each fan, the other four channels keep their live commands and
arbitration. They are not stopped during the test, because stopping all five
would remove cooling. The fan under test is detached from speed control. [C]

1. Detach the fan from speed-control logic, save its current requested command
   and pre-test fault, and clear its fan fault. A global setter that arrives
   while this fan is under test updates the saved command, so restore uses
   the latest request rather than a stale one. A cancel or abort restores the
   pre-test fault.
2. Stop the fan under test: PWM 0, EN high. Do not wait for FG to stop; an
   FG coast-down check is unnecessary because the search begins from a known
   PWM command. Immediately continue with the search. [C]
3. Start the fan under test at the search start duty through the bottom-layer
   scheduler, which applies that duty and pulls EN low. The search starts at
   5% while `min_pwm_learned[i]` is false, otherwise at
   `max(5, min_pwm[i] - 10)`. Starting at the stored value itself would add
   the 5% margin again on every test and ratchet the learned value upward. [C]
4. Wait for valid FG while increasing PWM through the bottom-layer scheduler
   until FG appears or 100% is reached. While FG is absent the scheduler
   applies the default 1 percentage point per second; once FG appears its
   runtime FG feedback governs the upward rate. Record the first applied PWM
   that produced stable FG. [C]
5. Ramp to 100% PWM through the bottom-layer scheduler. With valid FG the
   same runtime FG-adaptive scheduler from Section 2.7.4 decides every step
   and interval; there is no self-test-specific fixed profile. If FG is lost
   or unresponsive, the 1%-per-second default applies. [C]
6. Wait for speed stability: the change over 1 s is less than 2% of
   `nominal_rpm`, held for 2 s. [C]
7. Measure RPM over the stability window.
8. Classify at 100% PWM:
   - First validate the full-speed RPM range: the measured speed must be
     within 100-20000 RPM inclusive. Outside that range the fan is treated
     as broken: severe, detail `out_of_range`. The same full-speed range is
     used by the factory fan test (Section 2.15). [C]
   - Starting only at 100% PWM is a severe failure, detail `replace`, even
     if the measured speed is acceptable; it also blocks that channel from
     updating its `min_pwm`. [C]
   - Otherwise classify against `nominal_rpm`:
     - At least 95%: pass.
     - 90% to below 95%: warning, early aging; plan a replacement.
     - 70% to below 90%: warning, aged or degraded; replace the fan.
     - Below 70%: severe, replace the fan.
   - No FG after the search: severe, detail `no_fg`. No stable speed within
     30 s after PWM reaches 100%: severe, detail `unstable`. The 30 s limit
     is a tuning parameter and covers the settle time of a large fan. [C]
9. Restore the fan's saved command through the bottom-layer scheduler and
   reattach it to speed control. A downward or stop restore is immediate, an
   upward restore passes through the runtime FG-adaptive rate or the
   1%-per-second FG-less default. [C]

#### 2.8.3 Learning per-fan `min_pwm`

Each channel owns its learned minimum start PWM and learned flag:
`min_pwm[i]` and `min_pwm_learned[i]` for channel `i` in F1-F5. After any
completed test result for that channel with a stable start below 100% and
full-speed RPM in 100-20000:

```text
min_pwm_new[i] = clamp(first_start_pwm[i] + 5, 0, 100)
```

- The characteristic values are stored per fan because fan environment,
  tolerance and wear differ even within one fan model; only nominal
  information such as `nominal_rpm` is common to all five channels.
- `min_pwm_learned[i]` is a separate boolean stored with `min_pwm[i]`; zero is
  a valid learned value and is never used as the "not learned" sentinel. [C]
- Learning runs independently for every completed test row: a single-channel
  test updates only that channel, and `test fan all` or the power-on test
  updates each channel as its own test completes. A channel updates only when
  it produced a valid stable start below 100% and a full-speed RPM inside the
  100-20000 RPM range; a fan with no FG, a fan starting only at 100%, or an
  out-of-range full speed leaves its own stored values unchanged. Other
  channels' learned values are never modified by that channel's result. [P]
- The search target rises in 5% stages; while FG is absent the scheduler
  applies those stages at the default 1 percentage point per second and the
  recorded start duty is the first applied duty that produced stable FG. The
  learning margin is 5 percentage points and the result is clamped to
  0-100. [C]
- After a qualifying completed result `fan_control` loads the current recorder
  image, changes that channel's `min_pwm[i]` and sets `min_pwm_learned[i]`
  true in the loaded image, calls `recorder::set`, and updates its runtime
  parameter copy to the same values. The controller reloads the image and
  republishes the system snapshot. At the end of the test sequence (`Done` or
  `Canceled`), the console writes one parameter record when any committed
  completed result changed a channel's learned flag from false to true or its
  new value differs from the stored value by at least 5 percentage points. [C]
- On first boot `min_pwm[i]` is 0 and `min_pwm_learned[i]` is false for every
  channel: each channel's runtime floor is the conservative
  `FAN_DEFAULT_START_PWM` (50% [P]) and each per-fan search starts at 5%. [C]
- On later tests with `min_pwm_learned[i]` true the search for that channel
  starts 10 percentage points below its stored value, at
  `max(5, min_pwm[i] - 10)`, in two 5% stages. This lets a healthy fan reduce
  its own learned value instead of forcing it upward by the margin on every
  test. [C]

#### 2.8.4 Result mapping

- These mappings apply to every self-test row. A single-channel test and each
  fan of an all-channel test use the same mapping: the tested channel's
  completed result adjusts control parameters (Section 2.8.3) and determines
  its new fault. [C]
- Pass: leaves the tested channel's fan fault cleared, including fan damage
  after replacement; no new fault. The result row is `pass,ok`.
- Warning: sets or updates a warning for the tested channel. If no severe
  fault is active, FAULT blinks and normal control continues. The result row
  is `warning,early_aging` for a marginal fan (90% to below 95% of
  `nominal_rpm`) or `warning,replace` for a fan below 90%. [C]
- Severe: sets a severe fault for the tested channel, FAULT solid, and all
  fans `Full`; another severe channel's effect is unchanged. The result row
  is `severe,no_fg`, `severe,unstable`, `severe,replace` (below 70% of
  `nominal_rpm` or start only at 100%), or `severe,out_of_range` (full speed
  outside 100-20000 RPM). [C]
- The worst result across the tested channels sets the aggregate test
  outcome; each channel keeps its own fault level and reason. The aggregate
  fan fault is the worst level across all five channels. If another channel
  remains severe, the aggregate stays severe and all fans remain `Full`
  even after this channel clears.
- Cancel or abort: restore the latest saved commands and pre-test state for
  the fan in progress, including restoring its pre-test fault cleared at test
  start; do not create a new fault from an incomplete fan; other channels
  retain their faults. Completed fan rows remain committed and only those rows
  update faults and their own channel's learned values. The fan in progress
  emits `canceled,canceled` (or `canceled,undervoltage` for undervoltage)
  with `rpm` 0 and the `start_pwm` found so far or 0; untested fans emit no
  rows. The in-progress channel's `min_pwm[i]` and `min_pwm_learned[i]` are
  unchanged; completed rows keep their own learned updates. [P]

### 2.9 Temperature control

#### 2.9.1 Inputs and outputs

Inputs:

- `T_ctrl`: filtered CTRL group average.
- `T_env`: filtered ENV group average.
- `target_temp`, `stop_temp`, `overheat_temp`, `nominal_rpm`, `max_rpm`,
  `min_speed_percent`, and the per-fan `min_pwm[i]`, `min_pwm_learned[i]` for
  F1-F5.

Output: the global fan command through `fan_control::set_stop()`,
`set_speed(percent)` and `set_full()`; the per-channel effective results and
fault arbitration stay in `fan_control` (Section 2.7.1).

The group values arrive as `ReadingDone` events, one per completed cycle,
already filtered by the sensor module's 30 s exponential moving average
(Section 2.5.3). A NaN value means the last cycle published
nothing: it is not a fault, and the loop holds its state and skips the
threshold tests until a value arrives. [P]

There is no temperature-to-RPM table and no fixed curve. [C]

#### 2.9.2 Baseline state machine

The temperature layer runs every 30 s. The thermal load has a large lag, so a
slower loop is preferred over a fast loop chasing sensor noise. The period is
a tuning parameter. [P]

```text
if CTRL group is severe:
    request Full through the fault layer
    return

if T_ctrl >= overheat_temp:
    state = OverheatFull
    u = 100
    output Full
    return

if state == OverheatFull and T_ctrl > overheat_temp - 2:
    output Full
    return

if T_ctrl <= stop_temp:
    state = Off
    u = 0
    output stop
    return

if state == Off and T_ctrl < stop_temp + 2:
    output stop
    return

state = Modulate
```

`stop` calls `fan_control::set_stop()`, opening the EN switches. PWM 0 alone
is not used for `stop_temp` because some fans do not stop cleanly at 0% duty.
[C]

`u` is the target speed percentage. In `Modulate`:

```text
running_floor = max(effective_min_pwm, min_speed_percent)
error = T_ctrl - target_temp
trend = T_ctrl - T_ctrl_previous
if abs(error) <= 0.5:
    error_previous = error
    trend_previous = trend
    u = clamp(u, running_floor, 100)
else:
    aggressiveness = clamp(1 + max(0, T_env - target_temp) / 10, 1.0, 2.0)
    du = Kp * (error - error_previous)
       + Ki * error * dt
       + Kd * (trend - trend_previous)
    du = clamp(du, -du_max, +du_max)
    u = clamp(u + aggressiveness * du, running_floor, 100)
output speed(round(u))
```

- `dt` is the 30 s control period.
- The deadband is +/-0.5 degC. [C]
- While holding with an unchanged running floor, `u` and the published
  percentage stay unchanged, and the previous values are refreshed so that
  leaving the deadband does not apply a stale derivative kick. The floor clamp
  applies in both branches, so a raised `running_floor` takes effect on the next
  control cycle even inside the deadband. Constant conditions therefore produce
  a constant command; the loop must not limit-cycle. [C]
- The published value is `round(u)`. With an unchanged running floor, `u` does
  not move inside the deadband, so rounding cannot toggle between two adjacent
  percentages.
- `stop_temp` and `overheat_temp` hysteresis is 2 degC. [C]
- `effective_min_pwm` is the highest of the five channels' effective floors.
  Each channel's floor is its learned `min_pwm[i]` when `min_pwm_learned[i]`
  is true, otherwise the conservative `FAN_DEFAULT_START_PWM` (50% [P]). The
  fan control layer also applies each channel's own floor, and the outer loop
  raises the shared command floor to the highest channel floor, so a channel
  with a higher learned floor raises the shared floor for all five channels.
  [C]
- `min_speed_percent` is a shared user parameter, 0-100 percent of `max_rpm`,
  default 0. It is an acoustic minimum running target speed, not a learned
  floor: the running lower limit is
  `running_floor = max(effective_min_pwm, min_speed_percent)`, so it can only
  raise the shared lower limit set by the per-channel start floors and never
  lowers it. Off due to `stop_temp`, overheat `Full`, fault `Full`, self-test
  and factory tests bypass `running_floor`; the fan control layer still applies
  each channel's own start floor. [C]
- Anti-windup: if `u` is at `running_floor` or 100 and the error pushes
  further, freeze the integrator.
- The exact `Kp`, `Ki`, `Kd` and `du_max` values are tuning parameters. [P]
- `u` is a percentage of `max_rpm`: the fan layer maps it to
  `target_rpm = u * max_rpm / 100`. `nominal_rpm` is the feedforward and health
  reference, not the normal 100% target.
- Output `Full` calls `set_full()` and speed calls `set_speed(percent)`;
  `Full` bypasses `u` and drives 100% PWM.

#### 2.9.3 Adaptation

The baseline is deliberately simple and model-free:

- Base gains are tuned for the cabinet and the target fan model.
- ENV increases aggressiveness with the formula above: when the ambient is
  hotter than the target, the loop may take larger steps and use higher gains.
  The factor is clamped to 1.0-2.0. [P]
- A slow adaptation monitor adjusts the gains within 0.25x-4x of the base
  values:
  - Too many error sign changes around the deadband in a 60 s window: reduce
    `Ki`/`Kp` by 10%.
  - Large error with a very slow trend for a long time: increase `Ki` by 10%.
  - The exact window, thresholds and step are open. [O]
- The monitor ignores held periods: sign changes are counted only while the
  loop is outside the deadband, so a settled loop neither reduces nor
  increases its gains.
- `Full` due to overtemperature bypasses adaptation and sets `u = 100`.
  After the overheat hysteresis clears, modulation resumes from the current
  `u` (100% or the last value), then adapts down.
- `Off` due to `stop_temp` resets `u` to 0. On restart, the loop begins at
  `running_floor` and adapts up.

The adaptation must be validated against step responses and sustained-load
tests. The steady-state acceptance metric is requirements Section 4.2: with a
constant target and ENV temperature and a constant load, the command settles
and holds and CTRL stays inside the deadband. The gains, the settling time and
the deadband width remain open. [O]

#### 2.9.4 ENV role

- ENV is not only a display value. It increases the aggressiveness factor when
  it is above `target_temp`. [C]
- An ENV group severe fault forces `Full` through the fault layer. [C]
- ENV high alone does not change `stop_temp` or `overheat_temp`; both use CTRL
  only. [C]
- The aggressiveness formula is accepted provisionally and will be tuned
  during bench tests. [P]

### 2.10 LEDs

- READY on PF7, active-low:
  - Off until the LED module is initialized.
  - 1 Hz, 50% blink while the power state is uncertain, during the startup gate
    and during undervoltage.
  - Solid after startup completes, including when the system is in a fault
    state but still running.
- FAULT on PF6, active-low:
  - Off when normal.
  - 1 Hz, 50% blink for a warning.
  - Solid for a severe fault.
  - During undervoltage, show the severity of other active faults; if there are
    none, stay off. READY carries the undervoltage indication.
  - Overtemperature does not change FAULT by itself; existing fault patterns
    remain. [C]
- Both LEDs are driven by a 100 ms LED task. It sleeps 100 ms through the
  scheduler on the millisecond time base; the LED module uses no timer
  hardware. The blink pattern is one second total (500 ms on, 500 ms off).
  [C]
- If both a warning and a severe condition are present, the severe pattern wins.
- `test led {ready|fault} {on|off|blink}` overrides the automatic pattern of the
  named LED: `on` and `off` force the light state, `blink` runs the same 1 Hz,
  50% pattern, and `untest` returns the LED to automatic control. The two LEDs
  are overridden independently. An override lasts until `untest`, reboot, or
  entry into a self-test, factory mode or undervoltage, whichever comes first.
  `status` reports the current overrides as `led_ready_test` and
  `led_fault_test`. [C]
- The override is a bench aid and can hide a warning or a severe indication.
  It must not be left active in an equipment cabinet. [C]
- Set both output latches high before configuring the pins as outputs.

### 2.11 Undervoltage supervisor

Undervoltage is the highest-priority event. The ISR cuts the fans directly;
the `recorder` task owns the supervisor state and the recovery gate.

ISR path:

1. PA15 EXTI on both edges.
2. On a low level: force all five EN pins high, force all five PWM compare
   values to 0, set an atomic undervoltage flag and post the undervoltage
   event.
3. On a high level: post a release-observation event; the `recorder` task
   measures the continuous high time.

The ISR does not wait for the scheduler, the console or the recorder. It is an
ordinary flash-resident handler. While the flash is idle, the only bounded delay
it can see from firmware is the 1-wire bit critical section of at most 100 us
(Section 2.4); the 1 ms budget includes it. [P] While an FMC erase or program
runs, no interrupt executes at all and the pending edge is serviced when the
operation completes (Section 1.4). [C]

During early startup, before the timers are configured, the PWM pins are still
GPIO outputs latched low. In that window the ISR only needs to force EN high;
the timer compare writes take effect once the timers are running. Event posting
is skipped until the scheduler is running, but the atomic flag is always set.

Recorder task path:

1. Confirm the low level with a short debounce (1 ms proposed). The ISR has
   already cut the fans on the edge; the debounce only affects the task-level
   state and the flash write policy. [P]
2. Post a stop event to the `fan` and `control` tasks; stop the temperature
   control and any self-test. Clear both `test led` overrides, so READY can
   blink and FAULT can show the other faults.
3. If a flash write is in progress, let the FMC operation finish. Do not start
   a new write.
4. Keep all fans off. Do not report FG faults while stopped.
5. Keep READY blinking. Keep FAULT showing other faults.

The low-voltage threshold is fixed by the board: the TL431 divider sets it to
about 20 V. There is no firmware-adjustable threshold; PA15 is the only
indication. [C]

Release:

1. Wait for `POWER_LOW` continuously high for `T_recover` = `T_charge` +
   500 ms, about 600 ms. Any low level restarts the timer. This wait satisfies
   the startup gate; do not wait a second time.
2. Rerun the automatic self-test and control.
3. Do not restore the pre-undervoltage speed.

Normal-voltage flash writes do not stop the fans. Only an undervoltage event
cuts the fans first. [C]

The 3.3 V rail carries its own hold-up reservoir. C4 (1000 uF) and C5
(100 uF) sit on the U2 input behind D3, which blocks current back into the
fan bus; R4 limits the charge current and D4 bypasses it on discharge, so
both capacitors feed U2 directly. U1, the 5 V rail and the fans stay on the
24 V bus and are not part of this reservoir. From 23.5 V to the 4.5 V U2
minimum the stored energy is about 0.30 J, 0.24 J with both capacitors 20%
low. After the PWM is forced to 0 the rail draws about 20 mA (MCU 12.5 mA at
84 MHz plus housekeeping), giving a hold-up of about 3 s; even with the PWM
optocoupler LEDs at full duty for the whole window and a start at the 20 V
threshold it stays above 0.6 s. A cutoff delayed to the end of an FMC
operation therefore cannot run the MCU out of power before the ISR reacts.
The hardware-in-loop test measures the actual value. [P]

The flash-busy freeze is accepted: the PA15 edge stays pending during an FMC
operation and the 3.3 V hold-up covers the wait (Section 1.4). The on-board
verification of the freeze duration and of the hold-up remains open
(Section 6).

### 2.12 Flash driver

`flashrom` is the only code that commands the FMC. It owns the recorder
region, presents it as a zero-based virtual address space, and performs every
erase and program synchronously: an FMC operation stalls all flash accesses,
so the core cannot run until it completes, and the driver returns the outcome
from the call instead of posting an event (requirements NFR-001 and NFR-012).
The lock handling and the status reads are ordinary synchronous code. [C]

#### 2.12.1 Interface

```cpp
namespace flashrom
{

inline constexpr Size PAGE_SIZE = 1024; ///< Erase unit in bytes.
inline constexpr Size WORD_SIZE = 4;    ///< Program unit in bytes.

/**
 * @brief The reason a mapped read failed.
 */
enum class Error : U8
{
    OutOfRange, ///< The virtual range leaves the storage region.
};

/**
 * @brief Error flags raised by one FMC request.
 */
struct Status
{
    bool program_error; ///< `PGERR` was raised during the call.
    bool protect_error; ///< `WPERR` was raised during the call.
};

/**
 * @brief Read access to the recorder region.
 */
class Reader
{
public:
    /**
     * @brief Maps a region range as flash bytes.
     *
     * @note The span aliases the flash array and copies nothing.
     *
     * @param[in] address Virtual byte address inside the region.
     * @param[in] size Bytes to view; `address + size` stays inside the
     * region.
     *
     * @return The mapped bytes, or `Error::OutOfRange`.
     */
    base::Result<base::Span<const base::Byte>, Error>
    read(U32 address, Size size) const noexcept;
};

/**
 * @brief The single writer of the region.
 *
 * @note One instance at a time, created only by `flashrom::writer()`; the
 * object holds the FMC unlocked for its lifetime.
 */
class Writer
{
public:
    /**
     * @brief Relocks the FMC.
     */
    ~Writer() noexcept;

    /**
     * @brief Erases one page.
     *
     * @note Blocks until the operation completes; the core is frozen
     * meanwhile. A range or alignment violation is a caller defect.
     *
     * @param[in] page_address Virtual address inside the page; 1 KB
     * aligned.
     *
     * @return The error flags the erase raised.
     */
    Status erase(U32 page_address) noexcept;

    /**
     * @brief Programs bytes into erased flash.
     *
     * @note Blocks per word; the core is frozen during each word. A range
     * or alignment violation is a caller defect.
     *
     * @param[in] address Virtual address, 2-byte aligned.
     * @param[in] bytes Bytes to program; none when empty.
     *
     * @return The error flags the program raised.
     */
    Status write(U32 address, base::Span<const base::Byte> bytes) noexcept;
};

/**
 * @brief Initializes the region and the FMC state.
 *
 * @note Startup only, before `recorder::load`: sets `BPEN`, creates the
 * reader and leaves the FMC locked. Registers no interrupt.
 *
 * @param[in] base_address Physical start of the region.
 * @param[in] size Region size in bytes.
 */
void init(U32 base_address, Size size) noexcept;

/**
 * @brief Reports the region size.
 *
 * @return Usable storage in bytes at virtual address 0.
 */
Size storage_size() noexcept;
/**
 * @brief Returns the reader.
 *
 * @return The reader created by `init`.
 */
base::SharedPtr<const Reader> reader() noexcept;
/**
 * @brief Returns the writer.
 *
 * @return The single writer, or an empty pointer while one is alive.
 */
base::UniquePtr<Writer> writer() noexcept;

} // namespace flashrom
```

#### 2.12.2 Region and initialization

| Item | Value |
| --- | --- |
| Erase unit | One 1 KB page |
| Program unit | 32-bit word; one 16-bit halfword for a 2-byte-aligned `4n + 2` span |
| Region | Example: the last 16 pages, `0x0801C000`-`0x0801FFFF`, 16 KB (OI-01) |
| Virtual address | Region start maps to 0; the API never exposes the physical base |
| Bit programming | `FMC_WSEN.BPEN = 1`; a program stores the bitwise AND with the stored data |
| Lock | `FMC_CTL.LK`; unlock writes `0x45670123`, then `0xCDEF89AB` to `FMC_KEY` |
| Wait states | `FMC_WSEN.WSEN` and `FMC_WS.WSCNT`, owned by `platform` (Section 2.1) |

`flashrom::init(base_address, size)` runs once in the boot sequence before
`recorder::load` (Section 1.7, steps 8 and 9). It sets the bit-programming
enable the recorder's bitmap updates rely on: it unlocks the FMC, reads
`FMC_WSEN`, sets `BPEN` and writes the value back with `WSEN` unchanged, then
relocks with `CTL.LK`, creates the reader and publishes the region size. The
region base and size are board facts from the generated configuration, so
`init` performs no arithmetic on a runtime input and a wrong pair is a build
defect.

`BPEN = 1` changes the programming rule: a program into bytes that are not
erased no longer raises `PGERR` by itself, the FMC stores the bitwise AND of
the written and stored data, and the manual states that no programming error
is generated. The bitmap therefore clears bits in place, and a torn or stale
block is caught by the read-back verification the recorder performs on every
write (Section 2.13.3), not by an error flag. `PGERR` stays armed for the
case where `BPEN` was lost, and `Status` reports it.

#### 2.12.3 Reader and virtual addresses

The reader is immutable and lock-free; `init` creates it once and every
caller works on a `SharedPtr` copy of it. `read` translates the virtual
address by the region base and returns a `Span` over the mapped flash, so a
read copies nothing and the span aliases the array: a later program of the
same bytes changes what the span shows. The recorder verifies a block by
reading it back through the reader. A range that leaves the region returns
`Error::OutOfRange` and the caller decides, because a read cannot corrupt the
design; no host request reaches the reader directly.

Reads need no FMC operation and no lock. The only writer is the single
`Writer`, and while it runs an operation the core cannot call the reader at
all (Section 2.12.6), so a read never observes a half-programmed word of a
word span; the recorder's read-back runs between operations. [C]

#### 2.12.4 Writer, locking and the command sequences

`writer()` creates the single `Writer`. The acquisition masks interrupts,
writes the two unlock keys, verifies that `LK` is clear and returns with the
mask restored, so the FMC is unlocked exactly while the writer object exists:
the two key writes and the lock state form one step that no handler can
observe half-done. The destructor writes `LK = 1`, which relocks the
controller and clears every command bit in one store. Holding the writer is
the write permission of the region: `recorder` acquires it around one save or
factory format, performs the erase and program calls and releases it, and no
other code path can command the FMC in between. A second acquisition returns
an empty pointer; a caller that holds the writer while it does unrelated work
keeps the region writable for that time and is a defect.

`erase(page_address)` erases the page that contains the virtual address and
requires 1 KB alignment. `write(address, bytes)` programs an erased span at a
2-byte-aligned virtual address; a word-aligned start programs 32-bit words,
and a `4n + 2` span ends with one 16-bit halfword, because the FMC accepts
word and halfword writes only. Both calls return `Status`.

One call runs this sequence:

1. Translate and guard the range (Section 2.12.5).
2. Check `STAT.BUSY`; the writer is the only FMC user, so a busy controller
   is a defect.
3. Clear `ENDF`, `WPERR` and `PGERR`; each clears by writing 1.
4. Select the command: `CTL.PER` for an erase with the page address in
   `FMC_ADDR`, or `CTL.PG` for a program.
5. Start: an erase sets `CTL.START`; a program writes the next word or
   halfword through the data bus. The core stops fetching at the start and
   resumes when the operation completes (Section 2.12.6).
6. A program repeats: after each word read `STAT` and abort the remaining
   span on `PGERR` or `WPERR`; otherwise write the next word.
7. Clear the flags that were raised and set `CTL = 0`; the FMC stays unlocked
   for the next call of the same writer.

No `ENDIE` or `ERRIE` bit is set and no FMC interrupt exists: the call
returns only after the operation has finished, so there is no completion to
post. `ENDF` is read and cleared only by this sequence. [C]

#### 2.12.5 Range guard and failure handling

The writer's virtual address space is the region, and a caller outside it is
a firmware defect, not a recoverable state: a write span or erase page that
leaves the region, or an address that breaks the required alignment, ends in
the abnormal reboot `platform::reboot_abnormal` (Section 1.4.1) before the
FMC is commanded, so a layout bug cannot erase or program the code region.
The reader reports the same mistake as `Error::OutOfRange` to its caller,
because a read cannot damage anything.

An error `Status` is a data condition, not a defect: the recorder owns the
policy, retires the block, rewrites the record and verifies again
(Section 2.13). `protect_error` means the page is write protected; the design
sets no write protection, so it indicates option-byte corruption and the
recorder reports a storage fault.

#### 2.12.6 Timing and preemption

An FMC operation stalls all flash accesses and therefore the core. The manual
does not specify the stall; the design takes the conservative model that no
code runs until the operation completes, and OI-21 verifies it on the board.
The bounds below come from the datasheet and size the undervoltage margin,
the watchdog window and the time-base rule:

| Operation | Typical | Maximum |
| --- | --- | --- |
| Page erase | 45 ms | 300 ms |
| Word program | 37.5 us | 86 us |

A page erase is one continuous freeze. A program freezes once per word, so an
interrupt is serviced in each window between two words; a 12-word record
block takes about 0.45 ms typical and 1.03 ms at the maximum, plus the
handlers, and the 322 ms budget case is an erase (Sections 1.4 and 2.1). The
tick that would have fired during a freeze is taken once at completion, so
`SteadyClock` pauses by the frozen interval and every deadline expires late,
never early (NFR-016). The watchdog is not fed while the core is frozen
either, and its 2 s timeout covers the largest operation (Section 2.16).

Between two operations of one writer the FMC stays unlocked; the lock state
adds no timing. A reader call during an operation is impossible by
construction, because the only core that could call it is frozen.

### 2.13 Recorder

#### 2.13.1 Geometry

The geometry follows from the frozen record layout: the record is the parameter
data plus schema and reserved fields; the block is at least record + CRC; the
cluster is an integer number of blocks; the region is an integer number of
clusters. The values below are an example for a 48 B record and must be
recalculated when the record layout is final. [O]

| Item | Example value | Constraint |
| --- | --- | --- |
| Erase unit / cluster | 1 KB (one flash page) | Fixed by the MCU |
| Block | 64 B | Write unit, `block >= record + CRC` |
| Blocks per cluster | 16 | `cluster = 16 * block` |
| Superblock | Block 0 of each cluster | One block |
| Data blocks | Blocks 1-15 | Fifteen record slots per cluster |
| Record | 48 B | Example only; derived from the parameter set |
| Block CRC | CRC-32, 4 B | Covers the block except the CRC field |
| Recorder region | Last 16 pages, 16 KB | Example: 16 clusters, 240 record slots |
| Sequence | 16-bit | Circular comparison |

The last 16 pages are proposed as `0x0801C000`-`0x0801FFFF`. This leaves 112 KB
for code and constants. If the firmware outgrows that, the region must move or
shrink. [P]

#### 2.13.2 Record layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Record magic |
| 4 | 2 B | Record schema version |
| 6 | 2 B | `nominal_rpm` |
| 8 | 2 B | `max_rpm` |
| 10 | 2 B | `target_temp` (1/16 degC) |
| 12 | 2 B | `stop_temp` (1/16 degC) |
| 14 | 2 B | `overheat_temp` (1/16 degC) |
| 16 | 5 B | `min_pwm[1..5]`, one byte per channel, percent |
| 21 | 5 B | `min_pwm_learned[1..5]`, one byte per channel, 0 or 1 |
| 26 | 1 B | `name` length, 0-16 |
| 27 | 16 B | `name`, zero-padded to 16 B |
| 43 | 1 B | `min_speed_percent` |
| 44 | 4 B | Reserved, zero |

The record is 48 B. Schema version 1 includes the `name`, `min_speed_percent`
and per-fan `min_pwm`/`min_pwm_learned` fields from the start, because no
firmware has shipped without them. The record has no separate CRC;
the block CRC covers it. The user requirement is that CRC is a property of the
block, not of the record. [C]

#### 2.13.3 Block layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 48 B | Record |
| 48 | 12 B | Padding, left erased (`0xFF`) |
| 60 | 4 B | CRC-32 of bytes 0-59 |

Only the record and the CRC are programmed; the padding remains `0xFF` and is
included in the CRC calculation. This keeps the write short and avoids
programming erased bytes. CRC-32 (ISO-HDLC) is confirmed. [C]

A write is committed by:

1. Writing the record and CRC.
2. Verifying the read-back.
3. Clearing the bitmap bit from 1 to 0 in both copies, A first, then B.

Validity and allocation are separate. A block is a valid record when its CRC
verifies, and it counts as used when either bitmap copy shows 0 or its CRC
verifies. If power is lost after step 2 but before step 3, recovery still
accepts the new record and marks the block used; the previous record remains
valid until the new block verifies.

Every write is read back and verified. If programming or verification fails,
clear the failed block's bit in both copies to retire it as used, then write the
same record to the next free block and verify again. Repeat until a block
verifies, or until the cluster has no free block; in that case open a new
cluster. A retired block is never reused. [C]

#### 2.13.4 Superblock layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Magic |
| 4 | 2 B | Merged state/sequence |
| 6 | 2 B | Data-block bitmap, copy A |
| 8 | 2 B | Data-block bitmap, copy B |
| 10 | 54 B | Reserved |

- Sequence values:
  - `0xFFFF`: formatted but not active, or format-complete.
  - `0x0000`: invalid/reserved.
  - `0x0001`-`0xFFFE`: valid.
  - `0xFFFE` wraps to `0x0001`.
- The sequence is compared circularly, not as a numeric maximum. Sixteen bits
  are enough because the flash capacity limits the number of live clusters;
  the width is not tied to lifetime erase/write counts.
- Bitmap: `1` = free, `0` = used. Only data blocks are represented, not the
  superblock: bit 0 is block 1 through bit 14 is block 15; bit 15 is unused.
  Format leaves all bits `1`, including the unused bit.
- The bitmap exists in two copies, A at offset 6 and B at offset 8. A block
  commit clears the same bit in A first, then in B. Both copies are updated
  with 1-to-0 writes only, which NOR flash allows without an erase;
  `flashrom::init` sets `FMC_WSEN.BPEN`, so such a program stores the bitwise
  AND and raises no `PGERR` (Section 2.12.2).
- Recovery resolves the copies conservatively: a data block is used when its
  bit is 0 in either copy or when the block has a valid CRC; it is free only
  when both copies show `1` and no valid CRC exists. If the copies disagree,
  the stale copy is repaired by clearing the missing bits, a pure 1-to-0
  write.
- The bitmap is updated by clearing bits. NOR flash can only clear bits without
  an erase, so this is safe.
- The superblock has no CRC. Validity is established by the magic, a valid
  sequence and the two bitmap copies being consistent with the CRC-valid data
  blocks. A superblock CRC would conflict with in-place bitmap updates. [C]

#### 2.13.5 Write sequence

1. Acquire the recorder write lock.
2. If undervoltage is active, refuse the write and wait for release.
3. Select the active cluster:
   - Valid magic.
   - Sequence in `0x0001`-`0xFFFE`.
   - The resolved bitmap has at least one used block.
   - At least one CRC-valid data block.
   - Circular-newest sequence wins.
4. Find the first free data block: the first bit that reads `1` in both
   bitmap copies.
5. If no free data block exists:
   - Choose a formatted inactive cluster (valid magic, sequence `0xFFFF`).
   - If none exists, erase a non-active cluster and immediately write its
     superblock with `0xFFFF` and both bitmap copies all `1`.
   - Activate it by writing the next circular sequence.
   - Write the current record to its first data block and commit it.
   - After the new cluster has a committed block, erase and reformat the old
     active cluster. This is the "recycle after active has valid data" rule. [C]
6. Write the record and CRC to the free block; verify the read-back. On a
   verification failure, clear the failed block's bit in both copies to retire
   it and repeat with the next free block. Clear the good block's bit in both
   copies only after a successful read-back.
7. If undervoltage occurs during step 6, let the FMC operation finish, then stop
   new writes until release.
8. Release the lock.

All non-active clusters are kept formatted (magic valid, sequence `0xFFFF`,
both bitmap copies all `1`). Any cluster that still contains old data is erased
and reformatted as soon as the active cluster has a valid committed block.

Every erase and program goes through the single `flashrom::Writer`
(Section 2.12); each call blocks until the operation completes, because the
core cannot fetch while the FMC is busy, and returns its `Status`. There is
no FMC interrupt and no completion event. [C]

#### 2.13.6 Read and recovery

1. Scan all clusters.
2. Resolve each superblock's two bitmap copies into an effective bitmap: a data
   block is used when its bit is 0 in either copy or the block has a valid
   CRC, and free only when both copies show `1` and no valid CRC exists. If
   the copies disagree, clear the missing bits in the stale copy; this is a
   1-to-0 write and needs no erase.
3. Keep clusters with valid magic, a valid sequence and at least one CRC-valid
   data block. A cluster with no valid block is not a candidate.
4. Choose the circular-newest sequence among the candidates. This automatically
   falls back to an older cluster if the newest cluster has no valid block.
5. Within that cluster, choose the highest-index used block with a valid CRC.
   Writes are sequential within a cluster, so the highest valid index is the
   newest record.
6. If the highest block fails CRC, fall back to the next lower used block with
   a valid CRC. This is the block-level rollback rule. [C]
7. After a fallback, rewrite the recovered record to the next free block (or
   to a new cluster if the active cluster has no free block), so the active
   cluster has a fresh committed copy. This rewrite is subject to the write
   lock and the undervoltage write block.
8. If no candidate cluster yields a valid record, use build defaults and raise
   a warning or severe storage fault. The exact level is open. [O]

The previous cluster is not retained once the new active cluster has a valid
record. Rollback is only between blocks inside the active cluster. [C]

#### 2.13.7 Power-loss cases

| Power lost during | Result on next boot |
| --- | --- |
| Data block write, before bitmap clear | No bit cleared; a block whose CRC verifies counts as used and becomes the newest record, a torn block stays free and is retired on the next write; the previous record remains valid |
| Data block read-back / before bitmap clear | Same |
| After the bitmap clear in copy A, before copy B | New record committed; the 0 in copy A wins, and recovery repairs copy B |
| New cluster activation, before first data block | New cluster has no used blocks (both copies all `1`) and is ignored; old cluster remains active |
| New cluster first data block, before bitmap clear | Same as a data block write; old cluster remains active |
| After new cluster commit, before old cluster erase | Two valid clusters; circular-newest sequence wins |
| Old cluster erase/format | New cluster is valid and active |

#### 2.13.8 Parameter API, write triggers and locking

The recorder owns the current parameter image in RAM for the firmware as well
as its persistence. The controller loads the image with `recorder::load` and
passes the fan-layer fields to `fan_control::set_parameters`; the controller
and `fan_control` update the image with `recorder::set`, and `fan_control`
loads the image before a learned read-modify-write. Only the console calls
`recorder::save`:

- `recorder::load(Parameters&)` copies the current RAM parameter image into the
  output. The first call after boot, made by the controller before tasks start,
  performs the flash scan and recovery to fill the image; later calls copy the
  image without accessing flash.
- `recorder::set(const Parameters&)` replaces the image with one complete
  parameter set in RAM only. It accesses no flash; repeated calls before `save`
  coalesce to the last set. The controller passes validated user sets and build
  defaults; `fan_control` passes the image with its updated learned
  `min_pwm[i]`/`min_pwm_learned[i]` fields.
- `recorder::save()` is called only by the console. It writes the image as one
  record through the write sequence, verifies the read-back and returns the
  outcome. It writes nothing when the image equals the last committed record.
  On success the image is the committed record; on failure the image reverts to
  the last committed record, so a later save cannot persist a rejected
  candidate.

Write triggers:

- A console `set`, `reset` or `discard` only changes the staged set. For
  `update`, the console asks the controller to validate the staged set and
  build the candidate image through `recorder::set`; the console then calls
  `recorder::save` once. Only after that save succeeds does the controller
  publish the new active snapshot and call `fan_control::set_parameters` with
  the saved image. One `update` therefore writes at most one record,
  regardless of how many staged fields it contains. [C]
- A completed self-test row (single channel or one fan of all) updates only
  that channel's `min_pwm[i]` and `min_pwm_learned[i]`; `fan_control` loads the
  current image, changes those fields in the loaded image and calls
  `recorder::set`, which writes no flash, and updates its runtime parameter
  copy to the same values. The controller reloads the image with
  `recorder::load` after the row and republishes the system snapshot. A
  canceled or aborted in-progress fan
  leaves its values unchanged, while completed rows in a canceled test stay
  committed. At test end (`Done` or `Canceled`), the
  controller reports whether the persistence threshold is met and the console
  calls `recorder::save` once only when any committed result changes a channel's
  flag from false to true or its `min_pwm[i]` by at least 5 percentage points
  from the stored record; no record is written when no committed result crosses
  the threshold. [C]
- Before programming a free block, check that it is erased. A block with
  non-`0xFF` content and an invalid CRC is retired (its bit cleared in both
  copies) and the write moves to the next free block. [C]
- A single recorder write lock serializes console `save()` calls and the
  factory format. No module other than the console calls `save()`.
  `recorder::set` accesses no flash and takes no recorder write lock; the
  controller and `fan_control` update the image only while the console's
  command flow serializes that change with any save.
- Status reads do not take the recorder lock; they read the published
  parameter snapshot.
- Undervoltage does not wait for the lock. It cuts the fans first, then lets the
  current FMC operation finish and blocks new writes.

#### 2.13.9 Factory format

A confirmed `test factory` formats the recorder before the hardware tests. [P]

1. Acquire the recorder write lock and set `recorder_state = formatting`.
2. Erase every page in the recorder region.
3. Write a superblock to block 0 of each cluster: magic, sequence `0xFFFF`,
   both bitmap copies all `1`, reserved bytes zero. Verify every superblock and
   verify that every data block reads `0xFF`.
4. Verify that the recorder contains no valid parameter record and set
   `recorder_state = empty`.

A format failure is recorded and fails the overall test; the hardware tests may
continue. If undervoltage starts during an erase or program, let the current
FMC operation finish, then abort. A partially formatted region has no valid
record, so the next boot uses build defaults.

The factory test does not write a parameter record on pass or fail. The
recorder is left empty; the next normal boot uses build defaults until the user
runs `update`. [P]

### 2.14 Parameter manager

- Holds the staged set and a published immutable snapshot for console reads and
  system status. The canonical current parameter set is the recorder RAM image;
  the controller loads it with `recorder::load`, publishes a copy, and supplies
  the fan-layer fields through `fan_control::set_parameters`. `fan_control`
  updates its learned fields in the image with `recorder::set`
  (Section 2.13.8).
- `set` stages one user value; `reset {all|NAME}` stages build
  defaults; `discard all` drops the whole staged set and `discard NAME` drops
  one staged value. None of these changes running control. Every stage, reset
  or discard publishes a new snapshot so `get` can read without the write
  lock. [P]
- On boot, calls `recorder::load`; this first load scans and recovers the newest
  valid record into the recorder image and the active set. If none is valid,
  uses build defaults, reports a warning and calls `recorder::set` with those
  defaults so the recorder image matches the active set. In both cases it
  passes the active set to `fan_control::set_parameters`.
- A stage operation checks the value it is given:
  - A `set` or `reset` target is one of the seven user parameters (`name`,
    `nominal_rpm`, `max_rpm`, `min_speed_percent`, `target_temp`, `stop_temp`,
    `overheat_temp`); `fan1_min_pwm` to `fan5_min_pwm` and
    `fan1_min_pwm_learned` to `fan5_min_pwm_learned` are learned and read-only
    and are rejected.
  - The value parses and is inside the absolute range for that parameter
    (`nominal_rpm` and `max_rpm` 500-20000; `min_speed_percent` 0-100;
    temperatures -20 to 100 degC, or 125 degC for `overheat_temp`; `name`
    1-16 visible ASCII characters as in requirements Section 3.3). The tighter
    ordering and `max_rpm <= nominal_rpm` rules are applied at persist, not
    here.
  - Cross-parameter constraints are not checked here, because a later stage
    operation may complete the change (for example, raising `target_temp`
    before raising `overheat_temp`).
- `update` validates the whole staged set before writing:
  - All values are in range.
  - `max_rpm <= nominal_rpm`.
  - `stop_temp < target_temp < overheat_temp`.
  - `target_temp` at least 2 degC above `stop_temp` and 2 degC below
    `overheat_temp` (the hysteresis bands). [C]
  - If the staged set is invalid, `update` is rejected; the active set is
    unchanged and the staged set is kept for correction.
- A stage operation never changes the running control. For `update`, the
  controller validates and builds the complete candidate and passes it to
  `recorder::set`; the console calls `recorder::save` once, and only after that
  save succeeds does the controller publish the new active snapshot and call
  `fan_control::set_parameters` with the saved set. On a flash failure, the old
  set remains active, the fan layer keeps its previous copy, the staged set is
  retained for a retry and the recorder image reverts to the last committed
  record.
- `discard all` drops every staged value and publishes the active set;
  `discard NAME` drops only that parameter's staged value and leaves the rest
  of the staged set in place. A name with no staged value returns an `OK`
  `message` row. The active set and running control never change.
- Persists `name`, `nominal_rpm`, `max_rpm`, `min_speed_percent`,
  `target_temp`, `stop_temp`, `overheat_temp` and the per-fan learned
  `min_pwm[i]` and `min_pwm_learned[i]`. The staged set contains only the seven
  user parameters; per-fan learned values are always taken from the recorder
  image when a record is written, so a persist cannot overwrite them with a
  stale copy. `fan_control` updates those learned fields through
  `recorder::load`/`recorder::set` and updates its runtime copy in place, and
  the controller reloads and republishes the snapshot after the row. A
  learned-value change is persisted only when any
  channel's `min_pwm_learned[i]` changes from false to true or its `min_pwm[i]`
  differs from the stored value by at least 5 percentage points. The tach pulse
  rate is fixed by the fan standard and is not stored.
- When the factory test is confirmed, clear the staged set, load build defaults
  into the active set with `min_speed_percent = 0`, `min_pwm[i] = 0` and
  `min_pwm_learned[i] = false` for every channel, publish, pass the defaults
  to `fan_control::set_parameters`, and pass them to `recorder::set` without
  calling `save`. The factory format clears the
  recorder; no parameter record is written by the test, so the next normal boot
  uses build defaults. All parameter writes are rejected during the factory
  test and until the next reboot. [P]
- A factory-default build must define safe values for its fan model. The
  temperature defaults are fixed at 10/27/35 degC, `min_speed_percent` defaults
  to 0, and the `nominal_rpm` default (the nameplate value for the build) is
  still open. [O]

### 2.15 Factory test

`test factory` is an interactive factory hardware test. It is available only
from `Run` or `FaultFull`, not during startup, self-test or undervoltage. It
starts without changing anything, returns immediately, and asks for
confirmation through `status` and a printed question. The host polls
`factory_step` and `factory_prompt` and answers the printed question with
`yes`, `no` or `abort`; these tokens are prompt answers, not commands. The
factory test is the only interactive question-and-answer sequence. It formats
the recorder but does not write a parameter record and does not require a
loopback fixture. The console
that started the test is the main test terminal and is assumed good; the
questions are printed there, and the UART step prints a fixed string on the
other console. These lines are the only unsolicited output. [C]

1. Confirmation: clear `factory_result` to `none`, set `factory_step = confirm`
   and `factory_prompt = confirm`, and print
   `FACTORY: reply yes to run, no to cancel` on the
   control console. Normal control and normal commands continue while the
   confirmation is pending. `yes` discards the staged set, loads
   build defaults and enters factory mode; `no` clears the
   prompt, sets `factory_result = canceled` and returns to the previous state
   with `factory_step = idle`, without changing anything. `abort`
   here is the same as `no`. [C]
2. Enter factory mode: stop temperature control and any self-test; clear both
   `test led` overrides; turn all fans off; clear the normal fault state and
   its `error_status` entries; clear
   the staged set; load build defaults with `min_speed_percent = 0`,
   `min_pwm[i] = 0` and `min_pwm_learned[i] = false` for all five channels;
   publish and pass the defaults to `fan_control::set_parameters`. Normal
   command arbitration and temperature protection are suspended
   except undervoltage. The console that issued the start command is the control
   console; each prompt is answered on the console defined in Section 2.3.6,
   and any other console's answer is rejected with `FAILED,E_BUSY`. [P]
3. Format: set `factory_step = format` and `factory_prompt = none`; format the
   recorder as in Section 2.13.9. A format failure is recorded and the hardware
   tests continue. [P]
4. LED test, READY and FAULT separately: set `factory_step = led` and
   `factory_prompt = none`; drive the LED on for 2 s, off for 2 s and blink at
   1 Hz for 3 s; then set `factory_prompt = ready_led` or `fault_led` and print
   the matching question on the control console. Wait for `yes` or
   `no`. `no` fails that LED. The exact timings are tuning
   parameters. [C scope, P timing]
5. UART test, other console only, without a loopback: set
   `factory_step = uart` and `factory_prompt = none`. The control console is
   the main test terminal and is assumed good; the factory Q&A itself exercises
   it. On the other console, print a fixed string (`FACTORY UART TEST` sent
   three times, each ending CRLF; the exact text and count are tuning
   parameters). Then set `factory_prompt = uart0` or `uart1` for the tested
   port and print on the control console
   `FACTORY: did USART1 print the fixed test string? reply yes or no`
   (with the actual port name). Wait for the answer on the control console.
   `no` fails that port. A terminal or display on the other port is needed to
   observe the string; the answer is entered on the control console. [P]
6. Fan test, all five channels: set `factory_step = fan` and
   `factory_prompt = none`; all fans off. For each channel, drive PWM upward
   through the bottom-layer anti-inrush scheduler to 100% before EN is held
   low; wait up to 10 s for FG and measure stable RPM. Then set PWM to 50%,
   wait and measure again. Then EN off and verify FG stops within 1 s. Pass
   requires full-speed RPM inside 100-20000 RPM inclusive and at least 70% of
   `nominal_rpm`, FG at 100%, a measurable RPM drop at 50% and no FG when EN
   is off. The drop threshold and timings need bench data. The per-channel
   drive path through the scheduler is still open (OI-45); `fan_control`
   remains the only writer of the fan GPIOs. [P]
7. Sensor test, both buses: set `factory_step = sensor` and
   `factory_prompt = none`; wait for the next completed cycle (Section 2.5.1)
   and judge from the reading it delivers. Pass requires three valid devices
   per group; a `Warning` caused by extra devices still passes, any other
   `Warning` or a `Severe` fails that bus. [P]
8. Summary: set `factory_step = summary` and `factory_result` to `pass` or
   `fail`; each failed step publishes a severe `factory_test` entry in
   `error_status` with the failed item as the device (Section 2.18), so `errors`
   lists those rows. Fans
   stay off and control stays disabled. On pass READY is solid and FAULT is
   off; on failure FAULT is solid and the `factory_test` severe fault is
   raised. Reads (`version`, `status`, `errors`, `get`, `help`, `echo`) remain
   available; writes, `test fan` and `test led` are rejected until reboot.
   `reboot` is the normal exit. [P]

Prompt tokens:

| Token | Question | `yes` | `no` |
| --- | --- | --- | --- |
| `confirm` | Run the factory hardware test? | Proceed | Cancel before any change |
| `ready_led` | Did the READY LED pass on/off/blink? | Pass | Fail this LED |
| `fault_led` | Did the FAULT LED pass on/off/blink? | Pass | Fail this LED |
| `uart0`, `uart1` | Did the fixed test string appear on that port? Asked on the control console | Pass | Fail this port |

`factory_prompt = none` means no question is active; `yes` or
`no` then returns `FAILED,E_STATE`.

- `abort` or Ctrl-C aborts at any prompt or step after
  confirmation: fans off, control disabled, `factory_result = canceled`,
  `factory_step = aborted`, FAULT solid and the `factory_test` severe fault
  active. Failed steps already recorded keep their `error_status` rows; a
  cancellation with no failed step publishes the `factory_test` entry with
  device `none` (Section 2.18). The recorder may be empty or partially
  formatted at that point. [P]
- Undervoltage aborts immediately. After release, the normal gate and self-test
  run. This is the only abort that restores normal control without a reboot. A
  partially formatted recorder has no valid record, so defaults load.
- The watchdog stays enabled. The `control` task checks in while it waits for
  the host's answer, so a long operator pause does not reset the board; a hung
  task does. [P]
- The factory test is a bench procedure. Temperature protection and normal fan
  fault handling are suspended; do not run it in a hot cabinet without
  external cooling. [P]

### 2.16 Watchdog

- Use the independent watchdog (`FWDGT`), not the SysTick or a general timer.
- The timeout is estimated during implementation from the task periods and the
  322 ms FMC operation; 2 s is a starting estimate. [O]
- Disabled during startup until the gate and initialization are complete. [C]
- After startup, the `fault` task feeds the watchdog only when every critical
  task has checked in within its window. A hung task causes a reset. The exact
  check-in protocol is open. [O]
- On a watchdog reset, the EN pins return to high-Z and the fans turn off. The
  startup gate and self-test run again.
- The 322 ms page erase/program fits inside a 2 s timeout. The flash is not
  assumed readable while the FMC is busy: no code runs during an operation, so
  the scheduler, the flash-resident tasks and the PA15 ISR all stop until it
  completes; the 2 s timeout still covers the 322 ms worst case, and the pending
  undervoltage edge is serviced at the end of the operation (Section 1.4). [P]
- The freeze delays SysTick interrupts and the uptime pauses for the frozen
  interval: the first SysTick ISR after the operation adds one tick, so
  deadlines expire late by up to the freeze length and `SteadyClock` pauses
  (Section 2.1, requirements NFR-016). The CPU-usage sample counts that one
  busy tick instead of the frozen span, which is accepted for a statistic.
  [C]
- During a factory test, the `control` task checks in while it waits for the
  host's prompt answer, so a long operator pause does not trip the watchdog; a
  hung task does. [P]
- `DBG_CTL0.FWDGT_HOLD` freezes FWDGT while a debugger has the core halted, so
  a debug session and the CPU fault halt in Section 1.4.1 are not reset by the
  watchdog. It has no effect while the core runs. [P]
- The reset cause is decoded from `RCU_RSTSCK` and reported in
  `status.reset_cause` as `power_on`, `software`, `watchdog`, `fault` or
  `other`. `reboot` reports `software`; a CPU fault reset reports `fault`
  through the retained marker of Section 1.4.1. [C]

### 2.17 Log

- Purpose: forward leveled diagnostic lines live to registered line devices,
  mainly the `log` console command (Section 2.3.7). It keeps no history, ring
  or cache: a row is formatted, offered once and dropped if no matching device
  accepts it. Current active conditions are held by `error_status`
  (Section 2.18), not here. Logs are never persisted; the recorder still
  stores parameter records only.
- Levels, ordered by severity: `error` > `warning` > `info` > `debug`.
  - `error`: a severe fault or a protective action, such as an undervoltage
    cutoff or a fan declared damaged.
  - `warning`: a degraded condition that still runs, such as a sensor group
    warning or a recorder retry.
  - `info`: a state transition, self-test or factory result, parameter update
    or reboot request.
  - `debug`: development detail. Production code uses it sparingly because an
    attached console renders every enabled level.
- Module names: each logging module namespace owns its name as
  `inline constexpr base::StringView LOG_MODULE_NAME` and passes it to
  `log::write` or `log::writef`. The wire token is the namespace name:
  `controller`, `fan_control`, `sensors`, `console` or `recorder`. There is
  no central module enum or token table. An event carries the token of the
  namespace that logs it, so undervoltage, self-test and factory events use
  their owning module's token (`recorder`, `fan_control` or `controller`)
  instead of separate `power`, `selftest` or `factory` tokens:

  | Namespace | Owned constant | Wire token |
  | --- | --- | --- |
  | `controller` | `controller::LOG_MODULE_NAME` | `controller` |
  | `fan_control` | `fan_control::LOG_MODULE_NAME` | `fan_control` |
  | `sensors` | `sensors::LOG_MODULE_NAME` | `sensors` |
  | `console` | `console::LOG_MODULE_NAME` | `console` |
  | `recorder` | `recorder::LOG_MODULE_NAME` | `recorder` |

  There is no boot entry or `boot` token: the reset cause is reported only by
  `status.reset_cause`. There is no `led` tag and `log` has no relation to the
  `led` module; the tag names the source of an event, not a display target.
- Init and workspace: `log::init()` runs once at startup in task context
  before any log call or device registration, and reserves two fixed
  workspace buffers from the `base` allocator: the entry's `text`
  `base::LinearBuffer` with capacity `LOG_TEXT_CAPACITY` (512 bytes) and the
  row `base::LinearBuffer` with capacity `LOG_LINE_CAPACITY` (1088 bytes).
  Their capacities never change after `log::init()`, so no log call allocates.
  The fixed module-private workspace holds the `LogEntry`, both buffers and the
  bounded module-private sinks; it is static module state reused by every
  call, not a per-call stack buffer. A log call resets both used lengths to 0
  before formatting; the capacities stay fixed. The entry holds 8-byte time
  (`clock::SteadyClock::TimePoint`), 4-byte `sequence`, the level, a
  `base::StringView module` and the `base::LinearBuffer text`. The message
  keeps at most `LOG_TEXT_CAPACITY` bytes in the buffer's used length
  (`data_size()`); no terminator byte is stored. The bounded message sink
  replaces CR, LF and NUL bytes in the input with spaces and stops storing
  after 512 bytes, so overlong `write` or `writef` output is truncated; the
  bounded row sink keeps the formatted row within 1088 bytes. The sinks check
  the buffer capacity before writing, because `LinearBuffer::write` itself
  treats a write past capacity as a defect. The cap is 512 bytes: it holds a
  complete diagnostic message while keeping the fixed workspace within the
  RAM budget. The types and constants are in Section 4.
- Sequence: every call consumes one value from a 32-bit counter, including a
  call with no matching device, one filtered out by every device's level and
  one every matching device refuses. The counter starts at 0 at reset; a call
  stamps its current value and increments it modulo 2^32. The sequence stays
  in `LogEntry`; it is not a column of the CSV row.
- Devices: `log::register_device(device, minimum_level)` registers one line
  device and returns a move-only RAII `DeviceHandle`; destroying or
  move-assigning the handle unregisters at most one slot. Registration runs
  after `log::init()`. Multiple devices may be
  registered at once, up to `LOG_DEVICE_CAPACITY` (4 proposed); a
  registration when the table is full returns an empty handle and registers
  nothing. Registration and handle destruction run in task context under the
  same bounded critical section. The device object must outlive its handle. A
  device receives entries whose severity is at or above its `minimum_level`:
  `debug` receives every level, `error` only errors.
- Device contract: a device provides
  `bool write_line(base::StringView row)` and satisfies `log::Device`. It is
  called in the logging caller's task context under the bounded log critical
  section once for each matching registered device, with one complete row. It
  must return promptly without blocking, allocating, calling `log`,
  registering or destroying a handle, or retaining `row`; it returns true
  when it takes the whole row and false to refuse it. A refusal drops the row
  for that device only; there is no retry, queue, block or partial line. The
  console supplies its own device and decides how to notify its task or send
  the row; `log` exposes no notification hook.
- Writer: `log::write(LogLevel, module, text)` and `log::writef(LogLevel,
  module, format, args...)` take `module` and `text` as `base::StringView`
  and take no `char*` argument; they use the `base` `Writer` and `Formatter`
  facility over the bounded module-private sinks wrapped around the workspace
  `base::LinearBuffer`s, with no bespoke printf subset. Each call runs in
  task context, never allocates and uses the one fixed workspace instead of
  caller stack storage. It runs under one bounded interrupt-mask critical
  section at the priority-2 `BASEPRI` threshold used by the 1-wire bit
  sections: the priority-0 PA15 undervoltage EXTI and priority-1 SysTick stay
  live, while PendSV and the priority-3/4 interrupts wait. Inside that section
  it samples `clock::SteadyClock::now()`, consumes the sequence and scans the
  device table; if no registered device accepts the level, it returns without
  formatting. Otherwise it fills the workspace entry, renders the sanitized,
  truncated message into `entry.text`, formats one complete row into the
  workspace row buffer (the prefix is at most 41 bytes and a fully quoted
  512-byte message is at most 1026 bytes, so the row is at most 1067 bytes),
  then calls `write_line` for every matching registered device in slot order.
  The section is bounded by the 512-byte message, the 1088-byte row and at
  most four prompt device calls, so task switches and the lower-priority
  interrupts wait only for that work. A log call is never made from an ISR,
  the CPU fault routine or the 1 ms paths.
- Line format: one complete CSV data row `time_ms,level,module,message` with
  no column-name row, checksum or CRLF. `time_ms` is the entry's uptime in
  milliseconds, `level` is the lowercase severity token and `module` is the
  source namespace's `LOG_MODULE_NAME` token above; `message` is RFC4180
  quoted when it contains a comma, a double quote or leading or trailing
  whitespace, with embedded double quotes doubled. The row never contains CR
  or LF. The console adds the column-name row, checksum, CRLF and stream
  framing and owns its line buffer; the console review settles those framing
  details.
- What is logged: application modules record significant events, not periodic
  samples. Covered events are system state transitions, fault set and clear,
  undervoltage entry and release, self-test results, per-fan `min_pwm`
  changes, parameter updates, factory steps and reboot requests. Drivers return status
  to their callers; the caller logs. The 100 ms fan loop and the sensor
  cycles write nothing while the state is unchanged. [P]
- Independence: `log` and `error_status` never call each other. A log call
  never adds, replaces or clears an active condition, and updating
  `error_status` never appends a log entry by itself; the module that owns the
  transition calls `log` separately when the event is also logged. [P]
- Reset: the registration table, sequence counter and workspace buffer used
  lengths are volatile; every reset and `reboot` clears the table, clears the
  buffers and restarts the sequence at 0, and the next startup calls
  `log::init()` to reserve the workspace buffers again; nothing is written to
  flash. There is no boot entry; the reset cause is preserved separately in
  `status`. [P]

### 2.18 Error status

- Purpose: own the `errors` command: hold the current active warnings,
  protections and faults it prints and render its response fields and messages.
  It is the only source for `errors`; it keeps no history, timestamps or
  sequence, writes no log entry and is never persisted. Every reset clears it.
  Section 2.17 defines the separate log.
- Command: `errors` takes no argument and no write lock. Its body is a
  `type,level,device,message` column-name row followed by one row per active
  condition in slot order; with no active condition it has only the
  column-name row. `type` is the kind of condition, a stable English token: fan
  reasons `no_fg`, `under_speed`, `early_aging`, `replace`, `unstable` and
  `out_of_range` (a fan row uses the same reason token as
  `fanN_fault_reason`), plus `sensor`, `undervoltage`, `overtemperature`,
  `storage` and `factory_test`. `level` is `warning`, `severe` or
  `protection`; `protection` is used for the protective actions (undervoltage
  cutoff and overtemperature `Full`), which do not light FAULT by themselves.
  `device` names the affected device or subsystem: `power`, `fan1` to `fan5`,
  `sensor_ctrl`, `sensor_env`, `flash`, `ready_led`, `fault_led`, `usart0`,
  `usart1` or `none`. `message` is a short fixed English description chosen
  from the entry. The fields are operator-facing text, not firmware
  identifiers and not a way to locate source code. The command never prints
  history or a cleared condition. The console adds the common header, CSV
  quoting and per-line CRC and sends the framed response. [C]
- Ownership: a module publishes and clears the entries for the conditions it
  owns; `error_status` only stores them and makes no severity, arbitration or
  recovery decision. `fan_control` publishes each channel's active fan fault
  (type equal to its reason token, level `warning` or `severe`, device `fan1`
  to `fan5`). The `controller` publishes each sensor group's `warning` or
  `severe` condition (`sensor`, device `sensor_ctrl` or `sensor_env`), the
  protection-level `undervoltage` and `overtemperature` entries (device
  `power`), and the severe `factory_test` entries for failed factory steps
  (failed item as device; device `none` for a cancellation with no failed
  step). `recorder` publishes its active storage condition (`storage`, device
  `flash`); whether that entry is `warning` or `severe` remains open under
  OI-04. Entering factory mode clears all normal entries before any factory
  step runs. A producer updates `error_status` at the same transition that
  changes its fault or status state and clears the entry when the condition
  ends; when the transition is also logged, the producer calls `log`
  separately in the same task context.
- Relation to `FaultState`: `FaultState` and `SystemStatus` continue to serve
  fault arbitration, `status` and LED indication; `error_status` does not
  replace them and `errors` does not read them directly. Producers update
  `error_status` from the same owned transitions so the two views agree
  without a second decision path in `error_status`.
- Entry: one `ErrorEntry` of `type`, `level` and `device` from Section 4. The
  module owns the mapping from those values to the `ErrorRow` wire fields,
  including the type and device tokens and the fixed English message;
  `error_status::render` returns views into static literals and the table
  stores no text. The pair of type and device identifies one active condition:
  `set` replaces an existing entry for the same pair or fills the first free
  slot, and `clear` removes its row.
- Table: `ERROR_CAPACITY` entries, 16 proposed, 3 bytes each, 48 bytes of
  static RAM. The worst normal case is nine entries (five fan faults, two
  sensor groups, undervoltage and overtemperature) and the worst factory
  failure is eleven entries (five fans, two sensor groups, flash, two LEDs and
  one UART port); 16 covers both. The final capacity follows the RAM budget.
  Entries keep slot order; `snapshot` returns the active entries in that order
  and `set` returns false without changing the table when no free slot exists.
- Calls: `error_status::set(ErrorType, ErrorLevel, ErrorDevice)` and
  `error_status::clear(ErrorType, ErrorDevice)` update the table under a short
  interrupt-disable critical section supplied by `schedule`; `clear_all()`
  clears every entry. `snapshot(ErrorEntry* out, U8 max)` copies the active
  entries in slot order under one critical section and returns the count;
  `render(const ErrorEntry&)` maps one entry to its `ErrorRow` without a
  critical section. The caller formats and writes outside the lock. The
  `console` task owns the snapshot buffer, sized `ERROR_CAPACITY`. Calls run
  in task context only and never allocate; no ISR and no fault routine sets,
  clears, snapshots or renders error status. [P]

---

## 3. State machines

### 3.1 System state

| State | Entry | Exit | Actions |
| --- | --- | --- | --- |
| `Reset` | Power-on, watchdog reset or software reset (including the CPU fault reset of Section 1.4.1) | Startup assembly completes | EN high-Z, PWM high-Z; fans off |
| `SafeInit` | `main` starts | Clock, SysTick, scheduler core, GPIO, LEDs and EXTI initialized | Set EN high and PWM low latches; configure outputs; READY blink |
| `PowerGate` | `SafeInit` done | Gate period passes | Keep fans off; READY blink; wait; no remaining peripheral init; 600 ms proposed for cold start |
| `Init` | Gate passes | Remaining peripherals and parameters loaded | Timers, UART, 1-wire, flash and recorder init; load parameters; console service still disabled |
| `SelfTest` | Tasks started after `Init` | Test passes/warns/fails or aborts | Power-on sequential fan test started by the `control` task; consoles unavailable until done; READY solid or blink as appropriate |
| `Run` | Self-test done | Undervoltage or reset | Normal control; console available; watchdog enabled |
| `Undervoltage` | PA15 low | Release gate passes | Fans off; no new writes; READY blink; FAULT other faults |
| `FaultFull` | Severe fault | Fault recovery | Fans `Full`; FAULT solid; console available |
| `FactoryTest` | `test factory` confirmed from `Run` or `FaultFull` | `reboot`, watchdog reset or undervoltage | Fans off; control disabled; interactive factory sequence driven by `status` polls and the `yes`/`no`/`abort` prompt answers; watchdog fed |

`FaultFull` is a convenience view of `Run` with a severe fault. The system can
still serve consoles and run self-test in this state.

State notes:

- The `fault` task owns the system state machine. The `recorder` supervisor
  reports its gate transitions (`PowerGate`/`Undervoltage`) to it; the PA15
  ISR still cuts the fans directly, before any state update.
- Undervoltage can be entered from any state. The ISR cuts the fans before the
  state machine updates.
- After undervoltage release, the system returns to `PowerGate`; the 600 ms
  release wait satisfies the gate, so it does not wait twice, then `Init` (or a
  reduced re-init) and `SelfTest`. It does not restore the previous speed. [C]
- `FactoryTest` suspends normal control and fault arbitration except
  undervoltage. A failed or canceled factory test after confirmation stays in
  `FactoryTest` with the fans off until `reboot` or reset; `no` at the
  confirmation prompt leaves the prior `Run`/`FaultFull` state unchanged. [P]
- A watchdog reset always starts at `Reset`.

### 3.2 Fan channel state

| State | Meaning | EN | PWM | FG supervision |
| --- | --- | --- | --- | --- |
| `Off` | Channel disabled | High | 0% | None |
| `Zero` | Enabled, zero target | Low | 0% | None |
| `Starting` | Enabled, holding the start floor and waiting for first valid FG | Low | Effective floor, then bottom-layer steps | Startup grace |
| `Running` | Closed-loop speed control | Low | Applied duty from the bottom-layer scheduler | Yes |
| `Full` | Open-loop `Full` target | Low | Bottom-layer scheduler toward 100% | Damage detection only |
| `Damaged` | No FG while commanded | Low | Effective global `Full` through the FG-less 1%-per-second staircase | Damage detection |

Transitions use the effective command after default-full and fault
resolution:

- `Off` -> `Zero`: effective `Percent(0)`.
- `Off` -> `Starting`: effective `Percent(p > 0)` (any positive value, no
  extra threshold) or effective `Full`.
- `Zero` -> `Starting`: effective `Percent(p > 0)` or effective `Full`.
- `Zero` -> `Off`: effective `Off`, or undervoltage.
- `Starting` -> `Zero`: the effective command drops to `Percent(0)` during
  start.
- `Starting` -> `Off`: effective `Off`, or undervoltage.
- `Starting` -> `Running`: valid FG and the target is `Percent`.
- `Starting` -> `Full`: valid FG and the target is `Full`, or the startup
  grace expires with severe `NoFg` (entered through the timed staircase).
- `Running` -> `Zero`: effective `Percent(0)`.
- `Running` -> `Full`: effective `Full`, including fault-forced or
  overtemperature `Full`.
- `Full` -> `Running`: effective `Percent(p > 0)` with bumpless handoff and
  immediate downward changes allowed.
- `Full` -> `Zero`: effective `Percent(0)`.
- `Running`/`Full`/`Zero` -> `Off`: effective `Off`, or undervoltage.
- `Running`/`Full` -> `Damaged`: FG loss while commanded.
- `Damaged` -> `Off`: undervoltage or effective `Off` when no severe
  condition forces `Full`.
- `Damaged` -> `Starting`: self-test after replacement, or a new start
  attempt. The latched fault remains until a successful test of that channel.

A speed request on a channel with no valid detection data resolves to `Full`
and is stored as `Full` until the next setter call; the channel follows the
normal start path into `Full` and is not a `Damaged` fault by itself
(Section 2.7.1).

### 3.3 Sensor cycle state

The sensor cycle, one step at a time, as the two temperature readers advance
it in the `control` task (Section 2.5.1).

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No cycle in flight | The `control` code calls `read()` → `Search` |
| `Search` | `search` on both groups; a stuck-low search or an absent reset marks that group `Severe` | Both groups past the search → `Convert` |
| `Convert` | reset and skip-ROM `Convert T` on each group; each `WriteDone` arms that reader's 750 ms deadline watch | Last `Convert T` written → `Wait` |
| `Wait` | Other events are dispatched; the previous cycle's readings stay published | The later deadline watch callback runs → `Read` |
| `Read` | Per group and used ROM ID: reset, match ROM, scratchpad read, CRC8, at most one immediate retry | All devices done → `Publish` |
| `Publish` | Consensus per group, filter, `ReadingDone` post, status-transition log | → `Idle`; the `controller` module decides the next `read()` (Section 2.9) |

### 3.4 Self-test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No test | The `control` task calls `Tester::test_one()` or `test_all()` |
| `Prepare` | Save latest commands and pre-test faults; select channel set; check undervoltage/overtemperature/severe non-fan aborts | Abort or next fan |
| `Search` | Detach one fan from speed control and clear its fan fault; stop it without waiting for FG coast-down; start at 5% while that channel is unlearned or `max(5, min_pwm[i] - 10)` when learned; search upward through the bottom-layer scheduler (1 point/s while FG is absent, runtime FG-adaptive once present) | FG found, 100% reached or severe |
| `Ramp` | Step to 100% through the bottom-layer scheduler (runtime FG-adaptive with valid FG, 1 percentage point/s fallback) | Stable or timeout |
| `Settle` | Wait for 1 s change <2% `nominal_rpm`, hold 2 s | Measure |
| `Measure` | Validate 100-20000 RPM range, start-only-at-100 and thresholds against `nominal_rpm`; emit `FanTested` and commit that fan's result | Next fan |
| `Restore` | Restore the fan's latest saved command through the bottom layer and reattach speed control | Next fan or done |
| `Done` | Summarize completed rows; apply committed fan faults and per-fan `min_pwm[i]`/`min_pwm_learned[i]` updates; post `TestDone` | Idle |
| `Canceled` | Ctrl-C, overtemperature, severe non-fan fault or undervoltage; completed rows stay committed; emit the in-progress `Canceled` row; restore latest saved commands and pre-test faults; leave in-progress learned values unchanged; post `TestDone` | Idle |

Single-channel and all-channel tests use the same per-fan states, fault rule
and per-fan control-parameter update. An incomplete channel's `min_pwm` and
`min_pwm_learned` are unchanged; completed rows keep their updates. [P]

### 3.5 Command arbitration

The fan control layer receives requests from several sources. The effective
command is selected in this order:

1. Undervoltage: `Off` (hardware path; aborts a running self-test).
2. Overtemperature or severe non-fan fault (sensor group): `Full`; aborts a
   running self-test with a `Canceled` row for the fan in progress while
   completed rows remain committed.
3. Self-test: the tested channel is detached from speed-control logic and has
   its fan fault cleared; the other four channels continue with levels 4 and
   5, including any global `Full` from a severe fan fault or overtemperature
   on another channel. The completed result determines the tested channel's
   new fault and control-parameter adjustment; cancel restores its pre-test
   fault.
4. Fan-related severe fault (no FG, under-speed below 70% of the target, or
   `nominal_rpm` in `Full`, self-test severe/out-of-range): `Full` for all
   five channels, reached through the bottom-layer scheduler. A warning does
   not force `Full`.
5. Normal stored command: `Off` or `Percent(p)`; a channel without valid
   detection data materializes `Percent` requests as `Full` with status
   `DefaultFull` until the next setter call.

`test factory` is a separate mode, not part of this arbitration. It cannot
start while a self-test is running. While active, its fan step uses the
bottom-layer anti-inrush scheduler, suspends temperature control and normal
fan-fault handling, and yields only to undervoltage, Ctrl-C or `reboot`. [P]

If two conditions produce the same fan command, the higher-priority condition
still determines the LED and recovery behavior. The detached test control on
the channel under test is the only case where a higher-priority source does
not drive that channel during the test; undervoltage, overtemperature and
non-fan severe faults still win and abort the test.

### 3.6 Factory test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No factory test | `test factory` |
| `Confirm` | Set `factory_prompt = confirm`; print the question; wait for `yes` or `no` | `no` cancels to `Idle`, `yes` enters `Format`, `abort` cancels to `Idle` |
| `Format` | Format and verify the recorder; no prompt | Led or abort |
| `Led` | READY/FAULT on/off/blink; print the question; wait for `yes` or `no` | Uart or abort |
| `Uart` | Print the fixed string on the other console; ask for confirmation on the control console | Fan test or abort |
| `Fan` | Per-channel EN/PWM/FG sequence | Sensor test or abort |
| `Sensor` | Three devices per bus; CRC and range checks | Summary or abort |
| `Summary` | Set `factory_result`; fans off; control disabled | `reboot` or abort |
| `Aborted` | `abort`, Ctrl-C, `reboot` or undervoltage; fans off; `factory_result = canceled` | `reboot` or reset; undervoltage release also leaves factory mode |

The format step leaves the recorder empty, and no factory step writes a
parameter record. [P]

---

## 4. Interfaces and data structures

These are design-level definitions. Names and layout are not final until the
implementation review.

```cpp
namespace base
{

/**
 * @brief A distinct byte type, the `std::byte` equivalent; bitwise and
 * shift operations only.
 */
enum class Byte : unsigned char
{
};

constexpr Byte operator|(Byte lhs, Byte rhs) noexcept;
constexpr Byte operator&(Byte lhs, Byte rhs) noexcept;
constexpr Byte operator^(Byte lhs, Byte rhs) noexcept;
constexpr Byte operator~(Byte value) noexcept;
constexpr Byte operator<<(Byte value, U32 shift) noexcept;
constexpr Byte operator>>(Byte value, U32 shift) noexcept;
constexpr Byte& operator|=(Byte& lhs, Byte rhs) noexcept;
constexpr Byte& operator&=(Byte& lhs, Byte rhs) noexcept;
constexpr Byte& operator^=(Byte& lhs, Byte rhs) noexcept;
constexpr Byte& operator<<=(Byte& value, U32 shift) noexcept;
constexpr Byte& operator>>=(Byte& value, U32 shift) noexcept;

template <typename To>
constexpr To to_integer(Byte value) noexcept;

using Size = UintPtr; ///< Bytes or elements; a plain alias like `size_t`.

/**
 * @brief The outcome of an operation that fails with a typed reason.
 *
 * The held payload is copied or moved with the result, and a reference
 * payload is stored as a pointer through a partial specialization, so a
 * reference result still copies, moves and assigns.
 */
template <typename T, typename E>
class Result
{
public:
    Result(const Result& other) noexcept;
    Result(Result&& other) noexcept;
    Result& operator=(const Result& other) noexcept;
    Result& operator=(Result&& other) noexcept;
    ~Result() noexcept;

    constexpr bool has_value() const noexcept;
    constexpr T& value() noexcept;
    constexpr const T& value() const noexcept;
    constexpr E error() const noexcept;
};

/**
 * @brief A non-owning view of a contiguous range; constness comes from
 * `T`.
 */
template <typename T>
class Span
{
public:
    constexpr Span() noexcept;
    constexpr Span(T* data, Size size) noexcept;
    constexpr T* data() const noexcept;
    constexpr Size size() const noexcept;
    constexpr bool empty() const noexcept;
    constexpr T& operator[](U32 index) const noexcept;
};

/**
 * @brief A non-owning view of `char` text.
 */
class StringView
{
public:
    constexpr StringView() noexcept;
    constexpr StringView(const char* data, U32 size) noexcept;
    /**
     * @brief Views a string literal without its terminating null.
     */
    template <U32 Size>
    constexpr StringView(const char (&text)[Size]) noexcept;

    constexpr const char* data() const noexcept;
    constexpr U32 size() const noexcept;
    constexpr bool empty() const noexcept;
    constexpr char operator[](U32 index) const noexcept;
    /**
     * @brief Returns a subview starting at `offset`.
     *
     * @note `offset + count` stays inside the view.
     */
    constexpr StringView substr(U32 offset, U32 count) const noexcept;
    constexpr bool operator==(StringView other) const noexcept;
};

/**
 * @brief An owning linear byte buffer with a capacity and a used length.
 */
class LinearBuffer
{
public:
    LinearBuffer() noexcept;
    explicit LinearBuffer(U32 buffer_size) noexcept;
    LinearBuffer(const LinearBuffer& other) noexcept;
    LinearBuffer(LinearBuffer&& other) noexcept;
    ~LinearBuffer() noexcept;
    LinearBuffer& operator=(const LinearBuffer& other) noexcept;
    LinearBuffer& operator=(LinearBuffer&& other) noexcept;

    void resize_buffer(U32 buffer_size, bool copy) noexcept;
    void resize_data(U32 data_size) noexcept;

    void write(Byte value) noexcept;
    void write(Span<const Byte> bytes) noexcept;

    Byte* data() noexcept;
    const Byte* data() const noexcept;
    U32 buffer_size() const noexcept;
    U32 data_size() const noexcept;
    bool empty() const noexcept;

    operator Span<Byte>() noexcept;
    operator Span<const Byte>() const noexcept;
};

/**
 * @brief Owns `char` text over a `LinearBuffer`; the capacity is fixed per
 * allocation.
 */
class String
{
public:
    String() noexcept;
    explicit String(U32 capacity) noexcept;
    explicit String(StringView text) noexcept;
    String(const String& other) noexcept;
    String(String&& other) noexcept;
    ~String() noexcept;
    String& operator=(const String& other) noexcept;
    String& operator=(String&& other) noexcept;
    String& operator=(StringView text) noexcept;

    void resize_buffer(U32 capacity, bool copy) noexcept;
    void clear() noexcept;

    void append(char value) noexcept;
    void append(StringView text) noexcept;

    const char* data() const noexcept;
    U32 size() const noexcept;
    U32 capacity() const noexcept;
    bool empty() const noexcept;

    StringView view() const noexcept;
};

/**
 * @brief An owning wrap-around byte ring; one writer and one reader
 * context.
 */
class RingBuffer
{
public:
    RingBuffer() noexcept;
    explicit RingBuffer(U32 buffer_size) noexcept;
    RingBuffer(RingBuffer&& other) noexcept;
    ~RingBuffer() noexcept;
    RingBuffer& operator=(RingBuffer&& other) noexcept;

    void clear() noexcept;

    U32 capacity() const noexcept;
    U32 used() const noexcept;
    U32 free() const noexcept;

    void write(Byte value) noexcept;
    void write(Span<const Byte> bytes) noexcept;
    U32 read(Span<Byte> out) noexcept;
};

/**
 * @brief The compile-time-checked C++20 format string; string literals
 * only.
 */
template <typename... Args>
class FormatString
{
public:
    template <U32 Size>
    consteval FormatString(const char (&text)[Size]) noexcept;
    constexpr const char* data() const noexcept;
    constexpr U32 size() const noexcept;
};

/**
 * @brief The specifier parser and renderer of one supported type.
 *
 * The primary is declared only. Each specialization provides
 * `constexpr void parse(Span<const char> spec)` and
 * `template <typename Sink> void write(Sink& out, const T& value) const`.
 */
template <typename T>
struct Formatter;

/**
 * @brief A text sink over a byte backend with `write(Byte)` and
 * `write(Span<const Byte>)`.
 */
template <typename Backend>
class Writer
{
public:
    /**
     * @brief Creates the sink over one backend.
     *
     * @param[in] backend Storage that receives the bytes.
     * @param[in] checksum_enabled Track the CRC-32 of every byte written.
     */
    explicit Writer(Backend& backend, bool checksum_enabled = false) noexcept;

    /**
     * @brief Reports the tracking state.
     *
     * @return True when CRC-32 tracking is on.
     */
    bool checksum_enabled() const noexcept;
    /**
     * @brief Turns CRC-32 tracking on or off.
     *
     * @note Set before the first byte; the accumulator is not recomputed.
     *
     * @param[in] enabled Track or stop tracking.
     */
    void set_checksum_enabled(bool enabled) noexcept;

    void write(Byte value) noexcept;
    void write(Span<const Byte> bytes) noexcept;

    template <typename... Args>
    void format(FormatString<typename TypeIdentity<Args>::Type...> fmt,
                Args&&... args) noexcept;

    /**
     * @brief Appends the checksum suffix.
     *
     * @note Appends `#` and the eight uppercase hex digits of the CRC-32
     * over the bytes written so far; the suffix is not covered; does
     * nothing when tracking is off.
     */
    void append_checksum() noexcept;
};

/**
 * @brief Whether a callable accepts one argument list.
 */
template <typename F, typename... Args>
concept CallableWith = requires(F& callable, Args... args) {
    callable(static_cast<Args&&>(args)...);
};

/**
 * @brief Whether an event argument pack fits one stored event value.
 */
template <typename... Args>
concept EventArguments =
    (IsTriviallyCopyable<Args> && ...) &&
    (sizeof(Args) + ... + 0) <= 8;

/**
 * @brief A move-only type-erased functor callable with `Args...`.
 *
 * Holds one allocator block containing the stored callable and its invoke
 * thunk (Section 1.3.1). Copying is deleted. Moving transfers the block and
 * leaves the source empty; calling an empty callback does nothing.
 */
template <typename... Args>
    requires EventArguments<Args...>
class EventCallback
{
public:
    /**
     * @brief Creates an empty callback.
     */
    EventCallback() noexcept;

    /**
     * @brief Copying is deleted because the stored callable is owned once.
     */
    EventCallback(const EventCallback&) = delete;

    /**
     * @brief Copy assignment is deleted because the stored callable is owned
     * once.
     */
    EventCallback& operator=(const EventCallback&) = delete;

    /**
     * @brief Transfers the stored callable and leaves the source empty.
     *
     * @param[in, out] other Callback to move from.
     */
    EventCallback(EventCallback&& other) noexcept;

    /**
     * @brief Releases any stored callable and takes the source's callable.
     *
     * @param[in, out] other Callback to move from; left empty.
     *
     * @return A reference to this callback.
     */
    EventCallback& operator=(EventCallback&& other) noexcept;

    /**
     * @brief Releases the stored callable.
     */
    ~EventCallback() noexcept;

    /**
     * @brief Stores a callable compatible with `Args...`.
     *
     * @note Allocates one allocator block.
     *
     * @param[in] callable Functor to store.
     */
    template <typename F>
        requires CallableWith<RemoveCvref<F>, Args...>
    explicit EventCallback(F&& callable) noexcept;

    /**
     * @brief Invokes the stored callable; does nothing when empty.
     *
     * @note Runs in the owning task's dispatch context with the watcher lock
     * released; must not block (Section 1.3.1).
     *
     * @param[in] args Arguments reconstructed from the event value.
     */
    void operator()(Args... args) noexcept;

    /**
     * @brief Reports whether a callable is stored.
     *
     * @return True when the callback is not empty.
     */
    explicit operator bool() const noexcept;
};

/**
 * @brief Maps one event value to the callback type it delivers.
 *
 * The primary maps an event without data to `EventCallback<>`; a service
 * specializes it once per value that carries data to name the callback alias
 * it declares beside the event (Section 1.3.1).
 */
template <auto Event>
    requires IsEnum<decltype(Event)>
struct EventCallbackRegister
{
    using type = EventCallback<>; ///< Nullary callback for events without data.
};

/**
 * @brief Whether a callable matches the callback registered for an event.
 *
 * Holds when the registered `EventCallback` type can be constructed from `F`,
 * which its constrained constructor accepts exactly when `F` satisfies
 * `CallableWith` for the event's argument pack.
 */
template <auto Event, typename F>
concept MatchesEventCallback =
    IsEnum<decltype(Event)> &&
    requires(F&& callable) {
        static_cast<typename EventCallbackRegister<Event>::type>(
            static_cast<F&&>(callable));
    };

} // namespace base

namespace base::chrono
{

/**
 * @brief One tick of a `Duration` equals `Num/Den` seconds.
 */
template <S64 Num, S64 Den>
struct Ratio
{
    static constexpr S64 NUM = Num;
    static constexpr S64 DEN = Den;
};

using Second = Ratio<1, 1>;       ///< A tick of one second.
using Milli  = Ratio<1, 1000>;    ///< A tick of one millisecond.
using Micro  = Ratio<1, 1000000>; ///< A tick of one microsecond.

/**
 * @brief A count of ticks with the tick length in the type.
 */
template <typename Rep, typename Period>
class Duration
{
public:
    constexpr Duration() = default;
    constexpr explicit Duration(Rep count);
    constexpr Rep count() const;
};

/**
 * @brief An instant on a clock whose ticks are `Duration`.
 */
template <typename Duration>
class TimePoint
{
public:
    constexpr TimePoint() = default;
    constexpr explicit TimePoint(Duration since_epoch);
    constexpr Duration time_since_epoch() const;
};

using Seconds      = Duration<S64, Second>; ///< A count of seconds.
using Milliseconds = Duration<S64, Milli>;  ///< A count of milliseconds.
using Microseconds = Duration<S64, Micro>;  ///< A count of microseconds.

template <typename To, typename Rep, typename Period>
constexpr To duration_cast(Duration<Rep, Period> from);

} // namespace base::chrono

namespace clock
{

/**
 * @brief The firmware's monotonic millisecond clock.
 */
class SteadyClock
{
public:
    using Duration  = base::chrono::Milliseconds;        ///< The tick length.
    using TimePoint = base::chrono::TimePoint<Duration>; ///< The instant type.

    static TimePoint now() noexcept;
};

} // namespace clock

/**
 * @brief Requested fan operating mode.
 */
enum class FanMode : U8
{
    Off,     ///< Channel disabled: EN high, PWM 0.
    Percent, ///< Closed-loop speed percentage of `max_rpm`.
    Full,    ///< 100% PWM open loop, bypassing the speed loop.
};

/**
 * @brief One normalized fan mode request.
 *
 * @note `percent` is 0 for `Off`, 100 for `Full` and 0-100 for `Percent`;
 * every command stored or returned by `fan_control` is normalized.
 */
struct FanCommand
{
    FanMode mode;    ///< Requested operating mode.
    U8      percent; ///< 0-100 percent; meaningful only for `Percent`.
};

/**
 * @brief Severity of one fault source.
 */
enum class FaultLevel : U8
{
    None,
    Warning,
    Severe,
};

/**
 * @brief Reason attached to one channel's fan fault.
 */
enum class FanFaultReason : U8
{
    None,       ///< No active fault.
    NoFg,       ///< No tach feedback while the channel is commanded to run.
    UnderSpeed, ///< Running fan is below its target speed.
    EarlyAging, ///< Self-test early-aging warning.
    Replace,    ///< Self-test degradation or replacement warning/fault.
    Unstable,   ///< Self-test speed did not stabilize.
    OutOfRange, ///< Full-speed RPM outside the valid 100-20000 RPM range.
};

/**
 * @brief Level and reason of one channel's fan fault.
 */
struct FanFault
{
    FaultLevel     level;  ///< `None`, `Warning` or `Severe`.
    FanFaultReason reason; ///< Cause; `None` when no fault is active.
};

/**
 * @brief Consensus status of one sensor group.
 */
enum class SensorGroupStatus : U8
{
    Ok,
    Warning,
    Severe,
};

/**
 * @brief Console reading of one sensor group.
 */
struct SensorGroupReading
{
    SensorGroupStatus status;      ///< Status of the last completed cycle.
    S16               average;     ///< 1/16 degC; valid when `has_value`.
    U8                valid_count; ///< Devices with a valid reading, 0 to 3.
    U8                total_count; ///< Enumerated devices, 0 to 8.
    bool              has_value;   ///< The last cycle published a value.
};

/**
 * @brief Snapshot of one fan channel.
 */
struct FanTelemetry
{
    FanCommand command;     ///< Effective normalized command.
    U16        rpm;         ///< Measured speed, RPM.
    U8         pwm_percent; ///< Applied duty, 0-100 percent.
    bool       enabled;     ///< Channel is enabled.
    bool       fg_valid;    ///< The latest FG measurement is valid.
    FanFault   fault;       ///< Fan fault level and reason.
};

/**
 * @brief The console a command arrived on.
 */
enum class ConsolePort : U8
{
    Usart0,
    Usart1,
};

/**
 * @brief Kind of self-test.
 */
enum class TestKind : U8
{
    None,
    PowerOn,
    Fan,
};

/**
 * @brief Step of the self-test sequence.
 */
enum class TestState : U8
{
    Idle,
    Prepare,
    Search,
    Ramp,
    Settle,
    Measure,
    Restore,
    Done,
    Canceled,
};

/**
 * @brief Step of the factory test.
 */
enum class FactoryStep : U8
{
    Idle,
    Confirm,
    Format,
    Led,
    Uart,
    Fan,
    Sensor,
    Summary,
    Aborted,
};

/**
 * @brief Question the factory sequence waits on.
 */
enum class FactoryPrompt : U8
{
    None,
    Confirm,
    ReadyLed,
    FaultLed,
    Uart0,
    Uart1,
};

/**
 * @brief Outcome of the factory test.
 */
enum class FactoryResult : U8
{
    None,
    Pass,
    Fail,
    Canceled,
};

/**
 * @brief Mode of one panel LED test.
 */
enum class LedTestMode : U8
{
    Auto,
    On,
    Off,
    Blink,
};

/**
 * @brief Why the MCU last reset.
 */
enum class ResetCause : U8
{
    PowerOn,
    Software,
    Watchdog,
    Fault,
    Other,
};

/**
 * @brief Reset cause and fault registers captured at boot.
 */
struct ResetInfo
{
    ResetCause cause;
    U32        cfsr; ///< Meaningful only for `Fault`.
    U32        hfsr;
    U32        pc;
};

inline constexpr U32 LOG_TEXT_CAPACITY   = 512;  ///< Message buffer capacity, bytes.
inline constexpr U32 LOG_LINE_CAPACITY   = 1088; ///< Formatted row buffer capacity, bytes.
inline constexpr U32 LOG_DEVICE_CAPACITY = 4;    ///< Registered line-device slots.

/**
 * @brief Severity of one log entry.
 */
enum class LogLevel : U8
{
    Error,   ///< Severe fault or protective action.
    Warning, ///< Degraded condition that still runs.
    Info,    ///< State transition, result or request.
    Debug,   ///< Development detail.
};

/**
 * @brief One transient log record.
 *
 * @note The message is one line of at most `LOG_TEXT_CAPACITY` bytes in a
 * `base::LinearBuffer` with capacity `LOG_TEXT_CAPACITY` and a used length;
 * no terminator is stored. The record lives in the module's fixed workspace,
 * whose buffer is reserved by `log::init()`, and is not retained after the
 * call returns.
 */
struct LogEntry
{
    clock::SteadyClock::TimePoint time;     ///< Uptime, milliseconds.
    U32                           sequence; ///< 32-bit call counter; wraps.
    LogLevel                      level;    ///< Entry severity.
    base::StringView              module;   ///< Source namespace's module token.
    base::LinearBuffer            text;     ///< Message bytes, capacity LOG_TEXT_CAPACITY.
};

namespace log
{

/**
 * @brief Reserves the fixed log workspace buffers once at startup.
 *
 * @note Startup only, in task context before any log call or device
 * registration; allocates `LOG_TEXT_CAPACITY` and `LOG_LINE_CAPACITY` bytes
 * once. The buffer capacities never change afterwards, so no log call
 * allocates.
 */
void init() noexcept;

/**
 * @brief A line device that accepts complete formatted rows.
 *
 * @note `write_line` is called in the logging caller's task context under the
 * log critical section, with task switches and lower-priority interrupts
 * masked; PA15 and SysTick stay live. It receives one complete row and must
 * return promptly without blocking, allocating, calling `log`, changing a
 * registration or retaining `row`; false refuses the row for this device only
 * (Section 2.17).
 *
 * @tparam T Candidate device type.
 */
template <typename T>
concept Device = requires(T& device, base::StringView row) {
    static_cast<bool>(device.write_line(row));
};

/**
 * @brief RAII handle owning one device registration.
 */
class DeviceHandle
{
public:
    /**
     * @brief Creates an empty handle that owns no registration.
     */
    DeviceHandle() noexcept;

    /**
     * @brief Copying is deleted because one registration has one owner.
     */
    DeviceHandle(const DeviceHandle&) = delete;

    /**
     * @brief Copy assignment is deleted because one registration has one
     * owner.
     */
    DeviceHandle& operator=(const DeviceHandle&) = delete;

    /**
     * @brief Transfers the registration and leaves the source empty.
     *
     * @param[in, out] other Handle to move from.
     */
    DeviceHandle(DeviceHandle&& other) noexcept;

    /**
     * @brief Unregisters this slot, then takes the source's slot.
     *
     * @note Task context only.
     *
     * @param[in, out] other Handle to move from; left empty.
     *
     * @return A reference to this handle.
     */
    DeviceHandle& operator=(DeviceHandle&& other) noexcept;

    /**
     * @brief Unregisters the device if this handle still owns a slot.
     *
     * @note Task context only.
     */
    ~DeviceHandle() noexcept;

    /**
     * @brief Reports whether this handle owns a registration.
     *
     * @return True while a slot is registered; false when empty or moved
     * from.
     */
    bool registered() const noexcept;
};

/**
 * @brief Registers a line device for live rows.
 *
 * @note Task context only; the device must outlive the returned handle.
 * When `LOG_DEVICE_CAPACITY` slots are occupied, returns an empty handle
 * and registers nothing.
 *
 * @tparam T Device type satisfying `Device`.
 * @param[in, out] device Device called with each matching complete row.
 * @param[in] minimum_level Lowest severity received, inclusive.
 * @return Move-only handle that unregisters the device on destruction.
 */
template <Device T>
DeviceHandle register_device(T& device, LogLevel minimum_level) noexcept;

/**
 * @brief Submits one diagnostic line at the given level and module.
 *
 * @note Task context only; never called from an ISR, the CPU fault routine
 * or the 1 ms paths, and only after `log::init()`. Never allocates or blocks.
 * Uses the fixed module workspace and one bounded critical section
 * (Section 2.17). Every call consumes one sequence value even when no device
 * receives the row. CR, LF and NUL in the message become spaces; output
 * longer than `LOG_TEXT_CAPACITY` bytes is truncated. `module` must remain
 * valid for the call and is normally the caller namespace's
 * `LOG_MODULE_NAME`.
 *
 * @param[in] level Severity of the entry.
 * @param[in] module Source namespace's module token.
 * @param[in] text Single-line message.
 */
void write(LogLevel level, base::StringView module,
           base::StringView text) noexcept;

/**
 * @brief Formats one message with `base` formatting and submits it.
 *
 * @note Same context, delivery and truncation rules as `write`.
 *
 * @tparam Args Argument types accepted by the format string.
 * @param[in] level Severity of the entry.
 * @param[in] module Source namespace's module token.
 * @param[in] format Compile-time-checked `base::FormatString`.
 * @param[in] args Arguments formatted into the message.
 */
template <typename... Args>
void writef(LogLevel level, base::StringView module,
            base::FormatString<typename base::TypeIdentity<Args>::Type...>
                format,
            Args&&... args) noexcept;

} // namespace log

/**
 * @brief Severity or protective action of one active condition.
 */
enum class ErrorLevel : U8
{
    Warning,    ///< Degraded condition that still runs.
    Severe,     ///< Fault that forces `Full`.
    Protection, ///< Protective action that does not light FAULT by itself.
};

/**
 * @brief Kind of one active condition reported by `errors`.
 */
enum class ErrorType : U8
{
    NoFg,            ///< Fan has no tach feedback.
    UnderSpeed,      ///< Running fan is below its target speed.
    EarlyAging,      ///< Self-test early-aging warning.
    Replace,         ///< Self-test degradation or replacement warning/fault.
    Unstable,        ///< Self-test speed did not stabilize.
    OutOfRange,      ///< Full-speed RPM outside 100-20000 RPM.
    Sensor,          ///< Sensor group warning or severe condition.
    Undervoltage,    ///< 24 V input below the low-voltage threshold.
    Overtemperature, ///< Temperature at or above the overheat threshold.
    Storage,         ///< Recorder storage condition.
    FactoryTest,     ///< Failed or canceled factory test or step.
};

/**
 * @brief Device or subsystem named by one active condition.
 */
enum class ErrorDevice : U8
{
    None,       ///< No single device, for example a canceled factory test.
    Power,      ///< 24 V input or thermal protection.
    Fan1,       ///< Fan channel 1.
    Fan2,       ///< Fan channel 2.
    Fan3,       ///< Fan channel 3.
    Fan4,       ///< Fan channel 4.
    Fan5,       ///< Fan channel 5.
    SensorCtrl, ///< Control-temperature sensor group.
    SensorEnv,  ///< Ambient-temperature sensor group.
    Flash,      ///< Internal flash recorder.
    ReadyLed,   ///< Front-panel READY LED.
    FaultLed,   ///< Front-panel FAULT LED.
    Usart0,     ///< USART0 console port.
    Usart1,     ///< USART1 console port.
};

/**
 * @brief One active condition held by `error_status`.
 *
 * @note The pair of `type` and `device` identifies one entry.
 */
struct ErrorEntry
{
    ErrorType   type;   ///< Kind of condition.
    ErrorLevel  level;  ///< Severity or protective action.
    ErrorDevice device; ///< Affected device or subsystem.
};

/**
 * @brief Wire fields of one `errors` row.
 *
 * @note All views refer to static literals owned by `error_status`.
 */
struct ErrorRow
{
    base::StringView type;    ///< Condition type token.
    base::StringView level;   ///< `warning`, `severe` or `protection`.
    base::StringView device;  ///< Device or subsystem token.
    base::StringView message; ///< Short fixed English description.
};

/**
 * @brief The persisted tunable parameters.
 */
struct Parameters
{
    U16  nominal_rpm;       ///< Nameplate speed, RPM, 500-20000.
    U16  max_rpm;           ///< Maximum closed-loop speed, RPM, 500-20000.
    U8   min_speed_percent; ///< Minimum running target speed, 0-100 percent of
                            ///< max_rpm.
    S16  target_temp;       ///< 1/16 degC.
    S16  stop_temp;         ///< 1/16 degC.
    S16  overheat_temp;     ///< 1/16 degC.
    U8   min_pwm[5];         ///< Per-channel learned floor, 0-100 percent.
    bool min_pwm_learned[5]; ///< Whether that channel's floor is learned.
};

/**
 * @brief Current fault state of every source.
 */
struct FaultState
{
    FaultLevel sensor_ctrl;
    FaultLevel sensor_env;
    FanFault   fan[5]; ///< Per-channel; the aggregate level is the maximum.
    FaultLevel factory_test;
    bool       over_temperature;
    bool       undervoltage;
};

/**
 * @brief Published system snapshot.
 */
struct SystemStatus
{
    SensorGroupReading            ctrl;
    SensorGroupReading            env;
    FanTelemetry                  fans[5];
    Parameters                    parameters;
    FaultState                    faults;
    TestKind                      test_kind;
    TestState                     test_state;
    U8                            test_current_fan; ///< 0 = none, else 1-5.
    FactoryStep                   factory_step;
    FactoryPrompt                 factory_prompt;
    FactoryResult                 factory_result;
    LedTestMode                   led_ready_test;
    LedTestMode                   led_fault_test;
    bool                          test_active;
    bool                          factory_mode;
    bool                          staged;
    clock::SteadyClock::TimePoint uptime;
};

/**
 * @brief RAM usage counters.
 */
struct RamStats
{
    U32 used;
    U32 total;
    U32 static_size;
    U32 heap_used;
    U32 heap_total;
    U32 stack_peak;
};

namespace fan_control
{

inline constexpr base::StringView LOG_MODULE_NAME =
    "fan_control"; ///< Log module token.

/**
 * @brief Outcome class of one tested fan.
 */
enum class TestResult : U8
{
    Pass,     ///< Healthy fan.
    Warning,  ///< Fan runs but is aging or degraded.
    Severe,   ///< Fan damaged or unable to run.
    Canceled, ///< Test stopped before this fan's result was committed.
};

/**
 * @brief Detail token accompanying one test result.
 */
enum class TestDetail : U8
{
    Ok,           ///< Healthy result.
    EarlyAging,   ///< 90% to below 95% of `nominal_rpm`.
    Replace,      ///< 70% to below 90%, or severe below 70% or start only at 100%.
    NoFg,         ///< No tach feedback appeared during the search.
    Unstable,     ///< Speed did not settle within the test limit.
    Undervoltage, ///< The test was aborted by undervoltage.
    Canceled,     ///< The test was canceled or aborted by another protection.
    OutOfRange,   ///< Full-speed RPM outside 100-20000 RPM.
};

/**
 * @brief Events posted by the tester.
 */
enum class Event : U16
{
    FanTested, ///< One fan's result row is ready.
    TestDone,  ///< All rows are posted and the test has restored the outputs.
};

/**
 * @brief Called when one fan's test step commits a result.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). A canceled or aborted fan reports
 * `rpm` 0 and the `start_pwm` found so far or 0.
 *
 * @param[in] fan Fan number, 1 to 5.
 * @param[in] result Outcome class of the fan.
 * @param[in] detail Detail of the outcome.
 * @param[in] rpm Stable measured speed, or 0 when none was obtained.
 * @param[in] start_pwm First PWM duty that produced stable FG, or 0 when none.
 */
using FanTestedCallback =
    base::EventCallback<U8, TestResult, TestDetail, U16, U8>;

/**
 * @brief Called when the whole test sequence has finished.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). Posted after the last
 * `FanTested` and after the tested channel's saved command has been restored
 * or committed; `busy()` is false once it is posted.
 */
using TestDoneCallback = base::EventCallback<>;

/**
 * @brief Per-channel outcome of a global setter call.
 */
enum class FanSetStatus : U8
{
    Applied,     ///< The requested command took effect.
    DefaultFull, ///< No detection data: a speed request was replaced by `Full`.
    FaultFull,   ///< A severe fan fault forces `Full` over the request.
    Off,         ///< A stop request took effect.
};

/**
 * @brief Effective command and outcome for one channel.
 */
struct FanSetResult
{
    FanCommand   command; ///< Effective normalized command.
    FanSetStatus status;  ///< Why that command resulted.
};

/**
 * @brief Effective command and outcome for all five channels.
 */
struct FanSetResults
{
    FanSetResult fan[board::FAN_COUNT]; ///< One result per fan, F1 to F5.
};

/**
 * @brief Service interface for asynchronous fan self-testing.
 *
 * @note Created by `init()` and handed to the controller through
 * `get_tester()`; calls come from the `control` task, events are posted from
 * the `fan` task. The last release retires the fan task and cuts the fans
 * (Sections 1.5 and 1.7).
 */
class Tester : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the service object.
     *
     * @note Only `init()` calls it; consumers receive a copy through
     * `get_tester()`.
     */
    Tester() noexcept;

    /**
     * @brief Releases the caller's reference.
     *
     * @note The last release posts the provider's `Released` event.
     */
    ~Tester() noexcept;

    /**
     * @brief Starts an asynchronous test of one fan.
     *
     * @note Returns immediately; completion arrives as `FanTested` and then
     * `TestDone` on `*this`. The caller must keep the tester alive and
     * dispatch until `TestDone`.
     *
     * @param[in] fan Fan number, 1 to 5.
     *
     * @return False when a test is already active or `fan` is out of range.
     */
    bool test_one(U8 fan) noexcept;

    /**
     * @brief Starts an asynchronous test of all five fans.
     *
     * @note Returns immediately; five `FanTested` rows arrive in fan order,
     * then `TestDone`.
     *
     * @return False when a test is already active.
     */
    bool test_all() noexcept;

    /**
     * @brief Requests cancellation of the active test.
     *
     * @note The fan in progress reports a `Canceled` row with `rpm` 0, the
     * saved commands are restored (Section 2.8.4), and `TestDone` follows.
     *
     * @return False when no test is active or cancellation is already pending.
     */
    bool cancel() noexcept;

    /**
     * @brief Reports whether a test sequence is active.
     *
     * @return True from an accepted `test_one`/`test_all` until `TestDone` is
     * posted.
     */
    bool busy() const noexcept;
};

/**
 * @brief Replaces the parameter values used by the fan layer.
 *
 * @note Controller context when the active set changes at boot, on a
 * successful `update` or on factory defaults; not called for learned updates
 * the fan layer makes itself. The copy is replaced atomically under a short
 * critical section and takes effect on the next fan task step.
 *
 * @param[in] parameters Validated current parameter set; the fan layer keeps
 * `nominal_rpm`, `max_rpm`, and the per-channel `min_pwm` and
 * `min_pwm_learned`.
 */
void set_parameters(const Parameters& parameters) noexcept;

/**
 * @brief Stops all fans.
 *
 * @note Updates all five stored commands and wakes the `fan` task.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_stop() noexcept;

/**
 * @brief Requests the same closed-loop speed on all fans.
 *
 * @note Values above 100 are clamped to 100. Updates all five stored
 * commands and wakes the `fan` task.
 *
 * @param[in] percent Target percentage of `max_rpm`, 0 to 100 after clamping.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_speed(U8 percent) noexcept;

/**
 * @brief Requests 100% PWM on all fans.
 *
 * @note Updates all five stored commands and wakes the `fan` task.
 *
 * @return Per-channel results for the new stored commands.
 */
FanSetResults set_full() noexcept;

/**
 * @brief Returns the tester interface.
 *
 * @note Task context only; `init()` has created it.
 *
 * @return A copy of the tester interface.
 */
base::SharedPtr<Tester> get_tester() noexcept;

/**
 * @brief Initializes the fan channels and creates the tester.
 *
 * @note Init phase only; opens EN, PWM handover and FG resources, registers
 * the fan task and the FG edge interrupts.
 */
void init() noexcept;

} // namespace fan_control

/**
 * @brief Maps `fan_control::Event::FanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FanTested>
{
    using type = fan_control::FanTestedCallback; ///< Fan result callback.
};
```

`base::chrono` is the firmware's only time facility and is not `<chrono>`.
`Duration<Rep, Period>` is the generic duration: a `Rep` count of ticks,
with the tick length carried by the `Period` tag, a `Ratio<Num, Den>` in
seconds; the `Seconds`, `Milliseconds` and `Microseconds` aliases are
`Duration<S64, ...>` specializations, so a value carries its unit and a
bare count is never taken for a time. Durations of the same specialization
support addition, subtraction, negation, scalar multiplication and
division, comparison, and the compound forms; `duration_cast<To>(from)`
converts between units only when the scale is an exact integer, so
`Seconds` to `Milliseconds` and `Milliseconds` to `Microseconds` compile
and a lossy conversion such as `Microseconds` to `Milliseconds` does not,
and no wait can silently truncate. The scaling multiplies the count and
requires the product to fit the signed 64-bit representation; the firmware
converts short intervals only, never an uptime. The microsecond aliases
serve the `one_wire` bit delays and the `fan_control` period and RPM
arithmetic; the scheduler, the watcher bounds and the published timestamps
use the steady clock's millisecond `Duration` and `TimePoint`.

`TimePoint<Duration>` is the generic instant: a `Duration` since the epoch,
with addition and subtraction of a duration, the difference of two points
as a duration, and comparison. Point arithmetic is computed modulo 2^64 on
the signed 64-bit count, and a point comparison is the wrapped-difference
test, so ordering stays correct across the counter wrap for instants less
than 2^63 ticks apart; for the steady clock's millisecond point that is
about 3 x 10^8 years (Sections 1.3.2 and 2.1). `clock::SteadyClock`
publishes `now()` and aliases the specializations as
`Duration = Milliseconds` and `TimePoint = TimePoint<Duration>`; it is the
only clock and the only time source. `TimePoint` is tagged by its duration
type rather than by a clock template parameter: a clock parameter would
drag the clock identity into `base`, whose watcher must carry a deadline
without naming any clock. The millisecond specialization is exactly
`clock::SteadyClock::TimePoint`, because both name the same type.

`base::Span<T>` is a non-owning pointer-and-`Size` view; `T` carries the
constness (`Byte` or `const Byte`), so one template serves both.

`base::Result<T, E>` carries one of the two typed alternatives and exposes
them through `has_value`, `value` and `error`. Copy construction and
assignment copy the held alternative; move construction and assignment move
it and leave the source in a moved-from state, as the payload type itself
defines. A payload may be a reference: the primary template would hold a
reference member and lose assignment, so an internal partial specialization
stores a reference payload as a pointer; `Result<T&, E>` and
`Result<T, E&>` keep the same public interface, stay copyable, movable and
assignable, and `value()` returns the reference, with a copy of the result
referring to the same object. Construction from the payloads and the
behavior of reading the alternative that is not held are settled at the
implementation review.

`base::StringView` is the non-owning text view: a `const char*` and a `U32`
length over text the view does not own, with the element type fixed at
`char`, so a byte view and a text view cannot be confused. The default view
is empty and may hold a null pointer, which is never dereferenced; the
literal constructor views a string literal without its terminating null, so
a constant needs no hand-written length. `data`, `size`, `empty` and
`operator[]` read the text, `substr` returns the sub-view and requires
`offset + count <= size()`, and `operator==` compares size and bytes, so a
command or keyword comparison does not depend on a terminator. `StringView`
never allocates and never writes.

`base::LinearBuffer` owns one linear byte range with two sizes: `buffer_size`
is the capacity and `data_size` the used length, and `data_size <=
buffer_size` always holds. Storage comes from the `base` allocator;
exhaustion is a defect rather than a runtime condition, because the heap is
budgeted (OI-19), so no LinearBuffer operation has an allocation-failure
path. Copy construction and copy assignment make the target equal to the
source, storage included; move construction and move assignment steal the
storage and leave the source empty, so a LinearBuffer moves through an
interrupt handler without allocating.
`resize_buffer(size, copy)` changes the capacity: with `copy` the first
`min(old data_size, size)` bytes survive and `data_size` clamps to the new
capacity; without it the new storage is zeroed and `data_size` becomes 0.
`resize_data(size)` only moves the used length inside the capacity. The span
conversion covers the first `data_size` bytes, never the whole capacity.
`write` appends at `data_size` and advances it; a write that would pass the
capacity is a defect, because every caller sizes the buffer to its worst
case.

`base::String` owns mutable text in a `LinearBuffer` and exposes that
buffer's bytes as `char` text. Its capacity is fixed per allocation:
construction from a capacity or from a `StringView` sets it, `resize_buffer`
changes it, copy construction and assignment duplicate the source's capacity
and text, and move construction and assignment steal the storage and leave
the source empty. `size` is the used length (the buffer's `data_size`) and
`capacity` is the storage (the buffer's `buffer_size`). `append` writes one
character or a view at the end and `operator=` replaces the whole text; both
require the result to fit the current capacity, and a longer result is a
defect, so the caller sizes the string to its worst case as it does a
buffer. `clear` sets the length to zero, and `view()` returns the
`StringView` over the used text without allocating; there is no implicit
conversion from `String` to `StringView`, so a borrow is always named.
Storage comes from the
same allocator, and exhaustion while the storage grows is the same defect as
for `LinearBuffer`.

`base::RingBuffer` owns a wrap-around byte range from the same allocator.
One context writes and one reads, and there is no internal lock. `write`
appends at the write cursor and drops the bytes that do not fit; full is a
normal state, and `free()` lets a writer check before it composes. `read`
moves up to `out.size()` bytes out in order; `capacity`, `used` and `free`
report the sizes; `clear` discards the contents. No operation allocates
after construction.

`base::FormatString<Args...>` is the C++20 format string. It is constructed
only from a string literal, and its `consteval` constructor validates the
text against `Formatter<RemoveCvref<Args>>` for every replacement field, so a
wrong field count, a missing formatter or an unsupported specifier fails the
build; an lvalue argument and its value type share one formatter, so a call
may pass either. The `format` parameter wraps each `Args` in
`TypeIdentity<Args>::Type`, a non-deduced context, so `Args...` is deduced
from the value arguments alone and the literal converts to
`FormatString<...>` afterwards. The supported argument types are `bool`,
`char`, every integer type, `const char*`, `StringView`, `String`, `void*`,
`const void*`, the null pointer type `nullptr_t`, every object pointer and
every enumeration that provides the text function below; function pointers
stay unformattable, and floats have no formatter on purpose (NFR-013). The
accepted grammar is the C++20 replacement-field syntax limited to
`[[fill]align][0][width][.precision][type]` with `<`, `>` and `^`
alignment, `d`, `x`, `X`, `b`, `o`, `c` and `s` conversions, and a string
truncation precision; `const char*`, `StringView` and `String` share the
string presentation, and `String` renders exactly as its `view()`; there is
no locale, no sign or alternate-form flag, no dynamic width or precision,
and no user formatter class; the only type-specific hook is the enumeration
text function below. A pointer field accepts only fill, alignment, the `0`
option and width. The
address renders as `0x` plus exactly eight lowercase hexadecimal digits,
so a null pointer of any type prints as `0x00000000` and is never
dereferenced. A `void*`, a `const void*` or a pointer to a type without a
formatter prints the address alone; an object pointer whose pointed-to
type has a formatter and whose value is not null prints `*` address `=`
and the pointed-to value in that type's default presentation, for example
`*0x20001A2C=42`, and a pointer to a formattable pointer nests by the same
rule. Apart from the null test, the dereference is unconditional, so a
debug print of an object pointer requires a valid, readable pointer.
`const char*` stays text rather than a dereference, `char*` points at one
character, and text is passed as `StringView` or `String`; a `Span` of
characters is not a format argument.

Type classification uses `base`'s own freestanding subset of `<type_traits>`,
in `namespace base`, not the library header and not reflection. The subset
follows the project naming instead of the standard spellings: the predicates
are UpperCamelCase concepts (`IsSame`, `IsIntegral`, `IsPointer`,
`IsNullPointer`, `IsVoid`, `IsObject`, `IsFunction`, `IsArray`, `IsEnum`,
`IsConvertible` and `IsTriviallyCopyable`) and the transforms are
UpperCamelCase alias templates (`RemoveCv`, `RemoveReference`, `RemoveCvref`
and `Conditional`), with no `_v` or `_t` suffix, plus the class template
`TypeIdentity<T>`, whose nested `Type` names `T` unchanged and makes a
template argument non-deduced; the `requires` clauses of the formatter, the
`EventCallback` argument pack, `MatchesEventCallback` and `Watcher::add` are
written over these names. One constraint judges a callable instead of a
type, because GCC provides no builtin for it: `CallableWith<F, A...>` holds
when an `F` can be called with `A...`, and it is written as a
requires-expression. A trait the compiler implements as a builtin is taken
from it directly (`__is_same`, `__is_pointer`, `__is_object`,
`__is_function`, `__is_array`, `__is_enum`, `__is_convertible`,
`__is_trivially_copyable`, `__remove_cv`, `__remove_reference` and
`__remove_cvref`); the others are explicit specializations written the way
libstdc++ writes them, without including it. No libstdc++ header enters the
build and `-freflection` stays off.

Enumerations are formatted through a function call, not reflection. An
enumeration that is passed to `format` has
`StringView to_text(E value) noexcept` beside its declaration, and the
`Formatter<E>` partial specialization for `IsEnum` types calls it through
argument-dependent lookup. The text is a view, so the formatter needs no length
search.
For a value that equals one of the enumerators, `to_text` returns the
enumerator's qualified name as a literal through `StringView`'s
string-literal constructor, which drops the terminating null: the full type
name, `::` and the enumerator name (`FanMode::Off`, `uart::Which::Usart0`), and
no length is written by hand. For any other value it returns an empty view,
which no enumerator produces, and the formatter casts through GCC's
`__underlying_type` and prints the underlying integer in decimal, so a value
that came from a wire or a corrupted record stays visible instead of turning
into empty text. The switch lists every enumerator and has no default, so an
enumerator added later leaves an obvious case to add. An enum field accepts
fill, alignment and width only, applied to the produced text; there is no
conversion, precision or `0` option. An enumerated type without `to_text`
cannot be formatted, and the build fails at the format call.

`base::Formatter<T>` renders one supported type. `parse` reads the spec
text; the same function serves the `consteval` check and the runtime pass,
so validation and rendering cannot disagree. `write` is a template over the
sink and is inline by construction. A format call expands through a fold
expression into straight-line byte writes: no type-erased argument array,
no function pointer, no allocation and no runtime recursion. The price is
code, not data: each argument type combination instantiates its own
conversion code.

`base::Writer<Backend>` is a non-owning text sink over any byte backend with
`write(Byte)` and `write(Span<const Byte>)` overloads: `LinearBuffer`,
`RingBuffer`, or a bounded module-private sink such as the `log` message and
row sinks wrapped around its workspace `LinearBuffer`s. It keeps no position
of its own, because the backend's append point is the position (`data_size` or
the write cursor). `write`
appends raw bytes for output that is not formatted, such as quoted and
escaped echo text; `format` appends one validated format expansion.
Neither buffer type formats: the `Writer` is the only formatting front end
in the firmware. A `Writer` is constructed per use over the buffer it
fills; formatting a response line into a `LinearBuffer` through it is what
produces the bytes that `uart::Port::send` takes.

The `Writer` also carries the per-line checksum as a property. With
tracking on, every byte written through `write` or `format` also feeds a
CRC-32/ISO-HDLC accumulator, and `append_checksum` appends `#` and the
eight uppercase hexadecimal digits of the value over the bytes written so
far, without covering the suffix itself. The accumulator starts fresh with
the ISO-HDLC initial value at construction and tracks only bytes written
through this `Writer`, so one `Writer` serves one line; the
property is given to the constructor or set with `set_checksum_enabled`
before the first byte, and `checksum_enabled` reads it. The console enables
tracking
for every response line, including body rows and `help` lines, and leaves
it off for the local echo, which is not a framed line.

Every linear byte buffer in the firmware is a `base::LinearBuffer`; its
wrap-around sibling is `base::RingBuffer`. Ring windows, DMA staging windows
and fixed-layout records keep their own storage.

Interfaces:

- `fan_control::set_stop()`, `set_speed(percent)` and `set_full()` are the
  only normal command inputs; each updates all five stored commands and
  returns the per-channel effective commands and setting statuses.
  `fan_control::set_parameters(parameters)` applies the active parameter copy
  after boot, a successful `update` or factory defaults. The fan
  task handles every channel loop, the bottom-layer anti-inrush staircase and
  the output state machine (Section 2.7).
- `base::SharedPtr<fan_control::Tester> fan_control::get_tester()` returns a
  copy of the module-private interface pointer created in `init`. The
  `control` task obtains it when its task begins and keeps the copy for its
  lifetime; `test_one`, `test_all`, `cancel` and `busy` operate
  asynchronously and results arrive as `FanTested`/`TestDone` events. The
  `fan` task retires only after `control` has exited, and it cuts the five
  channels at that point (Section 1.5). Every task-serviced module follows
  the same `SharedPtr` getter pattern, for example the `one_wire::Bus` copies
  handed out by `one_wire::get_bus`.
- `controller::get_status()` returns a published snapshot for the consoles.
- `flashrom::init(base_address, size)` runs once at startup, sets
  `FMC_WSEN.BPEN`, creates the reader and leaves the FMC locked (Section
  2.12.2). `flashrom::storage_size()`, `reader()` and `writer()` expose the
  region at virtual address 0: `Reader::read(address, size)` returns
  `base::Result<base::Span<const base::Byte>, Error>` over the flash bytes
  without copying, and `writer()` returns the single `Writer`, which holds
  the FMC unlocked for its lifetime, relocks at destruction and reports each
  erase and program in its returned `Status`. The calls block until the
  operation completes and post no event.
- `recorder::load(Parameters&)`, `recorder::set(const Parameters&)` and
  `recorder::save()` operate on the recorder RAM parameter image: the first
  `load` after boot recovers the newest valid flash record into the image, and
  later `load` calls copy the image without flash access; `set` replaces the
  image without accessing flash; `save` writes it as one record with read-back
  verification. The controller and `fan_control` call `load` and `set`; only
  the console calls `save`. The controller supplies the fan layer's runtime
  copy with `fan_control::set_parameters`. `recorder::is_busy()` reports an
  active recorder write.
- The `control` task creates one `sensors::TemperatureReader` per group when
  it begins, hands each the task's watcher so it registers its own `one_wire`
  completion callbacks and one-shot conversion deadline watches, and receives
  every completed cycle as a `ReadingDone` event whose callback takes an
  `F32` value and a `SensorGroupStatus` as direct arguments (Section 2.5.3).
- `base::Watcher` is the only task-wait primitive; a service posts through
  `IWatched<Event>`, an event with data specializes
  `EventCallbackRegister` with the callback alias declared beside it, and a
  task registers any callable that matches - in practice a lambda capturing
  its state - with `add<Event>()` and dispatches the type-erased
  `EventCallback<Args...>` functors one per call. A timed callback
  is a one-shot deadline watch registered with
  `add_deadline(base::chrono::TimePoint<base::chrono::Milliseconds>,
  callable)`: when the deadline passes its entry becomes pending and the next
  `dispatch()` runs it, and an armed deadline is part of the wake limit
  `wait()` parks with. `wait()` parks the task through the `WaitPort`
  implementation in `schedule` until an entry is pending (Section 1.3.2),
  `dispatch()` runs one pending callback and never waits, and
  `wait_for(base::chrono::Milliseconds)` and
  `wait_until(base::chrono::TimePoint<base::chrono::Milliseconds>)` bound
  the wait and return `WaitResult::Event` or `WaitResult::Timeout` without
  consuming an entry on timeout. The wait types are `base::chrono` value
  types, so `base` carries a deadline without calling or naming the clock;
  the wrapped-difference rule lives in the point type. Only operations with
  latency and deadline watches participate; register-level calls return their
  result immediately. There are no coroutines and no `std::function`.
- `clock::init()` programs and starts SysTick, the 64-bit tick counter and
  the TIMER14 microsecond time base at 1 MHz;
  `clock::SteadyClock::now()` returns the counter coherently in every
  context (the ISR publishes the two halves under a short interrupt mask,
  readers retry on a changed high word, Section 2.1), and
  `clock::SteadyClock` is the only scheduler-facing time interface, with
  `Duration = base::chrono::Milliseconds` and
  `TimePoint = base::chrono::TimePoint<Duration>`. A second query,
  `clock::microseconds()`, returns the extended TIMER14 value as
  `base::chrono::Microseconds` in any context; only `fan_control` consumes
  it, for the FG timestamps and count windows (Section 2.6), and it never
  feeds a scheduler deadline.
  `clock::set_tick_entry(entry)` stores the scheduler entry the ISR calls
  after counting, passing the raw
  `EXC_RETURN` captured by the two-instruction SysTick vector stub; until it
  is called the ISR counts only. `clock` keeps no task, no PendSV and no
  frequency table; the reload derives from `platform::CPU_HZ` (Section 2.1).
- `schedule::sleep_for(clock::SteadyClock::Duration)` and
  `schedule::sleep_until(clock::SteadyClock::TimePoint)` block the calling
  task for time only. The scheduler owns the tick entry, the deadline-ordered
  sleeper list and the expiry scan in the PendSV path; it computes
  `now() + duration` for the relative form, an expired deadline returns
  immediately, and the comparison is the wrapped difference of the time
  points (Section 1.3.2).
- `schedule::init()` registers the tick entry and makes the boot context the
  idle task. Every module that owns a worker task registers it in its `init`
  through the scheduler's registration call (Section 1.5); a registration
  only records entry, priority and stack size. `schedule::start_tasks()`,
  called by `main` with interrupts masked as the last boot step, paints the
  stacks, marks the registered tasks ready and pends the first switch; the
  caller unmasks, and the pending PendSV performs the hand-over before the
  boot context reaches `schedule::idle_task()`, the idle loop: WFI only.
- `schedule::reboot()` is the normal reboot, the only scheduler-mediated
  reboot (Sections 1.7 and 2.3.3). It sets the shutdown state, posts the
  scheduler-owned exit service `IWatched`, wakes every sleeper with an
  immediate expiry and returns to its caller, which exits like every other
  task at its next wait or loop check. As each task returns from its entry
  the scheduler retires it; a provider retires only after its interface
  objects have been destroyed and its `Released` event has woken it
  (Section 1.5). When the last registered task has been retired, the idle
  loop masks interrupts and returns from `schedule::idle_task()`, and
  `main` runs the destructors and the terminal `platform::reboot()`.
- `schedule::cpu_usage_permille()` returns the last completed 1 s statistic
  (Section 1.3.3), in per-mille of busy ticks. `base::ram_stats()` recomputes
  a `RamStats` from the linker symbols, the heap wrapper and the stack ranges
  registered by the scheduler. The consoles read both live on every
  `get`/`status` request; neither is part of the `SystemStatus` snapshot.
- `platform::register_isr(Irq, Isr)` installs one interrupt handler in the
  native vector table during initialization (Section 1.4). `Irq` is the
  closed enumeration of virtual interrupt numbers; a dedicated vector stores
  the handler pointer directly, a shared EXTI vector keeps the platform
  dispatcher and stores the handler in the second-level table (PA15 checked
  first), and a second registration of one slot is a fatal initialization
  error.
- `platform::init()` is `main`'s first call: it enables the configurable fault
  handlers, sets `DBG_CTL0.FWDGT_HOLD`, starts HXTAL with a 20 ms timeout that
  ends in the abnormal reboot, writes the flash wait-state table when the
  plan needs one, programs the PLL and the prescalers and switches the core
  to 84 MHz (Section 2.1). It configures no pin and opens no peripheral clock
  gate. It leaves `AIRCR.PRIGROUP` at its reset value; the IRQ priorities
  follow the fixed table of Section 1.4.
- `[[noreturn]] platform::reboot()` is the terminal step of a normal
  reboot: it drives every output latch high, returns every GPIO port to its
  power-on configuration and resets through `AIRCR.SYSRESETREQ` (interrupts
  are already masked by the idle loop). It needs no pin map and touches no
  driver, allocator or scheduler state. Only `main` calls it, after the
  scheduler shutdown has retired every task and the destructors have run
  (Sections 1.7 and 2.3.3). Boot reports it as `software`.
- `[[noreturn]] platform::reboot_abnormal(U32 cfsr, U32 hfsr,
  U32 stacked_pc)` is the abnormal reboot: register-only, usable from
  any context including the four fault vectors and startup before drivers
  exist. It masks interrupts. With a debugger attached it loops on `BKPT`;
  otherwise it restores the pin states first (every output latch high,
  every port cleared, ports whose `RCU_AHBEN` gate is still closed
  skipped), writes the retained marker with the given status and requests
  `SYSRESETREQ`. Boot reports it as `fault` with the recorded status
  (Section 1.4.1).
- `platform::reset_info()` returns the startup `ResetInfo` once; the
  `controller` publishes its cause in `status`. A `ResetCause::Fault` carries
  the retained `CFSR`, `HFSR` and stacked PC (Section 1.4.1).
- `extern "C" [[noreturn]] void platform::start()` is the power-on entry. No
  module calls it: the reset vector points at it by name, and its body is the
  startup assembly `source/platform/start.S`. It hands `main` the idle stack,
  with MSP left as the interrupt stack, and never returns; `main`, in the root
  `source/main.cpp`, runs the orchestration of Section 1.7, becomes the idle
  task at `schedule::init()` and ends in `schedule::idle_task()`. Only a
  normal shutdown returns `main` from the idle loop; it then runs the global
  destructors and the terminal `platform::reboot()`.
- `log::init()` reserves the fixed message and row
  `base::LinearBuffer`s once at startup; `log::write(LogLevel,
  base::StringView, base::StringView)`, `log::writef(...)`,
  `log::register_device(...)` and the RAII
  `log::DeviceHandle` stamp, format and forward complete CSV rows to
  registered line devices in the caller's task context, using one fixed
  module-private entry/row workspace under one bounded interrupt-mask
  critical section; with no matching device the row is dropped without
  formatting (Section 2.17). `module` is the source namespace's
  `LOG_MODULE_NAME` `base::StringView`. The module keeps no ring, cache or
  history and is outside the `SystemStatus` snapshot; only its device table,
  sequence counter and fixed workspace are volatile state and its workspace
  buffers are allocated only in `log::init()`.
- `error_status::set(ErrorType, ErrorLevel, ErrorDevice)`,
  `error_status::clear(ErrorType, ErrorDevice)`,
  `error_status::clear_all()` and
  `error_status::snapshot(ErrorEntry* out, U8 max)` update and copy the active
  condition table; `error_status::render(const ErrorEntry&)` returns the
  `ErrorRow` wire fields of one entry (Section 2.18). `set` inserts or
  replaces the entry for one type and device and returns false when the table
  is full; `snapshot` returns the copied count in slot order; `render` returns
  views into static literals. The console owns the snapshot buffer, sized
  `ERROR_CAPACITY`, and frames the header, CSV rows and CRC. The table is
  volatile and outside the `SystemStatus` snapshot; it holds no history.

---

## 5. Resource and timing budget

| Resource / timing | Value | Status |
| --- | --- | --- |
| Core clock | 84 MHz | C |
| Arithmetic | Integer and Q16 fixed point outside the `control` and `console` tasks; the whitelisted sources of the `control` task (sensor reading and filter, temperature algorithm) and the console's output formatting use single-precision hardware floating point under a hard-float ABI with lazy stacking; no `F64` anywhere | C |
| PWM period | 40 us (25 kHz) | C |
| FG edge time base | TIMER14 free-running at 1 MHz, 1 us per count | C |
| F4 count resolution | 30 RPM at the 1 s window, one pulse of quantization | C |
| 1-wire time base | TIMER16 free-running at 1 MHz, 1 us per count; HXTAL accuracy | C |
| 1-wire bit critical section | at most 100 us; reset low may stretch | P |
| SysTick | 1 ms | C |
| Uptime counter | `clock::SteadyClock` over a 64-bit SysTick tick count in milliseconds; Sleep loses none; an FMC stall pauses it by decision | C |
| Fan speed loop | 100 ms | P |
| Temperature control | 30 s | P |
| Sensor conversion | 750 ms | C |
| Sensor cycle | About 990 ms per cycle when running; the cadence is decided in the `controller` module review (Section 2.9) | P |
| Temperature filter | 30 s EMA | P |
| Control deadband | +/-0.5 degC | C |
| Stop/overheat hysteresis | 2 degC | C |
| Startup grace, 120 mm fan | 3 s | P |
| Startup grace, 150 mm fan | 5 s | P |
| Running FG loss | `max(1 s, 5 * last period)` | P |
| Self-test stability | 1 s change <2% `nominal_rpm`, hold 2 s | C |
| Self-test no-stability limit at 100% | 30 s | C |
| Self-test classification | Full-speed RPM within 100-20000 inclusive; >=95% pass; 90% to <95% early aging warning; 70% to <90% replace warning; <70% severe, of `nominal_rpm` | C |
| Runtime under-speed stability | 2% of `max_rpm` peak-to-peak over 10 s | C |
| Effective start floor | Per channel, its learned `min_pwm[i]` when `min_pwm_learned[i]`, otherwise `FAN_DEFAULT_START_PWM` 50%; the outer loop uses the highest channel floor | P |
| Minimum running speed | Shared `min_speed_percent`, 0-100 percent of `max_rpm`, default 0; while modulating, the lower limit is the higher of the effective start floor and `min_speed_percent` | C |
| Anti-inrush FG-less default | 1 percentage point per second per fan (10 points in 10 s), fixed-time, applied to every upward change on all five channels including bad-FG and self-test paths | C |
| Anti-inrush FG-feedback adaptation | Step size and interval adapted at runtime from measured FG response for every FG-valid upward path including `Full` and self-test; no fixed step, interval or per-mode profile; adaptive response law, its stability/aggressiveness parameters, response thresholds and fallback window are tuning parameters | P |
| F4 sample sanity | Reject delta above 100 counts per 100 ms sample (20000 RPM is about 67); discard sample and reset counter reference | C |
| Power-on gate | 600 ms proposed; may be shorter | P |
| Undervoltage recovery gate | `T_charge` + 500 ms, about 600 ms | C |
| Flash page erase + program | about 322 ms | P |
| Factory LED sequence | 2 s on, 2 s off, 3 s blink per LED | C |
| Factory UART output | fixed string on the other console; bench-dependent manual confirmation | P |
| Factory per-fan EN/PWM/FG | up to 10 s at 100%, 5 s at 50%, 1 s stop check | P |
| Factory recorder format | 16 pages, about 5 s | P |
| Factory total | bench-dependent; about 2 min plus the UART confirmation and host polling | P |
| CPU fault reaction | `BKPT` halt with a debugger attached; immediate `SYSRESETREQ` reset otherwise; no task involvement | C |
| Watchdog | estimated during implementation | O |
| Recorder region | last 16 KB | P |
| Log state | device registration table, 32-bit sequence counter and fixed workspace holding two `base::LinearBuffer`s: 512 B message and 1088 B row allocated once by `log::init()`, 1,600 B of heap plus under 100 B of static state; no ring, cache, per-call allocation or per-call stack row buffer; volatile; follows the RAM budget | P |
| Error status table | 16 x 3 B = 48 B in static RAM, plus a 48 B console snapshot; volatile; capacity follows the RAM budget | P |
| UART port objects | 32 B DMA staging window and a 256 B RX `base::RingBuffer` per port, 288 B each, 576 B of heap while both ports are alive; one `base::LinearBuffer` line per port, about 224 B, allocated with the port and reused for every line | P |

Flash and SRAM budgets are not frozen. The implementation must produce a map
file and a stack-usage report, then adjust the task stacks, heap and recorder
region. The linker script is generated at configure time from a template:
CMake substitutes the MSP, task stack, heap and region sizes, and the script
carries `ASSERT` checks so an overflow fails the link instead of silently
overlapping. The partition values stay open until the first map (OI-19). No
dynamic allocation is allowed in the control path.

---

## 6. Open issues

| ID | Issue | Proposed resolution | Needed |
| --- | --- | --- | --- |
| OI-01 | Recorder geometry: cluster/block/record sizes and region | Derive from the frozen record layout; the 1 KB / 64 B / 48 B values are examples only | Freeze with the record layout |
| OI-04 | All clusters invalid after corruption | Use build defaults and report a storage warning | Decide warning vs severe |
| OI-07 | First-build RPM values | 10/27/35 degC accepted; `nominal_rpm` comes from the fan nameplate; `max_rpm` defaults to `nominal_rpm`; both ranges are 500-20000 RPM | Confirm the nameplate RPM for the build |
| OI-13 | Self-test tolerances and ramp tune | Full-speed RPM must be within 100-20000 inclusive; 90% to <95% early aging, 70% to <90% replace, <70% severe, start only at 100% severe `replace`; 30 s no-stability limit; search start at 5% or `max(5, min_pwm[i] - 10)` using that channel's learned value; back-off and runtime FG-adaptive response parameters need bench data | Bench tuning |
| OI-14 | Adaptive loop gains and acceptance | 30 s control period; gain scheduling + oscillation detector; the steady-state acceptance metric is requirements Section 4.2 | Tune the gains and the settling time |
| OI-15 | ENV aggressiveness formula | `clamp(1 + max(0, T_env - target)/10, 1, 2)` | Bench tuning |
| OI-16 | Runtime under-speed window | 2% of `max_rpm` peak-to-peak over 10 s, no fixed timeout; warning <95% of target, severe <70% of target (`Full` uses `nominal_rpm`); with `max_rpm` up to 20000 the absolute window reaches 400 RPM, so a low target may need a tighter or target-relative window; consider a long safety cap if a fan never stabilizes | Bench tuning |
| OI-17 | Watchdog timeout and feed policy | Estimate during implementation; `fault` task with check-ins | Implementation estimate |
| OI-19 | Stack sizes and heap budget | Measure from map, `ram_stack_peak` and stack usage; CMake substitutes the values into the generated linker script | After first build |
| OI-21 | Low-voltage response target | 1 ms from PA15 edge to EN high with the flash idle, and at the end of the running FMC operation (322 ms worst case) during a flash erase or program; the test also measures the freeze duration and confirms that TIMER14 keeps counting while the core is frozen, which the FG discard rule of Section 2.6 requires; confirm the F4 100-counts-per-100-ms sample bound and reference reset across a freeze | Verify on board |
| OI-22 | AFC1524DG current rating | Verify the current rating on the actual fan label/datasheet | Hardware check |
| OI-30 | Cold power-on gate | 600 ms is proposed at power-on; confirm whether a cold start should use the same gate or a shorter confirmation | Confirm |
| OI-32 | Factory fan test thresholds and timing | Drive 100% through the bottom-layer scheduler for up to 10 s until FG and stable RPM; full-speed RPM within 100-20000 inclusive and >=70% of `nominal_rpm`; 50% step with measurable RPM drop; EN-off FG stop within 1 s | Bench tuning |
| OI-33 | Factory recorder end state | The test formats the recorder and writes no parameter record; a completed format leaves it empty, while an abort during format may leave it partially formatted. The next boot uses build defaults | Confirm |
| OI-34 | Factory prompt and abort behavior | `test factory` starts and returns; `status` exposes `factory_step` and `factory_prompt`; each question is printed on the control console; the UART test string goes to the other console; the bare `yes`/`no` tokens answer the current prompt; `abort` or Ctrl-C aborts; the `control` task checks in with the watchdog while waiting for the host | Confirm |
| OI-37 | Console protocol schema stability | Protocol version starts at 1; adding `status` keys or CSV columns is backward compatible; removing or renaming a key or changing a CRC rule requires a version bump | Confirm |
| OI-38 | 1-wire bit timing under preemption | TIMER16 1 MHz polling with BASEPRI-raising critical sections of at most 100 us that leave the priority-0 EXTI unmasked; verify every slot constant, the stretched edges and the PA15 latency with a logic analyzer | Bench test |
| OI-39 | Per-fan PWM loop gains and deadband | PI with feedforward; bumpless handoff on starting or leaving `Full`; freeze integrator while an upward staircase step is pending; use applied duty for anti-windup and deadband; hold inside 0.5% of the target or 5 RPM with exit at 1.0% or 10 RPM; whole-percent duty steps; F4 holds with a 30 RPM floor and exits at 60 RPM because its 1 s count window quantizes to 30 RPM; tune gains and oscillation detector | Bench tuning |
| OI-41 | Uptime across an FMC stall | Accepted: the tick count pauses while the core is frozen and resumes at completion, so deadlines expire late, never early; the bench check only confirms the pause equals the measured page erase/program duration across a recorder write | Board test |
| OI-42 | Interrupt table and shared-vector bring-up | Confirm on the first board that the `VTOR` switch reaches the SRAM table, that a dedicated vector and the shared IRQ7 dispatch (PA15 checked first) enter the registered handlers, and that a duplicate registration triggers the fatal trap | Bring-up check |
| OI-43 | Sensor cycle timing and retry behavior | Measure a complete three-device cycle (search, `Convert T`, the 750 ms wait, six scratchpad transactions) and confirm the ~990 ms duration, then exercise the immediate retry, the per-ROM-ID failure counter, a device removed and reinserted and the filter across a failed cycle | Bench test |
| OI-44 | Anti-inrush adaptive scheduler and floor defaults | Fixed FG-less default of 1 percentage point per second per fan (10 points in 10 s) and `FAN_DEFAULT_START_PWM` 50%; runtime FG-adaptive adaptation applies to every FG-valid upward path including emergency `Full` and single-channel or all-channel self-test, with no fixed per-mode profile; tune the adaptive response law, its stability/aggressiveness parameters, response thresholds and fallback window; verify the FG-less staircase on every upward path | Bench tuning |
| OI-45 | Factory fan test channel control | The factory fan step needs per-channel 100%, 50% and EN-off FG-stop commands through the bottom-layer scheduler, while the current `Tester` exposes only `test_one`/`test_all` and global setters; define the controller/factory-to-`fan_control` path during the controller and factory review, keeping `fan_control` the only writer of fan GPIOs | Resolve in controller/factory review |
| OI-46 | Acoustic minimum running speed | `min_speed_percent` defaults to 0 and can only raise the shared lower limit above the learned start floors; where a fan model has audible low-duty noise, choose a nonzero value from a bench duty/noise sweep | Bench tuning |

---

## 7. Change log

| Version | Date | Change |
| --- | --- | --- |
| 0.1 | 2026-12-06 | First consolidated requirements and design draft for review |
| 0.2 | 2026-12-06 | State the four-wire fan standard as the purpose; fix the tach rate at two pulses per revolution and remove it from the parameters and record |
| 0.3 | 2026-12-08 | Apply the owner's answers: CTRL-only thresholds, EN-off stop, no FAULT for overtemperature, fixed three sensors with pairwise consensus and runtime re-enumeration, 10 s undervoltage recovery, self-test priority over fan faults, 5% `min_pwm` step and margin, CRC-32 and bad-block retirement, `set`/`update` staging, 30 s control period, hard-float and 115200 confirmed. Superseded by 0.4 where they differ |
| 0.4 | 2026-12-08 | Split the RPM reference into `nominal_rpm` (nameplate, health and aging) and `max_rpm` (user maximum in normal operation); set the self-test pass/aging/severe thresholds to 95/90/70% of nominal with a 30 s stability limit; choose a 2% of `max_rpm` peak-to-peak under-speed window over 10 s with warning below 95% and severe below 70% of target; set undervoltage recovery to `T_charge` + 500 ms (~600 ms) and propose the same 600 ms gate at cold power-on; withdraw the proposed command set and reserve the command grammar for the owner while keeping the staged parameter transaction; mark the self-test details and `min_pwm` back-off accepted |
| 0.5 | 2026-12-08 | Adopt the owner-supplied command set (`set`, `get`, `discard`, `reset`, `update`, `test fan`, `test factory`, `reboot`, `version`, `status`, `errors`); require `discard <name>` or `discard all` and `get <name>...` or `get all`, with `discard <name>` dropping one staged value; define `reset all`/`reset <name>` as staged defaults requiring `update`, `reboot` as fan-off and pin-reset restart, a single-channel `test fan` updating only that channel's fan fault and `all` updating all five and `min_pwm`; add the interactive destructive `test factory` sequence with recorder format, LED and UART loopback tests, per-fan EN/PWM/FG test, sensor test and PASS/FAIL summary; add the factory state and fault handling, factory recorder format, updated fault priority and budget/acceptance/open-issue entries |
| 0.6 | 2026-12-08 | Add `help` and `echo` (thirteen commands) and the framed console protocol: CRLF, `OK/FAILED,<port>,<echo>,<CRC32>` header, CRC-32/ISO-HDLC coverage, CSV bodies with a per-row checksum and RFC4180 quoting, one-row `FAILED` body, plain-text `help` lines with checksums, no prompt/banner/asynchronous output, and host polling of `status`; make `test fan` blocking with one result row per completed fan, and `test factory` a start-plus-poll-plus-`yes/no/abort` sequence; add the `status`, `errors`, `version` and `get` CSV schemas and the factory prompt tokens |
| 0.7 | 2026-12-08 | De-scope mass production: keep `test factory` as an interactive bench hardware test of the LEDs, fans and sensors, and remove recorder formatting, the factory parameter record and the UART loopback fixture and console handoff; drop the `Format`/`Uart` factory steps, the `uart0`/`uart1` prompts and their open issues |
| 0.8 | 2026-12-08 | Restore the factory recorder format and add an interactive UART check without a loopback: each question is printed on the console that must answer, the UART step prints a line on each port and waits for a manual reply on that port, and the LED steps change the LED state before the printed question; no factory parameter record is written |
| 0.9 | 2026-12-08 | Make the console that starts `test factory` the main test terminal: every factory question is printed and answered there, and the UART step only prints a fixed string on the other console, whose result is confirmed on the main terminal without a loopback fixture; add `test led <ready or fault> <on/off/blink/untest>` as a per-LED bench override, cleared by `untest`, reboot, self-test, factory mode or undervoltage, and report it as `led_ready_test`/`led_fault_test` in `status` |
| 0.10 | 2026-12-08 | Widen the RPM parameter range to 500-20000; state that the 80 MHz clock inherits the HXTAL accuracy (X32258MOB4SI, no PLL frequency error) and that 1-wire bit-banging from DWT is reliable only with bounded per-edge critical sections of at most 100 us, with reset low allowed to stretch and the PA15 latency verified |
| 0.11 | 2026-12-08 | Add Appendix A, a consolidated command reference with usage, success response body and CRC-valid examples for all fourteen commands, plus framed failure examples |
| 0.12 | 2026-12-08 | Separate every line from its CRC-32 with `#` instead of `,` in headers, data rows, `FAILED` rows and `help` lines; drop the `checksum` pseudo-column so column-name rows only name the data fields; rewrite Appendix A as a compact command table plus grouped framed examples to fix the misaligned wide table |
| 0.13 | 2026-12-08 | Allow an optional trailing `#<CRC32>` on every command, computed over the exact content before `#` with no trimming, case folding or other modification; a mismatch rejects the command with the new `E_CHECKSUM` code, and a different digit count is not a checksum. The plain command is the human form for terminal use; the checksummed command is the machine form for host software. The echo now carries the input without the optional checksum suffix, RFC4180-encoded so that unescaping reproduces it byte for byte, replacing the earlier whitespace-trimmed echo |
| 0.14 | 2026-12-08 | Add the `name` user parameter, a host-assigned device name that is case-sensitive, 0-32 visible ASCII characters with no `#`, empty by default and never used by control; stage and persist it like the other parameters, grow the record to 56 B with a length byte and a 32 B name field, and update `get all`, `reset all`, the parameter manager, the acceptance tests and the geometry example |
| 0.15 | 2026-12-08 | Limit `name` to 16 characters and shrink the record to 48 B: length byte plus a 16 B name field and 14 B reserved, block padding 76 B; `set` rejects names longer than 16 characters |
| 0.16 | 2026-12-08 | Shrink the block to 64 B: 16 blocks per 1 KB cluster, block 0 superblock, blocks 1-15 data, 15 record slots per cluster and 240 in the 16 KB region; block layout becomes record 48 B + padding 12 B + CRC 4 B at offset 60, and the superblock keeps a 56 B reserved area with bitmap bits 0-14 for blocks 1-15 |
| 0.17 | 2026-12-08 | Duplicate the superblock data-block bitmap: copy A at offset 6 and copy B at offset 8, each with bits 0-14 for blocks 1-15, and shrink the reserved area to 54 B; a commit clears the bit in A then in B, and recovery merges the copies conservatively (used if either copy is 0 or the block CRC is valid) and repairs the stale copy with 1-to-0 writes |
| 0.18 | 2026-12-08 | Require a checksum on every response line except the terminating blank line: the CSV column-name row now ends with `#<CRC32>` like data rows, with the CRC covering the row bytes before the final `#`, and the protocol rules, acceptance tests and Appendix examples are updated accordingly |
| 0.19 | 2026-12-08 | Fix the bad-checksum example: the echo omits the malformed command checksum suffix, so the response header is `FAILED,USART1,update#EF416B7F` with one checksum, not `update#00000000#5FAA9FD1` |
| 0.20 | 2026-12-08 | Tabulate the parameter names accepted by `set`, `get`, `reset` and `discard`, including the `all` keyword and the read-only `min_pwm`, and summarize the matrix in Appendix A |
| 0.21 | 2026-12-08 | Extend `get` with the read-only live values `ctrl_temp_c`, `env_temp_c` and `fan1_rpm` to `fan5_rpm`, formatted as in `status` with an empty `staged` field; `get all` ends with these values, and `set`, `reset` and `discard` reject them |
| 0.22 | 2026-12-08 | Make `test factory` the only factory command: its printed questions are answered with the bare, case-insensitive tokens `yes`, `no` or `abort`, which are prompt answers recognized before command parsing, optionally checksummed, and acknowledged with a header-only frame; rename the live temperature names to `ctrl_temp` and `env_temp`; list the active settings in `status`; write every usage column in Linux synopsis style |
| 0.23 | 2026-12-08 | Redefine the `errors` body as `type,level,device,message`: the kind of condition, the level, the affected device or subsystem and an operator description; the fields are operator-facing text, not firmware identifiers or a way to locate source code |
| 0.24 | 2026-12-09 | Split from the combined requirements-and-design draft: this document keeps the architecture, detailed design, state machines, interfaces, budget, open issues and console reference; section numbers renumbered |
| 0.25 | 2026-12-09 | Define steady-state convergence for both loops: the temperature loop holds `u` and refreshes the previous values inside the 0.5 degC deadband so constant conditions produce a constant command; the per-fan loop filters RPM, holds a deadband with hysteresis and freezes the integrator so a constant target yields a constant duty; the adaptation monitor ignores held periods; add OI-39 and point the acceptance metric at requirements Section 4.2 |
| 0.26 | 2026-12-09 | Raise the core clock to 84 MHz, the datasheet maximum, as directed: PLL 8 MHz / 2 x 21; AHB/APB2 84 MHz, APB1 42 MHz; SysTick 84,000 clocks; PWM `ARR = 3359`, FG capture `PSC = 839`; update the DWT time base and the flash wait-state note |
| 0.27 | 2026-12-09 | Derive every clock-dependent value at compile time: `CPU_HZ` is the only frequency literal; PLL fields, prescalers, SysTick reload, PWM `ARR`, FG capture `PSC`, USART divisors, DWT delays and FMC wait states come from `constexpr`/`consteval` code with `static_assert` checks; wait states are a datasheet table lookup, not a literal |
| 0.28 | 2026-12-09 | Take the crystal frequency from CMake: `BOARD_HXTAL_HZ` is substituted by `configure_file` into the generated `board_config.h`; `make_clocks` derives the PLL fields and the bus and timer clocks from it, and the reloads, divisors, DWT delays and FMC wait states follow layer by layer; the generated header is a build artifact |
| 0.29 | 2026-12-09 | Carry all board hardware facts in the same generated `board_config.h`: pins, peripheral instances and channels, fan and sensor counts and active polarities; pin names in the document describe the default build only; every dependent constant is derived at compile time from the generated inputs, and a contradictory board fact fails the build |
| 0.30 | 2026-12-09 | Replace the `WaitSet` wait model with asynchronous I/O: strictly preemptive priority scheduling; provider-side `IWatchedImpl` plus a type-checking `IWatched<Event>` template over a 16-bit event enum; task-side `Watcher` with a pending list, a watched-event index, trigger-flag coalescing, RAII watch handles and one callback per `dispatch()`; update the module map, the console DMA wording and the interface summary |
| 0.31 | 2026-12-09 | Apply the atomic check-and-park discipline to the interrupt wait: the scheduler disables interrupts, re-checks the ready list and executes WFI only if it is still empty; every device interrupt posts its deferral through the owning service's `IWatched` part, with no second notification path |
| 0.32 | 2026-12-09 | State that the idle WFI uses Cortex-M4 Sleep mode only: `SLEEPDEEP` stays 0, HCLK, the peripheral clocks and SysTick keep running, and any enabled interrupt, including SysTick, wakes the core; deep-sleep and standby are never entered because they stop the clocks and break the 1 ms time base and the undervoltage latency |
| 0.33 | 2026-12-09 | Simplify the idle path: the idle task is a loop executing WFI only, with no ready-list check around it; a pending interrupt completes the WFI immediately, and an interrupt taken before it returns through the scheduler to the woken task |
| 0.34 | 2026-12-09 | State that SysTick stays enabled and unmasked in the idle path and is the 1 ms wake source for the WFI; the time base and the PWM/FG timers continue through Sleep mode |
| 0.35 | 2026-12-09 | Add scheduler CPU usage sampling (per-mille over a sliding 1000-tick window, idle counted only in thread mode with the idle task current) and RAM statistics (`ram_static`, heap used/total, stack high-water peak, `ram_used`, `ram_total`); expose `cpu_usage`, `ram_used` and `ram_total` through `get`, and the full breakdown through `status` |
| 0.36 | 2026-12-09 | Align the module split with the wait model and the statistics: `IWatched`/`Watcher` and the CPU sample live in `schedule`, RAM statistics in `base`, task stack ranges are registered by the scheduler and scanned by `base::ram_stats()`; the event-post half is the only `schedule` interface a driver includes; controller also owns the watchdog monitor and the parameter manager; update the layer box and the module map |
| 0.37 | 2026-12-09 | Decide the arithmetic model: software ABI (`-mfloat-abi=soft`, no `-mfpu`), the FPU never enabled and no FP state in the exception model; runtime arithmetic is integer/Q16 fixed point; a module listed in `FLOAT_ALLOWED_MODULES` may use single-precision float (list empty by default, never in interrupt handlers, the 1 ms paths or the safety path); runtime `double` is banned; a post-build `nm` gate rejects soft-float helper references outside the whitelist and double helpers everywhere; add the numeric-format table, remove the FPU-enable startup step, and supersede the earlier hard-float decision |
| 0.38 | 2026-12-09 | Allow hardware floating point in the control task: the whole program uses the hard-float ABI (`-mfpu=fpv4-sp-d16 -mfloat-abi=hard`); startup enables the FPU (`SCB->CPACR` CP10/CP11, `FPCCR` ASPEN/LSPEN) and hardware lazy stacking preserves the FPU state; replace the module whitelist with the per-source `FLOAT_ALLOWED_SOURCES`, initially the `control` task's temperature-algorithm sources, because `controller` also hosts the safety `system` task; the post-build gate scans object disassembly for VFP instructions and rejects soft single-precision helpers anywhere and double helpers everywhere; add the extended-frame stack margin; `double` remains banned; supersede the v0.37 soft-float policy |
| 0.39 | 2026-12-09 | Reorganize the platform split and task order as directed: merge `start` into `platform`; move the asynchronous wait framework (`IWatched`/`Watcher`/`WaitPort`), containers and ring buffers into `base`, with `schedule` implementing `WaitPort`; confine tinyalloc to `base`; replace the nine tasks with eight in the directed priority order (`fault`, `recorder`, `1wire`, `fan`, `led`, `control`, `console`, `idle`), where `recorder` owns both undervoltage and flash, `1wire` only moves bytes and `control` runs the DS18B20 protocol through 1-wire watcher callbacks, the temperature algorithm, self-test and factory sequencing; update the startup gate, watchdog feed owner, factory handover and remaining task references to the new owners |
| 0.40 | 2026-12-09 | Define CPU execution faults: the configurable fault handlers are enabled and all fault vectors branch to one fatal routine; with a debugger attached (`DHCSR.C_DEBUGEN`) it halts in a `BKPT` loop and leaves the stacked frame and the fault status registers intact for the debugger, without a debugger it requests `SYSRESETREQ` and the MCU reboots with the fans off; the routine uses no driver, allocator, watcher or scheduler service, and the `fault` task handles runtime faults only; freeze FWDGT while the debugger halts the core (`DBG_CTL0.FWDGT_HOLD`, set at startup); add OI-40 for reporting a fault reset after boot |
| 0.41 | 2026-12-09 | Split I/O by latency as directed: only operations that must wait for hardware (1-wire transactions, flash program/erase, UART DMA completion) use the `IWatched`/`Watcher` path; immediate register-level accesses (GPIO writes, timer compare updates, status reads) are synchronous driver calls and never take the watcher lock or switch tasks; update the scheduling rules, the wait-model section, the dependency rules, the UART console service and the interface summary |
| 0.42 | 2026-12-09 | Follow the requirements merge: point the companion references at the merged `requirements.md` and the new `hardware-design.md` |
| 0.43 | 2026-12-10 | Add the `log` module and the `log {error\|warning\|info\|debug}` console command as directed: a fixed 16-entry, 64-byte ring in RAM records uptime, sequence, level, module tag and single-line text; the command prints every retained entry at or above the given level, oldest first, one checksummed CSV row each; logs are volatile, only task context writes them, and the recorder still stores parameter records only; add the module map row, the dependency rule, the detailed design, the interface types, the command reference, the budget row and the requirements changes |
| 0.44 | 2026-12-10 | Settle the platform review: the flash is not assumed readable while the FMC is busy, so the 84-entry vector table and the PA15 low-voltage path are copied to SRAM and `VTOR` is relocated, and the SRAM reservation is part of the compile-time budget; the fatal routine leaves a retained-RAM marker (`.noinit`) so a CPU fault reset is reported as `fault` after boot; `platform` enables the configurable fault handlers before any driver; the linker script is generated by CMake with `ASSERT` checks; accept the `FWDGT_HOLD` debug freeze; correct the recorder erase wording for the fetch stall and add OI-41 for the time-base drift |
| 0.45 | 2026-12-10 | Record the 3.3 V hold-up analysis: C4/C5 sit behind D3 on the U2 input and are isolated from the fan bus, so the reservoir is about 0.30 J and holds the rail for seconds, at least 0.6 s in the absolute worst corner; a missed 1 ms cutoff cannot lose the MCU before the SRAM path or the recorder reacts; correct the undervoltage section, which still called the flash-fetch stall risk open |
| 0.46 | 2026-12-10 | State the premises the SRAM low-voltage path depends on: the copied handler is self-contained (no flash-resident calls, literals or tables, straight-line register code), and an FMC operation stalls flash accesses only while SRAM fetch and data access continue; the user manual does not document the stall, so OI-21 verifies it on board together with the 1 ms latency |
| 0.47 | 2026-12-10 | Drop the SRAM vector table and the SRAM PA15 path as directed and accept the FMC freeze, superseding 0.44-0.46: no interrupt runs during an erase or program, the pending PA15 edge is serviced at completion (322 ms worst case), and the 3.3 V hold-up, the 2 s watchdog and the recorder data tolerance cover the wait; the 1 ms target now applies with the flash idle only, the vector table stays in flash, and startup, the linker script, the budget table and OI-21 are simplified accordingly |
| 0.48 | 2026-12-10 | Make the boot-referenced uptime accurate across the FMC freeze as directed: `uptime_ms` is not counted from SysTick interrupts (one sticky `COUNTFLAG`, no wrap history) but accumulated by the SysTick ISR from a free-running 10 kHz counter, TIMER16 by default, whose 6.55 s wrap stays above the 322 ms FMC bound; the counter runs through Sleep and FMC stalls, so timestamps and sleep deadlines lose no time; close the drift concern in the watchdog section and reduce OI-41 to the on-board check |
| 0.49 | 2026-12-10 | Record the power-on entry model as directed: the C-linkage `extern "C" platform::start()` is the entry the startup assembly branches to after `.data`/`.bss` and the FPU enable; it keeps the initial MSP at the top of SRAM as the interrupt stack, paints it and the idle stack, switches thread mode to the idle stack (`CONTROL.SPSEL`) and calls `main` there; `main` lives in the root `source/main.cpp`, belongs to no module, runs the startup orchestration and then becomes the idle task instead of returning; update the platform module row, the layout rules, the stack-painting wording, the startup sequence and the interface list |
| 0.50 | 2026-12-10 | Collapse the reset path as directed: the vector-table reset entry points directly at `start`, the startup assembly body in `source/platform/start.S`, so there is no separate `Reset_Handler`; `start` is register-only until it switches stacks, copies `.data`, zeroes `.bss`, enables the FPU, paints the interrupt and idle stacks, then switches thread mode to the idle stack and calls `main`; the `extern "C"` declaration of `platform::start` remains only as the documented linker contract |
| 0.51 | 2026-12-10 | Name the core initialization entry `platform::init()` as directed, replacing the proposed `init_core`: `main` calls it first and it enables the configurable fault handlers and sets `DBG_CTL0.FWDGT_HOLD`, configuring no clock, GPIO or other peripheral; update the fault section, the startup sequence, the platform module row and the interface list |
| 0.52 | 2026-12-10 | Fix the module initialization naming as directed: every module that needs one-shot initialization exports `<module>::init()`, `main` calls them in the startup order, and a module without one-shot configuration has no `init` |
| 0.53 | 2026-12-10 | State the clock ownership while answering the review question: `clock::init()` raises the core to 84 MHz from HXTAL and programs the flash wait states before the switch; correct Section 2.1, which attributed the 10 kHz uptime counter to platform initialization — TIMER16 starts in `timer::init()` right after the clock tree is up, because its prescaler is valid only at the 84 MHz timer clock |
| 0.54 | 2026-12-10 | Export `platform::reboot()` as directed: it masks interrupts, drives every output latch high so the EN pins turn the P-FETs off, clears `CTL0`/`CTL1`/`PUD` of every port so all pins return to their power-on state, and requests `AIRCR.SYSRESETREQ`; the function needs no pin map and no driver, the `reboot` command flushes its `OK` header and the UART first; update the command section, the platform module row and the interface list |
| 0.55 | 2026-12-10 | Settle the NVIC priority ordering as directed: PA15 EXTI 0, SysTick 1 (swapped above FMC on request), FMC `ENDF` 2, FG capture 3, USART DMA 4, PendSV 15; PWM timers raise no interrupt because the `fan` task writes compare values synchronously; the four implemented priority bits all serve preemption, `PRIGROUP` stays at its reset value, and each driver programs its priority from a named constant with no runtime changes |
| 0.56 | 2026-12-10 | Settle the clock and wait model as directed: `platform::init` owns the clock plan and the switch (HXTAL start with a 20 ms timeout into the fatal routine, FMC gate, wait states before the switch, PLL and prescalers, `CPU_HZ` export, no peripheral gate); `clock` becomes SysTick 1 ms, a 64-bit tick-count uptime and the tick-entry registration point, with no task, no PendSV and no frequency table; the scheduler tick entry samples CPU usage and pends PendSV, and the switch path wakes expired sleepers; `base::Watcher` gains `wait_for`/`wait_until` and `schedule` gains `sleep_for`/`sleep_until` over a deadline-ordered sleeper list; TIMER16 moves to `1wire` as its 1 MHz delay timer, the DWT is dropped, and the uptime is accepted to pause during an FMC stall (requirements NFR-016, v0.42); open OI-41 reduces to the board check and OI-38 is restated for timer polling |
| 0.57 | 2026-12-10 | Settle the clock interfaces as directed and restructure the boot around the scheduler: the tick entry takes the raw `EXC_RETURN` captured by a two-instruction SysTick vector stub and the scheduler tests bit 2; the uptime is a plain modulo-2^64 counter published under a short interrupt mask and read with a high-low-high retry, so reads are coherent in every context; deadline tests and sleeper ordering compare wrapped differences, the saturating add is dropped and `UINT64_MAX` is not a `forever` sentinel (unbounded waits use `dispatch()`); `schedule::init()` moves into the early sequence so the boot sequence, which needs scheduling for its blocking waits, keeps running in `main` as the idle task; `main` walks a possibly non-empty `.init_array` before any `init` (global smart pointers are allowed; constructors use no driver or scheduler service); every module registers its worker task in its own `init`, `schedule::start_tasks()` starts the registered set at the end of the boot sequence with interrupts masked so the first switch is one atomic hand-over, and `schedule::idle_task()` is the WFI loop, which returns only after a normal shutdown; the normal reboot is provided by the scheduler (`schedule::reboot()` sets the shutdown state, posts the exit `IWatched` and wakes the sleepers, every task returns from its entry and providers retire only after the interface objects they created have been destroyed by their consumers' releases (`base::SharedPtr<IFan>` getters; a call is only possible through a held copy, so a released object is unreachable), so the `fan` task cuts the channels after `control` has dropped its pointers, `main` walks `.fini_array` in reverse and the terminal `platform::reboot()` restores the pins and requests `SYSRESETREQ`), while the register-only abnormal `platform::reboot_abnormal()` stays with the fault vectors and the HXTAL timeout and also masks interrupts and restores the pin states; the firmware adopts the `base` fixed-width aliases (`U8`-`U64`, `S8`-`S64`, `F32`/`F64`, built from GCC's exact-width predefined types rather than from library headers) in place of the stdint and float spellings, and `base` defines `Byte` as the builtin `unsigned char` for raw byte buffers, because the freestanding image has no `std::byte`; CPU usage counts 100% until the idle loop starts; the time interfaces are wrapped in a minimal freestanding chrono as directed: `base::chrono::Milliseconds` (signed 64-bit 1 ms count) and `TimePoint`, with point arithmetic and comparisons modulo 2^64 and ordering by wrapped difference; `clock::SteadyClock` is the only time interface (`Duration`/`TimePoint` aliases and a coherent `now()` in every context), `Watcher::wait_for`/`wait_until` and `schedule::sleep_for`/`sleep_until` take the chrono types, `WaitPort` carries the request so `base` never calls the clock, and the status snapshot and log entries store `TimePoint` while the console renders the epoch count; update Sections 1.1, 1.2.1, 1.3, 1.3.2, 1.3.3, 1.4, 1.4.1, 1.5, 1.6, 1.7, 2.1, 2.3, 2.3.3, 2.15, 2.16, 3.1, 4 and 5 |
| 0.58 | 2026-12-10 | Rework the time types as directed around the generic `Duration<Rep, Period>` and `TimePoint<Duration>` templates over a `Ratio<Num, Den>` period tag: `Duration` is a unit-carrying signed 64-bit count and `TimePoint` a count since the epoch with modulo-2^64 point arithmetic and wrapped-difference comparison, and the `Seconds`, `Milliseconds` and `Microseconds` aliases cover every unit the firmware uses; `duration_cast` is exact-only, so a microsecond quantity cannot silently truncate into an early millisecond deadline; the microsecond aliases serve the `1wire` bit delays and the `fan_control` period and RPM arithmetic, while the scheduler, watcher bounds, log entries and status snapshot stay in `clock::SteadyClock`'s millisecond `Duration`/`TimePoint`; `TimePoint` is tagged by its duration type and not by a clock template parameter, which would drag the clock identity into `base`; the log entry time and the status uptime are typed `clock::SteadyClock::TimePoint`, and `log` and `controller` add `clock` to their dependencies because both read `SteadyClock::now()`; update Sections 1.1, 1.3.2, 1.6, 2.1, 2.4, 2.6, 2.16 and 4 |
| 0.59 | 2026-12-10 | Define `Byte` as the freestanding equivalent of `std::byte` as directed: the `unsigned char` alias of 0.57 is replaced by the standard's own definition, `enum class Byte : unsigned char {};`, with the bitwise and shift operators and `to_integer`, so `Byte` is a distinct type with no arithmetic and no implicit conversions and no longer coincides with `U8`; unlike `std::byte`, a defined enumeration has no permission to alias other objects, and the design never views an object through `Byte` because records are serialized field by field; update Sections 1.2.1, 1.6 and 4 |
| 0.60 | 2026-12-11 | Settle the interrupt and FG-measurement architecture as directed, superseding the flash-resident table of 0.47 and the FG-capture priority of 0.55: the native 84-entry exception table moves to SRAM (`VTOR`, 512-byte alignment) and is activated in `platform::start` after the `.data` copy, while the flash table stays the reset source and the pre-switch fault source; drivers register handlers through `platform::register_isr(Irq, Isr)` with a closed virtual-number enumeration and compile-time traits (NVIC vector, EXTI line, priority, and an equal-priority check per vector); dedicated vectors take the handler directly, shared EXTI vectors keep a platform dispatcher with a second-level table and PA15 checked first; IRQ7 runs at priority 0 carrying PA15 and the F1/F2 fan edges, IRQ5 at priority 3 carries F3/F5, and SysTick keeps clock's own `EXC_RETURN`-capturing entry; the FG allocation is option B: F1/F2/F3/F5 timestamp rising edges through EXTI7/4/0/1 and F4 counts pulses on TIMER2_CH0 in external clock mode 0; TIMER14 becomes the 1 MHz microsecond witness in `clock` (wrap counter, `UPIF`-corrected reads) and the edge channels discard samples whose TIMER14 interval disagrees with the paused uptime by more than 5 ms (premise OI-21), while the counting path is freeze-immune by ratio but quantizes to 30 RPM at its 1 s window, so the F4 loop holds with a 30 RPM floor and settles coarser than 0.5% below about 6000 RPM; update Sections 1.2, 1.2.1, 1.4, 1.5, 1.6, 1.7, 2.1, 2.2, 2.4, 2.6, 2.7.2, 2.7.5, 4, 5 and 6 (OI-21 and OI-39 extended, OI-42 added) |
| 0.61 | 2026-12-11 | Settle the PWM pin handover as directed — scheme A with per-module pin ownership: each module opens the pins of its own function in its own `init`, replacing the central `gpio::init`; `timer::init` latches its five PWM pins low as GPIO outputs, programs the channels in PWM mode 1 with compare 0 so the output is inactive and the pin low, then selects the timer alternate function, so the handover cannot glitch; `gpio` becomes a pin-level helper library that owns no pins and has no `init`, and `timer` adds `gpio` to its dependencies; the FG EXTI inputs belong to `fan_control` and the F4 alternate-function input to `timer`; update Sections 1.4.1, 1.6, 1.7, 2.2 and 2.6 |
| 0.62 | 2026-12-11 | Settle the PWM interface and the LED cadence as directed: every PWM caller passes whole percent 0-100 and `timer` maps it internally, `compare = (percent * (ARR + 1) + 50) / 100`, with 100 mapping to `ARR + 1` = 3360 for a true 100% (always-active output) and 0 to 0; correct the compare range of Section 1.2.1 accordingly; `led` drops the `timer` dependency and drives its 100 ms blink cadence from a scheduler sleep on the millisecond time base; update Sections 1.2.1, 1.5, 1.6, 2.6 and 2.10 |
| 0.63 | 2026-12-11 | Add the `gpio` per-pin helper interface as directed, with every name carrying its object: `configure_pin` writes the mode, driver type, pull and AF number of one pin, fixes the output speed at the lowest setting and never touches the output latch; `configure_pin_exti` configures one pin's EXTI source, edge, pending clear and unmask, enables the SYSCFG clock itself and runs after `platform::register_isr`; `write_pin`/`toggle_pin` are single `BOP`/`BC`/`TG` writes to the latch and `read_pin` samples `ISTAT`; the pin type is a plain `gpio::GPIOPin` enumeration of the bonded LQFP48 pins whose value is the port code (A-F = 0-5, also the `RCU_AHBEN` offset and the `SYSCFG_EXTISS` source value) in the high nibble and the pin index in the low nibble, and `board_config.h` assigns each signal directly, `inline constexpr gpio::GPIOPin EN_F1 = gpio::GPIOPin::PB11;`; update Sections 1.2 and 2.2 |
| 0.64 | 2026-12-11 | Define the `uart` service interface as proposed: `uart` stays taskless and exposes one `Port` per console over `base::IWatched<Event>` with `RxData`/`TxDone`, a whole-buffer-or-nothing `send`, a single-consumer `receive` and `tx_idle` for the final flush; RX is a 32 B circular DMA staging area copied into a 256 B ring by the USART IDLE and DMA wrap interrupts, TX is a 512 B ring sent as contiguous DMA segments; `TxDone` is posted by the USART `TC` interrupt after `TCIE`, so it means the wire is idle rather than the DMA handed over, and `USART_INTC.IDLEC`/`TCC` clear without touching `RDATA`; `platform::Irq` gains `Usart0` and `Usart1` for the IDLE/TC vectors at priority 4, and the interrupt and priority tables split the USART vectors from the two DMA vectors; USART0 stays on APB2 with DMA channels 1/2, USART1 runs on APB1 with channels 3/4; the 32/256/512 B buffers (1.6 KB) are proposed; update Sections 1.3, 1.4, 1.6, 2.3.1 and 5 |
| 0.65 | 2026-12-11 | Verify the `uart` section against the user manual and the datasheet: PA9/PA10 and PA2/PA3 are AF1 USART0/USART1 pins on the xB/8/6 parts; the gates are USART0EN (APB2EN bit 14), USART1EN (APB1EN bit 17), `DMAEN` (AHBEN bit 0) and `PAEN` (AHBEN bit 17); `USART0SEL` keeps its reset 00 on APB2; USART0 keeps DMA channels 1/2 while the `SYSCFG_CFG1` remap bits 9/10 stay clear, and USART1 has channels 3/4; the USART0/1 vectors are IRQ 28/29, the DMA channel pairs IRQ 10/11, and `USART_STAT`/`USART_INTC`/`USART_CTL2`/`USART_BAUD` bit layouts match the design; correct the gate name from "DMA0EN" to `DMAEN`, name the AF number, add `UEN` and the `DENT`/`DENR` DMA request enables to the init list, widen the longest line to about 220 B, replace the fault-path second writer with the factory prompt path, add `schedule` to the `uart` dependencies for the enqueue critical section, and update the console task wake sources; record the unassigned factory prompt sender and the line-atomic versus frame-contiguous output as an open point |
| 0.66 | 2026-12-11 | Settle the `uart` service lifetime as directed: `init` configures both USARTs, their DMA channels and the interrupts but enables neither port; the module keeps one empty `base::WeakPtr` per port, the getters lock-and-return or construct-and-store, and the `Port` constructor enables the USART and its DMA while the destructor, running in the last releasing task under an interrupt mask, clears the module's published raw pointer and every enable; the interrupt handlers stay free functions registered once, read the published pointer and tolerate null, and never lock the weak pointer; the consumer releases only with `tx_idle()` true and declares its `WatchHandle`s after the port copies so deregistration precedes destruction; the 32/256/512 B buffers become `Port` members carried by the heap allocation (800 B per live port), the getters return `base::SharedPtr<Port>` instead of references, `base` gains `WeakPtr` with `lock`, and a taskless service shuts down in its destructor without a provider task; update Sections 1.3, 1.6, 1.7, 2.3.1 and 5 |
| 0.67 | 2026-12-11 | Remove the raw published pointer as directed, superseding that part of 0.66: the module keeps only the two weakly held handles, every interrupt handler locks its port's weak handle per event and releases the copy before returning, a failed lock clears the pending flags and drops the byte, and the control block owned by the handle still answers with empty after the port is gone; `base::WeakPtr` is specified as an atomic, allocation-free `lock` over control blocks that the weak handles keep alive; the last-release rule stands because an interrupt temporary is never the last reference - no task runs during a handler and the handlers do not nest - so destruction stays in task context; a handle replacement is published under a short interrupt mask; update Sections 1.7 and 2.3.1 and the `base` row |
| 0.68 | 2026-12-11 | Switch the TX path to the ownership handoff as directed: `send` takes a `base::UniquePtr<Byte[]>` by rvalue reference, the port holds it while the line is in flight and hands it back through `take_sent()` from the `TxDone` callback; the 512 B TX ring, the segment engine and the TX DMA interrupt are removed, the `TC` handler moves the buffer to the sent slot without freeing, and `send` frees an unreclaimed buffer so the slot is empty whenever a line is in flight; `send` returns false while a line is in flight and leaves the pointer with the caller, a failed allocation drops the response, one submitting task per port (the console task) is required, and the factory prompt now has to go through the console task; the `Port` constructor programs only the RX channel and `send` arms the TX channel per line behind a `DSB`; the port drops to 288 B of heap and `base` gains the array-form `UniquePtr`; update Sections 1.4, 1.6, 2.3.1 and 5 |
| 0.69 | 2026-12-11 | Add the `base::Span` and `base::Buffer` types as directed and route the linear byte buffers through them: `Span<T>` is a non-owning pointer-and-size view whose `T` carries constness, `Buffer` owns a linear range with `buffer_size` and `data_size`, supports copy and move construction and assignment (copy equalizes the storage, move steals it), `format` (zeroes the storage), `resize_buffer` with the optional copy flag (a no-copy resize zeroes) and `resize_data`, and converts to `Span<Byte>` and `Span<const Byte>` over the used length; allocation exhaustion is a defect under the OI-19 heap budget, so Buffer operations have no failure branch; the `uart` line handoff becomes `base::Buffer` (send drops its size argument, `take_sent` returns a Buffer, `receive` takes `Span<Byte>`), while the RX staging window, the rings and fixed-layout records keep their own storage; update Sections 1.6, 2.3.1, 4 and 5 |
| 0.70 | 2026-12-11 | Rename the owning linear buffer to `base::LinearBuffer` so a declaration cannot be mistaken for a ring buffer: the wrap-around container is named `base::RingBuffer`, so the pair states the difference at every use; no semantics change; update Sections 1.6, 2.3.1, 4 and 5 |
| 0.71 | 2026-12-11 | Keep the single in-flight line deliberately and record why the port has no send queue: the only submitting task formats a line in microseconds against milliseconds of wire time, the wait for `TxDone` still services `RxData`, and a queue would hold more heap and move the completion bookkeeping into the handler; the `send` note now states the one-line contract; no interface change; update Section 2.3.1 |
| 0.72 | 2026-12-11 | Add the `base::Writer` text sink as directed: a `Writer<Backend>` over a `LinearBuffer` or `RingBuffer` backend appends raw bytes with `write` and renders C++20 replacement fields with `format`; `base::FormatString<Args...>` is literal-only and its `consteval` constructor validates every field against the per-type inline `base::Formatter<T>` (bool, char, integers, `const char*`, `Span<const char>`; no floats, enums, locale or dynamic width), and a fold expression expands a call into straight-line byte writes with no type erasure, function pointer, allocation or runtime recursion; `LinearBuffer` loses its wipe `format` and gains `write`, with overflow past the capacity a defect; `RingBuffer` gains the sink and reader interface and drops bytes that do not fit; the `uart` RX ring becomes a `base::RingBuffer` and the console keeps one reused line buffer per port; update Sections 1.6, 2.3.1, 4 and 5 |
| 0.73 | 2026-12-11 | Give `base::Writer` the per-line checksum as a property as directed: `Writer(backend, checksum_enabled)` selects CRC-32/ISO-HDLC tracking at construction, `checksum_enabled` and `set_checksum_enabled` read and change it afterwards, every byte written through `write` or `format` feeds the accumulator, and `append_checksum` appends `#` and the eight uppercase hex digits over the bytes so far without covering the suffix; the accumulator starts fresh with the ISO-HDLC initial value per `Writer`, so one `Writer` serves one line, and the console enables tracking for every response line while the local echo stays untracked; update Sections 2.3.1 and 4 |
| 0.74 | 2026-12-12 | Support pointer arguments as directed: `void*`, `const void*`, `nullptr_t` and every object pointer gain formatters that render `0x` and exactly eight lowercase hexadecimal digits of the address (a null pointer of any type prints `0x00000000` and is never dereferenced) and accept only fill, alignment, the `0` option and width; an object pointer whose pointed-to type has a formatter prints `*` address `=` the pointed-to value in its default presentation when its value is not null, otherwise it prints the address alone, so `const char*` stays text, `char*` points at one character and function pointers stay unformattable; add the pointer-sized aliases `UintPtr` and `IntPtr` from GCC's `__UINTPTR_TYPE__` and `__INTPTR_TYPE__`, with the pointer formatter converting through `UintPtr`; update Sections 1.2.1 and 4 |
| 0.75 | 2026-12-12 | Provide the type-trait subset in `base` as directed instead of reflection, which is deferred, and name it by the project rules: the formatter and the `base` templates classify types through the UpperCamelCase concepts `IsSame`, `IsIntegral`, `IsPointer`, `IsNullPointer`, `IsVoid`, `IsObject`, `IsFunction`, `IsArray` and `IsConvertible` and the UpperCamelCase alias templates `RemoveCv`, `RemoveReference` and `Conditional`, with no `_v` or `_t` suffix, taking each trait from a GCC builtin where one exists (`__is_same`, `__is_pointer`, `__is_object`, `__is_function`, `__is_array`, `__is_convertible`, `__remove_cv`, `__remove_reference`, `__remove_cvref`) and from libstdc++-style explicit specializations otherwise, so no libstdc++ header and no `-freflection` enter the build; enumerated types keep no formatter; add the concept naming and template-constraint rules to `AGENTS.md` (concepts are UpperCamelCase, every template type parameter is constrained, and a complex concept is declared separately) and state them in Section 1.7; update Sections 1.2, 1.6, 1.7 and 4 |
| 0.76 | 2026-12-12 | Apply the review answers: judge the GPIO output speed from the board and keep the lowest setting, 2 MHz, because the fastest edges the board drives are the 25 kHz PWM, a 115200 baud UART bit and the 1 us 1-wire slots, the datasheet's 44 ns rise and fall at 30 pF for this setting stays far below each of them, and the 10 MHz and 50 MHz settings and the over-50 MHz mode stay unused; confirm the `uart` service text (the Section 2.3.1 `[P]` items become `[C]`); format enumerations through a function call as directed: the `Formatter<E>` partial specialization for `IsEnum` types calls the enumeration's `StringView to_text(E)` through argument-dependent lookup, a valid enumerator prints its qualified name as a literal view (`FanMode::Off`, `uart::Which::Usart0`) built through the new string-literal constructor of `StringView` and any other value returns an empty view and prints the underlying integer, an enum field accepts fill, alignment and width only, and an enumeration without `to_text` fails the build; implement text as separate types as directed: `StringView` is the non-owning `char` view (string-literal constructor, `substr`, text equality, never allocates), `String` owns mutable text over a `LinearBuffer` with a capacity fixed at allocation, the `size`/`capacity`/`view` accessors, copy and move semantics, and `append` and whole-text assignment that must fit the capacity under the same defect-on-exhaustion rule, the formatters of both render the string presentation, `Span<const char>` is no longer a formatting argument so text has one view type, the field dispatch goes through `Formatter<RemoveCvref<Args>>` so an lvalue argument matches the formatter of its value type, the `format` parameter wraps each `Args` in `TypeIdentity<Args>::Type` because the bare `FormatString<Args...>` parameter fails deduction on every call (the literal is then a non-deduced context and the value arguments alone deduce the pack), and `RemoveCvref` and `TypeIdentity` join the trait subset; add `IsEnum` to the trait subset from `__is_enum`; close the same-priority scheduler question (the registered tasks have distinct priorities, and a tie would resolve FIFO); update Sections 1.3, 1.6, 2.2, 2.3.1 and 4 |
| 0.77 | 2026-12-14 | Settle the `flashrom` module as directed and make the flash driver synchronous: an FMC erase or program stalls all flash accesses, so the core cannot run until it completes and the driver returns the outcome from the call instead of posting an event (requirements NFR-001 and NFR-012 exclude flash program and erase; requirements v0.43); `Reader`/`Writer` present the recorder region as a zero-based virtual address space with `storage_size()`, `reader()` (a `SharedPtr` created by `init`) and `writer()` (the single `UniquePtr`), `Reader::read` returns `Result<Span<const Byte>, Error>` over the mapped flash bytes without copying, `flashrom::init` owns the region base and size, sets `FMC_WSEN.BPEN` so the recorder's 1-to-0 superblock writes store the bitwise AND and raise no `PGERR`, and leaves the FMC locked, while the `Writer` unlocks the FMC for its lifetime and relocks at destruction, so holding the writer is the write permission; `Writer::erase`/`write` block per operation (45/300 ms continuous page erase, 37.5/86 us per-word programs with interrupt windows between words, 322 ms worst case being erase only, premise OI-21) and return a `Status`, range and alignment violations end in `platform::reboot_abnormal` before the FMC is commanded, and there is no FMC interrupt, no `ENDIE`/`ERRIE` bit and no priority-2 handler; state `Size = UintPtr` as a plain alias and add a `Result<T, E>` sketch with the confirmed `has_value`/`value`/`error` accessors that copies or moves its held payload and stores a reference payload as a pointer through a partial specialization, so a reference result stays assignable; confirm the two gpio `[P]` points (the SYSCFG clock inside `configure_pin_exti`, which is `RCU_APB2EN.CFGCMPEN`, and `toggle_pin` kept), closing Section 2.2 to `[C]`, and defer the factory-prompt mechanism to the console review; rewrite the wait model of Section 1.3 to the `EventCallbackRegister`/`EventCallback` function-pointer declarations as directed (`add<Event>()` and `set_event<Event>(...)` name the value, a trivially copyable payload of at most 8 bytes travels to the callback with the latest post winning, a failure reason is the event's own parameter, there is no `std::function` and no closure, and `FunctionResult`/`IsVoidFunctionPointer` live in the `base` trait subset); insert the flash driver as Section 2.12 and shift Recorder through Log down to 2.13-2.17, updating every cross-reference; replace the recorder's `ENDIE`/`ENDF` completion paragraph with the synchronous writer text and state the BPEN rule in the superblock layout; remove the asynchronous-flash remnants from the architecture: the FMC ISR row, `Irq::Fmc` and priority 2, the recorder wake source, the FMC gate claims (the FMC needs no software gate because `RCU_AHBEN.FMCSPEN` gates only in Sleep mode), the startup naming and the wait-state text, which now states that `WSCNT` is effective only under `WSEN` and `platform::init` writes neither at zero wait states; add the flash driver to the `Init` state and update Section 4 with `Size`, `Result`, `Span`'s `Size` parameters, the callback declarations, the flashrom interface bullet and the corrected recorder `is_busy` and `platform::init` text; update Sections 1.2.1, 1.3, 1.4, 1.5, 1.6, 1.7, 2.1, 2.2, 2.12, 2.13, 2.15, 3.1 and 4 |
| 0.78 | 2026-12-14 | Rename the `1wire` module and task to `one_wire` as directed (the name is a namespace, and Rust-style module names are snake_case with lowercase acronyms) throughout the live text, leaving the historical rows and the prose "1-wire" unchanged, and write the module review as Sections 2.4.1-2.4.3: the two `Bus` service objects are created by `init` in module-private `SharedPtr`s and fetched through `get_bus(Which)`; one operation per bus is in flight and each submit method returns false while the slot is occupied; a submit stores the operation in the bus's request slot and posts one module-private request event in the caller's context, needs no lock because the task cannot run before that wake, and the task clears the slot before posting, so a consumer that finds the slot free always has its completion pending and issues the next operation only after the callback ran; completion events are typed (`ResetDone` carries `Presence`, `ReadBitDone` the sampled level, `WriteDone` and `ReadDone` none) and the byte transfers are batched into non-blocking `write_bytes`/`read_bytes` over a caller span that must stay alive until the completion event, so a nine-byte scratchpad read is one request while the bit primitives remain for the ROM search; a reset's masked region covers the release, the stuck-low check and the presence sample, and `Presence::StuckLow` restores the pin and counts as a bus failure for the group; each byte request runs eight slots with one critical section per timing-critical edge and unmasked stretchable waits between them; propose the slot constants (500 us reset low, 75 us presence sample, 8 us write-1, 65 us write-0, 12 us read sample, 70 us slot, 500 us presence cycle) against the DS18B20 limits; a request holds a strong copy of its bus and the task clears both slots on shutdown; `init` opens the pins, starts TIMER16 and registers the task at priority 3 without interrupts; the ROM search stays in `control` at about 190 slots per pass, roughly 15 ms including the switches and about 60 ms per bus in the 1 s sensor cycle; update Sections 1.1, 1.5, 1.6, 2.1, 2.4, 4 and 5 |
| 0.79 | 2026-12-14 | Apply the dictated Doxygen layout to every documented declaration and state it in `AGENTS.md`: one command group per paragraph separated by a blank line, in the order `@brief`, body prose when the brief needs context, `@note` for caller requirements, `@tparam`, `@param` for every parameter with its direction (`[in]`, `[out]` or `[in, out]`, names aligned), and `@return` last; reflow the blocks shown in Sections 2.3.1, 2.4.2, 2.12 and 4 to that layout, adding `@brief` lines and marking the output parameters (`receive`'s span and `read_bytes`' span), with every statement's content unchanged; no interface or behavior change |
| 0.80 | 2026-12-14 | Move the ROM search into the `one_wire` module as one request as directed, superseding the search part of 0.78: `Bus::search(Span<RomId> out)` runs the whole enumeration in the task - each pass resets, samples the value and its complement per bit position, writes the chosen direction and records the last divergence for the next pass, and the 64th position completes one ROM ID - and the pass loop ends when a pass finds no new divergence, a reset reads stuck low, a read pair of two zeros appears or `out` is full; `SearchDone` carries the written count, the IDs travel through the caller's ROM array (the new `RomId` holds the 64-bit code with the family code in the low byte and the CRC8 in the top byte) and so stay out of the 8-byte payload path, and the reported codes are unchecked, with the sensor layer applying CRC8 to each and ignoring a code that fails; the public `write_bit`/`read_bit` leave the interface because the module drives the search slots itself, so the protocol layer keeps only reset, byte transfers, match/skip ROM selection, `Convert T`, `Read Scratchpad` and CRC8; the CTRL-first bound grows to a search under 150 ms with the eight-device cap, and the search-cost bullet now counts 192 slots per pass, about 15 ms without task switches; update Sections 1.5, 1.6, 2.4, 2.4.2 and 2.4.3 |
| 0.81 | 2026-12-14 | Apply the dictated comment forms to the declaration listings: class, struct, enum and function comments are `/** ... */` blocks above the declaration; function-pointer types count as functions and carry the same block with the call contract (`EventCallback` now states its signature and call context, `Isr` its interrupt contract, and the two `EventCallbackRegister` specializations their no-argument delivery), plain aliases keep a `///<` line (`Size`, the six chrono aliases `Second`, `Milli`, `Micro`, `Seconds`, `Milliseconds` and `Microseconds`, and the two `SteadyClock` member aliases), and member, constant and enumerator comments stay `///<` lines; every class, struct and enumeration in the listings gains a block brief, so the service interfaces gain comments for `Bus`, `Port`, `Reader`, `Status`, `Error`, the event, presence and selector enums, `Irq`, the gpio enumerations and `PinConfig`, and the Section 4 base and state types (from `Byte` through `SteadyClock` and from `FanMode` through `RamStats`), and the `//` comments of Sections 1.6, 2.2, 2.7.1 and 4 are converted; every `///` declaration comment of Sections 1.3, 2.3.1, 2.4.2, 2.12 and 4 takes the block form with the 0.79 paragraph layout unchanged inside; state the rule in `AGENTS.md` (functions, types and function-pointer/functor types carry `/** ... */` blocks; values and plain aliases carry `///<` lines); no interface or behavior change |
| 0.82 | 2026-12-14 | Apply the review answers to `one_wire` (Section 2.4): keep `Presence{Absent, Present, StuckLow}` as proposed, and re-pick every slot constant away from both ends of its DS18B20 limit as directed - reset low 600 us, release-to-stuck-low check 8 us, presence sample 68 us inside the guaranteed 60-75 us low window, write-1 low 8 us, write-0 low 80 us, read low 3 us with the sample at 8 us, slot end 90 us and presence cycle end 600 us - and recompute the dependent figures: a byte is 720 us, a nine-byte scratchpad read about 6.5 ms, a search pass 192 slots about 18 ms including its reset cycle, and four passes about 75 ms per bus; the earlier 150 ms CTRL-first search bound no longer holds at the new slot length (eight devices mean nine passes, about 166 ms), so the bound is set to under 200 ms, the most reliable figure with the eight-device cap; settle the critical-section form on BASEPRI as the most reliable choice, leaving the priority-0 EXTI (PA15 and the F1/F2 fan edges) unmasked so undervoltage detection never waits for bus timing, with the 7 us slot margins absorbing a short preemption; Section 2.4 closes to [C], and the slot and latency measurements stay bench items (OI-38); update Sections 2.4, 2.4.1, 2.4.2, 2.4.3 and 6 |
| 0.83 | 2026-12-14 | Rewrite Section 2.5 as the `sensors` module proposal: taskless, its code and bus traffic run in the `control` task over the two `one_wire::Bus` copies fetched when the task begins, with one `sensors::Cycle` per group holding the protocol state; a 1 s sensor tick starts each cycle and skips the tick whose previous cycle is still running, so the period is 1 s nominal and best-effort; each cycle searches both buses, broadcasts skip-ROM `Convert T` (`0xCC 0x44`), waits 750 ms from the later write, then per used ROM ID runs reset and match ROM (`0x55` plus eight bytes) and reads the nine scratchpad bytes, checks the Dallas CRC8 and applies the pairwise consensus; the budget with three devices per bus is about 990 ms (searches ~150 ms, `Convert T` ~5 ms, the wait 750 ms, six transactions ~85 ms), and an FMC stall of up to 322 ms or extra devices stretch one cycle past its tick, which is skipped once (OI-43 measures it); the cycle keeps running during self-test, factory test and undervoltage, and the factory sensor step triggers one cycle and judges both groups from its published result; before the first complete cycle a group reports the new zero enumerator `SensorGroupStatus::Unknown` (the fault layer ignores it; the console prints the `unknown` token); `sensors` publishes the unfiltered S16 1/16 degC average, and the 30 s EMA filter moves into the temperature control code of Section 2.9.1, whose loop holds and skips its threshold tests while a group is `Unknown`; the command set is three groups (skip-ROM `Convert T`, match ROM, read scratchpad), a failed transaction or CRC8 mismatch is retried once inside the same cycle before it counts, failures count per ROM ID and a valid reading clears the counter, the +85 degC power-on scratchpad value is accepted as a normal reading (a 1 degC outlier against two plausible devices, and all three resetting together is not credible), more than three devices use the three lowest ROM IDs and raise the group to `Warning` at least, and fewer than three enumerated devices are `Severe` at once; consensus keeps the confirmed pairwise rule and proposes the two-reading (consistent pair `Warning`, otherwise `Severe`), one-reading (`Severe`) and third-consecutive-failure (`Severe`) cases, with the average rounding from 1/48 degC to 1/16 degC; add the `sensors::Cycle` class listing in the dictated comment form, the new Section 3.3 sensor cycle state table and the OI-43 bench item; update Sections 1.5, 1.6, 2.3.4, 2.9.1, 4, 5 and 6 |
| 0.84 | 2026-12-14 | Apply the review answers to `sensors` (Section 2.5): the group reading is delivered through an async callback that returns the value and the status, and a missing value is NaN as directed (`sensors::ReadingCallback`, `F32` degC; NaN when the completed cycle published no value), which replaces the proposed `Unknown` status - `SensorGroupStatus` keeps `Ok`/`Warning`/`Severe`, the console rows lose the `unknown` token, and `SensorGroupReading` gains `has_value` for the console copy (the consoles still never format `F32`); the float policy follows the directive: the `sensors` sources join the whitelist and the group reading callback is the one module boundary inside the `control` task that carries `F32` (Sections 1.2.1 and 5, requirements NFR-013); the two- and one-reading consensus cases and the immediate in-cycle retry are confirmed (`[C]`), while the chain case (OI-28) and the rounding stay proposals; the filter stays in the sensor module as answered (`6b`), so the delivered value is a 30 s exponential moving average over the actual interval between published values, the first value initializes it, and a cycle without a value neither updates it nor delivers a value (Section 2.9.1 now only consumes the callbacks); the fixed 1 s sensor tick is removed after the review question about a period in a taskless module - the module owns no timer, the control entry starts the first cycle, every `Publish` starts the next one, and the pace is set by the 750 ms conversion (~990 ms per cycle, OI-43); Section 3.3 now runs `Publish` -> `Search`, the `control` task row loses the sensor tick, and Section 5 records the continuous cycle; the factory sensor step waits for the next completed cycle; update Sections 1.2.1, 1.5, 1.6, 2.3.4, 2.5, 2.9.1, 2.15, 3.3, 4, 5, 6 and `docs/requirements.md` NFR-013 |
| 0.85 | 2026-12-14 | Apply the follow-up `sensors` review answers: the console may use single-precision floating point for output as directed, because it has to print the values - the `firmware/source/console/` files that format numeric output join `FLOAT_ALLOWED_SOURCES`, the console converts the integer status snapshots to `F32` degC locally, and no float is stored in shared state or crosses a task boundary (Sections 1.2.1 and 5, requirements NFR-013); the chain case (two consistent pairs) is confirmed as answered (`3A`: use the common median device and report `Warning`), which closes OI-28 and leaves only the console-copy rounding as a proposal in Section 2.5.3; the sensor cycle period moves out of the sensor module into the `control` module review as directed - Section 2.5.1 now states that the module owns no timer or period, one cycle takes about 990 ms, and the `controller` module decides when a cycle starts (Section 2.9), so Section 3.3 returns `Publish` to `Idle`, the factory step keeps waiting for the next completed cycle, and OI-43 measures the cycle duration without the pace; update Sections 1.2.1, 1.5, 2.5.1, 2.5.3, 3.3, 5, 6 and `docs/requirements.md` NFR-013 |
| 0.86 | 2026-12-14 | Give `sensors` an asynchronous interface as directed: each completed cycle posts `Event::ReadingDone` through `base::IWatched<Event>` with a five-byte `Reading` payload (the filtered `F32` degC value, NaN when the cycle published no value, and the consensus status), the `ReadingCallback` alias and constructor parameter are removed, `Cycle` inherits `IWatched<Event>`, and `base::EventCallbackRegister<sensors::Event::ReadingDone>` declares `void (*)(sensors::Reading)`; the control watcher registers once with `add<Event::ReadingDone>(*cycle, ...)`, so the reading arrives like every other service completion; state that the cycle owns no task and no watcher and that the control code binds it to its own watcher in both directions (it registers `ReadingDone` on the cycle and forwards each bus's `one_wire` completions into the matching cycle), with the handles dropped before the cycles are destroyed; update Sections 1.2.1, 2.5, 2.9.1, 3.3 and 5 |
| 0.87 | 2026-12-14 | Replace the function-pointer callback model with functors as directed, so a callback carries its state in its captures and needs no reserved parameter: `base::EventPayloadRegister<Event>` maps an event value to its payload (`EventPayload` is `void` when the value carries none), the two `add<Event>()` overloads accept any callable that matches the payload and are constrained by the new `base::CallableWith<F, A...>` concept, and the watch entry stores the functor in one `base` allocator block with an invoke thunk, so `add` allocates once and dispatch never; the sensor `Cycle` constructor takes the task's watcher and registers its four `one_wire` completion callbacks as lambdas capturing `this`, which removes the controller-side forwarding and the group payload; the `EventCallbackRegister`/`EventCallback` pair, `FunctionResult` and `IsVoidFunctionPointer` are removed; update Sections 1.3.1, 1.3.2, 2.4, 2.5 and 4 |
| 0.88 | 2026-12-15 | Separate waiting from dispatch as directed: `Watcher::wait()` blocks until an entry is pending and `dispatch()` runs one pending callback without waiting - the check-and-park moves from `dispatch()` into `wait()`, which runs no callback and consumes no entry, and `dispatch()` returns at once when nothing is pending; the task loop becomes `wait()` then `dispatch()`, an unbounded wait is `wait()` and a timed-out wait leaves later events for the next `wait()` or `dispatch()`; update Sections 1.1, 1.3.1, 1.3.2, 1.6 and 4 |
| 0.89 | 2026-12-15 | Rename `sensors::Cycle` to `sensors::TemperatureReader` as directed, so the class name states that it reads temperature instead of reading like the measurement cycle it runs; the class listing, its constructor, the prose and the interface summary in Sections 2.5, 3.3 and 4 are updated, while "cycle" remains the name of the measurement cycle |
| 0.90 | 2026-12-15 | Move the sensor conversion wait behind a watcher deadline callback as directed: `Watcher::add_deadline(TimePoint<Milliseconds>, callable)` registers a one-shot nullary callback carrying the same `WatchHandle` as an event subscription; an expired deadline joins the pending list in deadline order, wakes `wait()` and the bounded waits through the scheduler's sleeper list, and runs from `dispatch()` in the owning task; each `TemperatureReader` keeps the task watcher reference and arms its 750 ms deadline from the `Convert T` `WriteDone` callback, starting that group's scratchpad reads from the deadline callback, so `on_conversion_done()`, `waiting_conversion()` and `conversion_deadline()` leave the public interface and the control task only calls `start()` and dispatches `ReadingDone`; update Sections 1.1, 1.3, 1.3.1, 1.3.2, 1.5, 1.6, 2.5, 2.5.1, 2.5.3, 3.3 and 4 |
| 0.91 | 2026-12-15 | Rename `sensors::TemperatureReader::start()` to `read()` as directed, so the call names the reading it starts; update the class listing and the prose and state table of Sections 2.5, 2.5.1, 2.5.3 and 3.3 |
| 0.92 | 2026-12-15 | Apply the `fan_control` review answers: replace event payload structs with move-only `base::EventCallback<Args...>` direct argument packs and `EventCallbackRegister`; add global `FanMode`/`FanFaultReason`/`FanFault`, `min_pwm_learned`, and the `fan_control` setter plus asynchronous `Tester` interface; remove the `min_pwm + 5` restart threshold and use the learned floor or the 50% default; move every upward PWM change in every mode through one bottom-layer anti-inrush scheduler with FG-adaptive or fixed-time staircase; specify PI handoff, FG ISR four-period ring, F4 count-only sampling with the 100-count sanity bound, full-speed 100-20000 RPM validation, cancel/abort commit and restore rules, and tested-channel-only self-test override; make the power-on self-test asynchronous from the started tasks and update console/status/Appendix A, budget, open issues and interfaces accordingly |
| 0.93 | 2026-12-15 | Set the anti-inrush default when FG is unavailable, invalid or unresponsive to 1 percentage point per second per fan (10 points over 10 s), independent of the active channel count and phased in round-robin order, replacing the 5%-per-turn and 2 s staircase; when FG is valid, the scheduler chooses the upward step and interval from measured FG feedback with the 1%-per-second staircase as fallback; apply the same default to self-test search/ramp and upward restore, record the first applied stable FG duty at 1-point resolution, and update Sections 2.7.2-2.7.5, 2.8.2, 2.8.3, 3.4, 5 and 6 (OI-13, OI-44) |
| 0.94 | 2026-12-15 | Apply the `fan_control` review directives: make FG-valid acceleration runtime FG-adaptive on every upward path including self-test, with no fixed step/interval table or per-mode profile; unify single-channel and all-channel self-tests so each tested channel is detached from speed control, has its fault cleared, runs the same test procedure, and on completion adjusts control parameters (`min_pwm`/`min_pwm_learned`) and determines its new fault; cancel or abort restores the in-progress pre-test fault; remove the resolved single-channel side-effect OI-35 and update Sections 1.8, 2.3.5, 2.7.4, 2.7.5, 2.8, 2.13.8, 3.4, 3.5, 5 and 6 |
| 0.95 | 2026-12-15 | Apply the `fan_control` review directives: store learned start floors per fan (`min_pwm[i]`, `min_pwm_learned[i]`, console `fan1_min_pwm` to `fan5_min_pwm` and `fan1_min_pwm_learned` to `fan5_min_pwm_learned`), learn each completed channel independently, update the 48 B record layout, outer-loop floor, parameter manager, status, Appendix A and requirements; remove OI-36 because the console write lock belongs to the console module, not `fan_control` |
| 0.96 | 2026-12-15 | Confirm the outer-loop floor rule as directed: raise the shared command's lower limit to the highest of the five per-channel effective start floors, so a higher-floor channel raises the shared floor for all fans; no other behavior change |
| 0.97 | 2026-12-15 | Add the shared `min_speed_percent` user parameter as directed: 0-100 percent of `max_rpm`, default 0, staged and persisted in the record; while modulating the outer loop's running floor is the higher of the effective start floor and `min_speed_percent`; update console commands, status, record layout, parameter manager, factory defaults, budget, open issues and requirements |
| 0.98 | 2026-12-15 | Add batched recorder parameter access as directed: `recorder::load` fills the recorder RAM image, `recorder::set` replaces that image without touching flash, and `recorder::save` writes it as one record and reverts the image on failure; `update` and self-test end commit through one `set`/`save` sequence instead of writing per field or completed row; the controller snapshot stays the runtime parameter source; update Sections 2.13.8, 2.14 and 5 and `docs/requirements.md` FR-022 |
| 0.99 | 2026-12-15 | Make the console the sole trigger of `recorder::save` as directed: the controller calls only `load` and `set`, `update` lets the console save once after the controller prepares the candidate image and publishes only after save succeeds, and self-test end lets the console save once when the controller reports the threshold met; no other module calls `save`; update Sections 2.3.4, 2.13.8, 2.14 and 5 and `docs/requirements.md` FR-022 |
| 1.00 | 2026-12-15 | Make the recorder RAM parameter image the shared current parameter set as directed: `recorder::load` copies the image (the first boot call performs flash recovery), `fan_control` also loads parameters and updates its learned `min_pwm`/`min_pwm_learned` fields through `recorder::set`, the controller reloads and republishes its snapshot after each learned row, and only the console calls `save`; add the `recorder` dependency to `fan_control` and update Sections 1.6, 2.7.1, 2.8.3, 2.13.8, 2.14, 5 and `docs/requirements.md` FR-022 |
| 1.01 | 2026-12-15 | Add the fan layer's own parameter setter as directed: `fan_control::set_parameters` atomically replaces the fan task's runtime copy of `nominal_rpm`, `max_rpm`, `min_pwm` and `min_pwm_learned`; the controller calls it after boot load, a successful `update` save and factory defaults, while a self-test learned row updates both the recorder image and the runtime copy in place; update Sections 1.6, 2.7.1, 2.8.3, 2.13.8, 2.14, 2.15, 5 and `docs/requirements.md` FR-022 |
| 1.02 | 2026-12-15 | Split active conditions from log history as directed: add the taskless `error_status` module holding a fixed table of current warnings, protections and faults, with owning modules publishing and clearing entries and the console reading a snapshot for `errors`; keep `log` as volatile history only, with no calls between the two; update Sections 1.1, 1.5, 1.6, 2.3.3, 2.3.7, 2.15, 2.17, 2.18, 4, 5 and `docs/requirements.md` FR-027, FR-042, NFR-017 and acceptance tests |
| 1.03 | 2026-12-15 | Move the `errors` command into the `error_status` module as directed: `error_status` owns the command body's schema, field tokens, fixed messages and row rendering through `ErrorEntry` and `ErrorRow`, with `render` returning static text views; move the detailed command body from Section 2.3.7 to Section 2.18 and leave the console only parsing, snapshots, CSV rows, framing and CRC; update Sections 1.1, 1.5, 1.6, 2.3.3, 2.3.7, 2.18, 4, Appendix A and `docs/requirements.md` FR-027 |
| 1.04 | 2026-12-15 | Apply the `log` review answers: remove the RAM ring, cache and snapshot and forward complete CSV rows live to registered line devices (`log::Device`, `log::register_device`, move-only RAII `log::DeviceHandle`, multiple registrations up to `LOG_DEVICE_CAPACITY`, console-supplied device and notification); use `base::StringView` and the `base::Writer`/`FormatString` facility instead of `char*` and the custom printf subset; keep transient `LogEntry` and the 32-bit sequence consumed by every call; raise the single-line text cap from 47 bytes to `LOG_TEXT_CAPACITY` 512 bytes with truncation and CR/LF/NUL replacement, and set `LOG_LINE_CAPACITY` to 1088 bytes for worst-case quoting; remove the `boot` log entry and `Boot` token, add no `led` tag, and leave log and `led` unrelated; update Sections 1.1, 1.5, 1.6, 1.7, 2.1, 2.3.1, 2.3.3, 2.3.7, 2.17, 2.18, 4, 5, Appendix A and `docs/requirements.md` FR-027, FR-035, FR-042, NFR-015 and acceptance tests |
| 1.05 | 2026-12-15 | Move log formatting from per-call stack buffers to one fixed module-private entry/row workspace under one bounded critical section at the priority-2 `BASEPRI` threshold, keeping PA15 and SysTick live; update Sections 1.3, 1.5, 1.6, 2.17, 4, 5 and `docs/requirements.md` FR-042, NFR-015 |
| 1.06 | 2026-12-15 | Apply the `log` interface directives: replace the central `LogModule` enum and fixed token list with per-namespace `inline constexpr base::StringView LOG_MODULE_NAME` constants carrying the namespace names (`controller`, `fan_control`, `sensors`, `console`, `recorder`), and make `LogEntry::text` a `base::LinearBuffer` with capacity `LOG_TEXT_CAPACITY` and a used length with no terminator; add one-shot `log::init()` to reserve the fixed workspace buffers once at startup and bounded module-private sinks that sanitize and truncate at capacity; update Sections 1.7, 2.3.7, 2.17, 4, 5, Appendix A and `docs/requirements.md` FR-042, NFR-015 and the log-command acceptance test |

---

## Appendix A. Console command reference

Sections 2.3 and the module sections it references are the normative
definition. The table lists the fifteen
commands, their usage and the success body shape; the fenced blocks after it
are complete framed exchanges. Every response uses CRLF and a terminating
blank line; every other line, the column-name row included, ends with
`#<CRC32>`. Examples use USART0, omit the terminating blank line, and
abbreviate bodies that hold one row per item. A `#` always separates the
payload text from its CRC-32; a command may append the same `#<CRC32>` suffix
as an optional checksum, defined in Section 2.3.2. The plain command is the
human form for terminal use; host software uses the checksummed form.

| Command | Usage | Success body |
| --- | --- | --- |
| `set` | `set NAME VALUE` | Header only |
| `get` | `get {NAME...\|all}` | `name,value,staged` column-name row, then one row per name |
| `discard` | `discard {NAME\|all}` | Header only; a named discard with no staged value adds one `message` row |
| `reset` | `reset {all\|NAME}` | Header only |
| `update` | `update` | Header only |
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | `fan,result,detail,rpm,start_pwm` column-name row, then one row per completed fan; runs through the asynchronous `Tester` while the issuing console waits for `TestDone` |
| `test factory` | `test factory` | Header only; the start returns immediately, and questions are plain-text lines on the control console, also polled from `status`; the answers `yes`, `no` and `abort` are prompt tokens, not commands |
| `test led` | `test led {ready\|fault} {on\|off\|blink\|untest}` | Header only |
| `reboot` | `reboot` | Header only; flushed, then all fans off, pins reset and MCU restarts |
| `version` | `version` | `key,value` column-name row and the `fw_version`, `build_date`, `build_id`, `protocol` rows |
| `status` | `status` | `key,value` column-name row and every key in Section 2.3.7 |
| `errors` | `errors` | `type,level,device,message` column-name row and one row per active condition; only the column-name row when none is active |
| `log` | `log {error\|warning\|info\|debug}` | `time_ms,level,module,message` column-name row, then rows received live at or above the level while the stream is active; no replay |
| `help` | `help [COMMAND]` | Plain text, one `<text>#<CRC32>` line per entry, no column-name row |
| `echo` | `echo {on\|off}` | Header only; per console and not persisted |

The `log` body is a live stream: rows arrive only while the subscription is
active, no past entries are replayed, and the console module defines its end
framing.

`set` accepts the seven user parameters `name`, `nominal_rpm`, `max_rpm`,
`min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`; `get` also
accepts `fan1_min_pwm` to `fan5_min_pwm`, `fan1_min_pwm_learned` to
`fan5_min_pwm_learned`, `ctrl_temp`, `env_temp`, `fan1_rpm` to `fan5_rpm` and
`all`; `reset` and
`discard` accept `all` or one user parameter and reject every read-only name.
Section 2.3.4 has the full matrix.

Parameter commands:

```text
OK,USART0,set max_rpm 8000#F88E0859
<empty line>

OK,USART0,get max_rpm#F1D69CCE
name,value,staged#55EADA29
max_rpm,8000,#B927947B
<empty line>

OK,USART0,get ctrl_temp fan1_rpm#DAA6FA21
name,value,staged#55EADA29
ctrl_temp,27.5000,#579DCF82
fan1_rpm,7800,#1138D17F
<empty line>

OK,USART0,discard all#EAC5126C
<empty line>

OK,USART0,reset target_temp#2509440C
<empty line>

OK,USART0,update#C15FF613
<empty line>
```

Test commands:

```text
OK,USART0,test fan all#F693DB22
fan,result,detail,rpm,start_pwm#266A86E9
1,pass,ok,7800,25#06349511
2,pass,ok,7750,25#6C18F330
<empty line>

OK,USART0,test factory#F96E7158
<empty line>

FACTORY: reply yes to run, no to cancel
OK,USART0,yes#4B1D08FA
<empty line>

OK,USART0,test led fault blink#DFBCF4E5
<empty line>
```

A test row's `detail` is `ok`, `early_aging`, `replace`, `no_fg`, `unstable`,
`out_of_range`, `undervoltage` or `canceled`. A canceled or aborted test keeps
completed rows committed and emits a canceled row only for the fan in progress.

System and read commands:

```text
OK,USART0,reboot#982947E7
<empty line>

OK,USART0,version#652511D0
key,value#72FF5A94
fw_version,0.1.0#C02EC9B2
build_date,2026-12-08#4144AA8C
build_id,dev#61CF17D2
protocol,1#B72D4E05
<empty line>

OK,USART0,status#227AA677
key,value#72FF5A94
protocol,1#B72D4E05
state,Run#9603AFDB
<empty line>

OK,USART0,errors#652B9076
type,level,device,message#6FBEEF3D
early_aging,warning,fan2,below 90% of nominal speed#ED5DF866
<empty line>

OK,USART0,log info#2501D020
time_ms,level,module,message#F2FACF2E
12500,warning,fan_control,fan3 FG lost#F5D4765E
43020,info,controller,all fans passed#55F14F10
<empty line>

OK,USART0,help#FADBA6DF
set NAME VALUE - stage one parameter value#BFB0CA57
get {NAME...|all} - print parameters#39A7494C
<empty line>

OK,USART0,echo off#48191916
<empty line>
```

A rejected command uses a `FAILED` header and exactly one code row; there is no
column-name row:

```text
FAILED,USART1,set max_rpm 99999#E7560800
E_RANGE,value out of range#C585EF5D
<empty line>
```

```text
FAILED,USART1,get#DD50CBA2
E_ARGUMENT,get needs names or all#1101D6AB
<empty line>
```

Commands are echoed byte for byte, so a line that needs CSV quoting is quoted
in the header:

```text
FAILED,USART1,"bogus, x"#ACDA41EB
E_UNKNOWN_COMMAND,unknown command#BC42EC4D
<empty line>
```

A bad command checksum fails before the command runs:

```text
FAILED,USART1,update#EF416B7F
E_CHECKSUM,checksum mismatch#4D846279
<empty line>
```

The stable error codes are `E_SYNTAX`, `E_UNKNOWN_COMMAND`, `E_ARGUMENT`,
`E_RANGE`, `E_STATE`, `E_BUSY`, `E_CHECKSUM` and `E_STORAGE`. The header CRC
covers the status through the echo field; a body CRC covers the row text
before its final `#`. The CRC-32 check value for `123456789` is `CBF43926`.
The `help` text in the examples is illustrative; the installed help text is
authoritative.

`set`, `get`, `discard`, `reset` and `update` use `E_ARGUMENT` and `E_RANGE`,
and `update` can also return `E_STORAGE`. `test fan`, `test factory` and
`test led` use `E_BUSY` and `E_STATE` as described in Sections 2.3.5, 2.3.6
and 2.10. `help <unknown>` returns `E_UNKNOWN_COMMAND`.
