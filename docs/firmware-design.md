# Fan Controller Firmware - Design

**Status:** Draft v0.87 for review. This document does not approve implementation.
**Date:** 2026-12-14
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
| log: leveled RAM log ring, snapshot for console read-out           |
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
- `base` owns the asynchronous wait framework (`IWatched`/`Watcher`), the
  minimal freestanding chrono (`Duration` and `TimePoint` templates with
  the `Seconds`, `Milliseconds` and `Microseconds` aliases), containers
  and ring buffers. `dispatch()` parks the calling task through a `WaitPort`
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
- `log` keeps a bounded volatile history. Tasks log through it in their own
  context; drivers return status to the caller, which logs the event. Nothing
  in `log` is persisted.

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
  the `Reading` payload of the `sensors::Event::ReadingDone` event, and the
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
  and do not use the watcher. Tasks do not poll peripherals. [C]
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

The wait model covers only I/O with latency: 1-wire transactions, UART DMA
transfers and similar operations that must wait for hardware. Register-level
accesses that complete immediately — a GPIO write, a timer compare update, a
peripheral status read — are ordinary synchronous driver calls; they never
take the watcher lock, allocate an entry or cause a context switch. Flash
program and erase are synchronous calls as well, because the core cannot run
during an FMC operation (Section 2.12). [C]

The wait side has a provider half and a consumer half:

| Half | Type | Role |
| --- | --- | --- |
| Provider | `IWatched<Event>` on `IWatchedImpl` | A service posts one of its event values |
| Consumer | `Watcher` | A task waits for any of its services, events and callbacks |

Both halves live in `base`. `Watcher::dispatch()` crosses into the scheduler
through the `WaitPort` interface, which `schedule` implements; this is the
only route from the wait framework to task switching.

The event type is a 16-bit `enum class`, so every service owns a distinct,
type-checked set of events. A value may also deliver a payload: the service
specializes `EventPayloadRegister` once per value that carries data, and the
primary declares none, so `EventPayload<Event>` is `void` for the values
without one:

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

} // namespace uart

/**
 * @brief Maps `one_wire::Event::ResetDone` to its payload (Section 2.4).
 */
template <>
struct base::EventPayloadRegister<one_wire::Event::ResetDone>
{
    using type = one_wire::Presence; ///< Presence the reset sampled.
};
```

Callbacks are functors: a lambda captures exactly the state its callback
needs, so a callback reaches its owner without module-level state and
without a parameter reserved for it. `add<Event>()` takes the service and
the callback and returns a move-only RAII `WatchHandle`; the two overloads
enforce the payload, so a value whose `EventPayload` is `void` accepts a
nullary callable and a value that carries a payload accepts a callable
taking that payload:

```cpp
template <auto Event, typename F>
    requires IsEnum<decltype(Event)> && IsVoid<EventPayload<Event>> &&
             CallableWith<F>
WatchHandle add(IWatched<decltype(Event)>& service, F&& callback) noexcept;

template <auto Event, typename F>
    requires IsEnum<decltype(Event)> && (!IsVoid<EventPayload<Event>>) &&
             CallableWith<F, EventPayload<Event>>
WatchHandle add(IWatched<decltype(Event)>& service, F&& callback) noexcept;
```

The two constraints are disjoint and together exact, so a callable that
matches no overload - wrong arity or wrong payload type - fails the build.
`IWatchedImpl` is the non-template implementation that keeps the service's
node table and the post function; `IWatched<Event>` binds a service to its
enumeration, so a post or a registration that names a value of another
service's enumeration fails the build.

A service posts from its interrupt or worker path:

```cpp
void Port::on_rx_data()
{
    this->IWatched<Event>::set_event<Event::RxData>();
}
```

A value whose `EventPayload` is not `void` carries that payload; it must be
trivially copyable and at most 8 bytes, which covers a status structure or a
small index, and a failure reason travels as the payload of the event it
belongs to instead of a generic detail field. The service passes the argument
with the post, `set_event<Event>(value)`. The node stores the payload
type-erased until the callback runs, and the entry's invoke thunk
reconstructs it through the event's payload type; a repeated post replaces
the stored payload, so coalescing keeps the latest. A value with a `void`
payload posts with no argument; UART's two events and `one_wire`'s
`WriteDone` and `ReadDone` carry none, and the payload path exists for the
services whose events report a result.

A task owns one `Watcher`, registers any number of watched services, events
and callbacks, and dispatches them in its own context:

```cpp
base::SharedPtr<uart::Port> console = uart::usart0();
WatchHandle rx = watcher.add<uart::Event::RxData>(
    *console, [console] { on_rx(console); });
WatchHandle tx = watcher.add<uart::Event::TxDone>(
    *console, [&sent] { sent = true; });

while (running)
{
    watcher.dispatch(); // run at most one callback, then return
}
```

`WatchHandle` owns the registration and the functor: destroying it removes
the registration and destroys what the lambda captured, so the captures must
stay valid until then and a callback may rely on them for the whole
subscription. `dispatch()` runs at most one callback per call, in the task
that owns the watcher, and returns; the callback runs with the watcher lock
released, so it may post events, take other locks or register and remove
watches. There is no `std::function`: the entry's invoke thunk is the whole
adapter, and only `add` allocates, once per registration. [C]

The same service may be registered by more than one watcher, and every watcher
that registered the fired event is woken. In the normal design a service is
watched by one task, so posting costs one index lookup and one list append.

#### 1.3.2 Watcher internals

A `Watcher` keeps two structures:

- A pending list of watch entries that are ready to run. A watch entry is one
  callback registration; it holds the callable's storage block with its
  invoke thunk, its event node and the pending link.
- A two-level index: watched service → event → the watch entries registered
  for that pair. Each `(service, event)` node carries a trigger flag, the
  stored payload and the count of its entries that are currently pending.
  `IWatchedImpl` keeps the service side of the index in an intrusive list, so
  posting needs no global search.

`set_event<Event>(...)` takes the watcher lock, finds the service's node for
the value, stores the payload over any earlier one and returns while the
node's trigger flag is set: a repeated event coalesces into the notification
that is already pending, with the latest payload. Otherwise it sets the flag,
appends every watch entry of the node to the pending list, wakes the owning
task through `WaitPort` and releases the lock. When the same service is
registered by more than one watcher, these steps run once per watcher.

`dispatch()` takes the lock. If the pending list is empty, it marks the task
blocked and calls `WaitPort::park()` in the same critical section, so a post
from an interrupt between the check and the park cannot be lost. The port
implementation in `schedule` runs the next ready task or switches to the idle
task and its WFI loop. Otherwise `dispatch()` takes the head entry, clears its
pending flag, unlinks it, clears the node's trigger flag when that was its last
pending entry, releases the lock, reconstructs the argument from the node's
payload through the event's payload type, calls the entry's invoke thunk with
the storage block and the argument and returns.

`wait_for(base::chrono::Milliseconds)` and
`wait_until(base::chrono::TimePoint<base::chrono::Milliseconds>)` are the
bounded forms: they block until an entry is pending or until the deadline
in the `SteadyClock` domain passes, then return `WaitResult::Event` or
`WaitResult::Timeout`. `Milliseconds` is a signed 64-bit count of 1 ms
ticks and `TimePoint<Milliseconds>` a count since the epoch; the wait and
sleep interfaces accept the duration and point of that unit only, because
the scheduler's granularity is the 1 ms tick and `base::chrono` provides no
lossy conversion, so a microsecond quantity cannot silently become an early
deadline. `base::chrono` orders points and tests expiry by the wrapped
difference, which stays correct across the counter wrap for any pair less
than 2^63 ms (about 3 x 10^8 years) apart, so no special case exists. The
relative form passes the duration and the absolute form the time point
through `WaitPort`; `schedule` computes `now() + duration` with the same
modular addition, and a zero duration means an immediate poll. A deadline
is not a sentinel: there is no `forever` value, and an unbounded wait is
`dispatch()`. A timed-out wait leaves any later event pending for the next
`dispatch()`, and a pending entry never disappears before its callback
runs, so the two steps cannot lose an event. [P]

`schedule::sleep_for(clock::SteadyClock::Duration)` and
`schedule::sleep_until(clock::SteadyClock::TimePoint)` park the calling
task for time only: no watcher, no callback, and an already-expired deadline
returns immediately. Both bounded waits and sleeps join the scheduler's
deadline-ordered sleeper list; an unbounded `dispatch()` park does not. An
event post wakes a watcher wait immediately and unlinks its deadline;
expiry is detected in the scheduler's switch path, not in the tick ISR. [P]

The watcher lock is a short interrupt-disable critical section supplied by
`WaitPort`, because providers post from ISRs. The watcher never calls a
callback under the lock. Registrations are made during startup or from the
owning task, and a handle is destroyed in the owning task, where no callback
can be running. Each registration owns one `base` allocator block holding
its functor; `add` creates it and the handle's destruction frees it, so that
allocation stays out of ISRs and off the control path. The entry pool is
sized at compile time; running out is a startup configuration error. [P]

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
| FG edges, F1/F2/F3/F5 | Stage 1 reads the extended `TIMER14` timestamp and posts the edge | Fan task computes the period and runs the speed loop; samples spanning an FMC freeze are discarded |
| FG counter, F4 | No edge interrupt; `TIMER2` counts pulses in hardware and interrupts only after a 65536-pulse wrap | Fan task samples the count against `TIMER14` every control period |
| TIMER14 update | Increments the wrap count of the 64-bit microsecond time | None; readers extend the 16-bit counter |
| USART0/1 IDLE, TC | On IDLE, copy the new RX bytes out of the DMA staging area and post `RxData`; on TC, move the sent line to the sent slot and post `TxDone` | Console task parses and formats |
| DMA0 ch2, ch4 | RX wrap copies the received block into the ring; the TX channels run with their interrupt disabled | Console task parses and formats |
| FWDGT | No interrupt; reset on timeout | Startup detects reset cause |

Interrupt priorities, 0 is the highest: [C]

| Priority | Interrupt |
| --- | --- |
| 0 | IRQ7 `EXTI4_15`: the PA15 undervoltage line first, then the F1 (EXTI7) and F2 (EXTI4) FG edges |
| 1 | SysTick |
| 3 | IRQ5 `EXTI0_1`: the F3 (EXTI0) and F5 (EXTI1) FG edges; TIMER2 (F4 counter wrap); TIMER14 (time-base wrap) |
| 4 | USART0/1 (`IDLE`, `TC`) and DMA0 channels 2 and 4 |
| 15 | PendSV, the lowest |

Priority 2 stays unused: the flash driver is synchronous and raises no FMC
interrupt (Section 2.12).

The part implements the upper four priority bits. `AIRCR.PRIGROUP` keeps its
reset value, which leaves all implemented bits in the preemption field, so the
ordering is strict with no subpriorities; each driver programs its IRQ
priority from a named constant in this table and priorities never change at
runtime. PA15 preempts every other handler; within its shared vector the
dispatcher checks line 15 before the two fan lines, and the fan stage 1 is
sized to finish in under 1 us, so an undervoltage edge never waits a
measurable time for a fan edge. Only the 1-wire bit critical sections mask it,
for at most 100 us (OI-38). PendSV is the lowest exception so a context switch
never preempts any handler.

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
    Timer2, Timer14, DmaUsart0, DmaUsart1,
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

DMA is used only for the two USART consoles. PWM raises no interrupt; the FG
edges and the TIMER2/TIMER14 interrupts are the only timer-domain interrupts.
No timer uses DMA.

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
| `fan` | 4 | 100 ms timer, FG edges, command changes | FG period and count processing, fan channel state machines, per-fan speed loops, sequential ramps, self-test ramp/measure |
| `led` | 5 | 100 ms sleep | READY/FAULT blink patterns |
| `control` | 6 | Conversion deadline, `one_wire` completions, 30 s control timer, fault events, `test factory` request, console input, step timers | Sensor readings, temperature filter, adaptive outer loop, `Off`/`Percent`/`Full` request; DS18B20 sensor cycles (Section 2.5); self-test and factory test sequencing |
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
copies through plain getters — `base::SharedPtr<IFan> get_fan(U32 index)`,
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

The `log` module has no task of its own. A log call copies one entry in the
calling task's context under a short critical section, and the `console` task
reads a snapshot in its own context. No ISR and no fault routine logs.

The registered tasks have distinct priorities (Section 1.5), so the ready set
never holds two tasks of the same priority and no same-priority selection
policy exists. Should two tasks ever share a priority, the one that became
ready first runs first: the order is FIFO. [C]

While factory mode is active, the `fan` task hands the fan outputs to the
`control` task and does not drive them. [P]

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
| `fan_control` | EN/PWM/FG channel driver with its own pin configuration (EN outputs and FG EXTI inputs), the four FG edge handlers (EXTI7/EXTI4/EXTI0/EXTI1), FG measurement (periods from edge timestamps, the F4 count window, the FMC-freeze discard), per-fan speed loop, ramps, self-test support, the `IFan` interface objects and the channel cut at task retirement | gpio, timer, log, base, schedule |
| `led` | READY/FAULT patterns | gpio, schedule |
| `console` | Command parser, status formatting, write-lock client | uart, controller, recorder, log, base, schedule |
| `recorder` | Undervoltage supervisor; record/block/cluster/superblock layout, write and recovery | flashrom, log, base, schedule |
| `flashrom` | FMC ownership (`BPEN`, lock), the zero-based `Reader`/`Writer` over the recorder region, synchronous page erase and word programming with error status | platform, base |
| `controller` | System state, fault arbitration, temperature control, self-test and factory sequencing, parameter manager (staging, validation, published snapshot) | sensors, fan_control, recorder, led, log, base, schedule, clock |
| `schedule` | Scheduler core: task registration and `start_tasks`, task control blocks and stacks, ready selection, the exit service (`IWatched`), the normal reboot `schedule::reboot()` and task retirement, the idle task and its WFI loop with the shutdown return, tick entry, deadline-ordered sleeper list, `WaitPort` implementation and task sleep, critical sections, stack painting and CPU usage statistics | platform, clock, base |
| `log` | Leveled log ring in RAM: fixed-size entries, bounded formatting, snapshot read-out for the console; no persistence | schedule, clock, base |
| `base` | The fixed-width type aliases (`U8`-`U64`, `S8`-`S64`, `UintPtr`, `IntPtr`, `Size`, `F32`, `F64`) and `Byte`, the freestanding equivalent of `std::byte` (a scoped enumeration over `unsigned char` with the standard bitwise and shift operators and `to_integer`; Section 1.2.1), the minimal freestanding chrono (`Duration`/`TimePoint` templates, the `Seconds`/`Milliseconds`/`Microseconds` aliases, exact `duration_cast`, wrapped-difference comparison), the async wait framework (`IWatched`/`Watcher`/`WaitPort`), containers, ring buffers (`RingBuffer`), the linear byte buffer (`LinearBuffer` with a capacity and a used length and its `Span` views), the text types (`StringView`, a non-owning `char` view with a string-literal constructor and text equality, and `String`, which owns text over a `LinearBuffer`), the text sink (`Writer` over either buffer, with inline `Formatter` specializations, the `to_text` hook that formats enumerations and a literal-only `FormatString` checked at compile time), allocator wrapper, smart pointers (`SharedPtr` with atomic counts, `WeakPtr` with atomic `lock` and control blocks kept alive by the weak handles, `UniquePtr` in the move-only array form with a fixed allocator deleter), utility code, the freestanding type-trait subset that classifies template arguments, RAM statistics | 3rdparty/tinyalloc |
| `3rdparty/tinyalloc` | C11 heap allocator, used only inside `base` | none |

The wait framework lives in `base`: a service inherits `IWatched` and posts
from its interrupt or worker path, while its buffers, control blocks and
other state stay in the owning module. A task waits through
`Watcher::dispatch()`, which reaches `schedule` only through the `WaitPort`
interface (Section 1.3.2), so a driver that only raises events includes `base`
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
   `clock::init()` and this registration the ISR counts only. Many modules
   need scheduling for their blocking waits, so the rest of the boot sequence
   runs from this point with the scheduler up, in the same context and on the
   same stack. [C]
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
   driver level but the command service remains disabled. Write one `boot`
   log entry with the reset cause.
9. Load the newest valid parameter record. If none is valid, use build
   defaults and raise a warning.
10. Run the automatic self-test. All fans are off at this point. The test
    follows the sequential procedure in Section 2.8.
11. If the self-test passed or only warned, mark the system ready and make
    the consoles available; if it failed severely, keep the fans at `Full`,
    light FAULT solid and remain in the fault state. Enable the watchdog.
12. Mask interrupts (`PRIMASK`) and call `schedule::start_tasks()`: it
    paints the stacks of the registered tasks, marks the whole set ready and
    pends the first switch. Unmask; the pending PendSV is taken immediately,
    so no interrupt can observe or preempt a partially started task set.
    `main` then enters `schedule::idle_task()`, the WFI loop. It returns
    only after a normal shutdown has retired every task (the shutdown
    paragraph below). Until this point a pended switch selected the idle
    task itself and changed nothing.
13. If undervoltage occurs at any point, abort the current operation, cut all
    fans, and return to the gate state after release. The 600 ms release wait
    satisfies the gate; do not wait twice. Do not resume the previous speed or
    the interrupted self-test.

After step 12 the orchestration is complete. The boot context has been the
idle task since step 3; the switch pended in step 12 lets the ready tasks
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
`control` has returned and dropped its `IFan` pointers — by driving the
five EN latches high and the PWM latches low; the destroyed objects are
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
| 2 | Factory test active (`test factory`) | Test steps drive EN/PWM directly; fans off otherwise | Solid | Off during the test; solid after a failed or canceled test | `reboot`, watchdog reset or undervoltage |
| 3 | Severe non-fan fault: sensor group damaged | `Full` | Solid | Solid | Sensor: next valid complete read |
| 4 | Overtemperature | `Full` | Solid | Off; only other faults show | Temperature falls below `overheat_temp - 2 degC` |
| 5 | Self-test running | Test override; overrides fan-related faults | Solid | Existing non-fan fault pattern | Test completes, is canceled or aborts on undervoltage |
| 6 | Fan-related fault: damaged fan, under-speed below 70% of the target (nominal in `Full`), self-test severe | `Full` | Solid | Solid | Successful self-test that includes the affected channel: `test fan N` for one, `test fan all` or the power-on test for all |
| 7 | Normal temperature command | `Off` or `Percent(p)` | Solid | Warning blink if a warning exists | Warning clears on the next consistent read or successful test |

Fault details:

- A warning does not stop normal control. It only blinks FAULT.
- A severe fault overrides a normal `Off` or `Percent` command with `Full`.
- Undervoltage overrides a fault-induced `Full` with `Off`.
- Fault state is retained while the cause is present. It clears only by the
  recovery rule above.
- A self-test overrides fan-related faults so a replaced fan can be verified.
  Non-fan faults, overtemperature and undervoltage remain above it. The fan
  fault state is retained and re-applied afterwards unless the tested channel
  passes; a passing single-channel test clears only that channel's fault. [C]
- Overtemperature forces `Full` but does not light FAULT by itself; it is a
  protection condition, not a fault indication. [C]
- A factory test is not a fault while it runs: it suspends normal control and
  fan-fault arbitration, and only undervoltage overrides it. A failed or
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
needs no handling by construction; no raw value is a special marker. The console
casts the epoch count to `U64` only when it renders a `status` or `log`
timestamp; nothing else handles raw milliseconds. The value lives as two
`volatile U32` halves: the ISR increments the low word and carries into the
high word under a short PRIMASK section, so even a priority-0 handler can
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
- Outside factory mode the firmware sends no prompt, boot banner, unsolicited
  line or broadcast; the host polls `status` for progress. In factory mode only,
  it prints one plain-text question on the control console for each active
  `factory_prompt` and, during the UART step, a fixed test string on the other
  console. Section 2.15 defines these lines. [C]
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
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | W | Run the blocking self-test; `all` updates `min_pwm` and all fan faults, a single channel updates only that channel's fan fault |
| `test factory` | `test factory` | W | Start the interactive factory hardware test; its printed questions are answered with `yes`, `no` or `abort`, which are not commands; Section 2.15 |
| `test led` | `test led {ready\|fault} {on\|off\|blink\|untest}` | W | Force one front-panel LED for bench testing, or return it to automatic control; Section 2.10 |
| `reboot` | `reboot` | none | Turn all fans off, return the pins to their power-on state and reset the MCU |
| `version` | `version` | R | Print firmware version and build information |
| `status` | `status` | R | Print the system, settings, CPU and RAM statistics, temperature, fan, fault, test, factory and recorder state |
| `errors` | `errors` | R | Print current active warnings, protections and faults only |
| `log` | `log {error\|warning\|info\|debug}` | R | Print every retained log entry at or above the given level, oldest first; Section 2.17 |
| `help` | `help [COMMAND]` | R | Print the command overview, or the syntax of one command |
| `echo` | `echo {on\|off}` | local | Enable or disable local echo on this console |

`reboot` is accepted without the write lock because it cuts fan power itself.
It cancels a running test, waits for an in-flight FMC operation to finish
(the recorder task exits only after its blocking call returns), flushes the
response and starts the normal shutdown. [C]

Every command in this table may carry the optional `#<CRC32>` suffix defined
in Section 2.3.2; the syntaxes above omit it. [C]

The user parameter names are `name`, `nominal_rpm`, `max_rpm`, `target_temp`,
`stop_temp` and `overheat_temp`. The read-only names accepted only by `get`
are `min_pwm`, `ctrl_temp`, `env_temp`, `fan1_rpm` to `fan5_rpm`, `cpu_usage`,
`ram_used` and `ram_total`. RPM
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
every command. Section 2.3 remains normative.

#### 2.3.4 Parameter commands

`get` returns a `name,value,staged` body. Each row holds the active value and
the staged value, or an empty staged field when none exists; live values never
have a staged field.
`get all` prints the six user parameters in the order `name`, `nominal_rpm`,
`max_rpm`, `target_temp`, `stop_temp`, `overheat_temp`, then the learned
`min_pwm`, then `ctrl_temp`, `env_temp` and `fan1_rpm` to `fan5_rpm` in
channel order, and finally `cpu_usage`, `ram_used` and `ram_total`.
`get NAME...` prints the named values in the order given; user parameters,
`min_pwm` and live values may be mixed. `all` cannot be combined with names,
duplicate or unknown names are rejected, and `get` without an argument is an
error. `get` is a read command and uses a published snapshot without the write
lock. [P]

The parameter names and the commands that accept them:

| Name | `set` | `get` | `reset` | `discard` | Value |
| --- | --- | --- | --- | --- | --- |
| `name` | `yes` | `yes` | `yes` | `yes` | 1-16 visible ASCII characters, no `#`; empty only as default |
| `nominal_rpm` | `yes` | `yes` | `yes` | `yes` | 500-20000 RPM |
| `max_rpm` | `yes` | `yes` | `yes` | `yes` | 500 to `nominal_rpm` RPM |
| `target_temp` | `yes` | `yes` | `yes` | `yes` | -20 to 100 degC |
| `stop_temp` | `yes` | `yes` | `yes` | `yes` | -20 degC to `target_temp` |
| `overheat_temp` | `yes` | `yes` | `yes` | `yes` | `target_temp` to 125 degC |
| `min_pwm` | `no` | `yes` | `no` | `no` | 0-100 percent, learned and read-only |
| `ctrl_temp` | `no` | `yes` | `no` | `no` | CTRL average, degC, four decimal places, empty when invalid |
| `env_temp` | `no` | `yes` | `no` | `no` | ENV average, degC, four decimal places, empty when invalid |
| `fan1_rpm` to `fan5_rpm` | `no` | `yes` | `no` | `no` | Measured RPM, decimal |
| `cpu_usage` | `no` | `yes` | `no` | `no` | CPU busy percentage over the last 1 s, one decimal place |
| `ram_used` | `no` | `yes` | `no` | `no` | Used SRAM, bytes (Section 1.3.3) |
| `ram_total` | `no` | `yes` | `no` | `no` | SRAM size, bytes |
| `all` | `no` | `yes` | `yes` | `yes` | Keyword, not a parameter |

`set` takes exactly one user parameter and one value. `get` takes `all` or one
or more readable names. `reset` and `discard` take `all` or exactly one user
parameter. The read-only names `min_pwm`, `ctrl_temp`, `env_temp`,
`fan1_rpm` to `fan5_rpm`, `cpu_usage`, `ram_used` and `ram_total` are rejected
by `set`, `reset` and `discard`; `all`
is rejected by `set`. Live rows always have an empty `staged` field. [P]

Parameter changes use this staged transaction:

- `set` checks the individual type and absolute range and never changes running
  control. It rejects unknown or read-only names (`min_pwm` included),
  malformed values and out-of-range values. Success has no body. [C]
- `reset all` stages build defaults for all six user parameters; `reset NAME`
  stages the build default for one. `reset` without an argument is an
  error, and a read-only name such as `min_pwm` is rejected. Staged defaults do
  not take effect until `update`. Success has no body. [C]
- A successful `update` validates the whole staged set, writes a record,
  verifies the read-back and publishes the new snapshot. Success has no body.
  Failure returns `FAILED,E_RANGE` or `FAILED,E_STORAGE`, keeps the old active
  set and retains the staged set for a retry. [C]
- If no staged value differs from the active set, `update` writes nothing and
  clears the staged set. [C]
- `discard all` drops the whole staged set; `discard NAME` drops only that
  parameter's staged value. Neither changes the active set or running control.
  A named discard with no staged value returns `OK` with a `message` body row
  `no staged value#<CRC32>`. `discard` without an argument, a read-only name
  such as `min_pwm`, and multiple names are errors. [P]
- Cross-parameter rules are checked at `update`, not at `set` or `reset`, so
  values can be staged in any order. The rules are `max_rpm <= nominal_rpm`,
  `stop_temp < target_temp < overheat_temp` and the 2 degC gaps in
  requirements Section 3.3. [C]
- The staged set is global to the controller, not per console. The write lock
  serializes access, and each stage, reset or discard publishes a new snapshot
  for lock-free `get`. [P]

#### 2.3.5 Self-test command

`test fan {1|2|3|4|5|all}` blocks the issuing console until the selected fans
have been tested or the test is aborted. The response is:

1. The `OK` header.
2. The `fan,result,detail,rpm,start_pwm` column-name row, sent immediately.
3. One data row for each fan as that fan completes.
4. The terminating blank line.

`result` is `pass`, `warning`, `severe` or `canceled`. `detail` is `ok`,
`early_aging`, `replace`, `no_fg`, `unstable`, `undervoltage` or `canceled`.
`rpm` is the measured stable speed, or 0 when none was obtained. `start_pwm` is
the first PWM duty that produced stable FG, or 0 when no stable FG was found.
The column-name row is sent even if the test is canceled before the first fan
completes. [P]

While the command is running, the issuing console is logically blocked and its
write lock is held; the console task still services both UARTs, so the other
console remains responsive. The other console may use `get`, `status`,
`errors`, `log`, `version`, `help` and `echo`; another write command is
rejected with `FAILED,E_BUSY` instead of waiting behind the test. Ctrl-C on
either console cancels the test. A cancel while a fan is in progress emits a
`canceled` row for that fan and no rows for untested fans. Undervoltage aborts
the test, emits a `canceled` row with detail `undervoltage` if a fan is in
progress, and ends the response. If the command cannot start because factory
mode, a pending factory confirmation, or another test is active, the header is
`FAILED` with `E_BUSY`; if undervoltage is active, it is `FAILED` with
`E_STATE`. [C]

Every test updates the tested channels' fan faults: a pass clears them, a
warning or severe sets them. A single-channel test updates only that channel
and never `min_pwm`. `test fan all` updates all five and may update `min_pwm`.
For an all-channel test, the terminating blank line is sent after the
`min_pwm` decision and any resulting recorder write complete, so the host can
read the new value with `get min_pwm` as soon as the response ends. The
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
| `target_temp` | Control target, degC, four decimal places |
| `stop_temp` | Stop threshold, degC, four decimal places |
| `overheat_temp` | Overheat threshold, degC, four decimal places |
| `min_pwm` | Learned minimum start PWM, 0 to 100 |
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
| `fan1_cmd` to `fan5_cmd` | `off`, `percent:<0-100>` or `full` |
| `fan1_pwm` to `fan5_pwm` | Commanded duty, 0 to 100 |
| `fan1_rpm` to `fan5_rpm` | Measured RPM |
| `fan1_en` to `fan5_en` | `0` or `1`; 1 means the channel is enabled |
| `fan1_fg` to `fan5_fg` | `0` or `1`; 1 means FG edges are currently valid |
| `fan1_fault` to `fan5_fault` | `none`, `warning` or `severe` |

The settings keys report the active values; staged values are visible with
`get`.

`errors` returns a `type,level,device,message` body with one row per
current active condition. `type` is the kind of condition, a stable English
token such as `early_aging`, `no_fg`, `undervoltage` or `overtemperature`.
`level` is `warning`, `severe` or
`protection`; `protection` is used for overtemperature, which forces `Full`
but does not light FAULT by itself. `device` names the affected device or
subsystem: `power`, `fan1` to `fan5`, `sensor_ctrl`, `sensor_env`, `flash`,
`ready_led`, `fault_led`, `usart0`, `usart1` or `none`. `message` is a short
English description. The fields are operator-facing text, not firmware
identifiers and not a way to locate source code. The command never prints
history or a cleared condition; with no active condition the body has only the
column-name row. [C]

`log {error|warning|info|debug}` returns a `time_ms,level,module,message`
body with one row per retained log entry at or above the requested level,
oldest first. Levels are ordered `error` > `warning` > `info` > `debug`.
`time_ms` is the entry's uptime in milliseconds; `module` is a short stable
token such as `boot`, `power`, `fan`, `sensor`, `control`, `console`,
`recorder`, `selftest` or `factory`. An invalid or missing level is
`E_ARGUMENT`; with no matching entry the body has only the column-name row.
The command takes no write lock and reads a snapshot. The history is volatile
and every reset clears it; Section 2.17 defines the module. [P]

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
the only commands that drive fans directly.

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
    ResetDone,   ///< The reset cycle finished; the payload is the `Presence`.
    WriteDone,   ///< The write ended; the request slot is free.
    ReadDone,    ///< The byte span is filled; the request slot is free.
    SearchDone,  ///< The search ended; the payload is the written count.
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
```

- Each event value carries its own payload: `ResetDone` delivers the
  `Presence`, `SearchDone` the written count, and `WriteDone` and `ReadDone`
  none. Byte data and ROM IDs never travel through a payload, whose bound is
  8 bytes; a write reads the caller's span, a read fills it, a search fills
  the caller's ROM array, and the caller keeps that span alive until the
  completion event (Section 1.3.1). [C]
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
from `one_wire::get_bus` when the task began (Section 1.5). One `Cycle`
object per group holds the protocol state; the control entry owns both and
gives each its watcher.

#### 2.5.1 Sensor cycle

- The module owns no timer and no period: the `control` code calls `start()`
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
  3. a 750 ms wait from the later `Convert T` write;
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
consensus average is exact in 1/48 degC steps, the `ReadingDone` payload
carries it in degrees, and the console snapshot stores it rounded to
1/16 degC. [P]

- A completed cycle posts `ReadingDone` through `IWatched` with a `Reading`
  payload. `Ok` and `Warning` deliver a value; `Severe` delivers NaN, so the
  temperature loop holds and the console snapshot prints `ctrl_temp` and
  `env_temp` empty (`has_value` false, Section 4). The snapshot also carries
  the valid and total counts. The control code registers once through
  `watcher.add<sensors::Event::ReadingDone>(*cycle, callback)`, where the
  callback is a lambda capturing the temperature state it updates; the
  payload is five bytes, so it travels by value (Section 1.3.1). [C]
- The cycle owns no task and therefore no watcher of its own: its constructor
  takes the `base::Watcher&` of the `control` task that creates it and
  registers the four `one_wire` completion events of its bus with lambdas
  that capture `this`, so each callback reaches its own cycle and neither a
  controller-side forwarder nor a group value in a payload is needed. The
  handles are cycle members, so a destroyed cycle drops its subscriptions in
  one place, in the task where no callback can be running; the lambdas die
  with the handles before the cycle's storage is released. [C]
- Filtering happens here: the delivered value is a 30 s exponential moving
  average over the actual interval between published values, so the loop
  sees the thermal lag rather than the 1/16 degC quantization. The first
  value initializes the filter; a cycle without a value leaves the state
  unchanged and delivers NaN (Section 2.9.1). [P]

```cpp
namespace sensors
{

/**
 * @brief Events posted by one sensor cycle.
 */
enum class Event : U16
{
    ReadingDone, ///< The cycle finished; the payload is the `Reading`.
};

/**
 * @brief Filtered reading of one completed sensor cycle.
 */
struct Reading
{
    base::F32         value;  ///< degC; NaN when the cycle published no value.
    SensorGroupStatus status; ///< Consensus status of the completed cycle.
};

/**
 * @brief The protocol driver of one DS18B20 group.
 *
 * Runs entirely in the `control` task and advances through the bus completion
 * events and one conversion deadline; it owns no task, no shared interface
 * object and no cadence - the `controller` module decides when a cycle starts
 * (Section 2.9). The constructor registers the bus callbacks with the task's
 * watcher as lambdas capturing `this`, and every completed cycle posts
 * `ReadingDone` through `IWatched` (Section 2.5.3).
 */
class Cycle : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the driver of one group and registers its callbacks.
     *
     * @note Called once, by the control entry, with the task's watcher and
     * the bus it fetched from `one_wire::get_bus` when the task began.
     *
     * @param[in] watcher Watcher of the owning `control` task.
     * @param[in] which Group served by this driver.
     * @param[in] bus Bus of the group; the driver keeps the copy.
     */
    Cycle(base::Watcher& watcher, one_wire::Which which,
          base::SharedPtr<one_wire::Bus> bus) noexcept;

    /**
     * @brief Starts one cycle with a ROM search.
     *
     * @note The cycle then advances only through its bus completion callbacks
     * and the task's conversion deadline.
     *
     * @return False while the previous cycle is still running.
     */
    bool start() noexcept;

    /**
     * @brief Ends the conversion wait and starts the scratchpad reads.
     *
     * @note Called by the control task when `conversion_deadline()` expires.
     */
    void on_conversion_done() noexcept;

    /**
     * @brief True while a conversion wait is running.
     */
    bool waiting_conversion() const noexcept;
    /**
     * @brief The deadline of the running conversion wait.
     *
     * @note Valid only while `waiting_conversion()`.
     *
     * @return 750 ms after the `Convert T` write, on the millisecond time base.
     */
    clock::SteadyClock::TimePoint conversion_deadline() const noexcept;
    /**
     * @brief True while a cycle is in flight.
     */
    bool busy() const noexcept;
};

} // namespace sensors

/**
 * @brief Maps `sensors::Event::ReadingDone` to its payload.
 */
template <>
struct base::EventPayloadRegister<sensors::Event::ReadingDone>
{
    using type = sensors::Reading; ///< Filtered value and consensus status.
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
  IRQ7), F3 = EXTI0 and F5 = EXTI1 (both in IRQ5). The handler is stage 1
  only: it reads the extended TIMER14 microsecond value and the uptime,
  stores the pair in the channel's edge slot and posts the edge; the `fan`
  task computes each period between successive timestamps. At most one
  TIMER14 wrap fits between two edges
  (the shortest period is 1.5 ms at 20000 RPM, the longest 60 ms at
  500 RPM, both below 65.536 ms), so the extended value never misses a wrap
  inside a period. [C]
- F4 is the only FG net that can clock a timer: TIMER2_CH0 runs in external
  clock mode 0 (`SMC = 111`, `TRGS = 101` CI0FE0, `CH0MS = 01`, input with
  filter) and counts pulses in hardware. There is no edge interrupt; the
  update interrupt fires only when the 16-bit counter wraps after 65536
  pulses, which no real fan reaches inside a 1 s window (the wrap takes 98 s
  at 20000 RPM), so it is a backstop that flags a glitch storm rather than
  part of the measurement. [C]
- The speed loop keeps an edge-channel period as
  `base::chrono::Microseconds`, one TIMER14 count per microsecond, and
  derives RPM from it. F4 samples `(count, TIMER14)` every control period
  and slides a 1 s window; `RPM = 30 * delta_count * 1e6 / delta_us`,
  evaluated in 64 bits because the product exceeds 32.
  One count of quantization is 30 RPM at 1 s, so F4 cannot hold the 5 RPM
  deadband of the edge channels: its loop uses a 30 RPM hold floor
  (Section 2.7.2), and below about 6000 RPM its steady-state accuracy is
  coarser than 0.5% of the target. This is the accepted cost of hardware
  counting on the one pin with a timer input. [C]
- The counting path is immune to an FMC freeze: the pulse count and the
  TIMER14 window run in the same timer domain, so the ratio is correct
  whether the timers keep running while the core is frozen or stop with it.
- An edge channel is not immune. Its timestamps are TIMER14 counts, which
  keep running while the SysTick-based uptime pauses; the discard rule
  compares the TIMER14 interval with the `SteadyClock` interval of the same
  sample. A mismatch above 5 ms means the core was frozen during the
  interval (premise OI-21), so the sample is discarded and its timestamp
  becomes the new reference. A freeze whose duration lands within 5 ms above
  a whole number of TIMER14 wraps produces a small mismatch and a
  plausible-looking period; only bench data on the real erase and program
  durations can bound that case. [P]
- A channel with no valid pulse for `max(1 s, 5 * last period)` while
  commanded to run is stale, evaluated in `base::chrono::Microseconds`;
  during startup the grace period is 3 s, or 5 s for a 150 mm fan. For F4
  the same rule reads a zero count over a full window. [P]
- Convert period to RPM with `RPM = 60 * f_FG / 2`, using the two pulses per
  revolution defined by the four-wire fan standard.

Safe state:

- EN high, PWM compare 0.
- On disable, set PWM to 0 and EN high. The order is not critical because the
  P-FET is off, but PWM 0 first avoids a latent 100% command.

### 2.7 Fan control layer

#### 2.7.1 Interface

The temperature layer sees only:

```cpp
/**
 * @brief Requested fan operating mode.
 */
enum class FanMode : U8
{
    Off,
    Percent,
    Full,
};

/**
 * @brief One fan mode request.
 */
struct FanCommand
{
    FanMode mode;
    U8  percent; ///< 0..100, valid only for `FanMode::Percent`.
};
```

Semantics:

- `Off`: EN off, PWM 0, no FG supervision.
- `Percent(0)`: EN remains enabled, PWM 0, no FG fault. The fan may stop.
- `Percent(1..min_pwm-1)`: while the fan is running, clamp the target to
  `min_pwm`. If the fan is stopped, stay stopped until the command reaches
  `min_pwm + 5` percentage points. [P]
- `Percent(100)`: closed-loop target `max_rpm`.
- `Full`: 100% PWM open loop, bypass the speed loop and the `max_rpm` cap; FG is
  used only for damage detection. The actual speed may exceed `max_rpm`.
- The self-test also drives 100% PWM and may exceed `max_rpm`; it compares the
  result against `nominal_rpm` for health and aging.

`Percent(0)` is not `Off`: the enable stays on so the next start can be
controlled, but the PWM is 0. `Percent(100)` is not `Full`: the closed loop may
settle below or at 100% PWM, while `Full` always drives 100%.

#### 2.7.2 Target and per-fan loop

The global target percentage is the same for all fans. Each fan has its own
measured RPM and its own PWM, because fan-to-fan variation and aging are real.
The target RPM is:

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
- `Full` bypasses this loop and drives 100% PWM.
- Clamp `pwm` to `[min_pwm, 100]` while running.
- Freeze the integrator when the output is saturated in the direction of the
  error (anti-windup).
- Filter `measured_rpm` before the loop uses it. An edge channel averages
  the last four periods, so edge jitter and PWM quantization do not drive the
  loop; the F4 count window is a 1 s average by construction and needs no
  further filter. [P]
- Deadband hold: while `abs(error)` is at most 0.5% of `target_rpm` or 5 RPM,
  whichever is larger, keep the current duty unchanged and freeze the
  integrator; the proportional term is not applied inside the deadband.
  Leave the hold when the error exceeds 1.0% of `target_rpm` or 10 RPM,
  whichever is larger, so the deadband has hysteresis. F4 adds its
  measurement floor: one count over the 1 s window is 30 RPM, so its hold
  band is `max(0.5% of target, 30 RPM)` and its exit band is
  `max(1.0% of target, 60 RPM)`, and below about 6000 RPM it settles only
  to within 30 RPM (Section 2.6). [P]
- Update the duty in whole-percent steps; a computed change smaller than one
  percentage point is not applied.
- At a constant target the loop converges to a fixed duty. The deadband stops
  noise-driven updates, and the integrator holds the difference between the
  feedforward estimate and the duty the fan actually needs. A periodic duty
  reversal is a tuning defect, not a normal limit. [C]
- If the measured RPM is stale during startup, use the open-loop start ramp
  until valid FG edges are available.
- The exact `Kp`/`Ki` values, the deadband values and the loop period are
  tuning parameters. [P]

#### 2.7.3 Start, stop and restart

1. `Off` -> `Percent(p > 0)`:
   - Set PWM to the learned `min_pwm` (or a conservative default on first boot
     [P]).
   - Pull EN low.
   - Wait for FG. If no valid edge within the startup grace period, mark the fan
     damaged (severe).
   - Ramp from `min_pwm` to the target using the sequential step rules.
2. `Percent(0)`:
   - PWM 0, EN stays on.
   - No FG fault.
   - To restart, the command must reach at least `min_pwm + 5`.
3. Running and the target falls below `min_pwm`:
   - Clamp to `min_pwm` while running.
   - If the target is 0, PWM 0; the fan may stop and then needs the restart
     threshold.
4. `Off`:
   - PWM 0, EN high, no FG supervision.
5. `Full`:
   - 100% PWM open loop.
   - Ramp upward with the same sequential rules.
   - FG is monitored only for damage.

#### 2.7.4 Anti-inrush sequential ramp

The requirement is to avoid a simultaneous current step across all five fans.

Baseline for an upward change:

- Use a 5% step and wait for the fan's speed change to settle, or 2 s, before
  moving to the next fan. [P]
- Round-robin order: FAN1, FAN2, FAN3, FAN4, FAN5. In each round, each fan that
  is below its new target gets at most one step. After a step, wait for that
  fan's RPM change to settle before stepping the next fan.
- Repeat rounds until all fans reach the target.
- If a new command arrives, recompute. A downward change is applied immediately
  to all fans; an upward change restarts from the current duties.
- `Full` due to overtemperature or a severe fault uses the same sequential
  order. The step size/interval for this emergency path may be larger/shorter
  than the normal path, but the sequential order is retained. [P]
- The ramp adapts to the FG response. After each step, if the measured speed
  changes slowly (the FG period takes longer than expected to settle), the load
  impact is larger, so the next step is reduced or the settle time extended. A
  fast, small response keeps the nominal 5% step. The exact criterion is a
  tuning parameter. [P]
- Downward changes are not sequenced and have no PWM slope limit. The TVS on
  each fan node absorbs the inductive kick. [C]

The 5%/2 s profile is a starting point. It can make a large upward change slow.
The emergency profile, the FG-based step adaptation and the exact settle
criterion need bench tuning. [O]

#### 2.7.5 FG loss and fan damage

- While a channel is commanded to run (`Percent > 0` or `Full`), a missing FG
  for `max(1 s, 5 * last period)` means the channel is damaged. For the
  counted channel the same rule reads a zero count over a full window. [P]
- During the startup grace period, FG loss is ignored.
- While `Off` or `Percent(0)`, FG loss is not a fault.
- Under-speed detection: with PWM at 100% and the target above the measured
  speed, wait until the filtered RPM has a peak-to-peak amplitude of at most
  2% of `max_rpm` over a 10 s window. There is no fixed timeout. If the RPM is
  still below 95% of the target, the channel is under-speed. Report it as a
  warning; below 70% of the target it is a severe fan fault. In `Full` the
  target is `nominal_rpm`. The 2% window is a design choice and may be tuned
  from bench data. [C]
- Any damaged fan puts all five fans into `Full`, including the damaged
  channel. [C]
- Fan faults are tracked per channel. The aggregate fan fault is the worst level
  across the five channels, and any severe channel forces all fans to `Full`. A
  successful test of one channel clears only that channel's fault; the other
  channels keep their faults. [P]
- A channel's fan-damage fault clears after a successful self-test that
  includes that channel, such as `test fan N` after replacement. [C]

### 2.8 Self-test

#### 2.8.1 Trigger and scope

- Automatic at power-on, after the startup gate; it tests all five fans. [C]
- Console command `test fan {1|2|3|4|5|all}` during normal operation. `all`
  tests all five; a single number tests that channel. The command blocks the
  issuing console and emits one result row per fan as that fan completes. [C]
- A single-channel console test updates only that channel's fan fault and never
  updates `min_pwm`. Its one result row reports the measured speed and
  classification. The power-on test and `test fan all` update all five
  channels' faults and may update `min_pwm`. [P]
- Tests run sequentially: the next fan is tested after the previous fan has
  reached a stable speed and has been measured. [C]
- A console-triggered test is cancelable with Ctrl-C. The power-on test is part
  of startup and is not cancelable from a console because the console is not
  available yet. [C]
- Undervoltage aborts the test immediately. [C]
- Starting a self-test clears both `test led` overrides, so the LEDs show the
  automatic patterns while the test runs. [C]
- `test factory` is a separate factory mode (Section 2.15). It does not run
  this self-test and the two cannot run at the same time. [C]
- A self-test has priority over fan-related faults because it is the means to
  clear them. Fan-related faults do not force `Full` during the test; the test
  drives the fan under test directly. Non-fan faults and overtemperature remain
  above the test. A channel's fan fault is retained unless that channel is
  tested and passes; a passing five-fan test can clear all five. [C]

#### 2.8.2 Per-fan procedure

For each fan, the other channels keep the command they had before the test or
the command from a non-fan fault. They are not stopped during the test, because
stopping all five would remove cooling. [C]

1. Save the fan's prior command.
2. Stop the fan under test: PWM 0, EN high.
3. Set PWM to the search start; pull EN low. The search starts at 5% on
   first boot, otherwise two 5% steps below the stored `min_pwm`
   (`max(5, min_pwm - 10)`). Starting at the stored value itself would add the
   5% margin again on every test and ratchet the learned value upward. [C]
4. Wait for valid FG. If no FG appears, increase PWM in 5% steps, with a short
   settle time, until FG appears or 100% is reached. Record the first PWM that
   produced stable FG. [C]
5. Ramp to 100% PWM. The fan under test is the only channel changing, so the
   test may use a shorter settle interval than the normal five-fan ramp; the
   exact interval is a tuning parameter. [C]
6. Wait for speed stability: the change over 1 s is less than 2% of
   `nominal_rpm`, held for 2 s. [C]
7. Measure RPM for the stability window.
8. Classify at 100% PWM against `nominal_rpm`:
   - At least 95% of `nominal_rpm`: pass. The 5% allowance covers fan tolerance
     and tach measurement error.
   - 90% to below 95%: warning, early aging; plan a replacement.
   - 70% to below 90%: warning, aged or degraded; replace the fan.
   - Below 70%: severe.
   - No FG after the start search, or no stable speed within 30 s after PWM
     reaches 100%: severe. The 30 s limit is a tuning parameter and covers the
     settle time of a large fan. [C]
9. Restore the fan's prior command and move to the next fan.

#### 2.8.3 Learning `min_pwm`

After all five fans:

```text
min_pwm_new = max(first_start_pwm[1..5]) + 5
```

- This learning runs only for the power-on test and `test fan all`. A
  single-channel test does not run the formula and persists nothing. A
  canceled or aborted all-channel test also does not update `min_pwm`. [P]
- The search step is 5%, the margin is 5 percentage points, and a change is
  persisted only when it is at least 5 points. [C]
- Clamp to 0-100.
- If a fan required 100% to start, that is a severe failure; do not persist a
  meaningless value.
- On first boot there is no stored value: the per-fan search in step 3-4 starts
  at 5% and walks up in 5% steps until stable FG appears. [C]
- On later tests the search starts two 5% steps below the stored value. This
  lets a healthy fan reduce the learned value instead of forcing it upward by
  the margin on every test. [C]

#### 2.8.4 Result mapping

- These mappings apply to every self-test. A single-channel test updates only
  the tested channel's fault and never `min_pwm`; the power-on test and
  `test fan all` update all five channels and may update `min_pwm`. [P]
- Pass: clears the tested channel's fan-related fault, including fan damage
  after replacement; no new fault. The result row is `pass,ok`.
- Warning: warning for the tested channel. If no severe fault is active, FAULT
  blinks and normal control continues. A result below 90% of `nominal_rpm` is
  reported as aging and names replacement; a result below 95% is reported as a
  marginal fan. The result row is `warning,early_aging` or
  `warning,replace`.
- Severe: severe fault for the tested channel, FAULT solid, all fans `Full`.
  The result row is `severe,no_fg` or `severe,unstable`; a speed below 70% of
  `nominal_rpm` uses `severe,replace`.
- The worst result across the tested channels sets the aggregate test outcome;
  each channel keeps its own fault level. The aggregate fan fault is the worst
  level across all five channels. If another channel remains severe, the
  aggregate stays severe and all fans remain `Full` even after this channel
  clears.
- Cancel: restore prior commands; do not create a new fault from the canceled
  test; retain pre-existing faults, including the faults of channels that were
  not tested. A fan in progress emits a `canceled,canceled` row; an
  undervoltage abort emits a `canceled,undervoltage` row. [P]

### 2.9 Temperature control

#### 2.9.1 Inputs and outputs

Inputs:

- `T_ctrl`: filtered CTRL group average.
- `T_env`: filtered ENV group average.
- `target_temp`, `stop_temp`, `overheat_temp`, `nominal_rpm`, `max_rpm`,
  `min_pwm`.

Output: one `FanCommand` for the fan control layer.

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
    output Off
    return

if state == Off and T_ctrl < stop_temp + 2:
    output Off
    return

state = Modulate
```

`Off` opens the EN switch. PWM 0 alone is not used for `stop_temp` because some
fans do not stop cleanly at 0% duty. [C]

`u` is the target speed percentage. In `Modulate`:

```text
error = T_ctrl - target_temp
trend = T_ctrl - T_ctrl_previous
if abs(error) <= 0.5:
    error_previous = error
    trend_previous = trend
    hold u
else:
    aggressiveness = clamp(1 + max(0, T_env - target_temp) / 10, 1.0, 2.0)
    du = Kp * (error - error_previous)
       + Ki * error * dt
       + Kd * (trend - trend_previous)
    du = clamp(du, -du_max, +du_max)
    u = clamp(u + aggressiveness * du, min_pwm, 100)
output Percent(round(u))
```

- `dt` is the 30 s control period.
- The deadband is +/-0.5 degC. [C]
- While holding, `u` and the published percentage stay unchanged, and the
  previous values are refreshed so that leaving the deadband does not apply a
  stale derivative kick. Constant conditions therefore produce a constant
  command; the loop must not limit-cycle. [C]
- The published value is `round(u)`. Because `u` does not move inside the
  deadband, rounding cannot toggle between two adjacent percentages.
- `stop_temp` and `overheat_temp` hysteresis is 2 degC. [C]
- `min_pwm` is the learned lower clamp. The fan control layer also clamps.
- Anti-windup: if `u` is at 0 or 100 and the error pushes further, freeze the
  integrator.
- The exact `Kp`, `Ki`, `Kd` and `du_max` values are tuning parameters. [P]
- `u` is a percentage of `max_rpm`: the fan layer maps it to
  `target_rpm = u * max_rpm / 100`. `nominal_rpm` is the feedforward and health
  reference, not the normal 100% target.
- `Full` bypasses `u` and drives 100% PWM.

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
  `min_pwm` and adapts up.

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
| 16 | 1 B | `min_pwm` |
| 17 | 1 B | `name` length, 0-16 |
| 18 | 16 B | `name`, zero-padded to 16 B |
| 34 | 14 B | Reserved, zero |

The record is 48 B. Schema version 1 includes the `name` field from the start,
because no firmware has shipped without it. The record has no separate CRC;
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

#### 2.13.8 Write triggers and locking

- A `set`, `reset` or `discard` command only changes the staged set. The
  `update` command writes a record, verifies the read-back and then publishes
  the snapshot. [C]
- An all-channel self-test persists a changed `min_pwm` if the change is at
  least 5 percentage points; a single-channel test never updates it. [C]
- Before programming a free block, check that it is erased. A block with
  non-`0xFF` content and an invalid CRC is retired (its bit cleared in both
  copies) and the write moves to the next free block. [C]
- A single recorder write lock serializes `update`, self-test persistence and
  the factory format.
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

- Holds the current parameter set, a staged set and a published immutable
  snapshot.
- `set` stages one user value; `reset {all|NAME}` stages build
  defaults; `discard all` drops the whole staged set and `discard NAME` drops
  one staged value. None of these changes running control. Every stage, reset
  or discard publishes a new snapshot so `get` can read without the write
  lock. [P]
- On boot, loads the newest valid record. If none is valid, uses build defaults
  and reports a warning.
- A stage operation checks the value it is given:
  - A `set` or `reset` target is one of the six user parameters (`name`,
    `nominal_rpm`, `max_rpm`, `target_temp`, `stop_temp`, `overheat_temp`);
    `min_pwm` is learned and read-only and is rejected.
  - The value parses and is inside the absolute range for that parameter
    (`nominal_rpm` and `max_rpm` 500-20000; temperatures -20 to 100 degC, or
    125 degC for `overheat_temp`; `name` 1-16 visible ASCII characters as in
    requirements Section 3.3). The tighter ordering and
    `max_rpm <= nominal_rpm` rules are applied at persist, not here.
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
- A stage operation never changes the running control. `update` writes a
  record, verifies the read-back and only then publishes the new snapshot. On a
  flash failure, the old set remains active and the staged set is retained for
  a retry.
- `discard all` drops every staged value and publishes the active set;
  `discard NAME` drops only that parameter's staged value and leaves the rest
  of the staged set in place. A name with no staged value returns an `OK`
  `message` row. The active set and running control never change.
- Persists `name`, `nominal_rpm`, `max_rpm`, `target_temp`, `stop_temp`,
  `overheat_temp` and the learned `min_pwm`. The staged set contains only the
  six user parameters; `min_pwm` is always taken from the latest learned value
  when a record is written, so a persist cannot overwrite it with a stale copy.
  The tach pulse rate is fixed by the fan standard and is not stored.
- When the factory test is confirmed, clear the staged set, load build defaults
  into the active set with `min_pwm = 0` and publish. The factory format clears
  the recorder; no parameter record is written by the test, so the next normal
  boot uses build defaults. All parameter writes are rejected during the
  factory test and until the next reboot. [P]
- A factory-default build must define safe values for its fan model. The
  temperature defaults are fixed at 10/27/35 degC; the `nominal_rpm` default
  (the nameplate value for the build) is still open. [O]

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
   `test led` overrides; turn all fans off; clear the normal fault state; clear
   the staged set; load build defaults with `min_pwm = 0`; publish. Normal
   command arbitration and temperature protection are suspended except
   undervoltage. The console that issued the start command is the control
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
   `factory_prompt = none`; all fans off. For each channel, set PWM to
   100% before EN on; wait up to 10 s for FG and measure stable RPM. Then set
   PWM to 50%, wait and measure again. Then EN off and verify FG stops within
   1 s. Pass requires FG at 100%, RPM at least 70% of `nominal_rpm`, a
   measurable RPM drop at 50% and no FG when EN is off. The drop threshold and
   timings need bench data. [P]
7. Sensor test, both buses: set `factory_step = sensor` and
   `factory_prompt = none`; wait for the next completed cycle (Section 2.5.1)
   and judge from the reading it delivers. Pass requires three valid devices
   per group; a `Warning` caused by extra devices still passes, any other
   `Warning` or a `Severe` fails that bus. [P]
8. Summary: set `factory_step = summary` and `factory_result` to `pass` or
   `fail`; `errors` lists each failed step with type `factory_test` and the
   failed item as the device. Fans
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
  active. The recorder may be empty or partially formatted at that point. [P]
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

- Purpose: keep a bounded, leveled diagnostic history in RAM for the `log`
  console command. Logs are never persisted; the recorder still stores
  parameter records only and `errors` still lists only current conditions.
- Levels, ordered by severity: `error` > `warning` > `info` > `debug`.
  - `error`: a severe fault or a protective action, such as an undervoltage
    cutoff or a fan declared damaged.
  - `warning`: a degraded condition that still runs, such as a sensor group
    warning or a recorder retry.
  - `info`: a state transition, self-test or factory result, parameter update
    or reboot request.
  - `debug`: development detail. Production code uses it sparingly because
    every level is retained.
- Entry: one fixed 64-byte record: 8-byte entry time
  (`clock::SteadyClock::TimePoint`), 4-byte `sequence`, one-byte level,
  one-byte module, a 48-byte text buffer and 2 bytes of padding. The text is
  a single line, NUL-terminated and truncated to 47 characters; CR and LF are
  replaced with spaces. A sequence number increases with every entry and is
  never reused. The types are in Section 4.
- Ring: `LOG_CAPACITY` entries, 16 proposed, 1 KB of static RAM. The oldest
  entry is overwritten when the ring is full. The capacity is a compile-time
  constant; the final value follows the RAM budget.
- Writer: `log::write(LogLevel, LogModule, const char* text)` stamps one entry
  with `clock::SteadyClock::now()` and copies it in the caller's task context
  under a short interrupt-disable critical section supplied by `schedule`.
  `log::writef(...)` is the bounded formatter:
  it accepts at most two integer arguments and the conversions `%d`, `%u`,
  `%x` and `%%`; there is no floating point and no other conversion. A log
  call never allocates and is never made from an ISR or the CPU fault routine.
- Reader: `log::snapshot(LogLevel, LogEntry* out, U8 max)` copies every
  retained entry at or above the level, oldest first, under one short
  critical section; the caller formats outside the lock. The `console` task
  owns the snapshot buffer, sized `LOG_CAPACITY`.
- What is logged: application modules record significant events, not periodic
  samples. Covered events are system state transitions, fault set and clear,
  undervoltage entry and release, self-test results, `min_pwm` changes,
  parameter updates, factory steps and reboot requests. Drivers return status
  to their callers; the caller logs. The 100 ms fan loop and the sensor
  cycles write nothing while the state is unchanged. [P]
- Startup writes one `boot` entry with the reset cause as soon as the time
  base runs (Section 1.7). [P]
- The ring is volatile: every reset and `reboot` clears it; nothing is
  written to flash. The reset cause is preserved separately in `status`. [P]

---

## 3. State machines

### 3.1 System state

| State | Entry | Exit | Actions |
| --- | --- | --- | --- |
| `Reset` | Power-on, watchdog reset or software reset (including the CPU fault reset of Section 1.4.1) | Startup assembly completes | EN high-Z, PWM high-Z; fans off |
| `SafeInit` | `main` starts | Clock, SysTick, scheduler core, GPIO, LEDs and EXTI initialized | Set EN high and PWM low latches; configure outputs; READY blink |
| `PowerGate` | `SafeInit` done | Gate period passes | Keep fans off; READY blink; wait; no remaining peripheral init; 600 ms proposed for cold start |
| `Init` | Gate passes | Remaining peripherals and parameters loaded | Timers, UART, 1-wire, flash and recorder init; load parameters; console service still disabled |
| `SelfTest` | `Init` done | Test passes/warns/fails or aborts | Sequential fan test; READY solid or blink as appropriate |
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
| `Starting` | Enabled, waiting for first FG | Low | `min_pwm` or start search | Grace period |
| `Running` | Closed-loop speed control | Low | PI output | Yes |
| `Full` | Open-loop 100% | Low | 100% | Damage detection only |
| `Damaged` | No FG while commanded | Low | Per global `Full` | Damage detection |

Transitions:

- `Off` -> `Zero`: `Percent(0)`.
- `Off` -> `Starting`: `Percent(p)` with `p >= min_pwm + 5`, or `Full`.
- `Zero` -> `Starting`: `Percent(p)` with `p >= min_pwm + 5`, or `Full`.
- `Zero` -> `Off`: global `Off`, or undervoltage.
- `Starting` -> `Zero`: the command drops to `Percent(0)` during start.
- `Starting` -> `Off`: global `Off`, or undervoltage.
- `Starting` -> `Running`: valid FG and stable speed.
- `Starting` -> `Damaged`: grace period expires with no FG.
- `Running` -> `Zero`: `Percent(0)`.
- `Running` -> `Full`: global `Full`.
- `Full` -> `Running`: global `Percent(p)`.
- `Full` -> `Zero`: `Percent(0)`.
- `Running`/`Full`/`Zero` -> `Off`: global `Off`, or undervoltage.
- `Running`/`Full` -> `Damaged`: FG loss while commanded.
- `Damaged` -> `Off`: undervoltage or global `Off`.
- `Damaged` -> `Starting`: self-test after replacement, or a new start
  attempt. The latched fault remains until a successful test of that channel.

### 3.3 Sensor cycle state

The control task's sensor cycle, one step at a time; the two group drivers
advance in parallel underneath it (Section 2.5.1).

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No cycle in flight | The `control` code calls `start()` → `Search` |
| `Search` | `search` on both groups; a stuck-low search or an absent reset marks that group `Severe` | Both groups past the search → `Convert` |
| `Convert` | reset and skip-ROM `Convert T` on each group; each records its conversion deadline | Last `Convert T` written → `Wait` |
| `Wait` | Other events are dispatched; the previous cycle's readings stay published | The later deadline → `Read` |
| `Read` | Per group and used ROM ID: reset, match ROM, scratchpad read, CRC8, at most one immediate retry | All devices done → `Publish` |
| `Publish` | Consensus per group, filter, `ReadingDone` post, status-transition log | → `Idle`; the `controller` module decides the next `start()` (Section 2.9) |

### 3.4 Self-test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No test | Trigger |
| `Prepare` | Save commands; select channel set; check undervoltage | Abort or next fan |
| `StartSearch` | Stop one fan, start at 5% on first boot or two steps below the stored `min_pwm`, search upward in 5% steps | FG found or severe |
| `Ramp` | Step to 100% with anti-inrush rules | Stable or timeout |
| `Settle` | Wait for 1 s change <2% `nominal_rpm`, hold 2 s | Measure |
| `Measure` | Compute RPM and classify against `nominal_rpm` | Record result; next fan |
| `Restore` | Restore the fan's prior command | Next fan or done |
| `Done` | Summarize; update the tested channels' fan fault levels; update `min_pwm` only for an all-channel test | Idle |
| `Aborted` | Ctrl-C or undervoltage; restore commands | Idle |

A single-channel test uses the same states but updates only that channel's fan
fault and skips the `min_pwm` update in `Done`. [P]

### 3.5 Command arbitration

The fan control layer receives requests from several sources. The effective
command is selected in this order:

1. Undervoltage: `Off`.
2. Overtemperature or severe non-fan fault (sensor group): `Full`.
3. Self-test: its per-fan override; fan-related faults are suppressed so the
   test can run. Other channels keep the underlying command.
4. Fan-related fault (fan damage, under-speed below 70% of the target, or
   `nominal_rpm` in `Full`, self-test severe): `Full`.
5. Normal temperature command: `Off` or `Percent(p)`.

`test factory` is a separate mode, not part of this arbitration. It cannot
start while a self-test is running. While active, it drives EN/PWM directly,
suspends temperature control and normal fan-fault handling, and yields only to
undervoltage, Ctrl-C or `reboot`. [P]

If two conditions produce the same fan command, the higher-priority condition
still determines the LED and recovery behavior. A self-test override is the
only case where a lower-priority source may temporarily change the fan command
while a higher-priority fan-related fault remains active. Undervoltage,
overtemperature and sensor faults still win.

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
 * @brief A text sink over a byte backend: `LinearBuffer` or `RingBuffer`.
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
 * @brief Maps one event value to the payload type it delivers.
 *
 * The primary declares no payload, so `EventPayload` is `void` and the
 * callback takes no argument; a service specializes it once per value that
 * carries data (Section 1.3.1).
 */
template <auto Event>
    requires IsEnum<decltype(Event)>
struct EventPayloadRegister
{
    using type = void; ///< No payload; the callback takes no argument.
};

template <auto Event>
    requires IsEnum<decltype(Event)>
using EventPayload =
    typename EventPayloadRegister<Event>::type; ///< Payload; `void` when none.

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
    Off,
    Percent,
    Full,
};

/**
 * @brief One fan mode request.
 */
struct FanCommand
{
    FanMode mode;
    U8  percent;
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
    FanCommand command;
    U16        rpm;
    U8         pwm_percent;
    bool       enabled;
    bool       fg_valid;
    bool       damaged;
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

/**
 * @brief Severity of one log entry.
 */
enum class LogLevel : U8
{
    Error,
    Warning,
    Info,
    Debug,
};

/**
 * @brief Source module of one log entry.
 */
enum class LogModule : U8
{
    Boot,
    Power,
    Fan,
    Sensor,
    Control,
    Console,
    Recorder,
    SelfTest,
    Factory,
};

/**
 * @brief One fixed-size log record.
 */
struct LogEntry
{
    clock::SteadyClock::TimePoint time;
    U32                           sequence;
    LogLevel                      level;
    LogModule                     module;
    char                          text[48];
};

/**
 * @brief The persisted tunable parameters.
 */
struct Parameters
{
    U16 nominal_rpm;
    U16 max_rpm;
    S16 target_temp;   ///< 1/16 degC.
    S16 stop_temp;     ///< 1/16 degC.
    S16 overheat_temp; ///< 1/16 degC.
    U8  min_pwm;
};

/**
 * @brief Current fault state of every source.
 */
struct FaultState
{
    FaultLevel sensor_ctrl;
    FaultLevel sensor_env;
    FaultLevel fan[5]; ///< Per-channel; the aggregate is the maximum.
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
`IsNullPointer`, `IsVoid`, `IsObject`, `IsFunction`, `IsArray`, `IsEnum` and
`IsConvertible`) and the transforms are UpperCamelCase alias templates
(`RemoveCv`, `RemoveReference`, `RemoveCvref` and `Conditional`), with no `_v`
or `_t` suffix, plus the class template `TypeIdentity<T>`, whose nested
`Type` names `T` unchanged and makes a template argument non-deduced; the
`requires` clauses of the formatter and of the two `add` overloads are
written over these names. One constraint judges a callable instead of a
type, because GCC provides no builtin for it: `CallableWith<F, A...>` holds
when an `F` can be called with `A...`, and it is written as a
requires-expression. A trait the compiler implements as a builtin is taken
from it directly (`__is_same`, `__is_pointer`, `__is_object`,
`__is_function`, `__is_array`, `__is_enum`, `__is_convertible`,
`__remove_cv`, `__remove_reference` and `__remove_cvref`); the others are
explicit specializations written the way libstdc++ writes them, without
including it. No libstdc++ header enters the build and `-freflection` stays
off.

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

`base::Writer<Backend>` is a non-owning text sink over a `LinearBuffer` or
a `RingBuffer`, and it keeps no position of its own, because the backend's
append point is the position (`data_size` or the write cursor). `write`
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

- `fan_control::set_command(FanCommand)` is the only normal control input.
  The fan layer handles per-fan loops and ramps.
- `fan_control::get_telemetry()` returns a snapshot for the console.
- `base::SharedPtr<IFan> fan_control::get_fan(U32 index)` returns a
  copy of the module-private interface pointer created in `init`; every
  operation of the channel is a member of `IFan`. `control` holds its
  copies for the lifetime of its task, so the `fan` task retires only
  after `control` has exited, and it cuts the five channels at that point
  (Section 1.5). Every task-serviced module follows the same pattern, for
  example the `one_wire::Bus` copies handed out by `one_wire::get_bus`.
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
- `recorder::load(Parameters&)` and `recorder::save(const Parameters&)`
  perform the persistent operations. `recorder::is_busy()` reports an active
  recorder write.
- The `control` task creates one `sensors::Cycle` per group when it begins,
  hands each the task's watcher so it registers its own `one_wire`
  completion callbacks, advances each cycle from those callbacks and the
  conversion deadline, and receives every completed cycle as a `ReadingDone`
  event whose payload carries an `F32` value and a status (Section 2.5.3).
- `base::Watcher` is the only task-wait primitive; a service posts through
  `IWatched<Event>`, a value with data declares its payload through an
  `EventPayloadRegister` specialization, and a task registers any callable
  that matches - in practice a lambda capturing its state - with
  `add<Event>()` and dispatches the functors one per call. `dispatch()`
  parks the task through the `WaitPort` implementation in `schedule`
  (Section 1.3.2); `wait_for(base::chrono::Milliseconds)` and
  `wait_until(base::chrono::TimePoint<base::chrono::Milliseconds>)` bound
  the wait and return `WaitResult::Event` or `WaitResult::Timeout` without
  consuming an entry on timeout. The wait types are `base::chrono` value
  types, so `base` carries a deadline without calling or naming the clock;
  the wrapped-difference rule lives in the point type. Only I/O with latency
  participates; register-level calls return their result immediately. There
  are no coroutines and no `std::function`.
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
  `controller` publishes its cause in `status` and writes it to the boot log
  entry. A `ResetCause::Fault` carries the retained `CFSR`, `HFSR` and stacked
  PC (Section 1.4.1).
- `extern "C" [[noreturn]] void platform::start()` is the power-on entry. No
  module calls it: the reset vector points at it by name, and its body is the
  startup assembly `source/platform/start.S`. It hands `main` the idle stack,
  with MSP left as the interrupt stack, and never returns; `main`, in the root
  `source/main.cpp`, runs the orchestration of Section 1.7, becomes the idle
  task at `schedule::init()` and ends in `schedule::idle_task()`. Only a
  normal shutdown returns `main` from the idle loop; it then runs the global
  destructors and the terminal `platform::reboot()`.
- `log::write(LogLevel, LogModule, const char*)` and the bounded
  `log::writef(...)` formatter append one entry in the caller's task context;
  `log::snapshot(...)` copies the retained entries at or above a level, oldest
  first, for the console (Section 2.17). The ring is volatile and outside the
  `SystemStatus` snapshot.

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
| Self-test classification | >=95% pass; 90% to <95% early aging warning; 70% to <90% replace warning; <70% severe, of `nominal_rpm` | C |
| Runtime under-speed stability | 2% of `max_rpm` peak-to-peak over 10 s | C |
| Restart hysteresis | `min_pwm + 5` percentage points | C |
| Anti-inrush step | 5%, settle or 2 s, FG-adaptive | P |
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
| Log ring | 16 x 64 B = 1 KB in static RAM, plus a 1 KB console snapshot; volatile; capacity follows the RAM budget | P |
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
| OI-13 | Self-test tolerances and ramp tune | Pass >=95% of `nominal_rpm`; 90% to <95% early aging, 70% to <90% replace, <70% severe; 30 s no-stability limit; search back-off and ramp intervals need bench data | Bench tuning |
| OI-14 | Adaptive loop gains and acceptance | 30 s control period; gain scheduling + oscillation detector; the steady-state acceptance metric is requirements Section 4.2 | Tune the gains and the settling time |
| OI-15 | ENV aggressiveness formula | `clamp(1 + max(0, T_env - target)/10, 1, 2)` | Bench tuning |
| OI-16 | Runtime under-speed window | 2% of `max_rpm` peak-to-peak over 10 s, no fixed timeout; warning <95% of target, severe <70% of target (`Full` uses `nominal_rpm`); with `max_rpm` up to 20000 the absolute window reaches 400 RPM, so a low target may need a tighter or target-relative window; consider a long safety cap if a fan never stabilizes | Bench tuning |
| OI-17 | Watchdog timeout and feed policy | Estimate during implementation; `fault` task with check-ins | Implementation estimate |
| OI-19 | Stack sizes and heap budget | Measure from map, `ram_stack_peak` and stack usage; CMake substitutes the values into the generated linker script | After first build |
| OI-21 | Low-voltage response target | 1 ms from PA15 edge to EN high with the flash idle, and at the end of the running FMC operation (322 ms worst case) during a flash erase or program; the test also measures the freeze duration and confirms that TIMER14 keeps counting while the core is frozen, which the FG discard rule of Section 2.6 requires | Verify on board |
| OI-22 | AFC1524DG current rating | Verify the current rating on the actual fan label/datasheet | Hardware check |
| OI-30 | Cold power-on gate | 600 ms is proposed at power-on; confirm whether a cold start should use the same gate or a shorter confirmation | Confirm |
| OI-32 | Factory fan test thresholds and timing | 100% PWM for up to 10 s until FG and stable RPM; 50% step; EN-off FG stop within 1 s; pass needs >=70% of `nominal_rpm` and a measurable RPM drop at 50% | Bench tuning |
| OI-33 | Factory recorder end state | The test formats the recorder and writes no parameter record; a completed format leaves it empty, while an abort during format may leave it partially formatted. The next boot uses build defaults | Confirm |
| OI-34 | Factory prompt and abort behavior | `test factory` starts and returns; `status` exposes `factory_step` and `factory_prompt`; each question is printed on the control console; the UART test string goes to the other console; the bare `yes`/`no` tokens answer the current prompt; `abort` or Ctrl-C aborts; the `control` task checks in with the watchdog while waiting for the host | Confirm |
| OI-35 | Single-channel `test fan` side effects | Updates only the tested channel's fan fault (clears on pass, sets on warning/severe) and never `min_pwm`; other channels keep their faults | Confirm |
| OI-36 | Blocking `test fan` lock scope | The issuing console blocks and holds the write lock for the whole test; the other console may only read and may cancel with Ctrl-C; one row is emitted per completed fan | Confirm |
| OI-37 | Console protocol schema stability | Protocol version starts at 1; adding `status` keys or CSV columns is backward compatible; removing or renaming a key or changing a CRC rule requires a version bump | Confirm |
| OI-38 | 1-wire bit timing under preemption | TIMER16 1 MHz polling with BASEPRI-raising critical sections of at most 100 us that leave the priority-0 EXTI unmasked; verify every slot constant, the stretched edges and the PA15 latency with a logic analyzer | Bench test |
| OI-39 | Per-fan PWM loop gains and deadband | PI with feedforward; hold inside 0.5% of the target or 5 RPM with exit at 1.0% or 10 RPM; whole-percent duty steps; F4 holds with a 30 RPM floor and exits at 60 RPM because its 1 s count window quantizes to 30 RPM | Bench tuning |
| OI-41 | Uptime across an FMC stall | Accepted: the tick count pauses while the core is frozen and resumes at completion, so deadlines expire late, never early; the bench check only confirms the pause equals the measured page erase/program duration across a recorder write | Board test |
| OI-42 | Interrupt table and shared-vector bring-up | Confirm on the first board that the `VTOR` switch reaches the SRAM table, that a dedicated vector and the shared IRQ7 dispatch (PA15 checked first) enter the registered handlers, and that a duplicate registration triggers the fatal trap | Bring-up check |
| OI-43 | Sensor cycle timing and retry behavior | Measure a complete three-device cycle (search, `Convert T`, the 750 ms wait, six scratchpad transactions) and confirm the ~990 ms duration, then exercise the immediate retry, the per-ROM-ID failure counter, a device removed and reinserted and the filter across a failed cycle | Bench test |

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

---

## Appendix A. Console command reference

Section 2.3 is the normative definition. The table lists the fifteen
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
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | `fan,result,detail,rpm,start_pwm` column-name row, then one row per completed fan; blocks the issuing console |
| `test factory` | `test factory` | Header only; the start returns immediately, and questions are plain-text lines on the control console, also polled from `status`; the answers `yes`, `no` and `abort` are prompt tokens, not commands |
| `test led` | `test led {ready\|fault} {on\|off\|blink\|untest}` | Header only |
| `reboot` | `reboot` | Header only; flushed, then all fans off, pins reset and MCU restarts |
| `version` | `version` | `key,value` column-name row and the `fw_version`, `build_date`, `build_id`, `protocol` rows |
| `status` | `status` | `key,value` column-name row and every key in Section 2.3.7 |
| `errors` | `errors` | `type,level,device,message` column-name row and one row per active condition; only the column-name row when none is active |
| `log` | `log {error\|warning\|info\|debug}` | `time_ms,level,module,message` column-name row, then one row per retained entry at or above the level |
| `help` | `help [COMMAND]` | Plain text, one `<text>#<CRC32>` line per entry, no column-name row |
| `echo` | `echo {on\|off}` | Header only; per console and not persisted |

`set` accepts the six user parameters `name`, `nominal_rpm`, `max_rpm`,
`target_temp`, `stop_temp` and `overheat_temp`; `get` also accepts `min_pwm`,
`ctrl_temp`, `env_temp`, `fan1_rpm` to `fan5_rpm` and `all`; `reset` and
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
12500,warning,fan,fan3 FG lost#46D5DA03
43020,info,selftest,all fans passed#FDEE58E6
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
