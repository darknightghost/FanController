# Fan Controller Firmware - Design

**Status:** Draft v1.34 for review. This document does not approve implementation.
**Date:** 2026-12-30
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
| executor: system, self-test, factory, parameters, faults, console |
| temperature_control: sensor cycles and temperature control       |
| console IO | led | sensors | fan_control | recorder               |
+---------------------------- services ------------------------------+
| schedule: tasks, tick entry, CPU/stack stats                       |
| watchdog: per-worker freshness slots, FWDGT start/feed/prereboot   |
| log: leveled live forwarding to registered output streams          |
| error_status: active conditions, errors body, FAULT update         |
| base: streams, buffers, async wait, formatting, memory, sync,      |
|       RAM stats                                                    |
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
- `temperature_control` owns only the temperature domain: the `temperature`
  task, the DS18B20 sensor cycles through `sensors`, the temperature filter
  consumption, the adaptive outer loop, the thermal and sensor-severe
  protection, and the `Off`/`Percent`/`Full` requests to `fan_control`. It
  exposes only the minimal `init`, `load_parameters`, `set_parameters`,
  `get_parameters`, `get_status`, `enable` and `disable` interface. `init()`
  installs its build defaults and starts disabled; the system_task calls
  `load_parameters()` in its initial startup to load the persisted fields from
  the shared `Parameters` record, and the module receives a runtime copy,
  including the current learned floors, through `set_parameters()`. It has no
  self-test, factory, console, parameter-manager or status-source logic and
  never calls `executor`.
- `executor` owns the system state machine, global fault arbitration,
  self-test and factory sequencing, the shared seven-field console staging
  table and update commands, system coordination, `SystemStatus` and
  `FaultState` publication, its own `Undervoltage` and `FactoryTest`
  `error_status` entries, and the console command service. Factory control
  and every command execution belong to the executor: its `system_task` task
  runs the system, factory and business flows, and its `terminal0` and
  `terminal1` tasks run the console sessions. It reads
  `temperature_control::get_status()` on demand when it needs a snapshot,
  updates temperature parameters only through the runtime-copy path, and
  drives `temperature_control::enable()`/`disable()` for startup, factory
  mode and undervoltage recovery. Its initial startup loads module parameters,
  runs the power-on self-test, initializes both consoles and releases the
  terminal tasks; it never supplies parameter values or pushes boot defaults.
  It does not run the temperature loop and publishes no condition owned by `sensors`,
  `temperature_control`, `fan_control` or `recorder`.
- `watchdog` is taskless and owns the FWDGT configuration, one freshness slot
  for every non-idle registered worker task, the permanent failure latch and
  the one-way PreReboot state. Its `init`, `start`, `feed` and `prereboot`
  functions are called by boot/main and by every monitored task after its
  waits and flash operations (Section 2.16).
- `recorder` owns the flash layout, the write sequencing, the record caches,
  the persisted seven-field user `Parameters` record, the serialization of
  complete-record writes, the undervoltage supervisor and the storage fault
  publication; `flashrom` only performs FMC operations. It owns no defaults:
  `load` returns null when no valid record exists, and each consuming module
  supplies its own persisted fields' defaults when the system_task calls its
  `load_parameters()` at startup. Runtime-only learned floors never enter the
  recorder. Only the executor's terminal task
  calls `recorder::update` and `recorder::format`; `update` validates the
  complete seven-field set, writes one fresh record and installs the new read
  snapshot without a write cache or candidate state.
- `console` is the taskless console I/O module for the two UART ports: each
  console owns a `console::Tty` with its `uart::Port`, RX/TX rings, pending
  whole-line workspace, nonblocking input/output streams, CRC state, echo
  state and watcher registrations. `Tty` moves received bytes, applies the byte echo rule
  (printable bytes unchanged, control bytes as `^X`, CRLF line endings, no
  line editing or backspace erase), commits and transmits TX ring segments
  through the port, returns completed segments, and reports stream readiness;
  it never parses commands, checksums or interprets lines, and has no task of
  its own.
- The executor's two terminal tasks, `terminal0` for USART0 and `terminal1`
  for USART1, own the console session handling: line assembly and the 96-byte
  input buffer/discard policy, optional command checksum and lexical parsing,
  semantic validation, every command and factory prompt answer execution,
  response formatting/framing and line CRC, request and message slots with the
  system_task, `echo`, `test led`, `reboot`, and the read queries over
  `executor`, `error_status`, `log`, `led` and scheduler statistics. Each
  terminal task starts parked with its watcher registered; the system_task
  creates and initializes both `console::Tty` objects after the startup
  self-test and releases the terminal tasks, after which each terminal task is
  the sole owner, dispatcher, port submitter/reclaimer and eventual destroyer
  of its `Tty`; ordinary stream calls run there, while a `log` framing view
  writes the shared ring from the logging caller's task under short
  priority-2 `BASEPRI` critical sections. Shared executor state is protected
  by short priority-2 `BASEPRI` critical sections; no other task parses or
  executes console input. Terminal tasks post requests through per-terminal slots and
  consume system_task messages; the system_task never formats console output
  or touches UART.
- `base` owns the unified nonblocking stream interfaces
  (`InputStream`, `OutputStream`, `AsyncInputStream`, `AsyncOutputStream`),
  the asynchronous wait framework (`IWatched`/`Watcher`, including one-shot
  deadline watches), the
  minimal freestanding chrono (`Duration` and `TimePoint` templates with
  the `Seconds`, `Milliseconds` and `Microseconds` aliases), containers,
  buffers and `format_to` over an `OutputStream`. `wait()` parks the calling
  task through a `WaitPort` interface declared in `base` and implemented by
  `schedule`, so a driver that raises events includes only `base`, never
  `schedule`.
- `schedule` keeps the CPU statistics and `base` keeps the RAM statistics;
  the executor reads both live for a console query instead of through a
  published snapshot.
- `base` has no peripheral dependencies; its `base::sync` primitives touch only
  the core interrupt-mask registers (`PRIMASK` and `BASEPRI`), and the
  `WaitPort` implementation in `schedule` is its only path to the scheduler
  and the peripherals.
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
- `error_status` owns the current active warnings, protections and faults,
  the fixed full-speed bit of every condition, the `errors` command body with
  its fixed tokens and messages, and the automatic FAULT LED indication derived
  from those entries. Owning modules
  set and clear their own entries at the state transition that owns the
  condition; `error_status` makes no fault decision, keeps no history and is
  never persisted. It calls `led::set(led::Id::Fault, pattern)` to update the
  FAULT automatic pattern; it never touches GPIO. The pattern is recomputed
  after each `set`, `clear` or `clear_all`, and an absent `clear` makes no
  call. The executor reads the `errors` snapshot and formats and frames the
  response in the issuing terminal task; `Tty` only moves the stream bytes.
- `log` forwards leveled lines live to registered `base::OutputStream`
  devices and keeps no history, ring or cache. Tasks log through it in their
  own context; drivers return status to the caller, which logs the event.
  Nothing in `log` is persisted. `log` and `error_status` do not call each
  other: updating an active condition does not log it and a log call never
  adds or clears an active condition.
- Each condition has exactly one owner that sets and clears its
  `error_status` entry: `fan_control` the fan entries, `sensors` the sensor
  group entries, `temperature_control` the overtemperature protection,
  `recorder` the storage entries and `executor` its own `Undervoltage` and
  `FactoryTest` entries. The system_task aggregates `SystemStatus` and
  `FaultState` for arbitration and `status`, but does not proxy another
  module's `error_status` update.

### 1.2 Build and runtime environment

| Item | Decision |
| --- | --- |
| Language | C++26 for firmware; GNU as ARMv7E-M Thumb-2 for startup and low-level code; C only for third-party code such as tinyalloc |
| Compiler | `arm-none-eabi-g++` / `arm-none-eabi-gcc` 16.2.0 |
| CMake | CMake 4.5.1, cross-compiling with `CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY` |
| Board constants | `configure_file` generates `board_config.h` in the build tree; the crystal frequency, the pin, peripheral and count settings, and the recorder geometry estimate are the only inputs |
| C++ flags | `-std=c++26 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -fno-unwind-tables -fno-asynchronous-unwind-tables -fdata-sections -ffunction-sections` |
| Link | `-nostdlib`, own linker script, `-Wl,--gc-sections`, `-lgcc` |
| Libraries | No newlib, no libstdc++ headers or library, no libsupc++, no host STL |
| SDK | No CMSIS and no GD32 firmware library; pure register definitions in C++26 |
| Floating point | Hard-float ABI for the whole program: `-mfpu=fpv4-sp-d16 -mfloat-abi=hard`. The FPU is enabled at startup with lazy stacking, and only the sources listed in `FLOAT_ALLOWED_SOURCES` may execute floating-point instructions - the temperature code and the sensor cycle of the `temperature` task, and the executor's output-formatting sources that run in the `terminal0`/`terminal1` tasks; every other object, including console I/O and executor parsing/execution, stays integer (Section 1.2.1). [C] |

`firmware/CMakeLists.txt` is currently empty. The build system is part of the
implementation phase and requires owner approval, because the project rules
forbid adding a build system without confirmation. This document does not add
one. When it is added, `configure_file` substitutes the board variables
(`BOARD_HXTAL_HZ`, the pin, peripheral and count settings, and the recorder
geometry estimate) into
`board_config.h` in the build tree, and the header is included as
`<board_config.h>`; the generated file is a build artifact and is never
committed.

The generated header is the single source of truth for the board: crystal
frequency, the pin of every signal, the peripheral instance and channel used
for each function, the fan and sensor counts, the recorder region estimate and
the active polarity of the discrete signals. The pin names used in this document (PA9, PB5, PF6 and so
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
| Recorder geometry estimate | Cluster count, cluster and block offsets, slot counts, alignment and range assertions, flashrom region base and size (Section 2.13.1) |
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
includes or calls it. The `base` wrapper lazily initializes the linker-defined
SRAM arena through `ta_init()` on its first `base::memory::allocate()` call;
`main` has no heap initialization step. The arena is its own section excluded
from `.data` and `.bss` (Section 1.3.3). The wrapper must guard against the
known edge cases (zero heap blocks, multiplication overflow in `ta_calloc`)
and serialize access. Every other module allocates through `base` only, and
the control path must not allocate.

Because the image links with `-nostdlib` and has no libc, `base` also supplies
the freestanding C-linkage runtime helpers `memset`, `memcpy`, `memmove`,
`memcmp` and `__cxa_pure_virtual`; the byte loops compile with loop
distribution disabled so GCC cannot fold them back into calls to themselves.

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
group value to the temperature code of the same `temperature` task as `F32`
degC, because a missing value is NaN and has no integer form (Section
2.5.3), and the `terminal0`/`terminal1` tasks convert the integer snapshots
to `F32` degC locally in the executor's whitelisted output-formatting sources
when they format output (Section 2.3.4). Only the `temperature` task and the
two terminal tasks may hold `F32` values, and no float is stored in a shared
structure or passed across a task boundary.

| Quantity | Representation |
| --- | --- |
| Temperatures, thresholds, hysteresis | `S16`, 1/16 degC (LSB 0.0625 degC) |
| Sensor group reading inside the `temperature` task | `F32` degC; NaN when the completed cycle published no value |
| Fan target, measured and filtered RPM | `S32` RPM; tach period in microseconds, one TIMER14 count each |
| PWM duty | whole percent 0-100 at the interface, mapped inside `timer` to the compare value 0-3360; `ARR + 1` = 3360 = 100% |
| Temperature loop output `u`, aggressiveness | Q8, 1/256 percent and 1/256 of 1.0-2.0 in integer code; `F32` in the whitelisted temperature-control code; the published command is an integer percent |
| Filter states, PI(D) gains | Q16 signed 32-bit with a 32x32 to 64-bit product and rounding shift in integer code; the whitelisted temperature sources may keep them as `F32` |
| CPU usage | per-mille integer; the executor output formatter prints one decimal from it |
| RAM statistics | bytes |
| Console text | formatted in the issuing terminal task by the executor output formatter; a 1/16 degC snapshot converts to `F32` degC and prints four decimals exactly |

Floating-point rules: [C]

- Integer by default. Every source outside the whitelist uses integer
  arithmetic only; the temperature-algorithm and sensor sources of the
  `temperature` task and the executor's output-formatting sources that run
  in the `terminal0`/`terminal1` tasks are the only code that may use
  floating point. The executor's `system_task` task, system and
  business code (parameter staging and update, self-test, factory sequencing,
  status/error publication), and its parser, command execution, slot and
  message relay code are integer-only and not whitelisted, as are the
  `console` I/O module and the taskless `watchdog` module.
- The whitelist is the CMake variable `FLOAT_ALLOWED_SOURCES`, a list of
  translation units, initially the `firmware/source/sensors/` files, the
  `firmware/source/temperature_control/` files that implement the sensor
  reading, consensus, filter and the temperature algorithm, and the
  `firmware/source/executor/` files that format numeric output. It is per
  file. The executor's `system_task` task, parameter staging and update,
  self-test and factory sequencing, status and error publication, parsing,
  command execution, slot/message relay and read-gathering sources, the
  `console` module and the taskless `watchdog` module are integer-only and not
  on the whitelist; only the whitelisted output-formatting files in
  `terminal0`/`terminal1` may convert
  the integers they gather to single-precision output locally.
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
  terminal task's local conversion of the integer snapshots for printing.
  Neither stores a float in shared state or hands one to another task.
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
  under-report by up to 72 bytes; the `temperature` task's stack budget adds
  that margin (Section 1.3.3).

#### 1.2.2 Flags and byte-order conversion

- [C] `base::misc::Flags<Enum>` is the flag-set type for a flag enumeration
  `Enum`. `DECLARE_FLAGS(Enum)` is placed at namespace scope in the enum's
  namespace directly after the enum declaration: it defines the ADL-visible
  marker checked by `base::traits::IsFlagType` and aliases `Enums` to
  `base::misc::Flags<Enum>`, so `StatusFlag` declares `StatusFlags`:

  ```cpp
  enum class StatusFlag : base::types::U8 {
      ProgramError = 1u << 0,
      ProtectError = 1u << 1,
  };
  DECLARE_FLAGS(StatusFlag);
  ```

- `Flags<Enum>` wraps one `Underlying` integer (`Flags<Enum>::Underlying`, also
  selected by `base::traits::UnderlyingType`) with the same size, alignment,
  trivial-copyability and layout as the flag enum and its underlying type.
  Construction is `constexpr`: default construction is zero, and construction
  and assignment from a single `Enum` convert implicitly. It provides `mask()`,
  `to_integer()`, `test(Enum)`/`test(Flags)`, static `from_integer(Underlying)`,
  `clear()`, `set(Enum)`/`set(Flags)`, `clear(Enum)`/`clear(Flags)` and compound
  assignment `|=`, `&=`, `^=` with an enum or flag set.
- Bitwise `|`, `&` and `^` between every combination of `Flags<Enum>` and
  `Enum` (including enum-enum) and unary `~` for both return `Flags<Enum>`.
  They are `constexpr` global operator templates constrained by
  `IsFlagType`; no per-enum `using` declarations are needed. The complement is
  taken within `Underlying`.
- `base::bits` declares the `constexpr` byte-order functions
  `to_little_endian`, `to_big_endian`, `from_little_endian` and
  `from_big_endian`. They accept non-bool integral values, as well as
  enumeration and `base::misc::Flags` values whose underlying type is a
  non-bool integral, at 1, 2, 4 or 8 bytes; an enumeration or flag set is
  byte-swapped through its object representation at the same width and the
  result keeps its type. `EndianValue` recognizes enumerations and flag sets
  through the `base::traits::UnderlyingType` selection. A one-byte value is
  unchanged, and wider values are byte-swapped when the compiler target's
  native byte order differs from the requested order. `to_*` yields a native
  value whose object bytes carry the requested target order, and `from_*`
  converts those target-order bytes back to the native value. `__BYTE_ORDER__`
  selects native order at compile time; the functions emit no runtime branch
  and call no library routine.
- Native byte order belongs to the compiled target object representation (the
  GD32F330 is little-endian). Target byte order belongs to an external
  contract: a protocol field, a persisted or flash byte layout, or a device
  register definition. The two are never conflated. Every multi-byte field,
  register value, flash word or serialized word that has a specified target
  order is wrapped in the matching helper at its exact width before it is
  stored or after it is loaded, and is never read through a native struct or
  integer image that assumes native order. Multi-byte flag enumerations specify
  their target order in the enumerator values themselves: every enumerator of
  one enum wraps its mask in the same `base::bits::to_little_endian` or
  `to_big_endian` call at the enum's exact underlying width, for example
  `base::bits::to_little_endian(base::types::U16 {1u << 0})`; a one-byte flag
  enum uses the literal mask. `Flags` stores the resulting native masks as-is
  and never applies a byte-order helper again in its operations.
- The existing flag uses are migrated: `flashrom` replaces its `Status` struct
  with `StatusFlag`/`StatusFlags` (Section 2.12), `sensors` replaces the
  `SensorGroupReading` booleans with `PublicationFlag`/`PublicationFlags`
  (Section 2.5), DS18B20 scratchpad temperature and recorder serialized fields
  use explicit little-endian target order through `base::bits` (Sections 2.5
  and 2.13), and `flashrom::Writer` takes its input span as an address-ordered
  byte sequence.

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
  operation completes. One 322 ms worst-case operation leaves about 0.5 s
  margin inside the 1.33 s shortest possible FWDGT timeout and stays inside
  the 3.3 V hold-up (Section 2.11). Multi-operation update and format sequences
  call `watchdog::feed()` between operations, and the paused `SteadyClock`
  consumes no freshness lease while the core is frozen (Sections 2.12 and
  2.16). [C]
- ISRs acknowledge hardware and post events. Deferred work runs in tasks.
- Synchronization primitives live in `base::sync`. `SpinLock` (with
  `SpinLockGuard`) masks every configurable interrupt through `PRIMASK` for the
  allocator and watcher; `CriticalSection` raises `BASEPRI` to priority 2 and
  leaves priority-0 EXTI and priority-1 SysTick unmasked for bounded driver
  sections. Critical sections are short and disable interrupts. They must not
  call flash, UART, 1-wire or the allocator.
- Parameter reads use RCU: the system_task builds an immutable snapshot,
  publishes it under a short critical section, and read-side critical sections
  disable preemption. On a single core the old snapshot can be reused
  immediately after the read-side section ends. There is no executor global
  write lock; persisted-record writes are serialized by command admission.
- Static allocation is the default. tinyalloc may back the `base` allocator for
  objects that cannot be statically sized, but only code inside `base` touches
  it. It is never used in ISRs or the fan fast path.
- Global dynamic constructors are allowed where an object needs them, for
  example a global smart pointer; the firmware still prefers constant
  initialization or `consteval`. The startup assembly copies `.data`, zeroes
  `.bss`, enables the FPU and calls `main` on the idle stack from the reset
  entry `start` (Section 1.7). `main` calls every module `init()` first, then
  walks `.init_array`, so the table may be non-empty. Constructors run after
  driver and scheduler-core initialization but before any worker thread
  starts; they may use initialized drivers and scheduler core services but
  must not start tasks or wait on task-serviced modules, and module `init()`
  code must not depend on dynamically constructed globals. On a normal
  shutdown `main` walks `.fini_array` in reverse order; the linker script
  keeps both tables.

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
current millisecond point and the blocking park and wake operations; the
watcher lock itself is `base::sync::SpinLock` inside `base`, and the port is
the only route from the wait framework to task switching.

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
    using Type = one_wire::ResetDoneCallback; ///< Reset completion callback.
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
the argument types of `EventCallbackRegister<Event>::Type`. `IWatchedImpl` is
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
this way, so the temperature task never reads or advances the reader's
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
`WaitPort::park()` with the watcher spinlock held, so a post from an
interrupt between the check and the park cannot be lost. With a deadline watch armed,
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

The watcher lock is a module-private `base::sync::SpinLock` shared by every
watcher and `post_event`, because providers post from ISRs; holding it masks
configurable interrupts through `PRIMASK`. `WaitPort` supplies no locking,
and `IWatchedImpl` keeps only its watched-node index, so `post_event` takes
the spinlock before walking it. The watcher never calls a callback under the
lock. Registrations are made during startup or from the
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
  size tracked by the `base` allocator wrapper around tinyalloc. The heap is
  initialized lazily on the first allocation; before that call
  `base::heap::used_bytes()` returns zero and `base::heap::total_bytes()`
  returns the configured arena size without initializing tinyalloc.
- `ram_stack_peak` is the sum of the stack high-water marks of all task stacks
  and the MSP stack. Each stack is filled with a pattern when its task is
  created; the interrupt stack and the idle stack are painted by
  `platform::start` before interrupts are enabled, and the deepest untouched
  word is found by scanning on read; the sum is an upper bound because the
  peaks occur at different times. For a task that can use the FPU, the
  lazy-stacking reservation can hide up to 72 bytes from the scan; the
  `temperature` task's and both terminal tasks' budgets add that margin
  (Section 1.2.1).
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

The issuing terminal task's executor code reads the statistics for a console
query without a lock and passes the integers to the executor output
formatter. The CPU value is a single
aligned word; the RAM values are recomputed from current counters and linker
constants when the read is executed, and a scan may be slightly stale while
an ISR is using the MSP stack. [P]

### 1.4 Interrupt model

| Source | ISR action | Deferred action |
| --- | --- | --- |
| PA15 EXTI, both edges | On low: force all EN high and PWM duty 0; set an atomic undervoltage flag; post event | Recorder debounces, owns the gate and blocks writes; fan stops; temperature disables output; the system_task aborts its sequence |
| SysTick | Increment the 64-bit tick counter; call the scheduler tick entry with `EXC_RETURN` | Tick entry samples CPU usage and pends PendSV; the switch path wakes expired sleepers |
| PWM timers | No interrupt; the `fan` task writes compare values synchronously | Fan task handles ramps |
| FG edges, F1/F2/F3/F5 | Read the extended `TIMER14` timestamp and uptime, discard an interval whose uptime and `TIMER14` difference exceeds 5 ms (a core freeze), and update the channel's edge-period statistics | Fan task snapshots the statistics every 100 ms and runs the speed loop |
| FG counter, F4 | No interrupt; `TIMER2_CH0` counts pulses in hardware | Fan task samples the 16-bit counter every 100 ms, takes its modulo-65536 difference against `TIMER14` and rejects an implausible delta |
| TIMER14 update | Increments the wrap count of the 64-bit microsecond time | None; readers extend the 16-bit counter |
| USART0/1 IDLE, TC | On IDLE, copy the new RX bytes out of the DMA staging area and post `RxData`; on TC, move the sent segment handle to the sent slot and post `TxDone` | Owning terminal task parses, executes and formats through the executor; `console::Tty` supplies the input/output streams and TX ring segments |
| DMA0 ch2, ch4 | RX wrap copies the received block into the ring; the TX channels run with their interrupt disabled | Owning terminal task parses, executes and formats through the executor; `console::Tty` supplies the input/output streams and TX ring segments |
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
interrupt (Section 2.12). USART0 and USART1 use IRQ 27 and IRQ 28 (native
vector slots 43 and 44); the DMA channel pairs use IRQ 10 and IRQ 11.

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
do not post an event, and no task can recover them.

- `base::diagnostics::abort()` is the single fatal helper for a caller-defect
  invariant violation. It is a `[[noreturn]] [[gnu::always_inline]] constexpr`
  wrapper around `__builtin_trap()`: on the target it emits `udf #255` at the
  call site, so the precise UsageFault enters the same fault handler as any
  other execution fault and follows the debugger/reboot branch below; host
  builds raise `SIGILL`. Inlining keeps the recorded stacked PC at the caller's
  check. It runs no cleanup, destructor, logging or recovery; consteval checks
  use it for compile-time violations. `base` never calls platform code or
  registers a hook: the hardware fault path provides the debugger attachment
  test and the abnormal reboot without a reverse dependency.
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
  task with one final `watchdog::feed()` per monitored task, `main` calls
  `watchdog::prereboot()` and then runs the global destructors, performs the
  final `watchdog::feed()`, before the terminal `platform::reboot()` restores
  the pins and requests `SYSRESETREQ`; it is reported as `software`. The
  abnormal `platform::reboot_abnormal()` is register-only, runs from any
  context even before `platform::init()`, writes the marker with the given
  status and is reported as `fault`. The HXTAL timeout in `platform::init()`
  takes the abnormal path with zeroed status.

### 1.5 Task decomposition

This is a proposed baseline, not a frozen task list. Priorities are lower
number = higher priority. Stack sizes are deliberately omitted until the map
and stack-usage reports are available.

| Task | Priority | Wake sources | Responsibilities |
| --- | --- | --- | --- |
| `recorder` | 2 | Write requests, normal undervoltage events | Normal undervoltage supervisor (debounce, recovery gate, write blocking), block/cluster writes, recovery, parameter persistence |
| `one_wire` | 3 | Bus operation requests | Reset/presence, bit/byte timing and the ROM search on both buses; posts results as events; no DS18B20 protocol |
| `fan` | 4 | 100 ms timer, command changes | FG statistics snapshot and F4 counter sampling, fan channel state machines, per-fan speed loops, mandatory sequential anti-inrush ramps, self-test ramp/measure |
| `led` | 5 | 100 ms sleep | READY/FAULT automatic patterns, per-LED test blink; private task |
| `temperature` | 6 | Conversion deadline watch, `one_wire` completions, 5 s control timer, enable/disable requests | DS18B20 sensor cycles while enabled (Section 2.5), sensor reading and filter consumption, 5 s adaptive outer loop, thermal and sensor-severe protection and the `Off`/`Percent`/`Full` request; maintains the integer `TemperatureStatus` and logs every control decision |
| `system_task` | 7 | `fan_control` test events, terminal work ports, fault and gate events, step timers | Initial startup: module parameter load, power-on self-test, placement-new construction and initialization of both `console::Tty` objects in executor static aligned storage using the parked terminal watchers, and terminal release only after both Ttys are initialized; then system state and fault arbitration, self-test and factory sequencing including the direct raw-input factory UV test and framed summary, terminal slots and arbitration, system coordination, `SystemStatus`/`FaultState` and own-fault publication; reads temperature status on demand |
| `terminal0` | 8 | USART0 stream events, its work port, system_task messages for USART0 | USART0 console session: starts parked with its watcher registered and continues only after the system_task has initialized both `console::Tty` objects and released it; then line assembly, input framing and checksum/parsing, command execution and formatting/framing, local reads, log stream; after release owns, dispatches, submits/reclaims and explicitly destroys once the USART0 `console::Tty` |
| `terminal1` | 8 | USART1 stream events, its work port, system_task messages for USART1 | USART1 console session: starts parked with its watcher registered and continues only after the system_task has initialized both `console::Tty` objects and released it; then line assembly, input framing and checksum/parsing, command execution and formatting/framing, local reads, log stream; after release owns, dispatches, submits/reclaims and explicitly destroys once the USART1 `console::Tty` |
| `idle` | 9 | Always ready | Loop executing WFI only |

Every task except `idle` is registered by its owning module in that module's
`init`: `executor` registers `system_task`, `terminal0` and `terminal1`;
`temperature_control` registers `temperature`; `recorder` registers
`recorder`; `one_wire` registers `one_wire`; `fan_control` registers `fan`;
and `led` registers `led`. A registration only
records the entry, priority and stack size; the task becomes ready only when
`schedule::start_tasks()` starts the registered set at the end of the boot
sequence (Section 1.7). `idle` is the boot context and is never registered.
Every worker task additionally watches the scheduler-owned exit service, so
a normal shutdown (Section 1.7) reaches it like a regular event. [C]

`executor` owns three registered tasks: `system_task` (priority 7, system and
business flows), and one terminal task per console, `terminal0` and
`terminal1` (priority 8). Each
terminal task runs the executor's line parser, command execution and formatter
for its own console and is the only task that touches that console's parser,
output stream and log-subscription state. The system_task owns system state,
self-test and factory sequencing, command-class execute-token arbitration,
`SystemStatus`, `FaultState` and the executor's own
`Undervoltage`/`FactoryTest` entries. The command-layer staging table lives
in the executor's shared state and is read or modified only by the terminal
tasks under short critical sections; the system_task neither owns nor reads
it. The two groups exchange an internal
request slot, an internal message slot and nullary work-port events:
terminal tasks write a request into their slot and post the system_task work
port; the system_task writes a message into a terminal's slot and posts that
terminal's work port. The shared executor state — terminal session slots,
request and message slots, passive/session modes, execute-token class state,
active command state, the seven-field staging table, factory state and
per-terminal log handles — is module-static; every cross-task state transition
runs in a short priority-2 `BASEPRI` critical section that never blocks, allocates or
calls a recorder or other module service, while all waiting happens in the
waiting task's watcher.
Command waiting is lock-like: a terminal task calls
`acquire_execute_token(command_class)` before executing and blocks in its
watcher while incompatible. Success returns a move-only RAII guard whose
destructor releases the token; when any command acquires the token, every
other thread currently blocked in acquisition fails it and returns an empty
guard. There is no command FIFO, waiting slot or queue order; releasing a
token wakes blocked terminal tasks to retry compatibility (Section 2.19).

`console` is taskless and has no worker thread: each `console::Tty` owns one
`uart::Port`, its RX/TX rings, streams, echo and line CRC state, and registers
the port's `RxData`/`TxDone` callbacks on the watcher supplied by the terminal
task bound to that port. The executor reserves two module-static storage
slots, each with the alignment and size of `console::Tty` and holding no
constructed object initially. The system_task constructs and initializes both
`Tty` objects by placement new in those slots with the already-registered
parked terminal watchers after the startup self-test, and releases both
terminal tasks only after both Ttys are initialized; each terminal waits for
that release and then takes ownership of the constructed object in its own
slot. Neither terminal opens a port, accepts commands or touches another slot
before both Ttys are initialized. `Tty` itself has no timer, polling loop or
autonomous work. During normal shutdown the terminal task is the sole
dispatcher, owner and port submitter/reclaimer and explicitly calls its Tty
destructor once after releasing its log handle; the static storage is not
freed, `system_task` never destroys a Tty, and no destructor runs for an
unconstructed slot or on abnormal reset. A `log` framing view may write the
shared TX ring from a logging caller's task under short priority-2 `BASEPRI`
critical sections.
A separate console task would add a third stack and task, duplicate the wait
context and force TX ownership handoff between tasks, so none is registered.

A task that serves other tasks retires only when nobody can call it any
more. Every task-serviced module creates its interface objects in its
`init`, keeps each in a module-private `base::SharedPtr` and hands out
copies through plain getters — `base::SharedPtr<fan_control::Tester> get_tester()`,
`base::SharedPtr<one_wire::Bus> get_bus(Which)` — and every operation of the
service is a member of the interface class. `temperature_control` is the
exception: its synchronous function interface is module-static, and the
`temperature` task obtains its bus copies at entry and releases them when it
exits; the `system_task` task also obtains bus copies at entry for the factory
direct sensor read and releases them when it exits. A consumer obtains the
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
other exceptions and interrupt events post to their owning task. The
`system_task` task owns runtime fault arbitration and the system state
machine; the taskless `watchdog` module supervises every non-idle worker
task's freshness and reloads FWDGT (Section 2.16). The PA15
EXTI is the exception among the interrupt sources: it cuts the fan enables
directly and posts to `recorder`, whose supervisor owns the recovery
gate. [C]

`temperature` is the core temperature task: it runs the temperature
algorithm and the DS18B20 sensor cycles, and together with the executor's two
terminal tasks it may execute floating-point instructions - the terminal tasks
only in the executor's whitelisted output-formatting sources
(Section 1.2.1). It owns no system, test or parameter-manager business logic.
The `system_task` task runs the business flows, self-test and factory
sequencing and `SystemStatus`/`FaultState` publication and stays
integer-only. The executor's terminal tasks parse, execute and format
console commands and operate the per-terminal slots in Section 2.19; their
parser/command code stays integer-only, while output-formatting sources may
use single-precision float. The terminal tasks gather read data for their own
formatter and send internal requests to the system_task; they use only their
own console's `Tty` streams. The `one_wire` task only moves
bits and bytes, runs the ROM search and reports completion, and the gaps
between slots have no timing limit, so reusing the caller's watcher costs
nothing.

The `log`, `error_status` and `watchdog` modules have no tasks of their own,
and `console` is taskless I/O as described above. `watchdog` has no task,
stack or timer of its own: the FWDGT peripheral is the timer, `start()` arms
it once, and monitored tasks call `feed()` in their own contexts after waits
and flash operations (Section 2.16). A log call runs in one bounded
critical section: it stamps the entry in a fixed module-private workspace and,
when a matching device is registered, formats one row there and writes it to
each matching `base::OutputStream` without waiting; with no matching device
it is dropped without formatting. During an active `log` command the issuing
terminal task registers its console's output view directly over `tty.output()`,
so a row is dropped whole when the TX ring cannot hold the complete framed
row; a partial row is never emitted and there is no staging buffer or
notification. An error-status update changes the active condition
`base::LinkedList` and calls `led::set(led::Id::Fault, pattern)` in the same
priority-2 critical section to update the automatic FAULT pattern; the
issuing terminal task's executor calls `error_status::snapshot()` for the
`errors` command, which reads the list size and fills the active entries
under short priority-2 `BASEPRI` critical sections and allocates the returned
`error_status::ErrorList` outside those sections; the executor then formats
the rows into its console output stream. No ISR and no fault routine logs or
updates error status.

The `led` module is a synchronous config module with module-static state and
its own private task; it creates no interface object, holds no heap memory and
exposes no task step. Its setters write the LED latch immediately under a
short priority-2 `BASEPRI` save/restore critical section, so the boot sequence
can toggle READY before the task starts; the task owns the 100 ms blink
advance.

The registered tasks have distinct priorities (Section 1.5) except the two
terminal tasks, which both run at priority 8. The ready set therefore holds
at most the two terminal tasks at the same priority; the one that became
ready first runs first, and no time slicing exists: the ready order is FIFO.
[C]

While factory execution is active, the normal PA15 undervoltage supervisor is
masked completely from the atomic entry transition through the post-factory
recovery self-test; only the dedicated UV test step reads raw `POWER_LOW`
directly to check trigger and recovery without entering the undervoltage
state, and every upward fan output change still passes through `fan_control`'s
bottom-layer anti-inrush scheduler. Factory entry is one atomic
interrupt-masked and scheduler-critical transition that grants the exclusive
execute token, revalidates `Run`/`FaultFull`, and sets the factory flag and
normal UV mask together; an invalid state releases the token with the mask
never set, and a pending unconfirmed PA15 event is discarded when the mask
activates. After `yes` through `Summary` or a cancelable-step abort entering
`Exit`, and before recovery begins, temperature output is disabled with sensor
cycles stopped and normal fan-fault arbitration is suspended; only
`recorder::format()` itself publishing `StorageSevere` on `Failed` and the
executor's `FactoryTest` entries are published. Fans are off except during the
factory fan step. The `fan` task remains the only writer of the fan GPIOs.
Before the factory exit path, `Summary` emits the framed factory summary on
the control console only; the summary frame is complete before `Exit`. When
the factory run ends by summary pass/fail or Abort/Ctrl-C after `yes`, the
sequence restores build-default user parameters, clears runtime learned
values, re-enables temperature control and triggers the recovery self-test
while terminals remain in factory execution until that self-test completes;
during recovery temperature and sensor modules operate normally and may
publish their own entries, while the recovery self-test itself updates only
fan faults. After cleanup on a confirmed decline, a pre-change abort or
recovery `TestDone`, `FactoryFinished` is posted to both terminals and the
control terminal releases the execute token last. [C]

### 1.6 Module map

| Module | Responsibility | Depends on |
| --- | --- | --- |
| `platform` | Startup assembly, the native exception table in SRAM and `VTOR`, `.data`/`.bss`, FPU enable, the interrupt registration interface (`Irq`, `register_isr`) and the shared-vector dispatchers, the C-linkage power-on entry `platform::start`, the interrupt and idle stacks, `main` call; register definitions, the compile-time clock plan (`CLK`, `make_clocks`, `CPU_HZ`, wait-state table) and the switch in `platform::init` (fault enables, debug watchdog hold, HXTAL start with timeout, wait states, prescalers, PLL lock and switch), the normal `platform::reboot` and the abnormal `platform::reboot_abnormal` shared by the fault vectors and startup failures, reset-cause decoding including the retained fault marker, CPU fault trapping (Section 1.4.1) | linker script, `base` types |
| `clock` | SysTick at 1 ms and its vector stub that captures `EXC_RETURN`, the 64-bit tick counter behind `SteadyClock`, the TIMER14 microsecond time base at 1 MHz with its wrap counter, the tick-entry registration point and `clock::SteadyClock` itself (the `Duration = Milliseconds` and `TimePoint = TimePoint<Duration>` aliases and a coherent `now()` in every context); no task, no PendSV, no peripheral gates | platform, base |
| `gpio` | Pin-level helper library with no pins of its own and no `init`: port clock gate enable (`enable_port_clock`), mode, output latch, alternate-function selection, EXTI line configuration (mask, edge, pending clear) | platform |
| `timer` | PWM (TIMER0/1/15) and the glitch-free handover of its own five pins (latch low, compare 0, then alternate function); the F4 pulse counter on TIMER2 with its own alternate-function input pin | platform, gpio |
| `uart` | USART0/1 and DMA0: two `Port` services created by `console::Tty` through per-port weak handles and freed on the last release (the constructor enables, the destructor disables), pin and register setup, RX staging into the Tty-owned ring, TX DMA over a ring segment handle and completion reclaim; no task and no line or stream state | platform, gpio, base, schedule |
| `one_wire` | Bit-banged 1-wire master; two `Bus` services over the wait framework, created by `init` and fetched through `get_bus(Which)`; owns the free-running TIMER16 at 1 MHz; the `one_wire` task executes reset/presence, bit/byte and search requests and posts completion events | gpio, platform, base, schedule, watchdog |
| `sensors` | DS18B20 protocol: cycle sequencing, commands, CRC8, abort/abandon of an in-flight cycle, group consensus, the 30 s group filter, one-shot direct read for the factory step, and its own `SensorWarning`/`SensorSevere` publication and clearing; runs in the `temperature` task for normal cycles and in the `system_task` task for the factory direct read | one_wire, clock, error_status, log, base |
| `fan_control` | EN/PWM/FG channel driver with its own pin configuration (EN outputs and FG EXTI inputs), the four FG edge handlers (EXTI7/EXTI4/EXTI0/EXTI1) updating per-channel period statistics, F4 `TIMER2` counter sampling, freeze discard, per-fan speed loops, the bottom-layer anti-inrush scheduler for every upward PWM change, asynchronous `Tester`, global channel setters, the per-channel NoFg stop rule, the undervoltage hold/cut interface, runtime parameter copy with RAM-only learned floors, `load_parameters()` called by the system_task at startup, per-loop decision logging, and the channel cut at task retirement; direct test control bypasses the normal command start-floor clamp while keeping every upward step in the scheduler | gpio, timer, clock, error_status, log, base, schedule, watchdog |
| `temperature_control` | Temperature domain only: minimal synchronous interface (`init`, `load_parameters`, `set_parameters`, `get_parameters`, `get_status`, `enable`, `disable`), build defaults in `init()` and persisted-parameter loading in `load_parameters()` plus runtime copy with learned floors, sensor cycle start/abort/stop, 5 s adaptive outer loop with velocity-form PID and gain adaptation, thermal and sensor-severe `Full` protection, overheat latch, self-publication/clearing of `Overtemperature`, per-decision debug logging and the integer `TemperatureStatus` snapshot; outputs only the three global fan commands; no self-test, factory, console, system or status-source logic | sensors, one_wire, fan_control, recorder, error_status, clock, log, base, schedule, watchdog |
| `led` | LED pins, READY/FAULT automatic patterns, per-LED fixed test blink and the private 100 ms pattern task; module-static state, no heap, no exposed task entry | gpio, schedule, watchdog |
| `console` | Taskless two-console I/O: one `Tty` per UART owning its `uart::Port`, RX ring (drop-newest on full), committed TX ring (provisional 1152 B) plus pending whole-line workspace (provisional 1152 B), nonblocking `AsyncInputStream`/console `OutputStream` pair with whole-line `flush()` commit and `discard_line()`, byte echo with enable switch (printable unchanged, control bytes as `^X`, CRLF endings, no line editing), and line CRC-32 controls over the output stream; port segment handles are returned as release credentials. The executor reserves two static aligned storage slots sized for `Tty` and holding no object initially; after startup self-test the system_task constructs and initializes both `Tty` objects in those slots by placement new with the terminal tasks' registered watchers and releases both terminals only after both are initialized; port callbacks and ordinary stream calls then run in the corresponding terminal task, whose watcher owns the port; each terminal explicitly calls its constructed Tty's destructor once at normal shutdown; a `log` framing view writes one line workspace and commits whole lines to the shared ring from the logging caller's task under short priority-2 `BASEPRI` critical sections, while only the terminal task submits/reclaims port segments; no command parsing, line limits, Ctrl-C semantics, formatting, framing decisions or task | uart, base |
| `executor` | Three module-owned tasks: `system_task` (priority 7, initial startup, system/business and factory control), `terminal0` and `terminal1` (priority 8, one per console). Initial startup calls module `load_parameters()`, runs startup self-test, constructs/initializes both `console::Tty` objects by placement new into the executor's two static aligned slots using the parked terminal watchers, waits until both are initialized before releasing both terminal tasks; system state, global fault arbitration, self-test and factory sequencing (including the direct raw-input factory UV test and the framed summary handshake), parameter staging and update commands, command-class execute-token blocking arbitration, terminal slots/messages, `SystemStatus`/`FaultState` and its own `Undervoltage`/`FactoryTest` publication; reads `temperature_control::get_status()` on demand and never runs the temperature loop, supplies parameter values or proxies other modules' error entries. Terminal tasks: start parked before Tty release; after release, line assembly from `Tty` input, 96-byte input buffer and discard policy, Ctrl-C, CRLF and optional command-checksum validation, lexical parsing, semantic validation, every command and factory prompt answer execution, response/prompt/log formatting and framing (CRC via the Tty output stream, CRLF, CSV quoting, help, version, error text), framed factory summary emission on the control terminal, shared seven-field staging table, parameter update through the owning modules and the sole `recorder::update` and `recorder::format`, whole-line terminal output commits, self-test result stream, factory prompt routing, `test led`, `reboot` full-frame drain, read-query gathering from live modules and the shared staging table, `log` subscription over the Tty output; per-terminal request/message slots with nullary work ports, shared state in short critical sections; the terminal task owns its constructed `console::Tty` after release and explicitly calls its destructor once at normal shutdown, while `system_task` never destroys a Tty; all three task stacks belong to the module; integer system/command code plus whitelisted terminal formatting sources | temperature_control, sensors, fan_control, recorder, gpio, console, error_status, log, led, schedule, base, clock, watchdog |
| `recorder` | Normal undervoltage supervisor and task; `POWER_LOW` pin ownership before the startup gate (GPIOA port clock, PA15 floating input, `Irq::Exti15` handler and both-edge EXTI); record/block/cluster/superblock layout captured as a CMake geometry estimate with compile-time derived constants, write and recovery, the persisted seven-field user `Parameters` record with serialized complete-record writes, one immutable `SharedPtr` read snapshot (lazy first-access load) and superblock cache, executor-only validated `update` and `format`, superblock and snapshot invalidation after cluster activation or format, storage fault publication; runtime learned floors are never stored | flashrom, gpio, platform, error_status, log, base, schedule, watchdog |
| `flashrom` | FMC ownership (`BPEN`, lock), the zero-based `Reader`/`Writer` over the recorder region, synchronous page erase and word programming with error status | platform, base |
| `schedule` | Scheduler core: task registration and `start_tasks`, current task ID and registered-task queries for `watchdog`, task control blocks and stacks, ready selection, the exit service (`IWatched`), the normal reboot `schedule::reboot()` and task retirement, the idle task and its WFI loop with the shutdown return, tick entry, deadline-ordered sleeper list, `WaitPort` implementation and task sleep, stack painting and CPU usage statistics | platform, clock, base |
| `watchdog` | Taskless FWDGT supervision: one freshness slot per non-idle worker task, permanent failure latch, `init`/`start`/`feed`/`prereboot`; configures `/32` and reload `2499` without starting, starts before tasks with all slots stamped and an initial reload, checks all existing slot timestamps against a 1 s paused-`SteadyClock` window before refreshing the caller and reloading, progress feeds after each `flashrom::Writer` operation, and one-way PreReboot direct reload ignoring slots and latch; no task, stack, allocation or log token | platform, clock, schedule, base |
| `error_status` | Current active warning, protection and fault `base::LinkedList`, the fixed full-speed bit of every condition (with its query), the `errors` command body (fixed field tokens, fixed messages, ready-rendered rows) and the automatic FAULT LED update applied through the `led` interface: set and clear by the owning modules, move-only snapshot read-out; no GPIO access, history or persistence | led, schedule, base |
| `log` | Leveled live row forwarding: fixed transient entry and 512 B message workspace, `base::format_to` CSV row, registered `base::OutputStream` devices with RAII handles, nonblocking write and flush, level filtering; no row buffer, staging, cache or persistence | schedule, clock, base |
| `base` | The fixed-width type aliases (`U8`-`U64`, `S8`-`S64`, `UintPtr`, `IntPtr`, `Size`, `F32`, `F64`) and `Byte`, the freestanding equivalent of `std::byte` (a scoped enumeration over `unsigned char` with the standard bitwise and shift operators and `to_integer`; Section 1.2.1), the minimal freestanding chrono (`Duration`/`TimePoint` templates, the `Seconds`/`Milliseconds`/`Microseconds` aliases, exact `duration_cast`, wrapped-difference comparison), the async wait framework (`IWatched`/`Watcher`/`WaitPort`, `EventCallback` and `EventCallbackRegister`, including one-shot deadline watches), unified nonblocking `InputStream`/`OutputStream` and console-only `AsyncInputStream`/`AsyncOutputStream` interfaces, `LinearBuffer` and `RingBuffer` implementing the matching stream interfaces, containers including the non-intrusive `LinkedList<T>` and its detached `NodeHandle`, the text types (`StringView`, a non-owning `char` view with a string-literal constructor and text equality, and `String`, which owns text over a `LinearBuffer`), stream formatting (`format_to` over an `OutputStream`, inline `Formatter` specializations, the `to_text` hook that formats enumerations and a literal-only `FormatString` checked at compile time), allocator wrapper, smart pointers (`SharedPtr` with atomic counts, `WeakPtr` with atomic `lock` and control blocks kept alive by the weak handles, `EnableSharedFromThis` binding by `make_shared`, `UniquePtr` in the move-only array form with a fixed allocator deleter), the `base::sync` interrupt-mask primitives (`SpinLock`/`SpinLockGuard` over `PRIMASK` and `CriticalSection` over priority-2 `BASEPRI`), the `base::diagnostics::abort()` fatal caller-defect helper and RAM statistics, the `base::misc` helpers (`Flags`/`DECLARE_FLAGS`, the tri-state `Result<T, E>` and the STL-like `Optional<T>`), utility code, the freestanding type-trait subset that classifies template arguments, and the freestanding C runtime helpers | 3rdparty/tinyalloc |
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
`init` — enables the port clock with `gpio::enable_port_clock`, then the pin
mode, output latch, alternate function and EXTI line — and `gpio` provides
the helpers without owning a pin or running an `init` of its own. The output
latch is written to its safe level before the pin becomes an output, and no
module writes EN low before its PWM channel holds the intended duty
(Section 2.2). [C]

The existing placeholder directories `shedule` and `start` should be
renamed to `schedule` and merged into `platform` before implementation. [P]

Header and source layout: [C]

- `firmware/include/<module>/*.h` contains public declarations: types,
  constants and function prototypes. It does not contain ordinary function
  bodies.
- `firmware/include/<module>/*.hpp` contains the inline, `constexpr` and
  template implementations of the matching public header; the `.h` includes
  it at its end so every consumer sees those definitions.
- `firmware/source/<module>/*.cpp` contains out-of-line implementations.
- Startup and low-level assembly lives in `.S` files under `source/platform`
  and the relevant low-level module.
- `firmware/source/main.cpp` is the power-on orchestration. It belongs to no
  module: it calls the module initializers in the order of Section 1.7, walks
  `.init_array` for the global constructors after all module `init` calls and
  before any thread starts, calls `watchdog::start()` with interrupts masked
  and then `schedule::start_tasks()`, enters `schedule::idle_task()` and, when
  a normal shutdown returns from it with interrupts masked, calls
  `watchdog::prereboot()`, walks `.fini_array` in reverse order, calls
  `watchdog::feed()` once immediately before `platform::reboot()`.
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
and port gates it needs in its `init`, calling `gpio::enable_port_clock()`
for each port of its own pins: `timer` TIMER0/1/15 and TIMER2 plus its ports,
`one_wire` TIMER16 and its port, `uart` the USART and DMA gates plus its
ports, `led` its port, `fan_control` the ports of its EN and FG pins,
`recorder` the PA15 port; a port gate shared by several modules is enabled by
each of them. The FMC needs no software gate:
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
3. `main` runs the early sequence. `platform::init()` enables the configurable fault handlers and
   sets `DBG_CTL0.FWDGT_HOLD` so the watchdog freezes when a debugger halts
   the core (Section 1.4.1). It then starts HXTAL and takes the abnormal
   reboot when it does not stabilize within 20 ms (`BKPT` halt with a
   debugger attached, `SYSRESETREQ` otherwise), writes
   the flash wait-state table when the plan needs one, writes the AHB/APB
   prescalers while the core still runs from the reset IRC8M, programs and
   enables the PLL and waits for PLL lock, then switches the core to PLL at
   84 MHz and waits for the switch (Section 2.1). The clock plan is compile
   time and no peripheral gate is opened. Then `clock::init()` programs SysTick from `CPU_HZ` and starts the
   1 ms tick. Then `schedule::init()` registers the tick entry and makes the
   boot context the idle task; no ready task exists yet, and between
   `clock::init()` and this registration the ISR counts only. Then
   `log::init()` reserves the fixed log workspace `base::LinearBuffer`s once
   (Section 2.17), so no later log call allocates; this is the first
   allocation and therefore lazily initializes the heap arena. Many modules
   need scheduling for their blocking waits, so the rest of the boot sequence
   runs from this point with the scheduler up, in the same context and on the
   same stack. [C]
4. No central pin initialization: each module enables the port clock through
   `gpio::enable_port_clock()` and opens its own pins in its `init`, writing
   the output latch to its safe level (EN high, PWM low, LED high) before the
   pin becomes an output. The fans stay unpowered through their EN pull-ups
   until the self-test commands them, and no module writes EN low before the
   PWM channel holds the intended duty (Section 2.2). [C]
5. Initialize the LEDs with `led::init()`. Both latches are written high
   before the pins become outputs; READY's automatic pattern becomes `Blink`
   and its first half-cycle starts on, while FAULT is off.
6. Initialize the recorder input before the gate. `flashrom::init(...)`
   configures the region and registers no interrupt (Section 2.12).
   `recorder::init()` enables the GPIOA port clock, configures `POWER_LOW`
   (PA15) as a floating input, registers its handler on
   `platform::Irq::Exti15`, arms the PA15 both-edge EXTI line, clears the
   read snapshot and superblock cache and registers its task without
   touching flash. The startup gate is polled from the boot sequence: it
   waits in 1 ms `schedule::sleep_for` steps and keeps toggling READY through
   `led::set(Id::Ready, Pattern::On)` and
   `led::set(Id::Ready, Pattern::Off)` every 500 ms because the private LED
   task has not started yet; any low level of `POWER_LOW` restarts the gate
   and the toggle cycle. When the gate passes, the boot sequence restores the
   automatic pattern with `led::set(Id::Ready, Pattern::Blink)`. The
   `recorder` supervisor owns the gate once the recorder task runs. The time
   base has run since step 3. [P]
7. Startup gate: treat the board as undervoltage until `POWER_LOW` has been
   continuously high for the gate period. The cold power-on gate is
   `T_charge = 100 ms` [C], longer than eight worst-case `R4`/`C4` time
   constants (12.1 ms with `R4` 10 Ω ±1% and `C4` 1000 µF ±20%; nominal 10 ms);
   `C5` 100 µF sits directly on the `U2` input after `D3` and charges
   immediately. The undervoltage-recovery gate is
   `T_recover = T_charge + 500 ms`, about 600 ms [C]. If it is low, keep all
   fans off and keep READY blinking. This is a blocking startup step: do not
   initialize the remaining peripherals beyond step 6 or start the self-test
   before it passes.
8. Initialize the timers, UARTs and 1-wire buses, then all remaining module
   `init` functions. Each driver registers its interrupt handler through
   `platform::register_isr` in its `init`; the first registration of a
   shared EXTI vector installs the platform dispatcher. Each
   parameter-owning module's `init()` installs its own build defaults (and
   zero/false runtime learned tail) without flash access; module `init` code
   does not depend on dynamically constructed globals. The `console` module
   registers no task; `executor::init()` clears its shared state and registers
   `system_task`, `terminal0` and `terminal1`. Call `watchdog::init()` to
   clear the watchdog state and program FWDGT for prescaler `/32` and reload
   `2499` without starting the counter. Terminal tasks start parked in step
   10 and have no `Tty` yet; the command service remains disabled until step
   12, and input received before release is discarded with no response.
9. Walk `.init_array` to run the global constructors after every module
   `init()` and before any worker thread starts; the table can hold global
   objects such as smart pointers. Constructors may use initialized drivers
   and scheduler-core services but must not start tasks or wait on
   task-serviced modules. `temperature_control::init()` has started disabled
   and creates no sensor cycle until the executor enables it after startup
   completes.
10. Hold a `base::sync::SpinLock` (masks `PRIMASK`), call
    `watchdog::start()`, then call `schedule::start_tasks()`. `start()` stamps every non-idle registered
    worker task slot with the current `SteadyClock` time and writes `0xCCCC`
    followed immediately by `0xAAAA` to FWDGT, so the first interval uses the
    configured reload rather than the reset default. `start_tasks()` then
    paints the stacks of the registered tasks, marks the whole set ready and
    pends the first switch. Unmask; the pending PendSV is taken immediately,
    so no interrupt can observe or preempt a partially started task set.
    `main` then enters `schedule::idle_task()`, the WFI loop. It returns
    only after a normal shutdown has retired every task (the shutdown
    paragraph below). Until this step a pended switch selected the idle
    task itself and changed nothing. Both terminal tasks enter their parked
    state here, register their watchers with the executor and wait for the
    system_task's release, which occurs only after both Tty objects are
    initialized; they do not open ports, accept commands or touch either Tty
    slot before both are initialized.
11. The `system_task` task's initial startup first loads the persisted module
    data by calling `fan_control::load_parameters()` and
    `temperature_control::load_parameters()`. The first call performs the
    recorder's first access: it scans the clusters and loads the superblock
    and record caches (Section 2.13.6) under the armed watchdog. When no valid
    record exists `recorder::load()` returns an empty pointer and each module
    keeps its own build defaults without seeding the recorder; the executor
    supplies no parameter values and pushes no boot defaults, `set_parameters`
    or `recorder::update`. Runtime learned floors stay zero/false. This is not
    a flash write or recorder update; a clean empty region raises no storage
    fault and a damaged region publishes the storage fault defined in
    Section 2.13.6. After the module data load, the system_task starts the
    automatic power-on test by calling `Tester::test_all()`; all fans are off
    at that point. The test follows the sequential procedure in Section 2.8.
    No console exists yet, the command service stays unavailable while it
    runs, and READY stays `Blink` until `TestDone`. Temperature output stays
    disabled with no sensor cycles for the whole startup and power-on
    self-test; `temperature_control` is enabled only after startup completes.
    FWDGT was already armed by `watchdog::start()` in step 10, so the
    watchdog covers the flash load and self-test, and every worker task feeds
    it after each timed wait.
12. When the `TestDone` event arrives, complete startup: call
    `temperature_control::enable()` so temperature control starts a fresh
    cycle and loop, set READY to `On` with `led::set(Id::Ready, Pattern::On)`,
    mark a pass or warning as ready, and on a severe result whose full-speed
    bit is set enter `FaultFull` with the fans at `Full` and FAULT solid; a
    severe storage fault whose full-speed bit is clear keeps the normal fan
    command and only lights FAULT solid. Seed the executor's seven-field
    staging table from the active module values (`fan_control` for `name`,
    `nominal_rpm` and `max_rpm`, `temperature_control` for
    `min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`) so
    every staged value starts equal to the active value, with no flash access
    and no recorder write. The executor's two static storage slots, aligned
    and sized for `console::Tty`, still hold no constructed object. Using the
    watchers registered by `terminal0` and `terminal1` in step 10, the
    system_task constructs both `console::Tty` objects in those slots by
    placement new and initializes both, one per UART; each `Tty` constructor
    creates and enables its `uart::Port`. Both terminal tasks remain parked
    and continue only after the system_task has initialized both Ttys; only
    then does it set the startup release flag and release both terminal
    tasks, and each terminal takes ownership through the pointer to its
    constructed slot. Each terminal task then drains and discards any RX
    bytes buffered before release with no response, enables the executor
    command service on its console, and from that point is the sole owner,
    dispatcher, port submitter/reclaimer and eventual destroyer of its `Tty`.
    Commands are accepted only after this release; before it there is no
    console response and neither terminal opens a port or touches either Tty
    slot. From this point READY stays solid in every run-time state,
    including faults; console `test fan` tests do not change it, while
    factory `Exit` recovery blinks READY until its `TestDone` (Section 2.15).
13. If undervoltage occurs at any point after startup release, the PA15 path
    cuts the fans immediately and the recorder task calls `fan_control`'s
    undervoltage hold first; the system_task then aborts the current operation
    and calls `temperature_control::disable()`, which interrupts and abandons
    any in-flight sensor cycle and stops starting cycles until the next
    `enable()`. Both LED test blinks are cleared with `led::disable_test`,
    READY becomes `Blink`, and the system returns to the gate state after
    release. READY stays blinking through the release wait and recovery
    self-test, returning to `On` only when that self-test completes. The
    `T_recover` = 600 ms release wait satisfies the gate; do not wait twice. After the gate, the system_task
    first calls `temperature_control::enable()` (fresh `Off`, whose first
    evaluation with no completed post-enable reading selects `Full` and then
    the normal loop after a new valid cycle) and then reruns the automatic
    self-test. Do not resume the previous speed, sensor cycle or interrupted
    self-test.

After step 10 the boot orchestration is complete. The boot context has been
the idle task since step 3; the switch pended in step 10 lets the ready tasks
enter, and when idle is selected again the boot context resumes only to drop
into the idle loop (`WFI`, Section 1.3). `main` returns only through a
normal shutdown and never on its own.

A normal shutdown is provided by the scheduler; the `reboot` command is its
only software trigger, and the issuing terminal task enters it only after
its console `Tty` output stream has sent the complete `OK` frame including its
terminating blank line and `tx_idle()` confirms the wire is idle
(Section 2.19). `schedule::reboot()` sets the
shutdown state, posts
the exit service — a scheduler-owned `IWatched` that every task watches —
and wakes every sleeper with an immediate expiry, so no task waits out its
delay. It returns to its caller, and the calling task, like every other
task, acts on the shutdown at its next wait or loop check and returns from
its entry. A provider task does not retire while a consumer still holds an
interface pointer; it drops its own pointers and waits until every
interface object it created has been destroyed. The last release destroys
the object and its destructor posts the provider's `Released` event
(Section 1.5). `fan_control` cuts the fans at that point — after the
`system_task` task has returned and dropped its `Tester` pointer — by driving
the five EN latches high and the PWM latches low; the destroyed `Tester` is
the only route into the service, so no call can race the cut. The
`temperature` task drops its `one_wire::Bus` copies and destroys its
`TemperatureReader` objects when it exits, cancelling any in-flight bus
operation before releasing them; the `system_task` task holds its factory
bus copies until its entry exits and releases its temporary direct-sensor
`TemperatureReader` objects after each factory sensor step. Sensor output
stops before the fan cut. Each
terminal task cancels its console log stream, releases its `log` device
handle while its `console::Tty` output is still alive, then explicitly calls
the destructor of its constructed `Tty` exactly once; the destructor
unregisters its watcher handles before releasing the port and ring buffers,
the static storage is not freed, and the task returns. The `system_task`
never destroys a Tty and no destructor runs for an unconstructed slot or on
abnormal reset; the console module has no task and nothing to retire, and the
shared executor state is discarded on reset.
`schedule` retires each task
as it exits; every monitored worker task calls one final normal
`watchdog::feed()` immediately before returning from its entry while its task
identity is still valid, and any timed waits while retiring also feed on
return. When the last registered task has been retired, the idle loop masks
interrupts (`PRIMASK`) and returns from `schedule::idle_task()`. `main` then
calls `watchdog::prereboot()`, which one-way enters PreReboot and directly
reloads FWDGT while ignoring slots and the failure latch, walks `.fini_array`
in reverse order (the global destructors), calls `watchdog::feed()` once more
immediately before `platform::reboot()` (in PreReboot `feed()` is a direct
hardware reload), and `platform::reboot()` performs the terminal register
work: every output latch high, every port back to its power-on configuration,
`AIRCR.SYSRESETREQ`. The watchdog remains armed throughout: a task that never
exits prevents the idle return, and remaining Running supervision either
observes the stale slot on a later feed and latches failure with the reload
withheld or the hardware expires because no reload is issued; both reset as
`watchdog`, while a hang in `main` or a destructor after the final reload
times out unless another PreReboot `feed()` occurred.
A normal reset reports reset cause `software`; a watchdog timeout reports
`watchdog`. A failure latch already set during shutdown is ignored by
`prereboot()`, so that path can still end as a normal `software` reset with
no diagnostic record. In every reset the fan enables return to their
high-impedance power-on state and the fans stop.

### 1.8 Fault model and priority

| Priority | Condition | Fan command | READY | FAULT | Recovery |
| --- | --- | --- | --- | --- | --- |
| 1 | Undervoltage | `Off` (hardware path) | Blink | Shows other faults; off if none | `POWER_LOW` high for about 600 ms, then self-test |
| 2 | Factory test active (`test factory`) | Direct test control drives test steps through the bottom-layer scheduler while bypassing the normal command start-floor clamp and `running_floor`; fans off otherwise | `On` during confirmation and factory steps; `Blink` during `Exit` recovery until `TestDone`, then `On` | Follows active entries: `Off` during steps unless failed-format `StorageSevere` or published `FactoryTest`; solid for summary/abort `FactoryTest` or active severe entries; after recovery off only with no retained `FactoryTest`, `StorageSevere` or recovery-time fault | Atomic entry grants the token, revalidates `Run`/`FaultFull`, sets the factory flag and masks the normal UV supervisor in one interrupt-masked/scheduler-critical transition, discards any pending unconfirmed PA15 event, and releases the token with mask clear on invalid state; a confirmed decline or pre-change `abort`/Ctrl-C cleans up (clear prompt/factory flag/UV mask with a fresh 1 ms PA15 resample, restore sessions/service), posts `FactoryFinished` to both terminals, and the control terminal holds the command/token until it processes that completion and releases the guard last; summary pass/fail or `abort`/Ctrl-C after `yes` through `Sensor` restores build-default user parameters, clears runtime learned values, re-enables temperature and triggers the recovery self-test (skipping the summary before `Summary`); during recovery temperature/sensors operate normally and may publish entries while the recovery self-test itself updates only fan faults, retained `FactoryTest`/`StorageSevere` are preserved, and UV stays masked; at `Summary` the `system_task` fills the fixed snapshot, publishes failed `FactoryTest` entries (at most 12, plus the separate `StorageSevere` already published by `recorder::format()` itself on format failure, for at most 13 entries / 416 B at `Summary`) and the control terminal alone emits the complete framed summary block of Section 2.3.2 before `Exit`; `Summary` and recovery are non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored) with normal commands/`reboot` `FAILED,E_BUSY`; after recovery `TestDone` the same cleanup posts `FactoryFinished` to both terminals and the token guard releases last; the normal UV supervisor is masked completely from atomic entry through recovery while the UV test step reads raw `POWER_LOW` without entering UV state |
| 3 | Severe non-fan fault: sensor group damaged | `Full` | Solid | Solid | Sensor: next valid complete read |
| 4 | Overtemperature | `Full` | Solid | Off; only other faults show | Temperature falls below `overheat_temp - 2 degC` |
| 5 | Self-test running | Tested channel detached from speed control with its fan fault cleared; the other four keep normal command and global `Full` | Blink until `TestDone` during a power-on or recovery self-test; solid during a console `test fan` after startup | Existing non-fan fault pattern | Test completes, is canceled or aborts; completed rows stay committed |
| 6 | Fan-related severe fault: any severe `NoFg`, under-speed below 70% of the target (nominal in `Full`), full-speed test outside 100-20000 RPM, or self-test severe | A severe `NoFg` channel is stopped (`Off`, EN high, PWM 0) and cannot be re-driven; every other channel goes to `Full`. Other severe fan faults force `Full` on all five channels | Solid | Solid | Completed self-test result replaces the channel's fault; `test fan N` affects one channel, `test fan all`, recovery and the power-on test apply the same rule to each channel; a canceled test restores the pre-test fault |
| 7 | Normal temperature command | `Off` or `Percent(p)` | Solid | Warning blink if a warning exists | Warning clears on the next consistent read or successful test |

Fault details:

- A warning does not stop normal control. It only blinks FAULT. Each
  channel's fan fault keeps its exact reason in `FaultState.fan[i]`: no FG,
  under-speed, early aging, replacement, unstable speed or full-speed RPM
  outside 100-20000 RPM.
- Every condition has a fixed full-speed bit defined in Section 2.18; it is
  a property of the condition type, not a runtime setting. A severe fault
  whose bit is set overrides a normal `Off` or `Percent` command with `Full`.
  Severe storage faults (`StorageSevere`) and `FactoryTest` have the bit
  clear: a storage problem is reported through FAULT and `errors` but never
  forces full speed, so temperature control keeps running normally unless
  another full-speed condition is active. `sensors` publishes and clears its
  group conditions (`SensorWarning`/`SensorSevere`) at the completed cycle,
  and `temperature_control` publishes and clears `Overtemperature` at the
  latch transition. `temperature_control` also issues `Full` directly for a
  severe sensor group or overtemperature; the `system_task` task reads
  `temperature_control::get_status()` on demand for `SystemStatus`/`FaultState`
  and test abort, without publishing either condition on the owner's behalf.
  This keeps thermal protection immediate and leaves each module's error entry
  with its owner.
- A severe `NoFg` on any channel immediately forces that channel to `Off`
  (EN high, PWM 0) and keeps it stopped; no global `Full`, sensor severe,
  overheat or other fan-fault arbitration can re-drive it. All other,
  non-`NoFg` channels are forced to `Full` through the bottom-layer
  anti-inrush scheduler. With several `NoFg` channels all of them stay
  stopped and the rest go `Full`; if all five have `NoFg`, all five stay
  stopped. A severe `NoFg` remains a severe fault with FAULT solid and
  recovers only through a completed `test fan` or a restarted self-test, whose
  completion clears it or replaces it with the new result.
- Undervoltage overrides a fault-induced `Full` with `Off` through the
  immediate cut and the `fan_control` undervoltage hold; the hold cannot be
  overridden by temperature or self-test commands.
- Fault state is retained while the cause is present. It clears only by the
  recovery rule above.
- A channel under test is detached from speed-control logic and its fan fault
  is cleared at test start; the other four channels keep normal temperature
  control and global `Full` arbitration. A completed result adjusts control
  parameters and determines the channel's new fault. Overtemperature and a
  severe sensor fault (full-speed bit set) abort the test with a canceled row
  for the fan in progress; completed rows stay committed and only they update
  fan faults.
  Canceling or aborting restores the in-progress channel's saved command and
  pre-test fault state. [C]
- A channel with no valid FG detection data has no fan fault by itself; a
  speed request is materialized as `Full` with status `DefaultFull` until the
  next setter call (Section 2.7.1).
- Overtemperature forces `Full` but does not light FAULT by itself; it is a
  protection condition, not a fault indication. [C]
- The automatic FAULT indication follows `error_status`: after each `set`,
  `clear` or `clear_all` (an absent `clear` excepted), `error_status`
  recomputes solid for any severe entry, blink for at least one warning with
  no severe entry, and off otherwise, then calls
  `led::set(led::Id::Fault, pattern)` to apply it.
  Protection entries (`undervoltage`, `overtemperature`) do not contribute, so
  undervoltage shows any other active fault and overtemperature leaves the
  pattern unchanged. An absent `clear` performs no call.
  `led` owns the pins, the 100 ms pattern task, per-LED test blinks and the
  factory LED test; `error_status` does not manage tests and never touches
  GPIO. The list change and the `led` call run in the same priority-2
  `BASEPRI` critical section (Section 2.18). [C]
A factory test is not a fault while it runs. Factory entry is one atomic
interrupt-masked and scheduler-critical transition that grants the exclusive
execute token, revalidates `Run`/`FaultFull`, and sets the factory flag plus
the normal UV mask together, so neither the priority-0 PA15 ISR nor the
priority-2 recorder task can interleave between revalidation and masking; an
invalid state releases the token with the mask never set (`FAILED,E_STATE`),
and a pending unconfirmed PA15 event is discarded once the mask activates
while a confirmed undervoltage state fails revalidation. The normal UV
supervisor is masked completely from token acquisition through recovery,
including the PA15 EXTI/ISR hardware cut, flag/event, hold, gate, abort and
`Undervoltage` entry; only the dedicated UV test step reads raw `POWER_LOW`
directly and never enters this path. After confirmation `yes` and through
`Summary` or an abort entering `Exit`, before recovery begins, it disables
temperature command output with sensor cycles stopped and abandoned, suspends
normal fan-fault arbitration, and clears all `error_status` entries including
retained `FactoryTest` entries. Direct test control bypasses the normal
command start-floor clamp and `running_floor` so the fan step starts at the
100% build-default floor, while every upward PWM change still passes through
the bottom-layer anti-inrush scheduler. A confirmed decline (confirm `no`, or
`abort`/Ctrl-C before `yes`) or a pre-change abort changes no hardware,
parameters, defaults, learned values or recovery, preserves the staging table
and all prior `error_status` entries, publishes no summary or factory error,
cleans up by clearing the prompt, factory flag and normal UV mask with a fresh
normal 1 ms PA15 debounce resample, restores both terminal sessions and normal
service, and posts `FactoryFinished{}` to both terminals; the control terminal
keeps `test factory` active and holds its RAII token guard until it processes
that completion and releases the guard last. After `yes`, `abort`/Ctrl-C
during a cancelable step through `Sensor` skips `Summary` and enters the
common exit path, as does summary pass/fail. The exit path restores
build-default seven user parameters, clears runtime learned values, re-enables
temperature control and triggers the recovery self-test while undervoltage
remains masked and terminals stay in factory execution until recovery
`TestDone`; temperature and sensor modules operate normally during recovery
and may publish `SensorWarning`, `SensorSevere` or `Overtemperature`, while
the recovery self-test itself updates only fan faults, not learned values or
the recorder, and retained `FactoryTest` entries and `StorageSevere` are
preserved. `Summary` and recovery are non-cancelable (`abort`
`FAILED,E_STATE`, Ctrl-C ignored), the framed summary is emitted only on the
control terminal before `Exit` (a confirmed decline or an abort after `yes` before `Summary` skips it), and
failed or canceled runs publish severe `FactoryTest` entries (mapped per
failed step, at most 12 plus the separate `StorageSevere` published by
`recorder::format()` itself on a failed format, for at most 13 entries /
416 B at `Summary`)
retained until the next confirmed factory run (`yes`) clears all entries or
reset. Direct factory steps and Summary use READY `On`; the `system_task`
keeps READY `Blink` during `Exit` recovery until `TestDone`,
then `On`; FAULT follows active entries, so it is off during steps unless
failed-format `StorageSevere` or summary/abort `FactoryTest` entries are
active, and after recovery a passing summary with no recovery-time fault
entries ends off. Factory suppression after `yes` and before `Exit` is
per-module and needs no central `error_status` gate: `sensors` and
`temperature_control` publish nothing because temperature is disabled and
cycles are stopped, `fan_control` suspends normal fan-fault arbitration, and
the normal undervoltage supervisor is masked from atomic entry through
recovery (the UV step's raw input check only yields a `FactoryTest` `Power`
result). Only `recorder::format()` itself publishing `StorageSevere` before
returning `Failed` (Section 2.13.9) and the executor's `FactoryTest` entries
are published. After recovery `TestDone`, cleanup clears the prompt, factory
flag and UV mask with a fresh 1 ms PA15 resample, restores both sessions and
normal service, and posts `FactoryFinished{}` to both terminals; the control
terminal processes it and releases the token guard last. [C]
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
| APB2 | 42 MHz maximum |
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
inline constexpr Clocks   CLK = make_clocks(HXTAL_HZ, CPU_TARGET_HZ);
inline constexpr U32 CPU_HZ = CLK.cpu_hz;
inline constexpr U32 FMC_WAIT_STATES = flash_wait_states(CPU_HZ);

// each module derives its own values from the plan, in its own header
inline constexpr U32 SYSTICK_RELOAD = CPU_HZ / SYSTICK_HZ - 1;         // clock
inline constexpr U32 PWM_ARR        = CLK.timer0_hz / PWM_HZ - 1;      // timer
inline constexpr U32 TIMER14_PSC    = CLK.timer14_hz / TIME_US_HZ - 1; // clock
inline constexpr U32 TIMER16_PSC    = CLK.timer16_hz / WIRE_HZ - 1;    // 1-wire

static_assert(CLK.cpu_hz == CPU_TARGET_HZ);
static_assert(CLK.apb1_hz <= 42'000'000);
static_assert(CLK.apb2_hz <= 42'000'000);
static_assert(CPU_HZ % SYSTICK_HZ == 0);
static_assert(CLK.timer0_hz % PWM_HZ == 0);
static_assert(CLK.timer14_hz % TIME_US_HZ == 0);
static_assert(CLK.timer16_hz % WIRE_HZ == 0);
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
`platform::CLK` in its own header, so `clock` holds no frequency table. No
wait-state, divider or reload literal appears at the point of use. To switch
safely, `platform::init()` writes the AHB/APB prescalers while the core still
runs from the reset IRC8M, programs and enables the PLL and waits for lock,
then switches the core clock to the PLL and waits for the switch.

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

Every module opens the pins of its own function in its `init` (Section 1.7):
it enables the port clock with `gpio::enable_port_clock()` before touching any
pin of that port; `gpio` is a helper library, not a pin owner. Two rules make
the pin states safe:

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
 * @brief One MCU pin.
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

void enable_port_clock(GPIOPin pin) noexcept;
void configure_pin(GPIOPin pin, PinConfig config) noexcept;
void configure_pin_exti(GPIOPin pin, Trigger trigger) noexcept;
void write_pin(GPIOPin pin, bool level) noexcept;
void toggle_pin(GPIOPin pin) noexcept;
bool read_pin(GPIOPin pin) noexcept;

}
```

`PinConfig` carries the mode, the driver type used by output and alternate
modes, the pull and the AF number used by `Mode::Alternate`.
`enable_port_clock` sets the `RCU_AHBEN` gate selected by the pin's port code
and is idempotent, so modules sharing a port each call it in their own `init`.
`configure_pin` writes those attributes of one pin and fixes the output speed
at the lowest setting, 2 MHz: the 25 kHz PWM outputs have a 40 us period, one
115200 baud UART bit lasts 8.7 us, the 1-wire slots are about 1 us wide with
their rising edges set by the 4.7 k pull-ups, the EN and LED outputs are
static, and the datasheet gives 44 ns rise and fall at 30 pF for this
setting, so no signal needs the 10 MHz or 50 MHz setting or the over-50 MHz
mode with I/O compensation. It never touches the output latch or the port
clock gate, so the caller enables the port with `enable_port_clock()` and
keeps the latch-before-mode rule above. `configure_pin_exti`
configures one pin's EXTI line: source selection, edge trigger, pending clear
and unmask; it enables the SYSCFG clock itself, the `RCU_APB2EN.CFGCMPEN`
system-configuration and comparator gate (idempotent, so every EXTI
user may call it), the pin must already be an input with its port clock
enabled, and the call must run after `platform::register_isr` (Section 1.4),
so an unregistered second-level slot never receives an edge. `write_pin` and
`toggle_pin` are single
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
- PA15: floating input with EXTI on both edges, configured by
  `recorder::init()` before the startup gate with `enable_port_clock()`,
  `configure_pin()`, `platform::register_isr()` and `configure_pin_exti()`
  (Section 2.11); the factory UV test also reads its level directly without
  using EXTI.
- 1-wire pins: open-drain outputs with the external 4.7 k pull-ups.

### 2.3 UART console

#### 2.3.1 Physical layer, Tty and streams

- Two identical consoles: USART0 on PA9/PA10 and USART1 on PA2/PA3.
- 115200 8N1, no flow control. [C]
- The low-level `uart` service has no task and exposes one `Port` per
  console through a weak handle. `init` configures both USARTs and their DMA
  channels but enables neither port; the getters create a port on demand
  while none is alive. `console::Tty` is the port's only owner and creator.
  The executor reserves two module-static storage slots, each aligned and
  sized for `console::Tty`, with no constructed object initially. The
  system_task constructs and initializes both `Tty` objects by placement new
  in those slots at startup step 12 after the power-on self-test, each with
  its `uart::Which` and the watcher registered by the matching parked terminal
  task; the `Tty` constructor creates and enables the port, and its destructor
  disables it. Both parked terminal tasks wait until the system_task reports
  that both Ttys are initialized; only then does the system_task release them,
  and each terminal takes ownership through the pointer to its constructed
  slot. Before both Ttys are initialized neither terminal opens a port,
  accepts commands or touches either slot, so the port is live exactly while
  its Tty is alive and commands are available only after the handoff. [C]
- `console::Tty` is the taskless owner of all I/O resources of one console:
  its `uart::Port`, RX ring, committed TX ring, pending whole-line workspace,
  nonblocking input and output stream objects, echo state, line CRC state and
  port watch handles.
  `Tty` constructor registers the port's `RxData` and `TxDone` callbacks on
  the watcher passed in and forwards readiness to its streams; that watcher
  belongs to the terminal task, so Tty callbacks and ordinary stream calls
  run in that task's context. During an active `log` command the framing view
  over `output()` may write from the logging caller's task under the log
  critical section; ring and CRC updates shared with the terminal callback
  use short priority-2 `BASEPRI` critical sections, and only the owning terminal task
  submits or reclaims port segments, so the terminal task is the sole
  submitter and reclaimer of its port after the handoff. `Tty` destructor
  unregisters its `WatchHandle`s before releasing the port and ring buffers;
  during normal shutdown the owning terminal task explicitly calls the
  destructor of its constructed Tty exactly once after releasing its `log`
  handle. The static storage is not freed, the system_task never destroys a
  Tty, no destructor runs for an unconstructed slot, and abnormal reset runs
  none. `console` never has its own task or timer. [C]

```cpp
namespace uart
{

/**
 * @brief Events posted by one port.
 */
enum class Event : U16
{
    RxData, ///< The Tty RX ring holds new bytes.
    TxDone, ///< The wire is idle; a sent segment is ready to reclaim.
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
 * @brief Move-only handle for one contiguous TX ring segment.
 *
 * @note Tty reserves the range in its TX ring and passes the handle to the
 * port; the port returns it unchanged through `take_sent()` as the release
 * credential, and Tty frees that range only after the wire is idle.
 */
class TxSegment
{
public:
    TxSegment() noexcept;
    TxSegment(const TxSegment&) = delete;
    TxSegment& operator=(const TxSegment&) = delete;
    TxSegment(TxSegment&& other) noexcept;
    TxSegment& operator=(TxSegment&& other) noexcept;
    ~TxSegment() noexcept;

    Byte* data() const noexcept;
    U32 size() const noexcept;
    explicit operator bool() const noexcept;
};

/**
 * @brief Low-level service of one console port.
 */
class Port : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the port and enables it.
     *
     * Programs the RX DMA channel from the staging buffer into `rx_ring` and
     * enables the USART.
     *
     * @param[in] which Console served by this port.
     * @param[in, out] rx_ring Tty-owned ring receiving copied RX bytes.
     */
    Port(Which which, base::RingBuffer& rx_ring) noexcept;
    ~Port() noexcept;

    /**
     * @brief Starts one TX ring segment on the wire.
     *
     * @note One segment at a time; no queue. The port owns the handle until
     * `take_sent()` returns it. A segment still waiting in the sent slot is
     * returned through `take_sent()` and overwritten only after that.
     *
     * @param[in] segment Contiguous ring range to transmit; 1 to 65535 bytes.
     *
     * @return False when a segment is in flight; the handle is not moved then.
     */
    bool send(TxSegment&& segment) noexcept;
    /**
     * @brief Reclaims the completed segment handle.
     *
     * @note Called from the `TxDone` callback.
     *
     * @return The completed handle, or an empty one when none waits.
     */
    TxSegment take_sent() noexcept;
    /**
     * @brief Reports the transmitter state.
     *
     * @return True when no segment is in flight and the wire is idle.
     */
    bool tx_idle() const noexcept;
};

base::SharedPtr<Port> usart0() noexcept;
base::SharedPtr<Port> usart1() noexcept;
void init() noexcept;

} // namespace uart

namespace console
{

class Tty
{
public:
    Tty(uart::Which which, base::Watcher& watcher) noexcept;
    ~Tty() noexcept;

    base::AsyncInputStream&  input() noexcept;
    OutputStream&            output() noexcept;
    bool echo_enabled() const noexcept;
    void set_echo_enabled(bool enabled) noexcept;
};

} // namespace console
```

- Port lifetime follows the existing weak-handle rule: the `uart` module
  keeps no raw pointer and stores one empty weak handle per port; the Tty
  owns the strong copy. Getters run in task context only and replace a weak
  handle under a short interrupt mask. Interrupt handlers lock their weak
  handle on every event; a failed lock clears pending flags and drops the
  event, and the handler's temporary copy can never be the last reference.
  The destructor runs in the task that releases the last copy with interrupts
  masked, disables both DMA channels and the USART transfers and clears the
  pending flags; member destruction frees the staging buffer and any handle
  still held. [C]
- `uart::Port` is register-level transport only. It has no line buffer, no
  stream and no scan/receive method. RX: DMA0 writes the port's 32 B staging
  buffer in circular mode; the DMA wrap and USART IDLE interrupts copy the
  new bytes into the Tty-owned `base::RingBuffer` and post `RxData`, with
  watcher coalescing removing duplicates. When that ring is full, newly
  arriving bytes are dropped; there is no overwrite and no extra error flag.
  `IDLEC` and `TCC` are cleared through `USART_INTC`, so the CPU never reads
  `RDATA` and cannot steal a byte from the DMA. [C]
- TX: `Tty` reserves a contiguous segment in its TX ring, fills it, and
  passes a `TxSegment` handle to `send`. The port owns the handle while a
  DMA run sends that segment on its TX channel, whose interrupt stays
  disabled; `send` clears the channel's transfer-complete flag and `TCC`,
  programs the memory address and count, orders the caller's stores with
  `DSB`, sets `TCIE` and enables the channel. The USART `TC` interrupt moves
  the handle to the sent slot, clears `TCC` and `TCIE` and posts `TxDone`.
  The `TxDone` callback in Tty calls `take_sent()`, returns the range to the
  TX ring and posts the output stream's `WriteReady`. One segment is in
  flight at a time; if a committed range crosses the ring end, Tty splits it
  into consecutive segment handles in byte order with no interleaving. Writes
  may continue while a segment is in flight as long as the ring has space;
  only a full ring makes `write` accept 0 bytes. A handle is returned and its
  range freed before that range can be overwritten. [C]
- TX is whole-line buffered: each Tty owns a committed TX ring and a separate
  pending line workspace, each provisionally 1152 B and revisited with the RAM
  budget during implementation (Section 5). Ordinary stream writes append
  bytes to the pending line workspace; a line is written completely
  (including checksum and CRLF) and then `flush()` atomically commits the
  entire pending line into the TX ring only when the ring has room for every
  byte. `flush()` returns true after the whole line was committed, clearing
  the pending line and resetting its CRC; when the ring cannot hold the whole
  line it returns false and retains the complete pending line for retry, with
  no byte of the line in the ring. `discard_line()` clears the pending line
  without committing anything. `write` is nonblocking and returns the accepted
  count into the pending workspace; capacity is bounded because every
  producer line has a fixed maximum (the worst framed log row is 1078 B). A
  segment in flight on the UART never by itself blocks or drops a line once
  the complete line fits the ring. Normal output (response headers, body
  rows, failed rows, terminating blank lines, prompts, help lines and factory
  lines) is never dropped: the terminal task retries `flush()` with bounded
  `WriteReady` waits, feeding the watchdog on return, until the whole line is
  committed. Only the active `log` framing view uses one-shot admission: it
  calls `flush()`, and when that returns false it calls `discard_line()` and
  drops the whole row without queue, retry or blocking. Output is line-atomic,
  not frame-contiguous: a whole response, prompt, echo or log line is
  committed at once, but whole lines from another flow may interleave between
  the lines of an open frame. `tx_idle()` is true when no committed bytes
  remain in the ring, no segment is in flight and the wire is idle, and the
  `reboot` path uses it to confirm that its complete response including the
  terminating blank line left the UART. [C]
- The console streams implement the unified nonblocking interfaces of
  Section 4: `input()` is a `base::AsyncInputStream` (`InputEvent::ReadReady`)
  over the Tty RX ring and `output()` is a `console::OutputStream` (a
  `base::AsyncOutputStream` with `OutputEvent::WriteReady`) over the TX ring.
  `peek` and `read_byte` return `-1` when no byte is available; `read`
  returns the copied count, 0 when none is available; `read_line` returns 0
  without consuming when no complete line is available and its output span is
  not full, and otherwise returns immediately with the copied length when a
  newline is reached or the span is full, leaving the remainder for the next
  call. CRLF or a lone LF is consumed and stripped at the line end; the
  caller must keep calling while bytes remain. No stream method blocks or
  waits; a caller probes synchronously and waits for `ReadReady`/`WriteReady`
  only when the stream reports no progress. [C]
- Echo is owned by Tty, not by the command parser. With echo enabled (the
  default after reset), printable bytes are echoed unchanged, control bytes
  are echoed as `^` followed by the corresponding uppercase letter (for
  example `0x03` as `^C`), and line endings are echoed as CRLF. The console
  does no line editing and has no backspace or erase behavior; line editing
  belongs to the host terminal. The switch affects subsequent input bytes;
  `echo off` disables all echo, including line endings. Echo bytes commit
  directly into the committed TX ring, bypassing the pending line workspace:
  each byte is appended behind already committed data when the ring has room
  for it, with no separate echo buffer, and dropped when the ring is full.
  Echo bypasses the line CRC and is not part of any response line. The input stream still carries the raw input bytes
  to the terminal task, which owns line assembly, the 96-byte buffer,
  overlong-line discard, Ctrl-C handling and overlong-line policy; Tty never
  parses a command. [C]
- The console output stream adds whole-line and CRC controls to the
  `OutputStream` contract: `flush()`, `discard_line()`,
  `set_checksum_enabled(bool)`, `checksum_enabled()`, `append_checksum()` and
  `tx_idle()`. With tracking on, every byte written to the pending line feeds
  a CRC-32/ISO-HDLC accumulator; `append_checksum()` appends `#` and the eight
  uppercase hexadecimal digits of the current line's CRC only when explicitly
  called and the switch is on. The CRC covers the current pending line and
  resets after the line is committed or discarded; the switch persists across
  lines. The executor's terminal task enables tracking for every response
  line, including body rows and `help` lines, calls `append_checksum()` before
  the CRLF, and leaves tracking off for local echo. [C]
- Log output uses no separate `RawLogStream`, no `log_sink()` and no
  per-console raw staging buffer. `log` registers a `base::OutputStream`
  directly; during an active `log` command the issuing terminal task supplies
  a framing view over its `tty.output()` that writes the row into the pending
  line workspace, appends the line checksum and CRLF through the console
  output stream and attempts `flush()` once. Output is exclusive to the log
  stream on that Tty while the command is active. The Tty commits the complete
  framed row to the TX ring only when the ring can hold all of it, regardless
  of a segment still in flight; otherwise the view calls `discard_line()` and
  drops the whole row without a partial row, queue, retry or blocking. The
  view reports success once the complete row is committed, independent of an
  in-flight UART segment, and failure when the row was dropped. The terminal
  task owns the stream lifecycle and termination framing (Sections 2.17 and
  2.19). [C]
- `init` opens its own pins: `gpio::enable_port_clock()` enables the port
  gate and `gpio::configure_pin` sets PA9/PA10 and PA2/PA3 to alternate
  push-pull, AF1; it also enables USART0EN (`RCU_APB2EN` bit 14), USART1EN
  (`RCU_APB1EN` bit 17) and `DMAEN` (`RCU_AHBEN` bit 0), programs the 8N1
  frame format and both baud divisors, configures the two DMA channel pairs
  (directions, widths, RX circular mode, RX higher priority) and registers
  `Usart0`, `Usart1`, `DmaUsart0` and `DmaUsart1` at priority 4; it enables
  neither USART and starts no transfer. The `Port`
  constructor programs the RX DMA channel from its staging buffer, clears
  pending flags and sets `UEN`, `REN`, `TEN`, `DENT`, `DENR` and `IDLEIE`;
  the TX channel is armed per segment by `send` and keeps its interrupt
  disabled. USART0 stays on APB2 (`RCU_CFG2.USART0SEL` keeps its reset value
  00 and is never written) at 42 MHz; USART1 is on APB1 at 42 MHz; both
  divisors are compile-time constants. USART0 keeps the default DMA channels
  1 (TX) and 2 (RX) - the `SYSCFG` remap bits stay 0 - and USART1 uses
  channels 3 and 4. [C]
- Buffers: each port has the 32 B DMA staging window; each Tty owns one
  256 B RX ring, one provisional 1152 B TX ring and one provisional 1152 B
  pending line workspace: 32 + 256 + 1152 + 1152 = 2,592 B per console,
  5,184 B for both, allocated with the Tty and freed with it. The old
  per-line `LinearBuffer` (about 224 B) and the old 1088 B raw log staging
  buffer are gone. (Section 5). [C]
- Factory prompts are the only unsolicited output. The `executor` system_task
  owns the factory sequence and prompt state; the executor routes the prompt
  request to the control console's terminal task and the fixed UART test
  string to the other terminal task. Each target terminal task formats the
  line and writes it to its Tty output stream; Tty only moves the bytes.
  Prompt lines carry no checksum, so a host can tell them apart. They follow
  the normal whole-line backpressure rule and are never dropped. The framed
  factory summary is normal response output, not a prompt or unsolicited
  line. Output is line-atomic: a whole prompt line may appear between the
  lines of an open response frame, and no participant relies on frame
  contiguity. [C]
- Input is line-based. A line ends with CRLF; a lone LF is also accepted for
  bench terminals. Lines are at most 96 bytes excluding the terminator. Empty
  and whitespace-only lines are ignored and produce no response. The
  terminal task owns the 96-byte assembly buffer: bytes beyond the limit are
  discarded until the line terminator, the line fails with `FAILED,E_SYNTAX`,
  and the header echo carries the portion actually accepted (the first 96
  bytes), not an empty field. There is no MCU line editing, no backspace
  handling and no command history; backspace and cursor editing stay on the
  host terminal. Ctrl-C is a control doorbell, not a command byte in the
  line buffer. [C]
- A command may optionally end with `#<CRC32>`, using the same checksum rule
  as responses; Section 2.3.2 defines the coverage and the rejection
  behavior. The plain command is the human form for terminal use; host
  software appends the checksum so corrupted input is rejected instead of
  executed. [C]
- Keywords, parameter names and subcommand words are case-insensitive. Tokens
  are separated by whitespace. [C]
- The `executor` owns command line assembly, the optional command checksum,
  lexical parsing, semantic validation and response/prompt/log formatting and
  framing in its terminal tasks (Section 2.19); the `console` module only
  provides the nonblocking byte streams, echo, line CRC state and TX ring
  transmission. A line rejected by checksum or lexical parse is formatted as
  `FAILED` by the executor without execution. Each terminal task keeps an
  originating-console identity for its own session and shares the single
  command state with the other terminal task through the executor's
  critical-section-protected state. The executor never accesses UART
  registers directly. [C]
- Outside factory execution and an active `log` stream, the firmware sends
  no prompt, boot banner, unsolicited line or broadcast, and the host never
  polls `status` to drive the factory test. During `test factory` only, the
  firmware prints one plain-text question on the control console for each
  active prompt and, during the UART step, a fixed test string three times
  on the other console. Section 2.15 defines these lines. A `log` stream
  sends only its header, column-name row and requested live rows (Section
  2.3.7). [C]
- The command service is unavailable until startup completes. The power-on
  self-test is part of startup and is not cancelable from a console. Both
  terminal tasks start parked with their watchers registered and have no Tty
  until step 12 constructs and initializes both Ttys and releases them; until
  that release they drain and discard input and produce no response (before
  Tty initialization there is no port and input is lost), and each task
  discards any RX bytes buffered before release with no response, then
  enables the command service. Commands are accepted only after the release;
  the host retries later. A console-triggered test later is cancelable
  except for the factory summary and factory recovery, which follow the
  factory rules. Section 3.1.1 summarizes command availability in every
  state. [C]
- Command admission is by command class, not by a global write lock:
  `Read` commands are mutually non-exclusive and compatible with `Set`
  commands; `Set` commands are mutually exclusive; `Update`, `Test` and
  `Reboot` are exclusive with every other command. Command waiting is
  lock-like, not a FIFO or queue: a terminal task calls
  `acquire_execute_token(command_class)` and blocks in its watcher while the
  class is incompatible with the classes currently held, then executes the
  command while holding the returned move-only RAII token guard, whose
  destructor releases the token. When any command acquires the token, every
  other thread currently blocked in `acquire_execute_token` fails
  acquisition and returns an empty guard; its command does not execute and
  its terminal replies `FAILED,E_CANCELED` except during reboot shutdown,
  where the canceled wait ends without a response. There is no waiting-
  command entry, queue order or reservation; releasing a token wakes blocked
  terminal tasks to retry compatibility, and another command that acquires
  the token first still fails the waiter. A terminal has at most one command
  active or waiting for a token: another request from that same terminal is
  rejected immediately with `E_BUSY`, and only Ctrl-C is accepted there.
  Ctrl-C on the waiting terminal withdraws its own token wait and replies
  `FAILED,E_CANCELED` without executing the command. Section 2.19 defines
  the shared slots, token state and messages. [C]
- Fault handling and undervoltage status bypass command admission and go
  directly through the modules that own them. A low-voltage event must never
  wait for a console command. The executor does not delay those events.
  Ctrl-C is a control character, not a command; each terminal task posts it
  directly so that terminal can withdraw its own token wait or cancel its own
  active test or `log`, while the only cross-terminal cancellation is the
  factory `abort`/Ctrl-C exception specified in Section 2.3.6. [C]
- `echo on` and `echo off` are per console and are not persisted. The default
  after reset is on. The issuing terminal task executes `echo` by calling
  `Tty::set_echo_enabled`; Tty then echoes subsequent raw input by the byte
  rule above. Local echo is separate from the header echo field, which always
  carries the command text accepted into the line buffer. The response is
  sent in both cases. A host that needs a clean stream sends `echo off` first
  and ignores the echoed command before the first response header.

#### 2.3.2 Response framing

The `executor` builds and frames every response in the terminal task that
issued the command and writes it through that terminal task's `console::Tty`
output stream; the `console` module only buffers, transmits and echoes bytes.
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
  `E_CANCELED`, `E_CHECKSUM` and `E_STORAGE`. The message is human-readable
  English.
- A `help` body is plain text, not CSV. Each line is `<text>#<CRC32>`; the CRC
  covers the text before the final `#`. There is no column-name row.
- CRC-32 is the same ISO-HDLC variant as the recorder: reflected polynomial
  `0xEDB88320`, initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`. The check
  value for `123456789` is `0xCBF43926`.

Factory summary response:

- A completed `test factory` run emits one additional complete response frame
  on the control console on entry to `Summary`, before `Exit`, using the same
  header, CSV, CRLF, RFC4180 and per-line CRC rules as every other response. It
  is normal framed output, never dropped and not an unsolicited prompt; the
  passive console receives nothing for it. A `confirm` decline or an abort or
  Ctrl-C during confirmation or any hardware step through `Sensor` skips it.
- Its header is `OK,<control port>,<echo>#<CRC32>`, where `<echo>` is the
  exact original accepted `test factory` input line with its optional command
  checksum suffix removed, byte-for-byte identical to the initial header echo.
  The status is `OK` even when the overall result is `fail`, because the
  command completed; failures are reported in the body.
- The column-name row is `item,result,detail,full_rpm,half_rpm`. Exactly 13
  data rows follow, in this fixed order: `overall`, `format`, `ready_led`,
  `fault_led`, `uart`, `uv`, `fan1`, `fan2`, `fan3`, `fan4`, `fan5`,
  `sensor_ctrl`, `sensor_env`. Nothing else appears before the terminating
  blank line.
- On every row `result` is `pass` or `fail`. For `overall` and every non-fan
  row, `detail` is `ok` on pass and `failed` on fail. For a fan row, `detail`
  is `ok`, `no_fg`, `out_of_range`, `under_speed`, `unstable`, `no_drop` or
  `still_running`; `canceled` never appears because an execution abort skips
  the summary. `overall` is `pass` iff all 12 step rows are `pass`; its
  `detail` is then `ok`, otherwise `failed`.
- `full_rpm` and `half_rpm` are plain unsigned decimal RPM integers measured
  during the factory fan step, with 0 for an unmeasured value and 0 on
  `overall` and every non-fan row.
- The summary is one whole-line-at-a-time normal output block written under
  bounded `WriteReady` waits and `watchdog::feed()` until every line including
  the terminating blank line has been committed. It carries no command state
  beyond the echoed original input and does not reset or add any error entry;
  failed rows correspond to the retained `FactoryTest` entries defined in
  Section 2.15. [C]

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

Factory questions are the only unsolicited output. During `test factory`, the
firmware prints a plain-text question ending in CRLF on the control console,
for example:

```text
FACTORY: READY LED blink test done; reply yes or no
```

During the UART step it also prints a fixed test string three times, each copy
ending in CRLF, on the console under test. These lines are not framed
responses, have no checksum and are not commands. The factory summary block
above is normal framed response output, not a prompt. Prompt answers use the
header/body framing above, with the accepted token as the echo and no body.
Output is line-atomic: a whole prompt or log line may appear between the lines
of an open response frame. [C]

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

| Command | Syntax | Class | Action |
| --- | --- | --- | --- |
| `set` | `set NAME VALUE` | `Set` | Stage one parameter value; no effect on running control until `update` |
| `get` | `get {NAME...\|all}` | `Read` | Print the named readable values or statistics, or the whole set listed in Section 2.3.4 |
| `discard` | `discard {NAME\|all}` | `Set` | Copy the active value of one parameter, or all seven, back into the staging table |
| `reset` | `reset {all\|NAME}` | `Set` | Write build defaults into the staging table for all seven parameters or one parameter; `update` is required |
| `update` | `update` | `Update` | Validate the staging table, apply the module setters, then write and verify one fresh persisted seven-field record; no rollback |
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | `Test` | Run a self-test through the asynchronous `Tester` while the issuing console waits for the framed rows; every tested channel is detached from speed control and its fault cleared, and a qualifying completed result updates runtime learned control parameters and its new fault; single-channel and `all` have the same per-channel effect |
| `test factory` | `test factory` | `Test` | Atomically acquire the exclusive execute token, revalidate `Run`/`FaultFull`, and set the factory flag and normal UV mask; become control console, make the other console passive, print questions answered with `yes`, `no` or `abort`, emit the framed summary on the control console at `Summary`, and hold both consoles and the token until cleanup posts `FactoryFinished{}` after recovery self-test `TestDone` or after a confirmed decline/pre-change abort; Section 2.15 |
| `test led` | `test led {ready\|fault} {on\|off}` | `Test` | Enable the fixed 1 Hz 50% test blink on one front-panel LED, or disable it and return that LED to its latest automatic pattern; Section 2.10 |
| `reboot` | `reboot` | `Reboot` | Wait for the exclusive execute token, send the complete response including the blank line, stop accepting commands, exit and flush both terminal streams, turn all fans off, return the pins to their power-on state and reset the MCU |
| `version` | `version` | `Read` | Print firmware version and build information |
| `status` | `status` | `Read` | Print the system, settings, CPU and RAM statistics, temperature, fan, fault, test and recorder state |
| `errors` | `errors` | `Read` | Print the body owned by `error_status`: current active warnings, protections and faults only; Section 2.18 |
| `log` | `log {error\|warning\|info\|debug}` | `Read` | Stream live rows at or above the given level on the issuing console; no replay; Section 2.17 |
| `help` | `help [COMMAND]` | `Read` | Print the command overview, or the syntax of one command |
| `echo` | `echo {on\|off}` | `Local` | Enable or disable local echo on this console |

The executor owns command admission and executes every command in this table.
`Read` commands are mutually non-exclusive and compatible with `Set` commands;
`Set` commands are mutually exclusive and never write flash; `Update`, `Test`
and `Reboot` are exclusive with every other command. Waiting is a blocking
`acquire_execute_token(class)` without a FIFO or queue: a conflicting command
on the other terminal blocks until compatible, acquires the token after a
release, or fails acquisition when another command acquires the token first,
in which case it does not execute and replies `FAILED,E_CANCELED`; a successful
result is a move-only RAII guard released by destruction. A second command
from a terminal that already has an active command or is waiting for a token
is rejected with `E_BUSY`; only Ctrl-C is accepted there. `Local` changes only
the issuing Tty's own echo switch and is not part of cross-terminal exclusion.
Section 2.19 defines admission, the shared slots, token state and the
resulting messages. [C]

`reboot` waits for the exclusive execute token like any other command and
never cancels an active command or bypasses admission. Once it holds the
token, the issuing terminal sends the complete `OK` frame including the
terminating blank line, both terminal sessions stop accepting commands, any
other thread blocked in token acquisition fails it and ends unexecuted
without a response, both terminal outputs are flushed to wire idle, and the
issuing terminal calls `schedule::reboot()` (Section 2.19). [C]

Every command in this table may carry the optional `#<CRC32>` suffix defined
in Section 2.3.2; the syntaxes above omit it. [C]

The user parameter names are `name`, `nominal_rpm`, `max_rpm`,
`min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`. The
read-only names accepted only by `get` are `fan1_min_pwm` to
`fan5_min_pwm`, `fan1_min_pwm_learned` to
`fan5_min_pwm_learned`, `ctrl_temp`, `env_temp`, `fan1_rpm` to
`fan5_rpm`, `cpu_usage`, `ram_used` and `ram_total`. RPM and percent values
are unsigned decimal integer digits only. A temperature is an optional
leading `-`, one or more integer digits and an optional decimal point followed
by one or more fractional digits; `+`, exponent notation, an empty fraction
and other forms are rejected. The parser converts a temperature exactly to
signed 1/16 degC with integer arithmetic, rounding halfway away from zero,
and then applies the range check; `get` prints four decimal places. A
malformed number or an overflow is `E_ARGUMENT`; a representable value outside
the absolute range is `E_RANGE`. `name` is a single case-sensitive token of
1-16 visible ASCII characters (`0x21`-`0x7E`) excluding `#`; a longer value,
whitespace, `#` or a non-printable byte is rejected as `E_ARGUMENT`. The empty
name exists only as the build default and after `reset name`. Absolute range
violations are rejected at `set`; `max_rpm <= nominal_rpm`, temperature
ordering and the 2 degC gaps are checked at `update` (`E_RANGE`). [P]

Uniform error mapping: a malformed command shape or wrong number of arguments
(missing or extra) is `E_SYNTAX`; an unknown command or help topic is
`E_UNKNOWN_COMMAND`; an invalid enum value, invalid or read-only parameter
name, duplicate name, mixing `all` with names, malformed numeric syntax or
numeric overflow is `E_ARGUMENT`; a well-formed numeric value outside its
absolute range, or a cross-field ordering/gap failure at `update`, is
`E_RANGE`; a state or undervoltage mismatch is `E_STATE`; same-terminal
occupancy, factory exclusivity or answer on the wrong console is `E_BUSY`; a
canceled execute-token wait is `E_CANCELED`; a command checksum mismatch is
`E_CHECKSUM`; a storage write failure is `E_STORAGE`. [C]

`test led` takes the LED name `ready` or `fault` and one action: `on` enables
the fixed 1 Hz, 50% test blink on that LED, and `off` disables it and returns
that LED immediately to its latest automatic pattern. The two LEDs are
independent. Any other name or action is rejected. Success has no body. The
command is an ordinary `Test` exclusive command: a conflicting command on the
other terminal blocks in execute-token acquisition until the token is free; a
same-terminal request while that terminal has an active command or is waiting
for a token is rejected with `E_BUSY`. It is rejected with `E_BUSY` while
factory execution (including the summary and recovery) holds the terminals,
and with `E_STATE` during undervoltage or the undervoltage-recovery self-test;
Section 3.1.1 summarizes every state. [C]

Appendix A consolidates the usage, success body and a CRC-valid example for
every command. Sections 2.3 and the module sections it references are
normative.

#### 2.3.4 Parameter commands

`get` returns a `name,value,staged` body. Every one of the seven user rows
always holds its active value and its staged value from the global staging
table; there is no unstaged state. Runtime learned rows hold active values and
an empty `staged` field; live values never have a staged field.
`get all` prints the seven user parameters in the order `name`, `nominal_rpm`,
`max_rpm`, `min_speed_percent`, `target_temp`, `stop_temp`, `overheat_temp`,
then the per-fan learned values in channel order, each followed by its learned
flag: `fan1_min_pwm`, `fan1_min_pwm_learned`, `fan2_min_pwm`,
`fan2_min_pwm_learned`, and so on through `fan5_min_pwm_learned`, then
`ctrl_temp`, `env_temp` and `fan1_rpm` to `fan5_rpm` in channel order, and
finally `cpu_usage`, `ram_used` and `ram_total`.
`get NAME...` prints the named values in the order given; user parameters,
each per-fan learned name and live values may be mixed. `all` cannot be
combined with names, duplicate or unknown names are rejected, and `get`
without an argument is `E_SYNTAX`. `get` is a `Read` command: the terminal
task snapshots the active seven fields directly from the owning modules
(`fan_control::get_parameters()` and
`temperature_control::get_parameters()`), the staged seven fields from the
executor staging table under a short critical section, and the live
statistics, then formats the rows. It writes no flash and changes nothing.
[P]

The parameter names and the commands that accept them:

| Name | `set` | `get` | `reset` | `discard` | Value |
| --- | --- | --- | --- | --- | --- |
| `name` | `yes` | `yes` | `yes` | `yes` | 1-16 visible ASCII characters, no `#`; empty only as default |
| `nominal_rpm` | `yes` | `yes` | `yes` | `yes` | 500-20000 RPM |
| `max_rpm` | `yes` | `yes` | `yes` | `yes` | 500-20000 RPM at `set`; at `update` at most `nominal_rpm` |
| `min_speed_percent` | `yes` | `yes` | `yes` | `yes` | 0-100 percent of `max_rpm` |
| `target_temp` | `yes` | `yes` | `yes` | `yes` | -20 to 100 degC |
| `stop_temp` | `yes` | `yes` | `yes` | `yes` | -20 to 100 degC at `set`; at `update` below `target_temp` by at least 2 degC |
| `overheat_temp` | `yes` | `yes` | `yes` | `yes` | -20 to 125 degC at `set`; at `update` above `target_temp` by at least 2 degC |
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
is rejected by `set`. Runtime learned rows always have an empty `staged`
field, while every user row always has a staged value. [P]

Parameter staging and update rules:

- The staging table is one executor-owned seven-field table, global to both
  consoles and always fully populated. There is no per-field presence bit and
  no unstaged state: every field simply holds a staged value. Both terminal
  tasks access it only in short critical sections, and active values are read
  from the owning modules. [C]
- `set` validates the parameter name, value syntax and absolute range, then
  overwrites only that field in the staging table. It rejects unknown or
  read-only names, malformed values and out-of-range values with the error
  mapping of Section 2.3.3. It never changes running control or accesses
  flash, and success has no body. [C]
- `reset all` writes the compile-time build defaults of all seven user
  parameters into the staging table; `reset NAME` writes the build default of
  one field. The build defaults are the same values the owning modules use on
  an empty recorder load. `reset` without an argument is `E_SYNTAX`, and a
  read-only name such as `fan1_min_pwm` or `fan1_min_pwm_learned` is
  `E_ARGUMENT`. Staged defaults do not take effect until `update`. Success has
  no body. [C]
- `discard all` copies all seven active values from the owning modules back
  into the staging table; `discard NAME` copies that one active value back.
  Neither changes the active set or running control. `discard` always returns
  a header-only `OK` response for a valid target, with no message row.
  `discard` without an argument is `E_SYNTAX`, a read-only name is
  `E_ARGUMENT`, and multiple names are `E_SYNTAX`. [P]
- `update` is executed entirely by the issuing terminal task while it holds
  the exclusive `Update` token; there is no system_task parameter request.
  It takes a local snapshot of the whole staging table and
  `fan_control::get_parameters()`, checks all seven fields against the absolute
  rules, name rule, `max_rpm <= nominal_rpm`, `stop_temp < target_temp <
  overheat_temp` and the 2 degC gaps, and rejects an invalid table with
  `E_RANGE` (or `E_ARGUMENT` for a malformed/name defect) before any module
  setter or flash access; the active values, staging table and flash stay
  unchanged. There is no no-change or equality skip. For a valid table it
  builds a complete `Parameters next` with the seven user fields from the
  staging table and the runtime learned tail preserved from `fan_control`,
  then calls `fan_control::set_parameters(next)`,
  `temperature_control::set_parameters(next)` and `recorder::update(next)`
  once, in that order. It leaves the staging table unchanged. Success has no
  body. [C]
- `update` results: `Updated` returns `OK`, the modules already hold the new
  seven user values and the recorder installed a fresh persisted snapshot.
  `Failed` returns `FAILED,E_STORAGE`; `BlockedUndervoltage` returns
  `FAILED,E_STATE`. There is no rollback: a failed or blocked recorder write
  leaves both layers at the new active values and the staging table unchanged,
  while the recorder keeps its previous read snapshot and publishes
  `StorageWarning` only for `Failed` (Sections 2.13.8 and 2.14). The next
  `update` retries the same staged values and writes one fresh record. [C]
- Cross-parameter rules are checked at `update`, not at `set` or `reset`, so
  values can be staged in any order. The absolute ranges apply at every
  `set`; the rules `max_rpm <= nominal_rpm`, `stop_temp < target_temp <
  overheat_temp` and the 2 degC gaps apply at `update` (requirements Section
  3.3). [C]
- `Set` commands acquire the mutually exclusive execute token, so only one
  `set`/`reset`/`discard` runs at a time while compatible `Read` commands may
  overlap. Shared-state updates are short critical sections; `get` and
  `status` read active values directly from the modules and staged values
  from the table, so no published runtime copy or system_task serialization is
  needed. [C]

#### 2.3.5 Self-test command

`test fan {1|2|3|4|5|all}` is an exclusive `Test` command executed by the
executor: the issuing terminal task submits `TestFanStart` to the system_task,
which validates state and starts the asynchronous `Tester` with console
ownership, and keeps the issuing console's open response until the test
finishes. The response is:

1. The `OK` header.
2. The `fan,result,detail,rpm,start_pwm` column-name row, sent immediately.
3. One data row for each fan as that fan's result is committed.
4. The terminating blank line after `TestDone`, which also releases the
   active command.

`result` is `pass`, `warning`, `severe` or `canceled`. `detail` is `ok`,
`early_aging`, `replace`, `no_fg`, `unstable`, `out_of_range`, `undervoltage`
or `canceled`.
`rpm` is the measured stable speed, or 0 when none was obtained. `start_pwm` is
the first PWM duty that produced stable FG, or 0 when no stable FG was found;
a canceled or aborted row reports `rpm` 0 and the `start_pwm` found so far or
0. The column-name row is sent even if the test is canceled before the first
fan completes. [P]

While the command is running, the issuing terminal keeps the command active
and accepts only Ctrl-C; another command from that same terminal is rejected
with `FAILED,E_BUSY`. Because `Test` is exclusive with every other command, a
command arriving on the other terminal blocks in execute-token acquisition
and produces no response until it acquires the token or fails acquisition: if
another command acquires the token first it fails without executing and
replies `FAILED,E_CANCELED`, otherwise it executes after the active command ends
or is canceled; the other console is not polled and receives no unsolicited
output. The
system_task receives `Tester` progress and completion events and
posts `TestRow` and `TestDone` messages to the issuing terminal task; the
terminal task formats each committed row and writes it through its Tty
output stream. Ctrl-C on the issuing console posts a cancellation request to
the system_task, which calls `Tester::cancel()`; Ctrl-C on the other console
affects only that console's own command or token wait. A cancel while a fan is in
progress emits a `canceled` row for that in-progress fan and no rows for
untested fans; completed rows stay committed. The in-progress channel's
pre-test fault is restored and its runtime learned values are unchanged;
untested channels are unchanged, including their learned values. Overtemperature
or a severe full-speed fault (a severe non-fan fault whose full-speed bit is
set) aborts the active test the same way, with detail `canceled`;
undervoltage emits detail `undervoltage` if a fan is in progress. If the
command cannot start because factory execution including the summary and
recovery holds the terminals, the header is `FAILED` with `E_BUSY`; if the
service state is outside `Run`/`FaultFull` (undervoltage or the
undervoltage-recovery self-test), it is `FAILED` with `E_STATE`; during
startup before console release no command service exists and input is
discarded with no response (Section 3.1.1). [C]

Every completed test row replaces the tested channel's fan fault: a pass clears
it, a warning or severe sets its level and exact reason. A single-channel test
and each fan of `test fan all` use the same per-channel procedure and have the
same effect. Only a qualifying completed row (Section 2.8.3) updates that
channel's runtime `min_pwm[i]` and `min_pwm_learned[i]` in `fan_control`; a
completed row with no stable FG, with a start only at 100%, or with a
full-speed RPM outside range leaves the learned values unchanged. A qualifying
row refreshes the temperature runtime copy through
`temperature_control::set_parameters` with the new floor values and never
touches the recorder. Qualifying completed rows in a canceled or aborted test
stay committed, including their runtime learned update; the in-progress
channel's earlier learned values remain unchanged unless its own completed
row qualified. `test fan` has no save step, no persistence threshold and no
`save_failed` row: `TestDone` makes the terminal task append the terminating
blank line and release the command, after which `get fan1_min_pwm` to
`fan5_min_pwm` already reports the runtime values. The runtime learned values
stay updated without automatic revert and are lost on reboot or factory exit
(Sections 2.13.8 and 2.14). The power-on and recovery tests are not console
commands, do not produce a response body, update only fan faults, and leave
learned values and the recorder snapshot unchanged. [P]

While a command is executing, Ctrl-C cancels only a command that is defined as
cancelable: a pending execute-token wait, `test fan`, factory execution while
it is cancelable (confirmation and the hardware steps through `Sensor`) or an
active `log`. Ctrl-C during any non-cancelable active command (including
`update`, read response output, `reboot`, the factory `Summary` and the
factory recovery self-test) is ignored until that command completes. [C]

#### 2.3.6 Factory-test command

`test factory` is executed by the executor and factory control belongs to the
executor's system_task/terminal command flow, not to a separate module. It is
a `Test` exclusive command and waits for the exclusive execute token through
the same blocking acquisition as every other command; any active command must
finish or be canceled before it acquires. Factory entry is one atomic
interrupt-masked and scheduler-critical transition that grants the exclusive
token, revalidates `Run`/`FaultFull`, and sets the factory flag and normal UV
mask together, so no PA15 ISR or recorder task can interleave; an invalid
state releases the token with the mask never set and replies `FAILED,E_STATE`,
and a pending unconfirmed PA15 event is discarded when the mask activates
while a confirmed UV state fails revalidation. A fresh request on either
terminal while factory execution is active is rejected with `E_BUSY`; outside
factory execution it is rejected with `E_STATE` when the service state is
outside `Run` or `FaultFull`; the factory flow does not run the normal
undervoltage supervisor; its dedicated UV test step samples `POWER_LOW`
directly (Section 2.15). Once the token is acquired no other command is
active. On the control terminal, the command receives the complete `OK`
header and terminating blank line, then the first interactive `confirm`
prompt; at `Summary` before `Exit` it receives one additional complete framed
summary response (Section 2.3.2), and the command remains active while the
control terminal holds the token until it processes `FactoryFinished{}` posted
after cleanup on a confirmed decline or pre-change abort, or after the
recovery self-test `TestDone`. [C]

The exclusive holder excludes every active command and stream, so no passive
command cleanup is needed and the atomic entry leaves no gap between
revalidation, flag and mask. The other terminal becomes the passive terminal
through `FactoryTakeover{}`: while factory execution is cancelable it accepts
only `abort` and Ctrl-C, and it rejects every normal command or `reboot` with
`E_BUSY` throughout factory execution including the summary and recovery; a
command already blocked in token acquisition when the factory command acquires
the token fails acquisition without executing and replies
`FAILED,E_CANCELED`. The system_task makes the issuing terminal the control
terminal and enters `Confirm`. Until cleanup completes, factory execution,
including recovery self-test, counts as a factory-test execution and returns
neither terminal to normal command service. [C]

While the factory test holds the terminals, the printed question is answered
with one bare whole-line token, not a command; the executor's terminal parser
recognizes the token before normal command parsing and validates it for its
console:

- `yes`: accept the current prompt, on the control terminal only.
- `no`: reject the current prompt, on the control terminal only.
- `abort`: abort the factory test during confirmation and the hardware steps
  through `Sensor`, on either terminal.
- Ctrl-C: abort the factory test during confirmation and the hardware steps
  through `Sensor`, on either terminal; ignored in `Summary` and the recovery
  self-test.

The tokens are case-insensitive and accept the same optional `#<CRC32>`
suffix as commands; the executor strips the suffix before matching and from
the echo, validates the state and ownership, and forwards accepted answers to
the system_task. An accepted answer clears the active prompt and advances the
state before its `OK` response is written; the response is a framed `OK` with
the token echo and no body (`abort` also returns a framed `OK`), while a
Ctrl-C abort may not produce a response. `yes` or `no` without an active
control prompt is `FAILED,E_STATE`; `abort` outside factory execution and in
the non-cancelable `Summary` and recovery self-test is `FAILED,E_STATE`.
During factory execution any other line is rejected: an invalid prompt answer
is `FAILED,E_SYNTAX`, a `yes`/`no` from the passive terminal or a normal
command or `reboot` from either terminal is `FAILED,E_BUSY`. A
command from the other terminal already blocked in token acquisition when the
factory command acquired the token failed acquisition and replied
`FAILED,E_CANCELED` without executing. The prompt is shipped only as a plain
prompt line to the control terminal via `FactoryPrompt`; there is no status
polling and no factory prompt or step is published in `status`. During the
UART step the passive terminal outputs the
fixed test string three times, each ending in CRLF, and waits until its TX
ring and wire are idle before the system_task prompts the control terminal.
During the UV step the control terminal prompts `uv_low` then, after `yes`,
`uv_restore`, while the system_task polls raw `POWER_LOW` without touching
the masked normal supervisor.
This is the only interactive question-and-answer sequence in the console. [C]


On entry to `Summary` after the `Sensor` step, the system_task fills the
fixed factory summary snapshot in shared state, publishes the failed
`FactoryTest` entries, and posts `FactorySummary{}` to the control terminal;
the passive terminal receives nothing for the summary. The control terminal
formats and writes the complete framed summary block of Section 2.3.2 from a
copy of the snapshot, then posts `FactorySummaryDone{}`; the system_task waits
for that acknowledgement before entering `Exit`. `Summary` is non-cancelable:
Ctrl-C is ignored and `abort` is rejected with `FAILED,E_STATE`, while normal
commands and `reboot` stay `E_BUSY`. A confirmed decline (`no` at the confirm
prompt or `abort`/Ctrl-C during confirmation before `yes`) skips the summary;
an `abort`/Ctrl-C during a cancelable hardware step after `yes` through
`Sensor` also skips the summary and enters the common exit path. [P]

Before any hardware change, a confirmed decline (`no`, or `abort`/Ctrl-C at
`confirm` before `yes`) ends the factory test without changing hardware,
parameters, defaults, learned values or recovery, and without emitting a
summary or factory error; it preserves the staging table and all prior
`error_status` entries. Its cleanup clears the active prompt and factory flag,
clears the normal UV mask with a fresh normal 1 ms PA15 debounce resample,
returns both terminals to their previous normal command service and restores
the previous running state, and then posts `FactoryFinished{}` to both
terminals; the control terminal keeps `test factory` active and holds the RAII
token guard until it processes that completion, and the guard releases the
token last. On `yes` (and for steps after confirmation), the system_task resets
the staging table to build defaults with no flash access, disables temperature
control so sensor cycles stop or are abandoned, aborts any self-test, clears
both LED test blinks, stops all fans through `fan_control::set_stop()` and
clears all `error_status` entries. [C]

After the summary pass/fail result or an `Abort`/Ctrl-C during a cancelable
step after `yes`, the exit path restores the seven user parameters to build
defaults, clears and resets the runtime learned floors, re-enables temperature
control and triggers the recovery self-test; an abort after `yes` before
`Summary` skips the summary block. Failure `FactoryTest` entries stay retained until the next
confirmed factory run (`yes`) clears all entries or reset. Temperature and
sensor modules then operate normally during recovery and may publish
`SensorWarning`, `SensorSevere` or `Overtemperature`; the recovery self-test
itself updates only fan faults, not learned values or the recorder, and
retained `FactoryTest` entries and `StorageSevere` are preserved. The recovery
self-test counts as factory-test execution: the terminals are not returned,
`abort` is `FAILED,E_STATE`, Ctrl-C is ignored, and no normal command or
`reboot` is accepted (`FAILED,E_BUSY`) until its `TestDone`; READY blinks
during recovery until `TestDone` and then returns `On`. After `TestDone`,
cleanup clears the active prompt and factory flag, clears the normal PA15 mask
with a fresh normal 1 ms resample, restores both sessions and normal service,
and posts `FactoryFinished{}` to both terminals; the control terminal processes
it and releases the execute token guard last. Factory execution masks the
normal PA15 undervoltage supervisor completely from token acquisition through
the recovery self-test: no ISR cut, flag, event, fan hold, gate, abort,
recovery gate or `Undervoltage` / `BlockedUndervoltage` result participates in
factory execution. The dedicated UV test step samples `POWER_LOW` directly to
verify trigger and recovery while the mask stays active (Section 2.15); any
PA15 low outside that step is manual bench adjustment, not a power loss.
Clearing the mask during cleanup on a confirmed decline, a pre-change abort or
after recovery `TestDone` starts a fresh normal 1 ms PA15 debounce, so an input
still low then enters normal undervoltage. The only persistence write in the
factory flow is the `recorder::format()` requested after confirmation; the
factory fan step uses build-default `nominal_rpm` directly, format clears the
recorder read snapshot, and the next boot's system_task data load calls both
module `load_parameters()` calls, which find an empty recorder and keep the
build defaults. [C]

#### 2.3.7 Read commands

`status` is a normal-state `Read` command returning a `key,value` body. It is
a complete snapshot: every active setting, both sensor temperatures, the speed
of all five fans, and the CPU and RAM statistics are included. The issuing
terminal task gathers the system_task's published `SystemStatus`/`FaultState`
snapshot, the active seven settings directly from `fan_control` and
`temperature_control`, the staged seven settings from the executor staging
table, the live statistics, the live LED test flags and the live recorder
state under short critical sections; the executor's terminal-task formatter
renders the rows and values and writes them through its Tty output stream.
`status` is not a factory polling interface and has no factory step, prompt or
result fields. All keys below are always present. A comma-separated key list or a `fanN` range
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
| `staged` | `0` or `1`; `1` iff at least one staged user value differs from its active value |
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
| `led_ready_test` | `auto` or `blink`; READY test blink disabled or enabled, read live from `led::test_enabled(Id::Ready)` |
| `led_fault_test` | `auto` or `blink`; FAULT test blink disabled or enabled, read live from `led::test_enabled(Id::Fault)` |
| `recorder_state` | `ready`, `empty`, `formatting` or `error`, read live from `recorder::get_state()` |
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
condition, and only the column-name row when none is active. The executor
calls `error_status::snapshot()` in the issuing terminal task, formats the
rows in its output formatter, writes them through its Tty output stream and
destroys the move-only list in the same task. It takes no argument and is a
`Read` command. [C]

`log {error|warning|info|debug}` starts a live log stream on the issuing
console. The executor executes the command: it validates the level and
registers a nonbuffering framing output view over the issuing Tty's output
stream with minimum level equal to the requested level (Section 2.17). The
issuing terminal task first writes the framed `OK` command header line, then
the framed `time_ms,level,module,message` column-name row, and then for each
matching log call formats the complete row directly into that view, which
adds the line checksum and CRLF through the console output stream's pending
line workspace and attempts `flush()` once; there is no separate staging
buffer, queue, retry or blocking. The response remains open while the command
is active. The row is committed to the console TX ring only when the ring has
room for the complete framed row, even while a UART segment is in flight;
when the remaining capacity cannot hold it, `discard_line()` drops the whole
row without emitting a partial row. Ctrl-C terminates the
stream and sends the terminating blank line, ending the command. Nothing is
replayed: entries logged before registration or while no console is
subscribed are lost. Levels are ordered `error` > `warning` > `info` >
`debug`. `time_ms` is the entry's uptime in milliseconds; `module` is the
logging namespace's own `LOG_MODULE_NAME` token: `executor`,
`fan_control`, `sensors`, `temperature_control`, `console` or `recorder`. A
missing level is `E_SYNTAX`; an invalid level is `E_ARGUMENT`. The `log`
module writes each
complete CSV row to every matching `base::OutputStream` device; the executor's
output view over the issuing Tty supplies the framing, checksum and
termination and the terminal task owns the stream lifecycle. `log` is a
`Read` command for admission, and while a terminal's log stream is active that
terminal accepts only Ctrl-C; the other terminal may run an independent log
stream, and any command exclusive with the active log blocks in execute-token
acquisition until the log ends. The factory test waits for the same token and
never closes a passive terminal's log. Output is exclusive
to the log stream on that Tty while the command is active; whole log lines
are line-atomic and may interleave with other whole lines, not split. Every
reset clears the registration table and restarts the sequence, and nothing
is persisted; Section 2.17 defines the module. [P]

`version` returns a `key,value` body with `fw_version`, `build_date`,
`build_id` and `protocol` rows. The four values are compile-time static
strings generated by CMake `configure_file` into the build configuration
header: `fw_version` is the semantic firmware version, `build_date` is
`YYYY-MM-DD`, `build_id` is the short Git revision or `dev`, and `protocol`
is `1`; the values contain no commas or line breaks. The executor formats and
frames the static rows and writes the response through its Tty output stream.
[P]

`get`, `status`, `errors`, `log`, `version` and `help` are `Read` commands:
they are mutually non-exclusive and compatible with `Set` commands. Protocol
version 1 accepts additive changes (new `status` keys, new CSV columns or new
error codes such as `E_CANCELED`); removing or renaming a key or column, or
changing an existing key's or column's meaning or the CRC rules, requires a
protocol version bump. OI-37 is settled by this rule. [C]

`help` returns a plain-text body. With no argument it lists every command and
its syntax on one line each, in the same order as the command table in
Section 2.3.3. `help COMMAND` prints the syntax, arguments and effect of that
command. A two-word command is written in full, for example `help test fan`;
`help test` is an unknown topic (`FAILED,E_UNKNOWN_COMMAND`), and extra
arguments after the command are `E_SYNTAX`. The body has no blank lines: each
help text line is framed and the terminating blank line is the only blank
line. Help text is human-readable and not a host-parsed contract. The
executor owns the command metadata and help text, formats the text lines and
adds checksums and framing. [P]

`echo on` and `echo off` change only the issuing console and are never
persisted; a reset returns both consoles to echo on. The issuing terminal task
executes the command locally by calling `Tty::set_echo_enabled` on its own Tty
and returns success. It is a `Local` loopback operation and takes part in no
cross-terminal command exclusion: it remains available on a terminal that has
no command active while the other terminal runs a test or log, but not while
factory execution holds the terminals or while that same terminal has an
active command or is waiting for an execute token. [C]

`reboot` is an exclusive `Reboot` command admitted through the same
command-class token acquisition as every other command; it never cancels an
active test, factory test or undervoltage path and never bypasses admission.
Once the execute token is acquired, no other command is active: the issuing
terminal task sends the complete `OK` response frame including the
terminating blank line through its Tty output stream, both terminal sessions
stop accepting commands and any wait for a token ends unexecuted, both
terminal outputs are flushed to wire idle through `tx_idle()`, and the
issuing terminal calls `schedule::reboot()`, the normal reboot entry. The scheduler posts its exit service; every task — the
two terminal tasks included — returns from its entry and retires only after
the interface objects it created are gone, so `fan_control` cuts the five
channels when the `fan` task retires; `main` runs the global destructors, and
`platform::reboot()` drives every output latch high so the EN pins turn the
P-FETs off before anything floats, clears `CTL0`, `CTL1` and `PUD` of every
GPIO port so all pins return to their power-on state, and requests
`AIRCR.SYSRESETREQ`. Staged values are discarded. The abnormal reboot
(Section 1.4.1) is register-only and never flushes the console. `reboot` is
unavailable while factory execution, including recovery self-test, holds the
terminals; a request from either terminal is rejected with `E_BUSY`. [C]

The command set has no manual fan override. `test fan` and `test factory` are
the only commands that command fan tests, and every fan output change still
passes through `fan_control`'s bottom-layer anti-inrush scheduler.

### 2.4 1-wire bus and DS18B20

`one_wire` is the bit-banged 1-wire master of both temperature buses. It moves
bits and bytes and runs the ROM search; the DS18B20 protocol above it - match
and skip ROM selection, `Convert T`, `Read Scratchpad` and CRC8 - runs in the
`temperature` task through the service's completion events (Section 2.4.2).
[C]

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
  and CRC8 are DS18B20 protocol steps that run in the `temperature` task through
  `Watcher` callbacks. The bus has no maximum inter-byte time, so the extra
  wakeup per byte transaction costs nothing. [C]
- `one_wire` is a task-serviced module (Section 1.5): `init` creates one `Bus`
  interface object per bus in a module-private `base::SharedPtr`, and
  `get_bus(Which)` hands out copies. The `sensors` layer in the `temperature` task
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
    /**
     * @brief Cancels any operation in flight and returns the bus to idle high.
     *
     * @note Task context only. Abandons the active request, releases the line
     * high, clears the request slot and posts no completion for the cancelled
     * operation; a late hardware completion is ignored. Idempotent when the
     * bus is already idle. A completion already queued before the call is
     * discarded by the cancelling consumer's abandonment state.
     */
    void cancel() noexcept;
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
    using Type = one_wire::ResetDoneCallback; ///< Reset completion callback.
};

/**
 * @brief Maps `one_wire::Event::SearchDone` to its callback type.
 */
template <>
struct base::EventCallbackRegister<one_wire::Event::SearchDone>
{
    using Type = one_wire::SearchDoneCallback; ///< Search completion callback.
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
- `cancel()` runs in task context only, aborts the active request, releases
  the line high and resets the slot and timing state so the next request
  starts cleanly. It posts no completion for the cancelled request and any
  late completion from that request is ignored; a consumer that had already
  received a queued completion discards it through its own abandonment state
  (Section 2.5.3). Cancellation is used by the sensor reader's `cancel()`, the
  temperature shutdown path and before the factory direct read. [C]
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
- 12-bit conversion takes up to 750 ms. The `temperature` task starts a conversion,
  waits, then reads all enumerated devices.
- Enumerate ROM IDs at every sensor cycle, not only at startup, so a sensor
  can be replaced while the board runs. Exactly three devices are used per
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
run in the `temperature` task, which owns the watcher and obtained both buses
from `one_wire::get_bus` when the task began (Section 1.5). One
`TemperatureReader` object per group holds the protocol state; the temperature
entry owns both and gives each its watcher.

#### 2.5.1 Sensor cycle

- The module owns no timer and no period: the `temperature` code calls `read()`
  when it wants a cycle and receives the completed cycle as the
  `ReadingDone` event. Cycles run only while `temperature_control` is enabled;
  while enabled it starts the next cycle when both groups delivered
  `ReadingDone`, so cycles run back to back (Section 2.9.1); one cycle itself
  takes about 990 ms (below). [P]
- The cycle, both groups in parallel and CTRL first wherever the `one_wire`
  task picks between them:
  1. a ROM search on each bus (Section 2.4.2);
  2. a reset followed by the skip-ROM `Convert T` broadcast (`0xCC 0x44`)
     on each bus;
  3. a 750 ms wait from each group's `Convert T` write, ending at the later
     deadline;
  4. per bus and per used ROM ID: reset, match ROM (`0x55` and the eight ROM
     bytes), then the nine scratchpad bytes;
  5. consensus per group (Section 2.5.3), own `error_status` update and
     publication.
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
- `TemperatureReader::cancel()` interrupts and abandons an in-flight cycle:
  it cancels the conversion deadline watch, cancels the bus through
  `one_wire::Bus::cancel()`, clears the reader's in-progress state and ignores
  any completion already queued. The abandoned cycle posts no `ReadingDone` and
  updates no filter, consensus, failure counter, `error_status`, status
  snapshot or `cycle_count`; the previous completed-cycle values stay frozen.
  A later `read()` starts a fresh cycle. `temperature_control::disable()`, the
  confirmed factory run, undervoltage abort and shutdown use this path. [C]
- The cycle drives no output. `temperature_control` schedules cycles only
  while enabled; disabling interrupts and abandons the in-flight cycle as
  above, and no cycle starts while disabled or during factory execution. [P]
- The factory sensor step runs one dedicated direct read on both buses through
  `sensors` in the `system_task` task (Section 2.15). It constructs fresh
  `TemperatureReader` objects in `Mode::Direct` with the system_task's bus
  copies after temperature is disabled and both buses are quiescent. A direct
  reader runs the same search, conversion, scratchpad, CRC8 and consensus
  rules for one cycle, but bypasses the filter and updates no failure counter,
  `error_status`, log, status snapshot or `cycle_count`, so a factory read
  produces no normal sensor side effects; its `ReadingDone`, status and counts
  only judge the factory step. [P]
- Before the first completed cycle no `ReadingDone` has arrived, so the
  consumers' copies stay NaN and no status exists for that window; boot
  cannot raise a sensor fault before a group was ever read. [P]
- `sensors` publishes and clears its own `error_status` entry for each group
  at the completed normal cycle that changes that group's status:
  `SensorWarning` or `SensorSevere` with device `SensorCtrl` or `SensorEnv`.
  Direct-mode cycles publish nothing. It updates no other condition and the
  executor never publishes a sensor entry on its behalf. [C]

#### 2.5.2 Commands, CRC8 and retries

- The module sends three DS18B20 command groups over `one_wire::Bus`: skip
  ROM (`0xCC`) with `Convert T` (`0x44`), match ROM (`0x55`) with the eight
  ROM bytes, and read scratchpad (`0xBE`) with nine read bytes. Bytes 0-1 of
  the scratchpad are the 12-bit temperature in 1/16 degC two's complement in
  explicit little-endian target byte order. The firmware treats bytes 0-1 as
  one 16-bit little-endian field and converts it with
  `base::bits::from_little_endian` at 16-bit width before sign-extending the
  12-bit value; it does not reinterpret the scratchpad bytes as a native
  integer image. All nine bytes are checked with the Dallas CRC8 (polynomial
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
  IDs; the extras are ignored and raise the group to `Warning` at least,
  with `ConsensusWarning` clear when no consensus degradation is present.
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

The delivered `SensorGroupReading` sets `PublicationFlag::ConsensusWarning` in
`flags` for the degraded consensus cases (exactly one consistent pair, the
chain case and a two-reading average) and leaves it clear for `Ok` or for a
`Warning` caused only by extra devices; when both apply, the flag stays set.
`Severe` carries no value. [C]

The pairwise rule, the chain case and the two- and one-reading cases are
confirmed. The consensus average is exact in 1/48 degC steps, the
`ReadingDone` argument carries it in degrees, and the integer snapshot stores
it rounded to the nearest 1/16 degC before the terminal formatter renders it.
[C]

- A completed normal cycle posts `ReadingDone` through `IWatched` with the
  filtered value and status as its argument pack. `Ok` and `Warning` deliver
  a value; `Severe` delivers NaN, so the temperature loop holds and the
  terminal formatter prints `ctrl_temp` and `env_temp` empty
  (`PublicationFlag::HasValue` clear, Section 4). The snapshot also carries
  the valid and total counts and `flags`, whose `PublicationFlag::HasValue`
  bit records whether a value was published and whose
  `PublicationFlag::ConsensusWarning` bit records whether a `Warning` came
  from consensus degradation (one consistent pair, the chain case or a
  two-reading average) rather than only from extra devices; a direct-mode
  cycle follows the same status rule without the filter or side effects
  (Sections 2.5.1 and 2.5.3). The temperature code registers once through
  `watcher.add<sensors::Event::ReadingDone>(*reader, callback)`, where the
  callback takes `(base::F32, SensorGroupStatus)` and is a lambda capturing
  the temperature state it updates; the argument pack is five bytes, so it
  travels by value (Section 1.3.1). [C]
- The reader owns no task and therefore no watcher of its own: its
  constructor takes the `base::Watcher&` of the `temperature` task that creates
  it, keeps the reference for the deadline watches, and registers the four
  `one_wire` completion events of its bus with lambdas that capture `this`,
  so each callback reaches its own reader and neither a temperature-module
  forwarder nor a shared group value is needed. The event handles and
  the live deadline handle are reader members, so a destroyed reader drops
  its subscriptions in one place, in the task where no callback can be
  running; the lambdas die with the handles before the reader's storage is
  released. [C]
- The 750 ms conversion wait is the reader's own one-shot deadline watch:
  when its `Convert T` write completes, the `WriteDone` callback arms a
  deadline 750 ms ahead through `add_deadline()` with a lambda capturing
  `this` and stores the handle over the previous, spent one; when the
  deadline passes, the temperature task's `dispatch()` runs the callback,
  which starts that group's scratchpad reads. Neither the wait nor the
  deadline state is visible to the temperature code, which only calls
  `read()` and dispatches `ReadingDone`; each group arms its own deadline, so
  the cycle's wait ends at the later one. The deadline callback never replaces
  its own handle: the next arming happens in the `WriteDone` callback of the
  next cycle or at reader destruction. [C]
- Filtering happens here: the delivered value is a 30 s exponential moving
  average over the actual interval between published values, so the loop
  sees the thermal lag rather than the 1/16 degC quantization. The first
  value initializes the filter; a cycle without a value leaves the state
  unchanged and delivers NaN (Section 2.9.2). [P]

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
 * @brief Operating mode of one temperature reader.
 */
enum class Mode : U8
{
    Normal, ///< Scheduled cycle with filter and error/publication side effects.
    Direct, ///< One-shot factory read with no filter, error or status effects.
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
class TemperatureReader : public base::IWatched<Event>
{
public:
    /**
     * @brief Creates the reader of one group and registers its callbacks.
     *
     * @note Called by the temperature entry for `Normal` readers, with the
     * task's watcher and the bus it fetched from `one_wire::get_bus` when the
     * task began, or by the `system_task` task for fresh `Direct` readers; the
     * reader keeps the watcher reference to arm its conversion deadline
     * watches, so the watcher must outlive it.
     *
     * @param[in] watcher Watcher of the owning task.
     * @param[in] which Group served by this reader.
     * @param[in] bus Bus of the group; the reader keeps the copy.
     * @param[in] mode Normal cycle or side-effect-free factory read.
     */
    TemperatureReader(base::Watcher& watcher, one_wire::Which which,
                      base::SharedPtr<one_wire::Bus> bus,
                      Mode mode) noexcept;

    /**
     * @brief Starts one cycle with a ROM search.
     *
     * @note The reader then advances only through its bus completion
     * callbacks and the conversion deadline watch it arms after the
     * `Convert T` write. A `Direct` reader produces one cycle and uses the
     * same consensus rule without filter, failure counters, `error_status`,
     * log, status snapshot or `cycle_count` updates.
     *
     * @return False while the previous cycle is still running.
     */
    bool read() noexcept;

    /**
     * @brief Interrupts and abandons the cycle in flight.
     *
     * @note Task context only; cancels the conversion deadline and the bus
     * request through `one_wire::Bus::cancel()`, clears the reader state and
     * ignores any queued completion. No `ReadingDone` is posted and no
     * filter, consensus, failure counter, `error_status`, status snapshot or
     * `cycle_count` update occurs. Idempotent when no cycle is in flight.
     */
    void cancel() noexcept;

    /**
     * @brief True while a cycle is in flight.
     */
    bool busy() const noexcept;

    /**
     * @brief Number of devices with a valid reading in the last completed cycle.
     *
     * @note Meaningful after `ReadingDone` and until the next `read()`; read
     * in the task that owns the reader (`temperature` for `Normal`, the
     * `system_task` for a factory `Direct` reader).
     *
     * @return Valid device count, 0 to 3.
     */
    U8 valid_count() const noexcept;

    /**
     * @brief Number of devices enumerated in the last completed cycle.
     *
     * @note Meaningful after `ReadingDone` and until the next `read()`; read
     * in the task that owns the reader.
     *
     * @return Enumerated device count, 0 to 8.
     */
    U8 total_count() const noexcept;

    /**
     * @brief Reports whether the last completed cycle's `Warning` came from
     * consensus degradation.
     *
     * @note Meaningful after `ReadingDone` and until the next `read()`; read
     * in the task that owns the reader. True for consensus degradation,
     * false for `Ok` or a `Warning` caused only by extra devices; when both
     * apply, true wins.
     *
     * @return True when consensus degradation contributed to the status.
     */
    bool consensus_warning() const noexcept;
};

} // namespace sensors

/**
 * @brief Maps `sensors::Event::ReadingDone` to its callback type.
 */
template <>
struct base::EventCallbackRegister<sensors::Event::ReadingDone>
{
    using Type = sensors::ReadingDoneCallback; ///< Cycle completion callback.
};
```

Recovery:

- A sensor group fault clears on the next valid complete read.
- A sensor warning clears on the next consistent read.
- ENV severe and CTRL severe both make the temperature layer request `Full`.
  [C]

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
  `ARR = platform::CLK.timer0_hz / PWM_HZ - 1` (3359 at 84 MHz). 0 maps to 0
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

The temperature control layer drives the fan layer through the three global
command setters, and the executor supplies terminal-command parameter
updates and the asynchronous tester. There is no per-channel interface object, no direct command setter
and no telemetry getter; status and telemetry reach the console through the
executor snapshot. `fan_control` owns a runtime copy of `Parameters`: `init()` installs the
build defaults and initializes the runtime-only `min_pwm[i]` and
`min_pwm_learned[i]` tail to zero and false with no flash access; the
system_task then calls `load_parameters()` in its initial startup to load the
seven persisted user fields with `recorder::load()`, falling back to the
module's build defaults when the returned pointer is empty. The executor never
supplies parameter values or pushes boot defaults. The tail is never
serialized, validated by the recorder or persisted across reboot; factory exit
clears and resets it. `set_parameters()` replaces the runtime copy on a
successful `update` (preserving the runtime learned tail carried in the
supplied runtime copy) and on factory exit with build defaults and
zero/unlearned floors; it is never used at boot. A console
`test fan` completed row updates the fan layer's own runtime floor in place,
and the system_task then snapshots `get_parameters()` to refresh the
temperature layer's runtime copy through `temperature_control::set_parameters`
without touching the recorder. `fan_control` never writes the recorder;
only the executor's terminal command persists (Section 2.13.8), and
`test fan` never persists either.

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
 * @brief Outcome of one channel in a factory fan test.
 *
 * @note Factory fan testing has no normal fan-fault mapping and never updates
 * learned floors or the recorder.
 */
enum class FactoryFanOutcome : U8
{
    Pass,          ///< Full-speed RPM and 50% drop and stop all passed.
    NoFg,          ///< No valid tach feedback appeared within 10 s.
    OutOfRange,    ///< Stable full-speed RPM outside 100-20000 RPM.
    UnderSpeed,    ///< Stable full RPM below 70 percent of nominal_rpm.
    Unstable,      ///< Speed did not stabilize during the full- or half-speed step.
    NoDrop,        ///< 50 percent duty produced no measurable RPM drop.
    StillRunning,  ///< FG remained active past the 1 s EN-off stop timeout.
    Canceled,      ///< Test canceled while this channel was in progress.
};

/**
 * @brief Events posted by the tester.
 */
enum class Event : U16
{
    FanTested,        ///< One normal test result row is ready.
    TestDone,         ///< A normal test has finished and posted all rows.
    FactoryFanTested, ///< One factory fan result row is ready.
    FactoryTestDone,  ///< A factory fan test has finished and left all fans off.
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
 * @brief Called when one factory fan test step commits a result.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). A canceled in-progress channel
 * reports zero for measurements not obtained, and untested channels emit no
 * row at all.
 *
 * @param[in] fan Fan number, 1 to 5.
 * @param[in] outcome Outcome class of the fan.
 * @param[in] full_rpm Stable full-speed RPM, or 0 when not measured.
 * @param[in] half_rpm Stable 50 percent RPM, or 0 when not measured.
 */
using FactoryFanTestedCallback =
    base::EventCallback<U8, FactoryFanOutcome, U16, U16>;

/**
 * @brief Called when the whole factory fan test sequence has finished.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). Posted after the last
 * `FactoryFanTested` or after a cancel with no further rows; all fans are
 * left off and `busy()` is false once it is posted.
 */
using FactoryTestDoneCallback = base::EventCallback<>;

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
 * @note Created by `init()` and handed to the executor through
 * `get_tester()`; calls come from the `system_task` task, events are posted from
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
     * @brief Starts an asynchronous factory test of all five fans.
     *
     * @note Shares `busy()` and `cancel()` with `test_one` and `test_all`.
     * Runs channels F1 to F5 sequentially through direct test control, which
     * bypasses the normal command start-floor clamp and `running_floor` while
     * still passing every upward change through the bottom-layer scheduler.
     * Each channel sets PWM to the build-default starting floor
     * (`FAN_DEFAULT_START_PWM`, 100 percent) while EN is off, enables EN,
     * waits up to 10 s for valid FG (`NoFg`), runs the FG-adaptive
     * bottom-layer scheduler to 100 percent and measures stable full RPM,
     * steps directly to 50 percent and measures stable half RPM, then
     * disables EN and waits up to 1 s for FG to stop (`StillRunning`). No valid FG within 10 s or FG loss
     * during the ramp, full-speed or half-speed measurement immediately
     * drives that channel `Off` (EN high, PWM 0), reports the matching
     * failure, skips the channel's remaining checks and leaves it off while
     * later channels continue. Pass requires full RPM in 100-20000 RPM and
     * at least 70 percent of build-default `nominal_rpm`, a measurable RPM
     * drop at 50 percent, and no FG after stop; stability and drop thresholds
     * are bench-tuned [P]. A channel failure does not stop the remaining
     * channels. Cancel immediately disables the in-progress channel, emits
     * `Canceled` only for it and no rows for untested channels. Completion
     * posts `FactoryFanTested` rows and then `FactoryTestDone`, leaves all
     * fans off, and performs no normal restore, learning or fault
     * publication.
     *
     * @return False when a test is already active.
     */
    bool test_factory() noexcept;

    /**
     * @brief Requests cancellation of the active test.
     *
     * @note Applies to normal and factory fan tests. The fan in progress
     * reports `Canceled` with rpm 0 (or the factory outcome row) and untested
     * channels emit no row; the normal test restores its saved command
     * (Section 2.8.4) except that a committed severe `NoFg` channel stays
     * `Off`, a factory test immediately disables the in-progress channel and
     * leaves all fans off, then the matching completion event follows.
     *
     * @return False when no test is active or cancellation is already pending.
     */
    bool cancel() noexcept;

    /**
     * @brief Reports whether a test sequence is active.
     *
     * @return True from an accepted `test_one`/`test_all`/`test_factory`
     * until its completion event is posted.
     */
    bool busy() const noexcept;
};

/**
 * @brief Replaces the runtime parameter copy used by the fan layer.
 *
 * @note Called by the executor's issuing terminal task after validation on
 * `update`, preserving the runtime learned tail carried in `parameters`, and
 * by the system_task on factory exit with build-default user fields and
 * zero/unlearned floors. Never called at boot: `init()` installs build
 * defaults and zero/false runtime tail, and the system_task's initial startup
 * calls `load_parameters()` to load the seven persisted fields. The complete
 * copy is replaced atomically under a short
 * critical section and takes effect on the next fan task step. A qualifying
 * completed console `test fan` row updates the fan layer's own runtime copy
 * in place before the system_task snapshots it for the temperature layer;
 * `set_parameters` is not called for that row.
 *
 * @param[in] parameters Runtime parameter copy; the fan layer uses
 * `nominal_rpm`, `max_rpm`, and the RAM-only per-channel `min_pwm` and
 * `min_pwm_learned`.
 */
void set_parameters(const Parameters& parameters) noexcept;

/**
 * @brief Returns the current runtime parameter copy.
 *
 * @note Task context only. The system_task uses this snapshot after a
 * completed `test fan` row to refresh `temperature_control::set_parameters`
 * with the new runtime floor without touching the recorder. The returned
 * copy includes the seven persisted user fields and the RAM-only
 * `min_pwm`/`min_pwm_learned` tail.
 *
 * @return Consistent runtime parameter copy.
 */
Parameters get_parameters() noexcept;

/**
 * @brief Enters the undervoltage hold and turns all fans off.
 *
 * @note Called immediately by the recorder task after undervoltage is
 * confirmed. Forces all five channels `Off`, cancels or overrides any active
 * test and normal fan command, and keeps all five channels stopped until
 * `release_undervoltage()` is called. The hold cannot be overridden by
 * temperature, fan-fault or self-test commands; the FG fault path does not
 * report while stopped.
 */
void hold_undervoltage() noexcept;

/**
 * @brief Leaves the undervoltage hold.
 *
 * @note Called by the system_task before the post-undervoltage
 * temperature re-enable and automatic self-test. Fan commands remain stopped
 * until normal arbitration issues new ones.
 */
void release_undervoltage() noexcept;

/**
 * @brief Re-applies the current effective fan outputs after a rejected glitch.
 *
 * @note Called by the recorder task after a low pulse shorter than the 1 ms
 * undervoltage debounce is rejected. The PA15 ISR already forced the pins off
 * on the low edge; this request makes the fan task rewrite the EN and PWM
 * outputs for its current logical command and state without changing any
 * command, fault, test or scheduler state. Task context only.
 */
void reapply_outputs() noexcept;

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
 * @brief Loads the seven persisted user parameters into the runtime copy.
 *
 * @note Called once by the `system_task` in its initial startup, after the
 * module init and task start and before the power-on self-test; task context
 * only. Calls `recorder::load()` (the first access may scan/recover flash
 * under the armed watchdog) and keeps the module's build defaults when it
 * returns null. Does not seed the recorder, write flash or call
 * `set_parameters()`. The runtime learned tail stays zero/false.
 */
void load_parameters() noexcept;

/**
 * @brief Initializes the fan channels and creates the tester.
 *
 * @note Init phase only; opens EN, PWM handover and FG resources, registers
 * the fan task and the FG edge interrupts, and installs build-default
 * parameters with a zero/false runtime learned tail and no flash access.
 * Persisted parameter loading happens later in `load_parameters()`.
 */
void init() noexcept;

} // namespace fan_control

/**
 * @brief Maps `fan_control::Event::FanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FanTested>
{
    using Type = fan_control::FanTestedCallback; ///< Fan result callback.
};

/**
 * @brief Maps `fan_control::Event::FactoryFanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FactoryFanTested>
{
    using Type = fan_control::FactoryFanTestedCallback; ///< Factory row callback.
};
```

`TestDone` and `FactoryTestDone` use the primary `EventCallbackRegister`, which
maps them to the nullary `TestDoneCallback` and `FactoryTestDoneCallback`.
`FanTested` and `TestDone` are posted from the `fan` task for normal tests;
`FactoryFanTested` and `FactoryTestDone` are posted from the same task for
factory fan tests. The test steps take seconds, so the `system_task` task
dispatches each row before the next one is posted.

Setter and command semantics:

- `set_parameters` stores the runtime copy under a short critical section
  shared with the fan task's reads, so the fan task sees one consistent set on
  its next 100 ms cycle or test step. The issuing terminal task calls it after
  a validated `update` with the runtime copy whose learned tail is preserved,
  and the system_task calls it on factory exit with build-default seven user
  fields and zero/unlearned floors; it is never called at boot or on entry
  into a factory run. The fan layer's own qualifying console-test learned
  update changes the same runtime copy in place and the
  system_task reads `get_parameters()` for the temperature copy (Section
  2.8.3). Automatic power-on and recovery tests never update learned values or
  the recorder.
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
  conservative build value `FAN_DEFAULT_START_PWM` (100% [C]) while unlearned.
- Direct test control paths (`Tester::test_one`, `test_all` and `test_factory`)
  present explicit target duties to the bottom-layer scheduler without
  applying the normal command `Percent` start-floor clamp or
  `running_floor`. This keeps the normal self-test search starting at 5% and
  the factory fan test starting at the 100% build default while
  `FAN_DEFAULT_START_PWM` is 100%. Every upward test step still passes
  through the bottom-layer scheduler.
- A channel with no valid detection data (no valid FG measurement since boot)
  cannot take a speed request. A `Percent(p)` request, including `Percent(0)`,
  is replaced by `Full` and stored as `Full`, reported as
  `DefaultFull`; the channel stays `Full` until the next setter call, even if
  valid FG data arrives in between. `set_stop` still stores `Off` with status
  `Off`, and `set_full` stores `Full` with status `Applied`.
- A severe fan fault on any channel forces all five effective commands to
  `Full`, except that a channel with severe `NoFg` stays `Off` and cannot be
  re-driven by any command or global arbitration; under a non-`NoFg` severe
  fault a request other than `Full` on a healthy channel reports `FaultFull`,
  with effective command `Full`, while a `set_full` request reports
  `Applied`. A channel with severe `NoFg` reports `Off` with status `Off` for
  every setter.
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
  marked severe `NoFg` and the channel is driven `Off` immediately; the other
  channels are forced `Full` through the bottom-layer scheduler
  (Section 2.7.5).
- Every 100 ms loop decision writes one `debug` log row per channel under the
  `fan_control` token: channel, state, target percent or RPM, measured and
  filtered RPM, error, feedforward, P/I terms, requested and applied PWM,
  effective floor, deadband hold/hysteresis state, integrator freeze and
  anti-windup state, scheduler pending/changed state, and the 1%-drop and step
  rate. It uses the nonblocking log stream and drops the whole row when the
  stream cannot accept it. [C]
- The exact `Kp`/`Ki` values, deadband values and loop period are tuning
  parameters. [P]

#### 2.7.3 Start, stop and restart

1. `Off` or stopped channel -> `Percent(p > 0)` or `Full`:
   - The bottom layer staggers the channel starts one at a time and sets the
     start duty to the effective floor before pulling EN low.
   - `Starting` holds that duty until valid FG appears; it then enters
     `Running` (`Percent`) or `Full` with the bumpless handoff above.
   - No valid FG within the startup grace marks the channel severe `NoFg`
     and drives that channel `Off`; the other non-`NoFg` channels are forced
     `Full` through the bottom-layer scheduler (Section 2.7.5).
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
   - `Full` forced by overtemperature, a severe full-speed fault (full-speed
     bit set) or default-full follows the same bottom-layer order. A channel
     with severe `NoFg` is never driven by any of these forces and stays
     `Off`; all other non-`NoFg` channels are driven `Full` through the
     scheduler.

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
  bad-FG channel's remaining upward paths, a channel completing its startup
  grace, fault or default `Full`, and every other upward path except the
  severe `NoFg` channel which stays `Off`. [C]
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
- `Full` due to overtemperature or a severe full-speed fault (full-speed bit
  set) uses the same sequential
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
  valid FG within its startup grace raises severe `NoFg`.
- Severe `NoFg` on any channel immediately drives that channel `Off` (EN
  high, PWM 0) and keeps it stopped. No global `Full`, overtemperature,
  sensor-severe, other fan fault or setter can re-drive it; it recovers only
  through a completed `test fan` or a restart self-test. Every other
  non-`NoFg` channel is forced `Full` through the bottom-layer anti-inrush
  scheduler. If several channels have severe `NoFg`, all of them stay `Off`
  and the remaining channels are `Full`; if all five have severe `NoFg`, all
  five are stopped. A self-test that finds no FG ends with that channel `Off`.
  [C]
- Other severe fan faults retain the all-five `Full` rule, except that any
  channel with severe `NoFg` remains `Off`. Faults remain severe and FAULT
  solid until cleared by a completed test or restart self-test.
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
  `Full`, including the faulted channel, except that a channel with severe
  `NoFg` stays `Off` and cannot be re-driven; all non-`NoFg` channels are
  forced `Full` through the bottom-layer scheduler. [C]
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

- Automatic at power-on, after the startup gate, and recovery after factory
  exit; each tests all five fans and the self-test itself updates only their
  fan faults. It does not update learned parameters, the recorder cache or the
  persisted record; only a user-initiated console `test fan` updates runtime
  learned floors, and no self-test persists them. During factory `Exit`
  recovery, temperature and sensor modules are enabled and may publish
  `SensorWarning`, `SensorSevere` or `Overtemperature`; the self-test's own
  effect updates only fan faults. [C]
- Console command `test fan {1|2|3|4|5|all}` during normal operation. `all`
  tests all five; a single number tests that channel. The command is an
  exclusive `Test` command admitted by the executor; its terminal task sends
  `TestFanStart` to the `system_task` task, which starts the asynchronous
  `Tester::test_all()` or `Tester::test_one(fan)`. The issuing terminal task
  keeps the console response open, formats and writes one row per `FanTested`
  event through its Tty output stream, and ends the response on `TestDone`.
  There is no save step and no persistence threshold. [C]
- `fan_control` does not decide when a self-test starts: the `system_task` task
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
- A console-triggered test is cancelable with Ctrl-C on its issuing console
  only; Ctrl-C on the other console affects only that console's own command
  or token wait. The factory `abort`/Ctrl-C exception is limited to factory
  execution. The power-on test is not cancelable from a console because the
  console is not available yet. [C]
- Undervoltage aborts the test immediately through the recorder's fan hold
  (Section 2.11). Overtemperature or a severe full-speed fault (severe
  non-fan fault whose full-speed bit is set) also aborts a running test. The
  `system_task` reads `temperature_control::get_status()` on demand while a
  test runs and issues the abort. Completed fan rows and their fault updates
  stay committed; the fan in progress emits a `Canceled` row, with detail
  `Undervoltage` for undervoltage or `Canceled` for the other aborts, and
  restores its pre-test fault, except that an already committed severe `NoFg`
  result stays `NoFg` and the channel stays `Off`. The fan hold keeps all
  outputs off during undervoltage until the recovery gate releases it. [C]
- Starting a self-test calls `led::disable_test` for both LEDs, so any test
  blink ends and the LEDs show their automatic patterns while the test runs;
  a console `test fan` after startup leaves READY solid, while a power-on,
  UV-recovery or factory `Exit` recovery self-test keeps READY blinking until
  `TestDone`; factory confirmation and hardware steps outside recovery keep
  READY `On`. [C]
- `test factory` is an executor command flow, not a module, and uses
  `Tester::test_factory()` for its fan step (Section 2.15). It does not run
  this normal self-test and the two cannot run at the same time. [C]
- The channel under test is detached from speed-control logic and has its fan
  fault cleared so a replaced fan can be verified. The other four channels
  keep the live temperature and fan-fault arbitration, including global `Full`
  from a severe channel or from overtemperature. Non-fan severe faults whose
  full-speed bit is set and overtemperature remain above the test and abort it;
  a severe storage fault has the bit clear and does not abort the test. A
  completed test result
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
   pre-test fault unless this test has already committed a severe `NoFg`
   result (step 4, 5, 6 or 7); once detected, `NoFg` is final and cannot be
   changed into `Canceled` or restored/redriven by a racing cancel.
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
   that produced stable FG. If 100% is reached without any valid FG, this is
   immediately severe `NoFg`: drive the channel `Off` (EN high, PWM 0), commit
   a `severe,no_fg` row, skip steps 5-8 and leave the channel off; it is never
   restored or redriven by the test. The search is bounded by reaching 100%
   (about 95 s from 5% at 1%/s); any shorter search-to-failure bound is a
   tuning parameter (OI-13). [C]
5. Ramp to 100% PWM through the bottom-layer scheduler. With valid FG the
   same runtime FG-adaptive scheduler from Section 2.7.4 decides every step
   and interval; there is no self-test-specific fixed profile. Valid FG that
   shows no measurable speed response to a step falls back to the
   1%-per-second staircase, not to a fault. If FG is lost at any time during
   the ramp, immediately drive the channel `Off`, commit severe `NoFg`, skip
   steps 6-8 and keep the channel stopped and never redriven. [C]
6. Wait for speed stability: the change over 1 s is less than 2% of
   `nominal_rpm`, held for 2 s, with valid FG present. If FG is lost during
   stability waiting, immediately drive the channel `Off`, commit severe
   `NoFg`, skip steps 7-8 and keep it stopped. [C]
7. Measure RPM over the stability window with valid FG present. If FG is lost
   during measurement, immediately drive the channel `Off`, commit severe
   `NoFg`, skip step 8 and keep it stopped. [C]
8. Classify at 100% PWM only if the channel still has valid FG and a stable
   measurement; the no-FG outcome was already committed at step 4, 5, 6 or 7:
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
   - No stable speed within 30 s after PWM reaches 100% with valid FG:
     severe, detail `unstable`. The 30 s limit is a tuning parameter and
     covers the settle time of a large fan. [C]
9. Restore the fan's saved command through the bottom-layer scheduler and
   reattach it to speed control, except that a channel whose result is severe
   `NoFg` is not restored or redriven and stays `Off`. A downward or stop
   restore is immediate; an upward restore passes through the runtime
   FG-adaptive rate or the 1%-per-second FG-less default. [C]

#### 2.8.3 Learning per-fan `min_pwm`

Each channel owns its learned minimum start PWM and learned flag:
`min_pwm[i]` and `min_pwm_learned[i]` for channel `i` in F1-F5. Only a
qualifying completed console-triggered `test fan` row for that channel updates
it: the row has valid FG, a stable start below 100% and a full-speed RPM in
100-20000. A no-FG result, a start only at 100%, an unstable or out-of-range
result leaves the channel's stored values unchanged. For a qualifying row:

```text
min_pwm_new[i] = clamp(first_start_pwm[i] + 5, 0, 100)
```

- The characteristic values are stored per fan because fan environment,
  tolerance and wear differ even within one fan model; only nominal
  information such as `nominal_rpm` is common to all five channels.
- `min_pwm_learned[i]` is a separate boolean stored with `min_pwm[i]`; zero is
  a valid learned value and is never used as the "not learned" sentinel. [C]
- Learning runs independently for every qualifying completed test row of a
  console-triggered `test fan`: a single-channel test updates only that
  channel, and `test fan all` updates each channel as its own test completes.
  It changes only the RAM-only runtime floor in `fan_control`. The automatic
  power-on and recovery self-tests, and the factory fan test, update only
  their own faults and leave every channel's `min_pwm[i]` and
  `min_pwm_learned[i]` unchanged; the recorder cache and persisted record are
  never touched by any self-test. A channel updates only when it produced a
  valid stable start below 100% and a full-speed RPM inside the 100-20000 RPM
  range; a fan with no FG, a fan starting only at 100%, or an out-of-range
  full speed leaves its own stored values unchanged. Other channels' learned
  values are never modified by that channel's result. [P]
- The search target rises in 5% stages; while FG is absent the scheduler
  applies those stages at the default 1 percentage point per second and the
  recorded start duty is the first applied duty that produced stable FG. The
  learning margin is 5 percentage points and the result is clamped to
  0-100. [C]
- After a qualifying completed result `fan_control` updates its own runtime
  copy's `min_pwm[i]` and `min_pwm_learned[i]` in place, never touching the
  recorder. The system_task then snapshots `fan_control::get_parameters()` and
  refreshes the temperature layer's runtime copy through
  `temperature_control::set_parameters`, so the shared floor in the
  temperature layer matches the fan layer. There is no save step, no
  persistence threshold and no `save_failed` row; `update` is the only command
  that persists parameters, and a completed `test fan` row cannot overwrite
  the staged or saved user fields because it changes only the RAM-only tail.
  [C]
- On first boot `min_pwm[i]` is 0 and `min_pwm_learned[i]` is false for every
  channel: each channel's runtime floor is the conservative
  `FAN_DEFAULT_START_PWM` (100% [C]) and each per-fan search starts at 5%
  through direct test control, which bypasses the normal command floor clamp.
  A reboot and factory exit lose/clear learned runtime floors back to this
  state. [C]
- On later tests with `min_pwm_learned[i]` true the search for that channel
  starts 10 percentage points below its stored value, at
  `max(5, min_pwm[i] - 10)`, in two 5% stages. This lets a healthy fan reduce
  its own learned value instead of forcing it upward by the margin on every
  test. [C]

#### 2.8.4 Result mapping

- These mappings apply to every self-test row. A single-channel test and each
  fan of an all-channel test use the same mapping: the tested channel's
  completed result determines its new fault; only a console-triggered test row
  updates runtime learned floors (Section 2.8.3), while an automatic power-on
  or recovery test row and a factory fan test update only the fan fault. [C]
- Pass: leaves the tested channel's fan fault cleared, including fan damage
  after replacement; no new fault. The result row is `pass,ok`.
- Warning: sets or updates a warning for the tested channel. If no severe
  fault is active, FAULT blinks and normal control continues. The result row
  is `warning,early_aging` for a marginal fan (90% to below 95% of
  `nominal_rpm`) or `warning,replace` for a fan below 90%. [C]
- Severe: sets a severe fault for the tested channel, FAULT solid; all
  non-`NoFg` channels are forced `Full`, and a channel whose result is severe
  `NoFg` ends `Off` and stays stopped. Another severe channel's effect is
  unchanged. The result row is `severe,no_fg`, `severe,unstable`,
  `severe,replace` (below 70% of `nominal_rpm` or start only at 100%), or
  `severe,out_of_range` (full speed outside 100-20000 RPM). [C]
- The worst result across the tested channels sets the aggregate test
  outcome; each channel keeps its own fault level and reason. The aggregate
  fan fault is the worst level across all five channels. If another channel
  remains severe, the aggregate stays severe and all non-`NoFg` fans remain
  `Full` (a severe `NoFg` channel remains `Off`) even after this channel
  clears.
- Cancel or abort: restore the latest saved commands and pre-test state for
  the fan in progress, including restoring its pre-test fault cleared at test
  start, subject to the severe `NoFg` rule: if this test already committed a
  severe `NoFg` row for that channel, the result stays severe `NoFg`, the
  channel stays `Off`, and a racing cancel cannot turn it into `Canceled` or
  restore/redrive it. Do not create a new fault from an incomplete fan;
  other channels retain their faults. Completed fan rows remain committed and
  only those rows update faults and, for a console-triggered test, their own
  channel's learned values. A fan canceled before any committed row emits
  `canceled,canceled` (or `canceled,undervoltage` for undervoltage) with
  `rpm` 0 and the `start_pwm` found so far or 0; untested fans emit no rows.
  The in-progress channel's `min_pwm[i]` and `min_pwm_learned[i]` are
  unchanged; completed rows keep their own learned updates. [P]

### 2.9 Temperature control

`temperature_control` is the temperature-only module; it does not run
self-test, factory, parameter-manager or console logic. It owns the
`temperature` task (priority 6), the two DS18B20 sensor cycles, the
temperature filter consumption, the adaptive outer loop, the thermal and
sensor-severe protection, and the integer status snapshot consumed by the
executor.

#### 2.9.1 Module boundary and interface

- `init()` installs the module's build defaults and the zero/false runtime
  `min_pwm`/`min_pwm_learned` tail with no flash access, registers the
  `temperature` task and starts disabled with output masked and no sensor
  cycle running. It creates no reader yet. The `system_task` calls
  `load_parameters()` once in its initial startup to load the seven persisted
  user fields through `recorder::load()`; when the pointer is empty the module
  keeps its own build defaults without seeding the recorder. The issuing
  terminal task calls `set_parameters()` after a validated `update` and before
  the recorder update (with no rollback on recorder failure or undervoltage
  block), the system_task refreshes the copy after each qualifying completed
  console `test fan` row, and factory exit resets it; automatic and factory
  tests never learn. The executor never supplies parameter values or calls
  `set_parameters()` at boot.
- The `temperature` task obtains both `one_wire::Bus` copies at its entry,
  creates one normal `sensors::TemperatureReader` per group with the task's
  watcher, and starts no cycle until `enable()`. While enabled, when both
  readers deliver `ReadingDone` for a cycle the task updates the group reading
  and status snapshot, increments `cycle_count`, and starts the next cycle on
  both readers; cycles therefore run back to back while enabled, independent
  of the 5 s control timer.
- `enable()` and `disable()` are the only commands that reset the loop and
  sensor scheduling. `enable()` starts a fresh `Off` loop and a fresh sensor
  cycle, resets its status snapshot to the pre-sampling state, sets
  `enabled = true`, clears the overheat latch, and does not restore the
  previous output, loop state, adapted gains or an old frozen snapshot. Until a complete
  post-enable cycle has produced usable readings from both groups, each
  evaluation selects `Full` as the fallback without setting the overheat latch
  or counting a sensor fault; after the first valid new cycle the normal loop
  runs. Calling `enable()` while already enabled changes nothing.
- `disable()` is nonblocking and may be called from any task context other
  than the temperature task itself (at undervoltage or factory `yes`).
  It atomically masks temperature command application under a short
  priority-2 `BASEPRI` critical section; no command computed before the call
  can apply after it. It does not issue a fan command or touch the fan layer's
  outputs; callers stop fans explicitly (the recorder's undervoltage hold, or
  the confirmed factory entry sequence). It clears the overheat latch,
  publishes/clears `Overtemperature` as needed, wakes the temperature task to
  interrupt and abandon any in-flight sensor cycle, and schedules no further
  cycle until the next `enable()`. Abandonment cancels
  the conversion deadline and bus request through `TemperatureReader::cancel()`
  and `one_wire::Bus::cancel()`; the cycle posts no `ReadingDone` and updates
  no filter, consensus, failure counter, status snapshot, `error_status` or
  `cycle_count`. The last completed readings and `cycle_count` stay frozen in
  `TemperatureStatus` with `enabled = false`; an empty pre-sampling snapshot
  has both `SensorGroupReading::flags` empty (`PublicationFlag::HasValue`
  clear) and all counts 0. Calling `disable()` while already disabled changes
  nothing.
- `get_status()` returns the integer `TemperatureStatus` snapshot copied under
  a short priority-2 `BASEPRI` critical section; the snapshot fields are the
  last completed normal cycle's group readings (nearest 1/16 degC),
  `cycle_count`, the overheat latch and `enabled`. There is no status event or
  status-source object; the system_task reads `get_status()` on demand when it
  needs a snapshot, for status output or self-test abort, and never polls it
  for factory display.
- `set_parameters()` stores the runtime parameter copy under a short
  priority-2 `BASEPRI` critical section and takes effect on the next 5 s
  evaluation. The issuing terminal task calls it after a validated `update`
  (seven user fields plus the preserved runtime learned floors) before
  `recorder::update()`, with no rollback if recording fails or is blocked, the
  system_task calls it after each qualifying completed console `test fan` row
  (refreshed from `fan_control::get_parameters()`), and on factory exit with
  build-default seven user fields and zero/unlearned floors. It is never called at boot. It
  does not reset PID history or adapted gains; the next evaluation clamps `u`
  to the new limits and recomputes `running_floor`. The module uses
  `target_temp`, `stop_temp`, `overheat_temp`, `min_speed_percent`,
  `min_pwm[0..4]` and `min_pwm_learned[0..4]`; it never writes the recorder.
- Every enabled 5 s evaluation writes one `debug` decision log under the
  `temperature_control` token with the inputs, state, error, trend,
  `running_floor`, deadband result, aggressiveness, PID terms, `du`,
  saturation/anti-windup effect, `u` or `Full`/`Stop`/latch/fallback result,
  and any gain adaptation before/after values. Overheat latch set and clear
  are logged at the same transition under the same token. The log call is
  nonblocking and never delays the control task.
- `temperature_control` publishes and clears its own `Overtemperature`
  entry in `error_status` at the overheat latch transition, in the temperature
  task context. It never calls `executor`, runs no self-test/factory state and
  keeps no console or persistence state. It issues the three global
  `fan_control` commands directly from the temperature task, including the
  sensor-severe and overheat `Full` protection.

```cpp
namespace temperature_control
{

inline constexpr base::StringView LOG_MODULE_NAME =
    "temperature_control"; ///< Log module token.

/**
 * @brief Copies the current temperature parameter fields.
 *
 * @note Task context only; the copy is taken atomically under a short
 * priority-2 `BASEPRI` critical section.
 *
 * @return Runtime copy of the shared parameter record fields used here.
 */
Parameters get_parameters() noexcept;

/**
 * @brief Copies the latest integer temperature status.
 *
 * @note Task context only; returns the last completed normal cycle snapshot,
 * frozen while disabled, with the current `enabled` and overheat latch. The
 * system_task reads it on demand, not by polling.
 *
 * @return Latest status snapshot.
 */
TemperatureStatus get_status() noexcept;

/**
 * @brief Replaces the temperature parameters used by the loop.
 *
 * @note Called by the system_task after a successful `update` with preserved
 * runtime learned floors, after a console-triggered learned self-test row
 * refresh, and on factory exit with build defaults and zero/unlearned floors.
 * Never called at boot. Takes effect on the next 5 s evaluation without
 * resetting PID history or adapted gains.
 *
 * @param[in] parameters Runtime parameter copy; the loop keeps `target_temp`,
 * `stop_temp`, `overheat_temp`, `min_speed_percent`, and the RAM-only
 * per-channel `min_pwm` and `min_pwm_learned`.
 */
void set_parameters(const Parameters& parameters) noexcept;

/**
 * @brief Enables temperature control from a fresh state.
 *
 * @note Caller context at startup completion or in the `system_task` task
 * after an undervoltage recovery gate. Starts a fresh `Off` loop and fresh
 * sensor cycle, clears the overheat latch and sets `enabled`; the previous
 * output, loop state and adapted gains are not restored. Until the first
 * complete post-enable cycle with usable readings from both groups, the loop
 * selects `Full` as a fallback without setting the overheat latch.
 */
void enable() noexcept;

/**
 * @brief Disables temperature control and stops sensor cycles.
 *
 * @note Task context other than the temperature task. Nonblocking; atomically
 * masks output, clears the overheat latch, abandons any in-flight sensor
 * cycle and starts no new cycle until `enable()`. It issues no fan command;
 * callers stop fans explicitly (undervoltage hold or factory `yes`). The
 * last completed snapshot stays frozen with `enabled` false.
 */
void disable() noexcept;

/**
 * @brief Loads the seven persisted user parameters into the runtime copy.
 *
 * @note Called once by the `system_task` in its initial startup, after the
 * module init and task start and before the power-on self-test; task context
 * only. Calls `recorder::load()` (the first access may scan/recover flash
 * under the armed watchdog) and keeps the module's build defaults when it
 * returns null. Does not seed the recorder, write flash or call
 * `set_parameters()`. The runtime learned tail stays zero/false.
 */
void load_parameters() noexcept;

/**
 * @brief Initializes the temperature control module.
 *
 * @note Init phase only; installs build-default parameters with a
 * zero/false runtime learned tail and no flash access, and registers the
 * `temperature` task. Starts disabled with no sensor cycle. Persisted
 * parameter loading happens later in `load_parameters()`.
 */
void init() noexcept;

} // namespace temperature_control
```

There is no `StatusSource`, status event or callback type. Event callbacks are
not used for status; the system_task reads `get_status()` on demand for
`SystemStatus`/`FaultState` and self-test abort. There is no factory status
display polling.

#### 2.9.2 Inputs and outputs

Inputs:

- `T_ctrl` and `T_env`: the filtered CTRL and ENV group averages delivered by
  the sensor module's `ReadingDone` events, one per group and cycle, already
  filtered by the 30 s exponential moving average (Section 2.5.3).
- `target_temp`, `stop_temp`, `overheat_temp`, `min_speed_percent`, and the
  per-fan `min_pwm[i]`, `min_pwm_learned[i]` for F1-F5, from the module's
  runtime parameter copy loaded in `init()` and refreshed through
  `set_parameters()` on a validated terminal `update`, each qualifying
  completed console `test fan` row refresh and factory exit.
- The 5 s control timer, completed enabled sensor cycles, and
  `enable()`/`disable()` transitions.

Outputs:

- The global fan command through `fan_control::set_stop()`,
  `set_speed(percent)` and `set_full()` while enabled; `disable()` itself
  issues no fan command. The per-channel effective results and fault
  arbitration stay in `fan_control` (Section 2.7.1).
- The integer `TemperatureStatus` snapshot read through `get_status()`; the
  system_task reads it on demand for `SystemStatus`/`FaultState` and self-test
  abort, while this module publishes its own `Overtemperature` condition and
  `temperature_control` decision logs.

`Full` is the fallback when either group has no completed post-enable reading
or any group is `Severe`; a sensor-severe `Full` does not set the overheat
latch. Before the first completed cycle the snapshot has no values
(`PublicationFlag::HasValue` clear in both group readings). There is no
temperature-to-RPM table and no fixed curve. [C]

#### 2.9.3 Baseline state machine

When enabled, the temperature layer evaluates every 5 s on the same evaluation
for protection and PID; there is no separate fast protection path. The period
is a tuning parameter; if bench response is too slow, the interval may be
shortened. While disabled the loop issues no fan command, keeps `state` in
`Off`, performs no evaluation or logging, and holds no overheat latch. [P]

```text
if not enabled:
    return

if CTRL or ENV group is Severe:
    if state != Off:
        history_valid = false
    output Full
    return

if no completed post-enable readings for both groups:
    output Full
    return

if T_ctrl >= overheat_temp:
    state = OverheatFull
    over_temperature = true
    u = 100
    output Full
    return

if state == OverheatFull and T_ctrl > overheat_temp - 2:
    over_temperature = true
    output Full
    return

if state == OverheatFull:
    state = Modulate
    over_temperature = false
    u = 100
    seed_history_at(u, T_ctrl)

if T_ctrl <= stop_temp:
    state = Off
    over_temperature = false
    u = 0
    history_valid = false
    output stop
    return

if state == Off and T_ctrl < stop_temp + 2:
    over_temperature = false
    output stop
    return

if state == Off:
    state = Modulate
    u = running_floor
    seed_history_at(u, T_ctrl)
```

`output stop`, `Percent` and `Full` call `fan_control::set_stop()`,
`set_speed(percent)` and `set_full()` in the temperature task under the
command-application critical section that rechecks the output enable flag
after `disable()` has masked it. They are the only fan commands the module
issues; `disable()` issues none. `stop` opens the EN switches; PWM 0 alone is
not used for `stop_temp` because some fans do not stop cleanly at 0% duty. [C] The overheat latch is part of `TemperatureStatus.over_temperature`;
its set and clear publish/clear `Overtemperature` and are logged. A
sensor-severe `Full` does not set the latch. [C]

`u` is the target speed percentage. In `Modulate`:

```text
running_floor = max(effective_min_pwm, min_speed_percent)
error = T_ctrl - target_temp
trend = T_ctrl - T_ctrl_previous
dt = actual elapsed time since the previous evaluation
if abs(error) <= 0.5:
    refresh error_previous and trend_previous
    u = clamp(u, running_floor, 100)
else:
    aggressiveness = clamp(1 + max(0, T_env - target_temp) / 10, 1.0, 2.0)
    du = Kp * (error - error_previous)
       + (omit_outward_ki ? 0 : Ki * error * dt)
       + Kd * (trend - trend_previous)
    du = aggressiveness * du
    du = clamp(du, -du_max, +du_max)
    u = clamp(u + du, running_floor, 100)
    refresh error_previous and trend_previous
output speed(round(u))
```

- `dt` is the actual elapsed time between evaluations, not a fixed constant;
  the nominal period is 5 s. The first evaluation after seeding history uses
  the nominal 5 s `dt` for the integral term and produces no derivative kick
  from earlier history. [P]
- The deadband is fixed at +/-0.5 degC. [C]
- While holding inside the deadband, `u` and the published percentage stay
  unchanged, the previous error/trend values are refreshed, and the deadband
  period is ignored by the adaptation monitor. The floor clamp applies in both
  branches, so a raised `running_floor` takes effect on the next evaluation
  even inside the deadband. Constant conditions therefore produce a constant
  command; the loop must not limit-cycle. [C]
- `omit_outward_ki` is true when `u` is already at 100 and `error > 0`, or
  `u` is at `running_floor` and `error < 0`; only the outward integral term is
  omitted, while P/D remain so the loop can leave saturation. `u` clamping is
  the anti-windup bound of this velocity form. [C]
- `aggressiveness` is applied before the `du_max` clamp, so `du_max` bounds the
  final command step. `round(u)` rounds nonnegative `u` to the nearest integer
  percentage, 0-100. [C]
- `stop_temp` and `overheat_temp` hysteresis is 2 degC. [C]
- `effective_min_pwm` is the highest of the five channels' effective floors.
  Each channel's floor is its learned `min_pwm[i]` when `min_pwm_learned[i]`
  is true, otherwise the conservative `FAN_DEFAULT_START_PWM` (100% [C]). The
  fan control layer also applies each channel's own floor to normal commands,
  and the outer loop raises the shared command floor to the highest channel
  floor, so a channel with a higher learned floor raises the shared floor for
  all five channels. [C]
- `min_speed_percent` is a shared user parameter, 0-100 percent of `max_rpm`,
  default 0. It is an acoustic minimum running target speed, not a learned
  floor: the running lower limit is
  `running_floor = max(effective_min_pwm, min_speed_percent)`, so it can only
  raise the shared lower limit set by the per-channel start floors and never
  lowers it. Off due to `stop_temp`, overheat `Full`, fault `Full`, self-test
  and factory tests bypass `running_floor`. Self-test and factory direct test
  control also bypass the normal command start-floor clamp in `fan_control`
  (Section 2.7.1), so the normal self-test search still starts at 5% and the
  factory fan test at 100%; every upward output step still passes through the
  bottom-layer scheduler. [C]
- History seeding on entering `Modulate` sets `u = running_floor`,
  `T_ctrl_previous = T_ctrl`, `error_previous = error`, `trend = 0` and
  `trend_previous = 0`; on leaving overheat `u = 100` and the same seed at the
  current reading, then modulation adapts down. `stop_temp` stop resets `u`
  and PID history but keeps adapted gains. Sensor-severe recovery to
  `Modulate` reseeds history at `running_floor` to avoid a kick. `disable()`
  resets `u`, PID history and adapted gains to baseline. [C]
- The exact `Kp`, `Ki`, `Kd` and `du_max` values are tuning parameters. [P]
- `u` is a percentage of `max_rpm`: the fan layer maps it to
  `target_rpm = u * max_rpm / 100`. `nominal_rpm` is the feedforward and health
  reference, not the normal 100% target.
- Output `Full` calls `set_full()` and speed calls `set_speed(percent)`;
  `Full` bypasses `u` and drives 100% PWM.

#### 2.9.4 Adaptation

The loop uses velocity-form PID with a slow, bounded gain adaptation:

- Base gains `Kp`, `Ki`, `Kd` and `du_max` are build defaults tuned for the
  cabinet and target fan model. Adapted `Kp` and `Ki` are clamped to
  0.25x-4x of their base values. [P]
- ENV increases aggressiveness with the formula above: when the ambient is
  hotter than the target, the loop may take larger steps. The factor is
  clamped to 1.0-2.0 and applied before the `du_max` clamp. [P]
- The adaptation monitor runs on the same 5 s evaluations and ignores
  deadband-held periods:
  - Sign-change window: 120 s, 24 evaluations at 5 s, counting sign changes
    only outside the deadband. Four or more sign changes reduce `Kp` and `Ki`
    by 10%.
  - Large-error slow-trend: `abs(error) > 2 degC` and `abs(trend) < 0.1 degC`
    per 5 s sustained for 300 s increases `Ki` by 10%.
  - Changes clamp to the 0.25x-4x limits and appear in the same decision log
    row as the evaluation that produced them. [C]
- `Full` due to overtemperature bypasses adaptation and sets `u = 100`.
  After the overheat hysteresis clears, modulation reseeds history at `u = 100`
  with the current readings and adapts down; adapted gains are kept.
- `Off` due to `stop_temp` resets `u` and PID history but keeps adapted gains.
  On restart the loop seeds at `running_floor` and adapts up. `disable()`
  resets `u`, PID history and adapted gains to baseline; `enable()` starts
  from that fresh baseline. A sensor-severe `Full` recovery reseeds history.

The adaptation and PID must be validated against step responses and
sustained-load tests. The steady-state acceptance metric is requirements
Section 4.2: with a constant target and ENV temperature and a constant load,
the command settles and holds and CTRL stays inside the deadband. The gains,
the settling time and the final tuning remain open. [O]

#### 2.9.5 ENV role

- ENV is not only a display value. It increases the aggressiveness factor when
  it is above `target_temp`. [C]
- An ENV group severe fault forces `Full` directly through
  `fan_control::set_full()` while enabled, without setting the overheat
  latch. [C]
- ENV high alone does not change `stop_temp` or `overheat_temp`; both use CTRL
  only. [C]
- The aggressiveness formula is accepted provisionally and will be tuned
  during bench tests. [P]

### 2.10 LEDs

- READY on PF7, active-low:
  - Off before `led::init()`.
  - 1 Hz, 50% blink from `led::init()` until startup completes and the
    consoles become available (`TestDone`), including the startup gate, the
    power-on self-test, undervoltage and the recovery gate and recovery
    self-test.
  - Solid after startup completes, including when the system is in a fault
    state, during factory execution or running a console `test fan`. A console
    `test fan` after startup does not change READY.
- FAULT on PF6, active-low:
  - Off when normal.
  - 1 Hz, 50% blink for a warning.
  - Solid for a severe fault.
  - If both a warning and a severe condition are present, the severe pattern
    wins.
  - During undervoltage, show the severity of other active faults; if there are
    none, stay off. READY carries the undervoltage indication.
  - Overtemperature does not change FAULT by itself; existing fault patterns
    remain. [C]
- The `led` module owns the LED pins, the automatic READY/FAULT patterns, the
  pattern timing, the per-LED test blink and the factory LED test; no other
  module writes the LED GPIOs. Its public interface is only
  `led::init()`, `led::set(Id, Pattern)`, `led::enable_test(Id)`,
  `led::disable_test(Id)` and `led::test_enabled(Id)`, with `Id` selecting
  `Ready` or `Fault` and `Pattern` selecting `Off`, `On` (solid) or `Blink`
  (1 Hz, 50%). The module keeps module-static state, allocates nothing and
  owns a private priority-5 task whose entry and blink step are not exposed.
  All interface calls run in task context, except `init()` and the boot gate's
  `set()` calls, which run in the boot context before tasks start. [C]
- `led::init()` writes both output latches high before configuring the pins as
  outputs, sets READY's automatic pattern to `Blink` with its first half-cycle
  on and FAULT's to `Off`, and registers the private `led` task. The task
  sleeps 100 ms through the scheduler on the millisecond time base and uses no
  timer hardware; the blink pattern is one second total (500 ms on, 500 ms
  off, ten 100 ms phases starting on). Before `schedule::start_tasks()` the
  boot gate toggles READY through `led::set(Id::Ready, Pattern::On)` and
  `led::set(Id::Ready, Pattern::Off)` every 500 ms and restores
  `Pattern::Blink` after the gate passes; once tasks run, only the private
  task advances blink phases. [C]
- `led::set(id, pattern)` stores the automatic pattern even while a test is
  enabled on that LED, but the test blink masks it; without an enabled test
  the new pattern applies immediately, including the output latch write.
  Entering `Blink` resets its phase to on; writing the same effective pattern
  does not reset it.
- `led::enable_test(id)` enables a fixed 1 Hz, 50% test blink on that LED only,
  starting on and hiding its automatic pattern. `led::disable_test(id)`
  disables it on that LED and immediately shows its latest automatic pattern,
  including updates received while the test was active. The two LEDs are
  independent and both test blinks may be enabled at once. A test blink lasts
  until disabled, reboot, or entry into self-test, confirmed factory
  execution (`yes`) or undervoltage; those entries call `disable_test` for
  both LEDs. Factory confirmation before `yes` leaves the test blinks
  untouched. Factory execution masks the normal undervoltage supervisor (its
  dedicated UV test only reads `POWER_LOW` directly), so it never enters the
  undervoltage state and never clears a test blink for that reason. [C]
- `led::set`, `enable_test`, `disable_test` and `test_enabled` run in a short
  priority-2 `BASEPRI` save/restore critical section that updates the
  module-static state and, when the effective pattern changes, writes one
  output latch; they allocate nothing and block nowhere. A nested section at
  the same threshold is valid, so `error_status` calls
  `led::set(led::Id::Fault, pattern)` inside its own priority-2 section: the
  active-list update and the automatic FAULT target are atomic, and the
  lower-priority `led` task cannot interleave. Only `led` writes the LED
  pins. [P]
- Console command `test led {ready|fault} {on|off}` is an ordinary `Test`
  exclusive command executed by the executor: it blocks in execute-token
  acquisition while a conflicting command on the other terminal is active,
  rejects a same-terminal active or token-waiting request with `E_BUSY`,
  rejects with `E_BUSY` while factory execution including recovery holds the
  terminals, and rejects with `E_STATE` during undervoltage. It maps
  `on` to `enable_test(id)` and `off` to `disable_test(id)` through the `led`
  interface. For `status`, the executor reads `led::test_enabled()` live and
  returns `blink` while the corresponding test is enabled and `auto`
  otherwise; the executor's terminal formatter renders `led_ready_test` and
  `led_fault_test`. [C]
- The test blink is a bench aid and can hide a warning or a severe indication.
  It must not be left active in an equipment cabinet. [C]

### 2.11 Undervoltage supervisor

Undervoltage is the highest-priority event. The ISR cuts the fans directly;
the `recorder` task owns the supervisor state and the recovery gate.

`recorder::init()` owns the PA15 input before the startup gate: it enables
the GPIOA port clock with `gpio::enable_port_clock()`, configures
`POWER_LOW` (PA15) as a floating input with `gpio::configure_pin()`, registers
its handler on `platform::Irq::Exti15` through `platform::register_isr()` and
arms the PA15 both-edge line with `gpio::configure_pin_exti()` (Section 1.7).
The supervisor is armed from that point, and the boot gate polls the same
input.

ISR path:

1. PA15 EXTI on both edges, except while factory execution, including its
   recovery self-test, is active.
2. On a low level: force all five EN pins high, force all five PWM compare
   values to 0, set an atomic undervoltage flag and post the undervoltage
   event. The logical fan commands and fan-task state are not changed.
3. On a high level: post a release-observation event; the `recorder` task
   measures the continuous high time.
4. While factory execution, including recovery, is active the normal PA15
   undervoltage path is masked completely: no ISR cut, no flag, no event, no
   supervisor state, no hold, no gate, no abort, no recovery gate and no
   `Undervoltage`/`BlockedUndervoltage` result; factory steps and parameters
   continue. The mask is deliberate because a low level during ordinary
   factory steps is manual bench adjustment, not a loss of power; only the
   dedicated factory UV test step lowers the supply on purpose and observes
   the raw pin without unmasking this path (below). The flag is set in the
   same atomic interrupt-masked and scheduler-critical transition that grants
   the factory execute token and revalidates `Run`/`FaultFull`, so no PA15 ISR
   or recorder task can interleave between those checks and masking; a pending
   unconfirmed PA15 event is discarded once the mask activates, and a
   confirmed undervoltage state fails revalidation with the mask never set.
   The mask is cleared during factory cleanup on a confirmed decline or
   pre-change abort, or after recovery `TestDone`, before `FactoryFinished{}`
   is posted: the prompt and factory flag are cleared, the mask is cleared
   with a fresh normal 1 ms PA15 debounce resample, both sessions and normal
   service are restored, and the control terminal processes `FactoryFinished{}`
   and releases the token guard last. Clearing starts a fresh normal 1 ms PA15
   debounce so an input still low at that moment enters normal undervoltage.
   Normal boot has the full path active.

The factory UV test is the only PA15 observation outside the recorder
supervisor and never unmasks it. While the mask remains active, the
system_task reads the raw `POWER_LOW` pin level through `gpio::read_pin()` in
timed 1 ms polls and applies the same 1 ms low debounce and `T_recover`
continuous-high criterion to those sampled levels: a sample of the opposite
level clears the pending run, elapsed time is measured from the first sample
of a qualifying run, and a pulse shorter than the poll spacing can be missed
because the normal ISR/recorder path remains the sub-millisecond detector.
It touches no ISR flag or event, recorder supervisor state, fan hold,
recovery gate, temperature, LED, fan, recorder or system state and
publishes no `Undervoltage` entry; its only outcome is the factory UV step
pass/fail recorded as a `FactoryTest` entry with device
`Power` (Section 2.15). The normal supervisor stays masked until cleanup on a
confirmed decline, a pre-change abort or after recovery `TestDone`, before
`FactoryFinished{}` and the last token release.

The ISR does not wait for the scheduler, the console or the recorder. It is an
ordinary flash-resident handler. While the flash is idle, the only bounded delay
it can see from firmware is the 1-wire bit critical section of at most 100 us
(Section 2.4); the 1 ms budget includes it. [P] While an FMC erase or program
runs, no interrupt executes at all and the pending edge is serviced when the
operation completes (Section 1.4). [C]

During early startup, before `timer::init()` and `fan_control::init()` run,
the EN and PWM pins are still at their reset high-Z state. In that window the
ISR writes the EN latches high and the PWM compare values to 0; the EN value
takes effect when `fan_control::init()` selects output mode, and the compare
write takes effect once the timers run. Event posting is skipped until the
scheduler is running, but the atomic flag is always set.

Recorder task path:

1. Debounce the low level for 1 ms. The ISR has already cut the outputs on the
   edge; the debounce decides whether this is a real undervoltage or a glitch.
   [P]
   - Low pulse shorter than 1 ms: reject it as a glitch. Do not enter the UV
     state, do not call the fan hold, do not abort tests or temperature, do
     not publish `Undervoltage` and do not change LEDs; notify `fan_control`
     to re-apply the current effective command's EN and PWM outputs, restoring
     the logical pre-edge command. [C]
   - Low persists through the debounce: confirm undervoltage and continue
     with the steps below. [C]
2. Confirm undervoltage: call `fan_control::hold_undervoltage()` immediately
   in the recorder task. It forces all five channels `Off`, cancels or
   overrides any active test channel and normal fan command, and holds them
   stopped until recovery.
3. Post the gate transition to the `system_task` task. The system_task aborts
   any current normal operation, calls `temperature_control::disable()` so
   temperature output is masked, any in-flight sensor cycle is cancelled and
   abandoned, and no further cycle starts, and publishes the
   `Undervoltage` entry through the executor-owned condition. The sensor
   cycles do not continue. Clear both LED test blinks with `led::disable_test`
   and set READY's automatic pattern to `Blink`, so READY blinks and FAULT
   shows the other faults; the automatic FAULT target follows `error_status`
   with undervoltage excluded.
4. If a flash write is in progress, let the FMC operation finish. Do not start
   a new write.
5. Keep all fans off. Do not report FG faults while stopped.
6. Keep READY in `Blink`. Keep FAULT showing other faults.

The low-voltage threshold is fixed by the board: the TL431 divider sets it to
about 20 V. There is no firmware-adjustable threshold; PA15 is the only
indication. [C]

Release:

1. Wait for `POWER_LOW` continuously high for `T_recover` = `T_charge` +
   500 ms, about 600 ms. Any low level restarts the timer. This wait satisfies
   the startup gate; do not wait a second time.
2. When the gate passes, the `system_task` task releases the fan hold with
   `fan_control::release_undervoltage()`, then calls
   `temperature_control::enable()` first so temperature control starts a fresh
   `Off` loop and fresh sensor cycle; with no completed post-enable reading its
   first evaluation selects `Full` as the fallback, then runs the normal loop
   after the first valid new cycle. It then reruns the automatic self-test. The
   temperature output stays enabled through that self-test; the test channel
   remains detached under its normal self-test rule. READY stays in `Blink`
   through the release wait and that self-test, and returns to `On` only when
   the self-test completes.
3. Do not restore the pre-undervoltage speed, sensor cycle, interrupted test or
   previous temperature loop state.

Normal-voltage flash writes do not stop the fans. Only an undervoltage event
cuts the fans first. [C] During factory execution from token acquisition
through its recovery self-test, the entire normal undervoltage path is masked
as above (only the dedicated factory UV step reads raw `POWER_LOW`), and the
mask is cleared with a fresh normal 1 ms PA15 debounce resample during cleanup
on a confirmed decline, a pre-change abort or after recovery `TestDone`, before
`FactoryFinished{}` returns both terminals and the token guard releases last;
normal `update()`/`format()` outside factory still see the supervisor's
`BlockedUndervoltage`.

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
enum class StatusFlag : U8
{
    ProgramError = 1u << 0, ///< `PGERR` was raised during the call.
    ProtectError = 1u << 1, ///< `WPERR` was raised during the call.
};
DECLARE_FLAGS(StatusFlag);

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
    base::misc::Result<base::collection::Span<const base::types::Byte>, Error>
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
    StatusFlags erase(U32 page_address) noexcept;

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
    StatusFlags write(U32 address, base::Span<const base::Byte> bytes) noexcept;
};

/**
 * @brief Initializes the region and the FMC state.
 *
 * @note Startup only, before the first `recorder` access: sets `BPEN`,
 * creates the reader and leaves the FMC locked. Registers no interrupt.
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
| Region | Recorder geometry estimate from CMake (initial estimate: last 16 pages, `0x0801C000`-`0x0801FFFF`, 16 KB; OI-01) |
| Virtual address | Region start maps to 0; the API never exposes the physical base |
| Bit programming | `FMC_WSEN.BPEN = 1`; a program stores the bitwise AND with the stored data |
| Lock | `FMC_CTL.LK`; unlock writes `0x45670123`, then `0xCDEF89AB` to `FMC_KEY` |
| Wait states | `FMC_WSEN.WSEN` and `FMC_WS.WSCNT`, owned by `platform` (Section 2.1) |

`flashrom::init(base_address, size)` runs once in the boot sequence before
`recorder::init()`, the startup gate and the first recorder access (Section
1.7, step 6). It sets the bit-programming
enable the recorder's bitmap updates rely on: it unlocks the FMC, reads
`FMC_WSEN`, sets `BPEN` and writes the value back with `WSEN` unchanged, then
relocks with `CTL.LK`, creates the reader and publishes the region size. The
region base and size come from the recorder geometry estimate in the generated
configuration, so
`init` performs no arithmetic on a runtime input and a wrong pair is a build
defect.

`BPEN = 1` changes the programming rule: a program into bytes that are not
erased no longer raises `PGERR` by itself, the FMC stores the bitwise AND of
the written and stored data, and the manual states that no programming error
is generated. The bitmap therefore clears bits in place, and a torn or stale
block is caught by the read-back verification the recorder performs on every
write (Section 2.13.3), not by an error flag. `PGERR` stays armed for the
case where `BPEN` was lost, and `StatusFlag::ProgramError` reports it.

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
observe half-done. The destructor writes `LK = 1`, which relocks the flash
controller and clears every command bit in one store. Holding the writer is
the write permission of the region: `recorder` acquires it around one update,
first-access repair or factory format, performs the erase and program calls
and releases it, and no
other code path can command the FMC in between. A second acquisition returns
an empty pointer; a caller that holds the writer while it does unrelated work
keeps the region writable for that time and is a defect.

`erase(page_address)` erases the page that contains the virtual address and
requires 1 KB alignment. `write(address, bytes)` programs an erased span at a
2-byte-aligned virtual address; a word-aligned start programs 32-bit words,
and a `4n + 2` span ends with one 16-bit halfword, because the FMC accepts
word and halfword writes only. Both calls return `StatusFlags`.

`bytes` is an address-ordered byte sequence: byte `i` is programmed at virtual
address `address + i`, independent of the compiler's native byte order. For
each 32-bit word or final 16-bit halfword the writer assembles the logical
value from consecutive span bytes with byte 0 as its least significant byte
and converts that value to the native FMC data-register representation with
`base::bits::to_little_endian` at the same 16- or 32-bit width. The programmed
flash bytes therefore keep the little-endian target layout of the recorder
regardless of how the caller built the span; the input is never reinterpreted
as a native integer image.

One call runs this sequence:

1. Translate and guard the range (Section 2.12.5).
2. Check `STAT.BUSY`; the writer is the only FMC user, so a busy FMC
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
post. `ENDF` is read and cleared only by this sequence. `flashrom` never calls
`watchdog::feed()`: it also runs during boot loading before the watchdog is
started, and every `erase` or `write` return is the caller's cue to feed. The
recorder calls `watchdog::feed()` immediately after every writer operation
returns, including retries, verification failures, skipped candidates, old
cluster recycling and every error path (Sections 2.13.5 and 2.13.9). [C]

#### 2.12.5 Range guard and failure handling

The writer's virtual address space is the region, and a caller outside it is
a firmware defect, not a recoverable state: a write span or erase page that
leaves the region, or an address that breaks the required alignment, ends in
the abnormal reboot `platform::reboot_abnormal` (Section 1.4.1) before the
FMC is commanded, so a layout bug cannot erase or program the code region.
The reader reports the same mistake as `Error::OutOfRange` to its caller,
because a read cannot damage anything.

An error `StatusFlags` value is a data condition, not a defect: the recorder
owns the policy. Any abnormal block is skipped and a fresh copy is written to
another block; a bitmap write failure is retried once and, if the retry still
fails, the whole cluster is skipped (Section 2.13). A storage write failure is
published as a warning (`StorageWarning`) and a console write command returns
failure. `StatusFlag::ProtectError` means the page is write protected; the
design sets no write protection, so it indicates option-byte corruption and the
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
never early (NFR-016). One 322 ms worst-case operation leaves about 0.5 s
margin inside the 1.33 s shortest possible FWDGT timeout, while multi-op
update and format sequences feed between operations (Sections 2.13 and 2.16).
The paused `SteadyClock` consumes no freshness lease during the freeze, so
the 1 s freshness window is measured in active time. [C]

Between two operations of one writer the FMC stays unlocked; the lock state
adds no timing. A reader call during an operation is impossible by
construction, because the only core that could call it is frozen.

### 2.13 Recorder

#### 2.13.1 Geometry

The geometry follows from the frozen record layout: the record is the parameter
data plus schema and reserved fields; the block is at least record + CRC; the
cluster is an integer number of blocks; the region is an integer number of
clusters. The values below are the initial estimate. CMake passes the recorder
region estimate through `configure_file` into the generated board header; the
recorder derives cluster count, block offsets, slot counts, alignment and range
checks as compile-time constants from those inputs (Section 1.2). When the
first firmware map shows the actual flash usage, the region size is recalculated
and changed only in the CMake configuration; source code does not repeat the
geometry values. [C]

| Item | Estimate value | Constraint |
| --- | --- | --- |
| Erase unit / cluster | 1 KB (one flash page) | Fixed by the MCU |
| Block | 64 B | Write unit, `block >= record + CRC` |
| Blocks per cluster | 16 | `cluster = 16 * block` |
| Superblock | Block 0 of each cluster | One block |
| Data blocks | Blocks 1-15 | Fifteen record slots per cluster |
| Record | 38 B | Derived from the seven persisted user fields and schema |
| Block CRC | CRC-32, 4 B | Covers the block except the CRC field |
| Recorder region | Initial estimate: last 16 pages, 16 KB | 16 clusters, 240 record slots (OI-01) |
| Sequence | 16-bit | Circular comparison |
| Cluster skip | 16-bit, count 0-16 | Consecutive bad clusters following a cluster (Section 2.13.4) |

The initial region estimate is `0x0801C000`-`0x0801FFFF`, leaving 112 KB for
code and constants. This is an estimate only; OI-01 tracks recalculating it
from the actual map before the first build is frozen. [O]

The geometry is constrained at compile time to at least two clusters and at
most 18 clusters. With at least two good clusters the longest run of bad
clusters between two good clusters is `cluster_count - 2`, so a cluster count
up to 18 always fits the 0-16 skip encoding; a larger region requires a wider
skip field. A layout identifier derived at compile time from the geometry
(cluster count, cluster size, block size, record size and record schema) is
stored in each superblock so a firmware built for different geometry rejects
the old layout instead of misreading it (Section 2.13.4). [C]

#### 2.13.2 Record layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Record magic |
| 4 | 2 B | Record schema version, currently 2 |
| 6 | 2 B | `nominal_rpm` |
| 8 | 2 B | `max_rpm` |
| 10 | 2 B | `target_temp` (1/16 degC) |
| 12 | 2 B | `stop_temp` (1/16 degC) |
| 14 | 2 B | `overheat_temp` (1/16 degC) |
| 16 | 1 B | `name` length, 0-16 |
| 17 | 16 B | `name`, zero-padded to 16 B |
| 33 | 1 B | `min_speed_percent` |
| 34 | 4 B | Reserved, zero |

All multi-byte integer fields in the record and block layouts are stored in
explicit little-endian target byte order, independent of the compiler's
native byte order: the bytes at a field's listed offset are the little-endian
encoding of its value at the listed width. Serialization converts each
multi-byte field with `base::bits::to_little_endian` at that exact width
before emitting its bytes; decoding reads the field bytes and converts them
with `base::bits::from_little_endian` at the same width. Single-byte fields
(`name` length, `name` text bytes and `min_speed_percent`) are raw bytes.
The block CRC value is serialized little-endian in its 4-byte field.

The record is 38 B and stores only the seven persisted user parameters
(`name`, `nominal_rpm`, `max_rpm`, `min_speed_percent`, `target_temp`,
`stop_temp`, `overheat_temp`). Schema version 2 uses this seven-field layout;
version 1 carried the per-fan `min_pwm`/`min_pwm_learned` runtime bytes and is
rejected as an unknown schema (a format is required). The runtime-only
`min_pwm[1..5]` and `min_pwm_learned[1..5]` floors are owned by `fan_control`
in RAM and are never serialized. The record has no separate CRC; the block CRC
covers it. The user requirement is that CRC is a property of the block, not of
the record. [C]

Serialization is field by field from the seven persisted user fields of
`Parameters` (Section 4): the `name` length and text bytes are copied
explicitly, each multi-byte field is encoded with
`base::bits::to_little_endian` at its exact width, and the unused text bytes
and reserved word are written zero; no structure image is copied by `memcpy`,
so padding and `bool` representation cannot leak into the record. The
runtime-only `min_pwm`/`min_pwm_learned` tail is ignored on both
set and load; `load()` returns it as zero/false because it is not persisted.
Unknown schema versions are invalid records and are skipped like any abnormal
block.

Field validation happens at `recorder::update()`, not at load: `update` checks
the seven persisted `Parameters` user fields against the requirements ranges
and cross-field rules (Section 4.3) before writing; it does not validate or
serialize the runtime tail, and an invalid update is a caller defect. `load`
and recovery validate only the superblock layout identifier, record magic,
schema version and block CRC; once those match, the decoded seven user fields
are trusted without range, ordering or padding revalidation. [C]

#### 2.13.3 Block layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 38 B | Record |
| 38 | 22 B | Padding, left erased (`0xFF`) |
| 60 | 4 B | CRC-32 of bytes 0-59 |

Only the record and the CRC are programmed; the padding remains `0xFF` and is
included in the CRC calculation. This keeps the write short and avoids
programming erased bytes. The CRC is computed over the stored bytes 0-59 and
its 32-bit value is stored in explicit little-endian target byte order at
offsets 60-63 with `base::bits::to_little_endian` at 32-bit width; verification
computes the same byte-stream CRC, decodes bytes 60-63 with
`base::bits::from_little_endian` at 32-bit width and compares the two values.
CRC-32 (ISO-HDLC) is confirmed. [C]

A write is committed by:

1. Writing the record and CRC.
2. Verifying the read-back.
3. Clearing the bitmap bit from 1 to 0 in both copies, A first, then B.

Validity and allocation are separate. A block is a valid record when its CRC
verifies, and it counts as used when either bitmap copy shows 0 or its CRC
verifies. If power is lost after step 2 but before step 3, recovery still
accepts the new record and marks the block used; the previous record remains
valid until the new block verifies.

Every write is read back and verified. Any abnormal block is skipped and the
record is written to a fresh block; a block is never overwritten in place. An
abnormal block is a block that is not erased when selected for a write, or
whose program or read-back verification failed. Its bit is cleared in both
bitmap copies to retire it as used, and the same record is written to the next
free block; if no free block remains or the bitmap cannot be updated, the
write moves to a new cluster (Section 2.13.5).

Each bitmap copy update is read back and verified. If a bitmap write or its
verification fails, it is retried once. If the retry still fails, the whole
current cluster is skipped: the write abandons it and continues in the next
candidate cluster with a fresh copy of the record (Section 2.13.4 and Section
2.13.5). A retired block is never reused. [C]

When recovery falls back past an abnormal block, the recovered record is
written to a fresh free block (or a new cluster) by the same rules, subject to
the write lock and undervoltage block (Section 2.13.6). [C]

#### 2.13.4 Superblock layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Magic |
| 4 | 2 B | Merged state/sequence |
| 6 | 2 B | Data-block bitmap, copy A |
| 8 | 2 B | Data-block bitmap, copy B |
| 10 | 2 B | `skip`: consecutive bad clusters following this cluster |
| 12 | 2 B | `layout`: compile-time geometry/layout identifier |
| 14 | 50 B | Reserved |

Every multi-byte field in the superblock (`magic`, merged state/sequence,
bitmap copies A and B, `skip` and `layout`) is stored in explicit little-endian
target byte order at the width listed in the table. Encoding and decoding wrap
each field with `base::bits::to_little_endian` and
`base::bits::from_little_endian` at that exact width. The bitmap bit numbering
stays logical inside its 16-bit little-endian field: bit 0 is block 1 through
bit 14 is block 15, and bit 15 is unused; byte order never changes the
bit-to-block mapping. Reserved bytes 14-63 are written zero and ignored on
read.

- Sequence values:
  - `0xFFFF`: formatted but not active, or format-complete.
  - `0x0000`: invalid/reserved; recovery ignores every cluster with this
    sequence. Format clears old sequences to this value before erasing the
    region (Section 2.13.9).
  - `0x0001`-`0xFFFE`: valid.
  - `0xFFFE` wraps to `0x0001`.
- `layout` must equal the compile-time identifier derived from the current
  geometry and record schema (Section 2.13.1). A superblock with a different
  identifier is invalid for this firmware and is ignored by recovery and write
  selection; format rewrites it with the current identifier. A change of
  recorder geometry or record schema therefore requires a format instead of
  reinterpreting old blocks.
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
  sequence, the two bitmap copies being consistent with the CRC-valid data
  blocks and a decodable `skip` field. A superblock CRC would conflict with
  in-place bitmap updates. [C]
- `skip` is the number 0-16 of consecutive bad clusters immediately following
  this cluster in circular cluster order. It is encoded monotonically from
  `0xFFFF` by clearing bits from the least significant bit upward: `0xFFFF` = 0,
  `0xFFFE` = 1, `0xFFFC` = 2, `0xFFF8` = 3, `0xFFF0` = 4, `0xFFE0` = 5,
  `0xFFC0` = 6, `0xFF80` = 7, `0xFF00` = 8, `0xFE00` = 9, `0xFC00` = 10,
  `0xF800` = 11, `0xF000` = 12, `0xE000` = 13, `0xC000` = 14, `0x8000` = 15,
  `0x0000` = 16. Incrementing the count clears the next low 1 bit, which is a
  1-to-0 write under `BPEN`. A torn or noncanonical value decodes as the
  number of consecutive cleared low bits, capped at 16; a torn increment
  therefore yields either the old or the new count. [C]
- The next candidate cluster after an active cluster at index `i` is
  `(i + 1 + skip) mod cluster_count`. If a candidate fails activation, erase,
  superblock write or bitmap retry, the active cluster's `skip` is incremented
  up to 16 and the next candidate is tried; a count already at 16 leaves no
  candidate and the write fails. Format precomputes `skip` for every good
  cluster from the bad-cluster layout (Section 2.13.9). A reformatted or
  recycled cluster preserves its prior `skip`; a later runtime failure
  increments it lazily.
- Updating `skip` does not touch bitmap copy B, `layout` or the reserved bytes.
  The recorder reads the current aligned 32-bit word at offsets 8-11 (bitmap
  copy B at bytes 8-9 and `skip` at bytes 10-11), decodes both 16-bit fields
  with `base::bits::from_little_endian`, replaces `skip` with its new encoded
  value, builds the logical word with bitmap copy B in bits 0-15 and the new
  `skip` value in bits 16-31, converts it with `base::bits::to_little_endian`
  at 32-bit width and writes the whole aligned word through the single
  `Writer` under `BPEN`. Bytes 12-63 (the layout identifier and reserved
  bytes) are outside this word and are never programmed. Because the stored
  value is the bitwise AND, bitmap copy B is unchanged and only the next skip
  bit clears. The write is read back and verified under the same field
  encoding; a failure is retried once, and a still failing update is a storage
  write failure. [C]
- A candidate cluster is never the active cluster. If the formula
  `(i + 1 + skip) mod cluster_count` yields the active index `i`, no candidate
  remains and the write fails. A usable formatted layout therefore requires at
  least two good clusters, and every good cluster must reach a distinct good
  cluster with `skip <= 16`. [C]

#### 2.13.5 Write sequence

`update(parameters)` validates the seven persisted user fields (Section
2.13.8), persists them with a zero/false runtime tail as one fresh record, and
returns `Updated`, `BlockedUndervoltage` or `Failed`. It does not take a
record from the current read snapshot; a usable empty layout can receive its
first record. No failure reverts the argument or module setters, and the
previous read snapshot stays installed unless the new record commits.

1. Acquire the recorder write lock and ensure the first-access scan has
   completed. If undervoltage is active, return `BlockedUndervoltage` without
   changing the snapshot or raising a storage fault.
2. Select the active cluster:
   - Valid magic, sequence in `0x0001`-`0xFFFE`, matching `layout` and a
     decodable `skip`.
   - The resolved bitmap has at least one used block.
   - At least one CRC-valid data block.
   - Circular-newest sequence wins.
   - If no active cluster exists but the region has a usable formatted layout
     (at least two good clusters forming a valid skip chain), activate one
     with sequence `0x0001` and treat it as active; its first data block is
     written by step 4. If the region has no usable formatted layout, fail
     with `StorageWarning` (`Failed`); only `format()` establishes a layout.
3. Find the first free data block: the first bit that reads `1` in both
   bitmap copies and whose content is erased (`0xFF`). An abnormal block with
   non-`0xFF` content and an invalid CRC is skipped: retire its bit in both
   copies and continue with the next free block. A bitmap retirement follows
   the retry rule below; if it still fails, skip the cluster by step 5.
4. Write the record and CRC field by field to the selected block; verify the
   read-back. On a program or verification failure, retire the failed block
   in both bitmap copies (retry once on a bitmap failure; if the retry still
   fails, skip the cluster by step 5) and continue with the next free block.
   Once the read-back verifies, clear the good block's bit from 1 to 0 in
   both copies, A first then B, verifying each bitmap write; each bitmap write
   is retried once. If a bitmap write still fails after its retry, the whole
   cluster is skipped by step 5 and the record is written as a fresh copy in
   the next candidate cluster. The superblock cache is invalidated
   immediately after the bitmap commit changes a block state.
5. If the active cluster has no free block, or the cluster was skipped, open a
   new cluster:
   - Choose the next candidate: `(active_index + 1 + active.skip) mod
     cluster_count`; without an active cluster, start from the first usable
     cluster and try each usable cluster once. A candidate equal to the active
     cluster is not tried; if the formula yields the active index, no
     candidate remains and the write fails.
   - Verify the candidate is erased and formatted with the current `layout`;
     if not, erase it and write its superblock (magic, `layout`, sequence
     `0xFFFF`, both bitmap copies all `1`, preserved or computed `skip`,
     reserved zero, and every multi-byte field in the little-endian layout of
     Section 2.13.4), then verify. A candidate that cannot be erased, written
     or verified is bad: increment the previous active cluster's `skip` (up to
     16, verified whole-word update); a failed skip update after its retry
     fails the update with `StorageWarning`; then try the next candidate. An
     active `skip` already at 16 or a next candidate equal to the active
     cluster leaves no candidate.
   - Activate the candidate by writing the next circular sequence and verify.
     Invalidate the superblock cache immediately after activation.
   - Write the current record as a fresh first data block of the new cluster
     through step 4. If that write fails and cannot be committed in this
     cluster, treat the candidate as bad, increment the previous active
     cluster's `skip`, and try the next candidate.
   - After the new cluster has a committed block, erase and reformat the old
     active cluster. This is the "recycle after active has valid data" rule. A
     failure to erase or reformat the old cluster leaves it unusable; recovery
     ignores it and a future active cluster reaches it through the skip rule.
     [C]
6. Undervoltage does not interrupt a running FMC operation. The blocking
   boundary is superblock/record consistency: once a data record has been
   programmed and its read-back verifies, undervoltage still allows the writes
   that make the superblock agree with that valid record: clear its used bit in
   both bitmap copies (including the retry rule) and finish a stale-copy
   bitmap repair needed to reconcile the superblock with CRC-valid records.
   When superblock and record are consistent, stop and start no new write
   (new record, cluster activation, fallback rewrite, abnormal-block
   retirement or old-cluster recycle). A record that reaches this
   consistency boundary and verifies returns `Updated` even if undervoltage
   became active before that boundary; otherwise the call returns
   `BlockedUndervoltage` after the current write. A failed consistency write
   returns `Failed` and publishes `StorageWarning` without starting a cluster
   switch; the next recovery treats the verified block as used by its CRC
   rule. Undervoltage itself is not a storage fault and does not publish one.
7. On a committed and verified record, allocate and install an immutable
   snapshot of the argument seven user fields with zero/false tail under the
   short cache critical section, release the old snapshot outside it, clear
   the storage fault, set `State::Ready` and return `Updated`. On any storage
   write failure publish `StorageWarning`, set `State::Error` and return
   `Failed`. The previous read snapshot and superblock cache are left as they
   were, including on a failed candidate block; no rollback is performed.
8. Release the lock.

Every `flashrom::Writer::erase` and `write` call in this sequence is followed
immediately by `watchdog::feed()` when the call returns, before any read-back
verification, retry, candidate skip, old-cluster recycle or error/failure
branch. The feed runs in the recorder task context while its task identity is
valid. This keeps each FMC operation individually bounded by the watchdog
even when an update performs a long chain of bitmap, record, superblock, skip
and recycle writes and some of them fail (Section 2.16). [C]

All good non-active clusters are kept formatted (magic valid, sequence
`0xFFFF`, both bitmap copies all `1`, `skip` encoding the following bad
clusters). Any cluster that still contains old data is erased and reformatted
as soon as the active cluster has a valid committed block. [C]
Every erase and program goes through the single `flashrom::Writer`
(Section 2.12); each call blocks until the operation completes, because the
core cannot fetch while the FMC is busy, and returns its `StatusFlags`.
There is no FMC interrupt and no completion event. [C]

#### 2.13.6 Read, recovery and caches

The recorder caches the superblock and one immutable read snapshot
(`base::SharedPtr<const Parameters>`) in RAM. The first access to the recorder
(the executor's boot module `load()`, or the first `load()`, `update()` or
`format()` if the boot path has not touched it) loads the caches. Later
`load()` calls copy the read shared pointer under a short critical section
and access neither flash nor the write lock. The superblock cache is
invalidated immediately after activating or committing a new block, after
activating a new cluster, after updating `skip`, and after format; the next
operation that needs it reloads it from flash. [C]

The first access performs the scan and recovery:

1. Acquire the recorder write lock. Scan all clusters.
2. Resolve each superblock's two bitmap copies into an effective bitmap: a data
   block is used when its bit is 0 in either copy or the block has a valid
   CRC, and free only when both copies show `1` and no valid CRC exists. If
   the copies disagree, clear the missing bits in the stale copy; this is a
   1-to-0 write and needs no erase. Each repair write is verified and retried
   once; if it still fails, skip that cluster (Section 2.13.5 step 7 rules
   for skipping a bad cluster on the next write). A stale-copy bitmap repair
   that reconciles the superblock with a CRC-valid record is a consistency
   write and is completed to the consistency boundary of Section 2.13.5 step 8
   even when undervoltage is active. [C]
3. Keep clusters with valid magic, a valid sequence, a matching `layout`
   identifier, a decodable `skip` and at least one CRC-valid data block. A
   cluster with no valid block is not a candidate. Record fields are trusted
   once magic, schema and CRC match; load does not revalidate parameter ranges
   or padding (Section 2.13.2).
4. Choose the circular-newest sequence among the candidates. This automatically
   falls back to an older cluster if the newest cluster has no valid block.
5. Within that cluster, skip every abnormal block (a block with non-`0xFF`
   content and invalid CRC, an unknown schema, or a torn block) and choose the
   highest-index used block with a valid CRC. Writes are sequential within a
   cluster, so the highest valid index is the newest record. [C]
6. If the highest block is abnormal or fails CRC, fall back to the next lower
   used block with a valid CRC. This is the block-level rollback rule. Any
   abnormal block is skipped and retired; it is never used or overwritten. [C]
7. After a fallback caused by an abnormal block, write the recovered record to
   a fresh free block (or a new cluster if the active cluster has no free
   block) using the write sequence, so the active cluster has a fresh
   committed copy. A normal newest valid record needs no rewrite.
   Abnormal-block retirement and the fallback fresh rewrite are new writes and
   stop at the superblock/record consistency boundary under undervoltage; a
   rewrite failure publishes `StorageWarning` and keeps the recovered record
   in the read cache. An undervoltage-blocked retirement or rewrite leaves the
   record available without raising a storage fault. [C]
8. If no candidate cluster yields a valid record:
   - When the region has a usable layout (at least two good clusters forming a
     valid skip chain, with no valid record committed), the caches hold an
     empty read record, `State::Empty` is reported, no storage fault is
     published, and `load()` returns an empty pointer. A clean format and an
     interrupted first update read this way.
   - When the region has no usable layout or the cluster index is damaged,
     the caches hold an empty read record, `State::Error` is reported,
     `StorageWarning` is published with device `Flash`, and `load()` returns
     an empty pointer. [C]
9. With a valid record, install a shared pointer to it as the read snapshot,
   load the superblock cache from the selected cluster, and report
   `State::Ready` when no storage fault remains. `load()` returns a
   shared-pointer copy; readers keep older snapshots alive after newer
   `update()` calls. The recorder supplies no defaults: every caller handles
   an empty return itself (Sections 1.7, 2.14, 2.7.1 and 2.8.3).

Every `flashrom::Writer` erase or write performed during first-access recovery
is followed by `watchdog::feed()` immediately on return, including bitmap
repairs, abnormal-block retirement, retries and failures, subject to the same
operation-bounded rule as update and format (Section 2.16). [C]

The previous cluster is not retained once the new active cluster has a valid
record. Rollback is only between blocks inside the active cluster. [C]

#### 2.13.7 Power-loss cases

| Power lost during | Result on next boot |
| --- | --- |
| Data block write, before bitmap clear | A torn block has invalid CRC and is skipped and retired on the next write; a block whose CRC verifies counts as used and becomes the newest record. If no previous record exists, load returns empty and falls back to module defaults |
| Data block read-back / before bitmap clear | Same |
| After the bitmap clear in copy A, before copy B | New record committed; the 0 in copy A wins, and recovery repairs copy B; if the repair write retries and still fails, the cluster is skipped on the next write |
| Bitmap write failure followed by cluster skip | The abandoned cluster is ignored; the next candidate cluster holds a fresh copy; the old cluster is recycled after the new commit |
| Skip increment write torn | `skip` decodes as either the old or the new trailing cleared-bit count; the next attempt continues from there, at worst trying the bad candidate again and incrementing again |
| New cluster activation, before first data block | New cluster has no used blocks (both copies all `1`) and is ignored; old cluster remains active |
| New cluster first data block, before bitmap clear | Same as a data block write; old cluster remains active |
| After new cluster commit, before old cluster erase | Two valid clusters; circular-newest sequence wins |
| Old cluster erase/format | New cluster is valid and active; a failed reformat leaves the old cluster unusable and future paths skip it |
| Format sequence invalidation torn or power lost | The sequence word may tear to a nonzero value that still compares as valid; an old superblock whose invalidation did not verify can expose its old record until erased, so format assumes stable bench power and verifies the zero sequence before erasing |
| Format interrupted after sequence invalidation | Every old sequence is `0x0000`, so old records stay inaccessible; next access scans, finds no valid record, and yields empty with defaults, or `StorageWarning` if the partial layout is not usable |

#### 2.13.8 Parameter API, caches, write triggers and locking

The recorder owns persistence and the current persisted seven-user-parameter
read snapshot. The persisted fields are the seven user parameters; the
runtime-only `min_pwm`/`min_pwm_learned` floors live in `fan_control` RAM and
never enter the recorder. Each module owns its fields and build defaults and
exposes `load_parameters()`, called once by the system_task in its initial
startup; the recorder still performs its first access lazily from that call.
Its public interface is wrapped in
`namespace recorder` (Section 4):

```cpp
namespace recorder {

inline constexpr base::StringView LOG_MODULE_NAME = "recorder";

enum class State : U8 { Ready, Empty, Formatting, Error };
enum class UpdateResult : U8 { Updated, BlockedUndervoltage, Failed };
enum class FormatResult : U8 { Formatted, BlockedUndervoltage, Failed };

void init() noexcept;
base::SharedPtr<const Parameters> load() noexcept;
UpdateResult update(const Parameters& parameters) noexcept;
FormatResult format() noexcept;
State get_state() noexcept;

} // namespace recorder
```

`State` tells what the caches currently represent; there is no record count
and no `Unchanged` result:

- `Ready`: a current record is cached and no storage fault is active.
- `Empty`: no current record is cached and no storage fault is active.
- `Formatting`: `format()` is in progress.
- `Error`: a storage warning or severe fault is active or the storage layout
  is unusable; a valid current record may still be cached.

`init()` runs before the startup gate, after `flashrom::init()`. It enables
the GPIOA port clock, configures `POWER_LOW` (PA15) as a floating input,
registers the PA15 handler on `platform::Irq::Exti15`, arms the PA15 both-edge
EXTI line, clears the read snapshot, marks the superblock cache invalid and
reports `Empty`; it touches no flash and registers the recorder task. Every
operation that needs storage performs the first access lazily: it loads the
superblock cache and runs the scan/recovery of Section 2.13.6, applying the
cache rules there.

`load()` returns the current immutable read snapshot:

- On the first access it scans and recovers as in Section 2.13.6, including
  the repair writes there. It returns an empty pointer when no valid record
  exists; it never substitutes defaults. A clean empty layout raises no
  storage fault; a damaged layout publishes `StorageWarning`.
- Later calls copy the read `base::SharedPtr` under a short critical section;
  they access no flash and allocate no record. Older snapshots remain valid
  and alive for their readers after a later `update()`.
- `State` follows the loaded result and any active storage fault.

`update()` is called only by the executor's terminal task as part of a
console `update` command (Section 2.19). It validates the seven persisted
user fields of `Parameters` against the ranges, name rules and cross-field
ordering of requirements Section 4.3; it does not validate or serialize the
runtime `min_pwm`/`min_pwm_learned` tail, which is ignored. An invalid
argument is a caller defect and ends in the abnormal reboot without changing
flash or the read snapshot. A valid update then:

1. Acquires the recorder write lock.
2. Runs the lazy first-access scan/recovery of Section 2.13.6 if it has not
   run yet.
3. Persists one fresh record carrying exactly the seven argument user fields
   and zero/false runtime tail through Section 2.13.5, including read-back and
   bitmap consistency. There is no equality check and no no-change skip: each
   valid call writes one record even when the seven fields equal the current
   snapshot. On success it allocates an immutable `Parameters` snapshot with
   those seven user fields and a zero/false tail, installs it as the read
   snapshot under the short cache critical section, releases the old snapshot
   outside the section, clears the storage fault and reports `State::Ready`.
4. Releases the write lock.

Results:

- `Updated`: the record was programmed, its read-back matched and its bitmap
  consistency update completed, even if undervoltage became active during
  that commit. The new snapshot is installed and the storage fault is
  cleared.
- `Failed`: a storage write failed, including a consistency-update failure;
  `StorageWarning` is published, `State` becomes `Error`, and the previous
  read snapshot and caches stay as they were, with no candidate or automatic
  revert.
- `BlockedUndervoltage`: undervoltage was active before a new write began or
  stopped it at the superblock/record consistency boundary before the record
  became valid; no storage fault is raised and the previous read snapshot and
  caches stay as they were.

A module setter failure does not exist; the executor applies module setters
before calling `update()`, and neither `Failed` nor `BlockedUndervoltage`
rolls those modules back (Section 2.19). Complete-record writes are serialized
by the recorder write lock and by executor command admission: `update` is the
only operation that writes a persisted record, no self-test writes one, and
concurrent readers only take shared-pointer copies. No allocation or
deallocation runs inside a critical section; an allocation failure is an
out-of-memory defect.

`format()` is called only by the executor's control terminal task on a
factory system_task request, never by the system_task directly. It runs
Section 2.13.9 and clears the read snapshot immediately once it starts; no
write cache exists and no default record is written. `Formatted` clears the
storage fault and reports `Empty`. `Failed` when no usable layout of at
least two good clusters can be established or a residual valid record remains
accessible publishes `StorageSevere` and reports `Error`, during factory
execution too. Factory execution masks the normal undervoltage supervisor, so the factory format
call never returns `BlockedUndervoltage`; the result remains defined for a
generic non-factory caller: before any format write it returns
`BlockedUndervoltage` without changing the read snapshot or state, and after
format has started the invalidation phase completes, no new write starts, and
the residual scan either fails with `Failed`/`StorageSevere` when a CRC-valid
record remains or reports `Empty` without a new storage fault and returns
`BlockedUndervoltage`.
`get_state()` returns the current state without accessing flash.

Storage fault publication is owned by the recorder and uses the device
`Flash`: `StorageWarning` for a damaged layout with no usable record, a failed
recovery rewrite or any failed update write; `StorageSevere` when format
cannot establish a usable good-cluster layout (including fewer than two
reachable good clusters) or a residual valid record remains accessible. Both
have the full-speed bit clear (Section 2.18); a storage problem never forces
full speed. A successful update or format clears the active storage
condition; undervoltage blocking is not a storage fault.

Write triggers:

- The executor command layer owns one seven-field console staging table; it
  is always populated and has no unstaged state. At startup step 12, after the
  system_task's step 11 module data load and self-test, it is seeded from the
  active module values with no flash access (Section 1.7).
  `set`, `reset` and `discard` only edit the staging table. For `update`, the
  terminal task validates the whole staging table, builds a complete
  `Parameters next` from `fan_control::get_parameters()` preserving its
  runtime learned tail, overwrites the seven user fields from the staging
  table, calls `fan_control::set_parameters(next)`, then
  `temperature_control::set_parameters(next)`, then `recorder::update(next)`
  once. Each valid `update` applies both setters and then attempts exactly
  one fresh recorder record, with no equality skip. The staging table is not
  changed by `update`. `Failed` reports `FAILED,E_STORAGE`; undervoltage
  blocking reports `FAILED,E_STATE`; neither rolls back the already-applied
  module setters nor reverts the recorder read snapshot (Section 2.13.8). [C]
- A qualifying completed console `test fan` row updates only that channel's
  runtime `min_pwm[i]` and `min_pwm_learned[i]` in `fan_control`; the
  system_task snapshots `fan_control::get_parameters()` and refreshes the
  temperature runtime copy through `temperature_control::set_parameters`. No
  self-test row, no automatic power-on or recovery test, and no factory fan
  test modifies the recorder snapshot or writes a record. There is no save
  step, persistence threshold or `save_failed` row for `test fan`; completed
  rows stay in RAM and are lost on reboot or factory exit. [C]
- Boot does not seed defaults into the recorder and does not call either
  layer's `set_parameters()`: module `init()` installs build defaults, and
  the system_task's initial startup calls `fan_control::load_parameters()` and
  `temperature_control::load_parameters()`, which read the seven persisted
  fields through `recorder::load()` and keep their own build defaults when it
  is empty (Sections 1.7, 2.7.1 and 2.9.1). The runtime
  `min_pwm`/`min_pwm_learned` tail starts at zero/false in RAM. Active console
  reads come from the owning modules; staged reads come from the executor
  staging table.
- A single recorder write lock serializes `update()`, `format()` and the
  first-access recovery inside the recorder module; there is no executor
  global write lock. No module other than the executor calls `update()` or
  `format()`. Persisted-record mutations are serialized by the exclusive
  execute token (`Update` is the only persisted-record writer) while `Read`
  commands may overlap. [C]
- Status reads do not take the recorder lock; the executor reads
  `recorder::get_state()` live for the status body and there is no record
  count.
- Undervoltage does not wait for a recorder lock. It cuts the fans first,
  then lets the current FMC operation finish and stops new writes at the
  superblock/record consistency boundary of Section 2.13.5 step 8; `update()`
  and `format()` return `BlockedUndervoltage` when blocked before their
  consistency boundary, while update consistency writes and format's
  sequence-invalidation phase complete before stopping new writes. Factory
  execution masks normal undervoltage processing completely from token
  acquisition through recovery (Section 2.11), so its format step never takes
  the `BlockedUndervoltage` path.

#### 2.13.9 Factory format

A confirmed `test factory` formats the recorder before the hardware tests.
`format()` is executed only by the executor's control terminal task
(Section 2.19): after `yes` at the confirm prompt the system_task posts
`FactoryFormat` to the control terminal, which calls `recorder::format()`
once and returns `FactoryFormatResult`. `recorder::format()` itself publishes
`StorageSevere` on `Failed` before returning it, even during factory
execution; the control terminal only returns the result, and the system_task
records that failed factory step and publishes the `FactoryTest` entry at
Summary or abort. The hardware tests continue. [P]

1. Acquire the recorder write lock. Factory execution masks the normal
   undervoltage supervisor completely from token acquisition through recovery
   (Section 2.11), so the factory format step sees no active undervoltage,
   performs no `BlockedUndervoltage` check and runs to `Formatted` or
   `Failed`; PA15 low levels do not affect format during factory execution. The `BlockedUndervoltage`
   result remains defined for a generic non-factory caller blocked before any
   sequence invalidation write begins.
2. Set `State::Formatting`, clear the read snapshot and invalidate the
   superblock cache immediately. Invalidate every old superblock sequence
   first: for each cluster whose block 0 carries the recorder magic and a
   sequence other than `0x0000`, clear the sequence to `0x0000` by writing the
   aligned word at offsets 4-7 under `BPEN` with bitmap copy A preserved (the
   magic at offsets 0-3 is outside that word), then verify the sequence reads
   zero; retry once on a failed write or verification. Call `watchdog::feed()`
   immediately after every invalidation write return, including retries and
   failed writes or verifications. This phase is a
   superblock consistency write: once begun, it finishes for every cluster
   even if undervoltage becomes active, and no erase or new superblock starts
   after undervoltage is seen. A cluster whose invalidation still fails is
   marked bad and its erase is still attempted. Recovery ignores every cluster
   whose sequence is `0x0000`, so an old record in a bad cluster whose
   sequence was invalidated stays inaccessible even if its erase fails. [C]
3. Factory execution never enters this branch; it masks the normal
   undervoltage supervisor so PA15 low levels never affect format. For a
   generic non-factory caller, if undervoltage is
   active after the invalidation phase or becomes active during a later erase
   or program, let the current FMC operation finish and start no new write.
   Run the read-only residual verification of step 7: if a cluster still
   exposes a valid record, fail as in step 7; otherwise raise no new storage
   fault, report `Empty` and return `BlockedUndervoltage`.
4. Erase every page of the remaining clusters in the recorder region, one
   page at a time, calling `watchdog::feed()` immediately after every erase
   return before verification or moving to the next page; the same feed
   follows every invalidation write and every other `flashrom::Writer` call,
   including retries and failures. A cluster whose invalidation failed, whose
   erase or erase verification fails, or whose data blocks do not all read
   `0xFF` is a bad cluster and is skipped, not retried into a usable one.
   Sixteen worst-case 300 ms erases would take about 4.8 s unfed and exceed
   the watchdog timeout, so these progress feeds are mandatory and the paused
   `SteadyClock` consumes no freshness lease during each erase. [C]
5. Write a formatted superblock to block 0 of each erased good cluster:
   magic, sequence `0xFFFF`, both bitmap copies all `1`, initial `skip`
   `0xFFFF` (count 0), the current `layout` identifier and reserved bytes
   zero. Verify the superblock and verify that every data block reads `0xFF`.
   A cluster whose superblock write or verification fails becomes bad and is
   skipped. [C]
6. Compute each good cluster's `skip` as the number of consecutive bad
   clusters following it circularly. A usable layout requires at least two
   good clusters and that every good cluster reaches a distinct good cluster
   with `skip <= 16`; otherwise there is no usable good-cluster chain. Write
   the computed `skip` fields by the whole-word `BPEN` update of Section
   2.13.4 preserving bitmap copy B, `layout` and reserved bytes, and verify
   them; a cluster whose skip write or verification fails becomes bad and the
   skip counts are recomputed. If no usable good-cluster chain remains,
   publish `StorageSevere`, set `State::Error`, leave the read snapshot empty,
   keep the superblock cache invalidated and return `Failed`. This publication is
   the one recorder storage report that is not suppressed during factory
   execution (Section 2.18). [C]
7. Verify that every good cluster has the formatted superblock with the
   current `layout`, sequence `0xFFFF`, bitmap copies all `1`, its computed
   `skip`, and erased data blocks, and scan every other cluster: no
   superblock with the recorder magic and a nonzero sequence may still expose
   a CRC-valid parameter record. A residual valid record, or an incomplete
   formatted layout after all writes succeeded, publishes `StorageSevere`,
   sets `State::Error`, leaves the read snapshot empty, keeps the superblock
   cache invalidated and returns `Failed`; this severe publication applies
   during factory execution too. On success clear the storage fault, set
   `State::Empty`, leave the read snapshot empty, keep the superblock cache
   invalidated and return `Formatted`.

A `Failed` format fails the factory step: `recorder::format()` itself
publishes `StorageSevere` before returning `Failed`, and the hardware tests
continue. Factory execution masks the normal undervoltage
supervisor completely from token acquisition through its recovery self-test,
so the format never returns
`BlockedUndervoltage` and never aborts on undervoltage; a `Formatted` region
has no readable parameter record because every old superblock sequence was
invalidated before any erase. Factory exit restores build-default runtime
parameters and triggers recovery self-test; the next normal boot's `load()`
returns empty after a passing format, or publishes `StorageWarning` when no
usable formatted layout remains, and each module uses its build defaults. A
`Failed` format because invalidation and erase both failed may leave a
residual readable record; the next boot loads it by the normal recovery rules.
The sequence-invalidation write is a single word program; a power loss during
that word can tear the sequence to a nonzero value that still compares as
valid, so the factory format assumes stable bench supply until it returns. [C]

The factory test does not write a parameter record on pass or fail. On a
passing format the recorder is left empty; factory exit restores build-default
runtime parameters without calling `recorder::update`, and the next normal
boot uses build defaults until the user runs `update`. [P]

### 2.14 Staging table and parameter updates

- The executor command layer owns one shared seven-field staging table holding
  `name`, `nominal_rpm`, `max_rpm`, `min_speed_percent`, `target_temp`,
  `stop_temp` and `overheat_temp`. It is always fully populated: every field
  has a value, and there is no unstaged/presence state, no system_task
  parameter manager and no published runtime parameter copy. Both terminal
  tasks read and modify it only in short critical sections. Active values
  always come from the owning modules: `fan_control` owns `name`,
  `nominal_rpm`, `max_rpm` and the runtime learned tail; `temperature_control`
  owns `min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`.
  Staged values always come from the staging table. [C]
- Module `init()` installs build defaults only; the system_task's initial
  startup calls each module's `load_parameters()` to read the seven persisted
  fields from `recorder::load()` and lets each module keep its build defaults
  on an empty pointer (Sections 1.7, 2.7.1 and 2.9.1). The runtime
  `min_pwm`/`min_pwm_learned` tail starts at zero/false. At startup step 12,
  before enabling the command service and releasing the terminal tasks, the
  executor seeds the staging table from the active module values
  (`fan_control::get_parameters()` and
  `temperature_control::get_parameters()`) so every staged value equals its
  active value; this reads no flash and performs no recorder write.
- `set NAME VALUE` validates syntax, the name rule and the absolute range for
  one of the seven user parameters, then writes that one field into the
  staging table under a short critical section. `fan1_min_pwm` to
  `fan5_min_pwm` and `fan1_min_pwm_learned` to `fan5_min_pwm_learned` are
  runtime RAM values, read-only to the console and rejected by
  `set`/`reset`/`discard`. The tighter cross-field rules are checked at
  `update`, not at `set`, because a later `set` may complete the change (for
  example, raising `target_temp` before raising `overheat_temp`). None of
  `set`, `reset` or `discard` changes running control or accesses flash. [P]
- `reset {all|NAME}` writes the compile-time build defaults of the selected
  field or all seven fields into the staging table. The defaults are the same
  values the owning modules use on an empty `recorder::load()`. A `reset` is
  valid only when the target is one of the seven user parameters or `all`;
  runtime learned parameters are rejected as above. `discard {all|NAME}`
  copies the active value(s) back from the owning modules into the staging
  field(s), replacing whichever staged values are there. A `discard` always
  succeeds for a valid target and always returns a header-only `OK` response;
  there is no "no staged value" case or message row. [P]
- A staging update checks all seven fields of the staging table only when
  `update` is requested:
  - All values are inside their absolute ranges and satisfy the name rule.
  - `max_rpm <= nominal_rpm`.
  - `stop_temp < target_temp < overheat_temp`.
  - `target_temp` is at least 2 degC above `stop_temp` and at least 2 degC
    below `overheat_temp` (the hysteresis bands). [C]
  If the table is invalid, `update` is rejected with `E_RANGE` or
  `E_ARGUMENT` as appropriate (Section 2.3.3), the active values and staging
  table are unchanged, no module setter or recorder call is made, and no flash
  access occurs.
- A valid `update` runs in the issuing terminal task while it holds the
  exclusive `Update` token:
  1. Read the staging table and the active
     `fan_control::get_parameters()` into a local `Parameters next`, overwrite
     its seven user fields with the staging table and keep the runtime
     `min_pwm`/`min_pwm_learned` tail unchanged. There is no equality or
     no-change check.
  2. Call `fan_control::set_parameters(next)`, then
     `temperature_control::set_parameters(next)`, then
     `recorder::update(next)` once.
  3. Report `Recorder::Updated` as `OK`, `Failed` as
     `FAILED,E_STORAGE`, and `BlockedUndervoltage` as `FAILED,E_STATE`. The
     staging table is left unchanged and is not cleared. [C]
- There is no rollback. The module setters run before `recorder::update`, so a
  `Failed` or `BlockedUndervoltage` result leaves both layers at the new
  seven-field active values with the learned tail preserved, while the
  recorder keeps its previous persisted read snapshot and reports its own
  storage fault or undervoltage block. The next successful `update` retries
  the same staging values and writes one fresh record; the next boot without
  a successful update reloads the previous persisted record. `Failed`
  publishes `StorageWarning` (Section 2.13.8). [C]
- Persists only the seven user parameters. The runtime `min_pwm[i]` and
  `min_pwm_learned[i]` floors are RAM-only in `fan_control`: they initialize
  to 0/false at boot, update only in place on qualifying completed console
  `test fan` rows (Sections 2.3.5 and 2.8.3), refresh the temperature runtime
  copy through `temperature_control::set_parameters`, and are lost on reboot
  or cleared on factory exit. They are never staged, saved, restored or
  mentioned in a persisted record. The tach pulse rate is fixed by the fan
  standard and is not stored. [C]
- On `test factory` confirmation `yes` the system_task resets the staging
  table to build defaults with no flash access; normal control is suspended
  by the factory flow, format clears the recorder read snapshot, and the
  factory fan step uses build-default `nominal_rpm` directly (Section 2.15).
  Confirmation `no`/`abort` before the change preserves staged values. The
  factory format step is executed by the control terminal through
  `recorder::format()` and clears the read snapshot; no parameter record is
  written by the factory test. Normal parameter writes and `reboot` are
  unavailable until factory exit and the recovery self-test complete and the
  execute token is released. [C]
- On factory exit after the summary pass/fail result or an abort during
  execution, the system_task restores the seven user parameters to build
  defaults, resets the runtime learned floors to 0/false, calls
  `fan_control::set_parameters` and `temperature_control::set_parameters`
  with that runtime copy, resets the staging table to the same build
  defaults, re-enables temperature control and triggers the recovery
  self-test; the terminals remain held until the recovery `TestDone`. The
  failed factory entries stay in `error_status` until the next confirmed
  factory run (`yes`) clears all entries or reset (Section 2.18). Factory exit
  performs no `recorder::update` or record write. [C]
- `get` reads active seven fields directly from the owning modules and staged
  seven fields from the staging table snapshot; runtime learned rows have no
  staged column value, and every user row always has a staged value.
  `status` reports `staged` as `1` iff at least one staged seven-field value
  differs from its active value, else `0`; it reads active settings from the
  owning modules and the staging table live, not from a system_task snapshot.
  `reboot` and reset discard the RAM staging table. (Sections 2.3.7 and 2.19)
  [C]
- A factory-default build must define safe values for its fan model. The
  temperature defaults are fixed at 10/27/35 degC, `min_speed_percent` defaults
  to 0, and the `nominal_rpm` default (the nameplate value for the build) is
  still open. [O]

### 2.15 Factory test


`test factory` is an interactive factory hardware test and factory control
belongs to the executor's system_task/terminal command flow, not to a separate
module. It is available only from `Run` or `FaultFull`, not during startup,
self-test, undervoltage recovery or an active factory execution. The command
waits for the exclusive execute token through the normal blocking acquisition;
factory entry is one atomic interrupt-masked and scheduler-critical transition
that grants that token, revalidates `Run`/`FaultFull`, and sets the factory
execution flag and normal UV mask together, so no PA15 ISR or recorder task
can interleave. An invalid state releases the token with the mask never set
and replies `FAILED,E_STATE`; a pending unconfirmed PA15 event is discarded
when the mask activates, while a confirmed undervoltage state fails
revalidation. Once admitted, the factory flow masks the normal undervoltage
supervisor completely through recovery and uses only its dedicated UV test
step to sample raw `POWER_LOW` (Section 2.11), and no other command or stream
is active. The issuing terminal holds that token through cleanup and becomes
the control terminal, receiving the complete `test factory` `OK` frame
followed by the interactive `confirm` prompt; the other terminal becomes
passive. The command does not return until it processes `FactoryFinished{}`
posted after cleanup on a confirmed decline or pre-change abort, or after the
recovery self-test `TestDone`; normal command handling, `reboot` and parameter
writes are rejected from both terminals until then (a command already blocked
in token acquisition when the factory command acquires the token fails
acquisition without executing and replies `FAILED,E_CANCELED`). [C] Before
`Exit`, entry to `Summary` emits one additional complete framed summary
response on the control console only (Section 2.3.2). A confirmed decline
(confirm `no`, or `abort`/Ctrl-C before `yes`) skips the summary and takes the
no-change cleanup path; an `abort`/Ctrl-C during a cancelable hardware step
after `yes` through `Sensor` also skips the summary and enters the common exit
path. `Summary` and the recovery self-test are non-cancelable. The host never
polls `status`: prompts are plain-text lines posted with `FactoryPrompt`, and
the UART-step fixed string is posted to the passive terminal with
`FactoryUartTest`. The factory test is the only interactive question-and-answer
sequence. It formats the recorder but does not write a parameter record and
does not require a loopback fixture. The control terminal is assumed good;
the factory Q&A itself exercises it. [C]


1. Acquisition and confirmation: enter factory execution atomically by
   granting the exclusive token, revalidating `Run`/`FaultFull`, and setting
   the factory flag and normal UV mask in one interrupt-masked and
   scheduler-critical step; on invalid state release the token with the mask
   never set and reply `FAILED,E_STATE`. A pending unconfirmed PA15 event is
   discarded when the mask activates, while a confirmed UV state fails
   revalidation. The mask stays active from token acquisition through steps,
   Summary and recovery until cleanup; the UV test step reads raw `POWER_LOW`
   while the path stays masked. Make the issuing terminal control and the
   other terminal passive through `FactoryTakeover{}`. Because the exclusive
   token excludes every active command and stream, no passive command or log
   cleanup is required; the passive terminal now rejects normal commands and
   `reboot` with `E_BUSY`, and accepts only `abort`/Ctrl-C; any other command
   already blocked on its token acquisition failed it and returned
   `FAILED,E_CANCELED` without executing. Send the control terminal the
   `confirm` prompt `FACTORY: reply yes to run, no to cancel`. While
   confirmation awaits an answer no hardware has changed. A confirmed decline
   (`no`, or `abort`/Ctrl-C before `yes`) ends the test without changing
   hardware, parameters, defaults, learned values or recovery, and without a
   summary or factory error; it preserves the staging table and all prior
   `error_status` entries. Its cleanup clears the active prompt and factory
   flag, clears the normal UV mask with a fresh normal 1 ms PA15 debounce
   resample, restores the previous normal running state and command service on
   both terminals, and then posts `FactoryFinished{}` to both terminals; the
   control terminal keeps `test factory` active and holds the RAII token guard
   until it processes that completion, and the guard releases the token last.
   [C]

2. Enter factory execution on `yes`: reset the staging table to build
   defaults with no flash access; call `temperature_control::disable()`, which
   nonblockingly masks temperature output, clears the overheat latch,
   interrupts and abandons any in-flight sensor cycle, and schedules no new
   cycle; wait until the temperature task has finished abandoning and the
   sensor buses are quiescent; abort any self-test and clear both LED test
   blinks with `led::disable_test`; stop all fans through
   `fan_control::set_stop()`; and clear all `error_status` entries
   (`clear_all()`), including retained `FactoryTest` entries from an earlier
   run. After `yes` and through `Summary`, or an abort entering `Exit`, before
   recovery begins (Option A), normal producers publish nothing by their own
   logic (Section 2.18): the disabled temperature module and stopped sensor
   cycles produce no entries, the fan factory path suspends normal fault
   arbitration and publication, and the normal undervoltage supervisor is
   masked completely; only a failed format's `StorageSevere` published by
   `recorder::format()` itself and the executor's `FactoryTest` entries are
   published. At `Exit`, defaults and settings are restored, temperature
   control and sensor operation are re-enabled, and the recovery self-test
   starts: temperature and sensor modules may then publish `SensorWarning`,
   `SensorSevere` or `Overtemperature` during recovery, while the recovery
   self-test itself updates only fan faults, not learned floors or the
   recorder, and retained `FactoryTest` and `StorageSevere` entries are
   preserved. The UV test step reads raw `POWER_LOW` without unmasking that
   path and publishes nothing while it runs. READY's automatic pattern is `On`
   during confirmation and hardware steps, and `Blink` during `Exit` recovery
   until its `TestDone`; FAULT is `Off` during steps unless a failed-format
   `StorageSevere` makes it solid from the Format step onward, and otherwise
   follows active entries. [C]

3. Format: the system_task posts `FactoryFormat` to the control terminal task;
   that task calls `recorder::format()` once (Section 2.13.9) and returns
   `FactoryFormatResult` without publishing any storage entry. On `Failed`,
   `recorder::format()` itself publishes `StorageSevere` before returning,
   even in factory execution; the system_task records that failed step, and
   the hardware tests continue. A `Formatted` result leaves the recorder
   empty. Factory execution masks the normal undervoltage supervisor
   completely, so `BlockedUndervoltage` is never returned and the format never
   aborts on undervoltage. [P]
4. LED test, READY and FAULT separately: for READY, call
   `led::enable_test(led::Id::Ready)` and let it blink at 1 Hz, 50% for 3 s
   [P]; then send the `ready_led` prompt
   `FACTORY: READY LED blink test done; reply yes or no` to the control
   terminal. Wait for `yes` or `no`, record a failure on `no`, and call
   `led::disable_test(led::Id::Ready)` after the answer. Then repeat the same
   sequence for FAULT with the `fault_led` prompt and
   `led::disable_test(led::Id::Fault)`. Each test blink returns to READY `On`
   or FAULT `Off` after its answer. The exact blink duration is a tuning
   parameter. [C scope, P timing]
5. UART test, passive console only, without a loopback: post
   `FactoryUartTest` to the passive terminal task. It writes the fixed string
   `FACTORY UART TEST` three times, each ending CRLF (exact text and count are
   tuning parameters), through its Tty output stream and waits until its TX
   ring and wire are idle before completing the message. The system_task then
   sends the `uart0` or `uart1` prompt for the tested port to the control
   terminal:
   `FACTORY: did USART1 print the fixed test string? reply yes or no`
   (with the actual port name). Wait for the answer on the control terminal;
   `no` fails that port. A terminal or display on the passive port is needed
   to observe the string; the answer is entered on the control terminal. [P]
6. Undervoltage test, all fans off: the normal PA15 undervoltage supervisor
   stays masked and the system_task samples the raw `POWER_LOW` pin level
   directly through `gpio::read_pin()` (Section 2.11); no PA15 ISR flag or
   event, recorder supervisor state, fan hold, recovery gate, temperature,
   LED, fan, recorder or system state is touched. Send the `uv_low` prompt
   `FACTORY: lower the 24 V supply slightly below the undervoltage threshold (about 20 V); reply yes when adjusted`
   to the control terminal and wait for `yes` or `no`. `no` records a failed
   UV step with device `Power` and skips the restore prompt. On `yes`, poll
   the raw input every 1 ms for up to 1 s [P] and require a continuously low
   sampled run of at least 1 ms, the normal debounce; record the trigger
   result, then always send the `uv_restore` prompt
   `FACTORY: restore the 24 V supply; reply yes when restored` so the supply
   is restored even when the trigger check failed. `no` records a failed UV
   step. On `yes`, poll the raw input every 1 ms for up to 2 s [P] and
   require a continuously high sampled run for `T_recover` = `T_charge` +
   500 ms, about 600 ms, with any low sample restarting the high run; record
   the recovery result. The UV step passes only when the trigger check,
   the restore answer and the recovery check all pass; otherwise record one
   failed UV step with device `Power`. A UV failure does not stop the
   remaining factory hardware steps, and the UV step never enters
   undervoltage state, cuts fans, changes
   LEDs or temperature, writes the recorder or publishes
   `Undervoltage`/`BlockedUndervoltage`. The poll loops use factory timed
   waits that remain abortable at any time. [P]
7. Fan test, all five channels: call `Tester::test_factory()` (Section 2.7.1);
   all fans are off. Channels run sequentially F1 to F5 through
   `fan_control`, the only writer of the fan GPIOs, with normal fault
   arbitration and publication suspended. Direct test control bypasses the
   normal command `Percent` start-floor clamp and `running_floor`, while every
   upward step still passes through the bottom-layer scheduler. For each
   channel: with EN off set PWM to the build-default starting floor
   `FAN_DEFAULT_START_PWM` (100%) [C]; enable EN; wait up to 10 s
   for valid FG; if no valid FG appears within 10 s, immediately disable EN
   and set PWM 0, fail the channel with `NoFg`, and skip its remaining
   full-speed, half-speed and stop checks; the channel remains off and the
   next channel starts. If FG is lost during the ramp to 100%, the full-RPM
   measurement, the 50% step or the half-RPM measurement, immediately disable
   EN and set PWM 0, fail the channel with `NoFg`, and skip the rest of that
   channel's checks; the channel remains off and the next channel starts.
   Otherwise drive to 100% through the bottom-layer FG-adaptive scheduler and
   measure stable full RPM; step directly to 50% and measure stable half RPM;
   disable EN and wait up to 1 s for FG to stop (`StillRunning`). Pass
   requires full RPM in 100-20000 RPM inclusive and at least 70% of
   build-default `nominal_rpm`, a measurable RPM drop at 50%, and no FG after
   stop. A channel failure does not stop the remaining channels. Cancel
   immediately disables EN and sets PWM 0 on the in-progress channel, emits
   `Canceled` only for that channel, emits no rows for untested channels, and
   `FactoryTestDone` leaves all fans off. Each completed channel posts one
   `FactoryFanTested` row. The factory fan test updates no learned floor, fan
   fault or recorder state. Stability, drop thresholds and timings need bench
   data. [P]
8. Sensor test, both buses: temperature control is disabled, its in-flight
   cycle has been abandoned, and both sensor buses are quiescent. The
   system_task holds copies of both `one_wire::Bus` objects obtained at task
   entry; for this step it creates fresh direct `sensors::TemperatureReader`
   objects in `Mode::Direct` in the system_task and runs one complete
   cycle on both buses. The cycle uses the same device search, conversion,
   scratchpad read, CRC and consensus rules as a normal cycle, but bypasses
   the temperature filter and updates no failure counter, `error_status`
   entry, log, temperature status snapshot or `cycle_count`. It does not
   depend on `temperature_control::get_status()` or on a temperature cycle.
   Judge both groups from the direct cycle's integer `SensorGroupReading`
   entries. Pass requires three valid devices per group; a `Warning` caused
   only by extra devices (`PublicationFlag::ConsensusWarning` clear) still
   passes; any `Warning` with `PublicationFlag::ConsensusWarning` set
   (consensus degradation) or a `Severe` fails that bus. The direct readers
   are released after the step.
   [C]

9. Summary and exit: on entering `Summary`, compute the fixed summary rows
   from the completed steps, record failed steps, publish one severe
   `FactoryTest` entry in `error_status` for each failed step, and keep fans
   off with temperature control disabled. No `FactoryTest` row is active
   while the steps run, and publication of the failed entries at `Summary`
   makes FAULT solid; on pass no `FactoryTest` entry is published. The failed
   step to error-device mapping is fixed: `format` to `flash`, `ready_led` to
   `ready_led`, `fault_led` to `fault_led`, `uart` to the tested passive port
   `usart0` or `usart1`, `uv` to `power`, `fan1` to `fan5` to the matching
   `fan1` to `fan5` device, `sensor_ctrl` to `sensor_ctrl` and `sensor_env` to
   `sensor_env`. There is at most one entry per failed step, so `Summary` has
   at most 12 `FactoryTest` entries (five fans, two sensors, format, two LEDs,
   tested UART and UV power); a failed format's separate `StorageSevere`
   entry makes at most 13 entries at `Summary`. The `overall` summary row has
   no error entry. Fill the fixed factory summary snapshot in shared state and
   post `FactorySummary{}` to the control terminal; the control terminal emits
   the complete framed summary block of Section 2.3.2 on the control console
   only (header `OK`, CSV schema and 13 rows in fixed order, per-line CRC,
   blank terminator, normal no-drop backpressure), then posts
   `FactorySummaryDone{}`. The system_task waits for that acknowledgement
   before entering `Exit`; the passive console receives no summary. `Summary`
   is non-cancelable: Ctrl-C is ignored, `abort` is rejected with
   `FAILED,E_STATE`, and normal commands and `reboot` stay `FAILED,E_BUSY`.
   A confirmed decline skips the summary and takes the no-change cleanup path
   of step 1; an `Abort`/Ctrl-C during a cancelable hardware step after `yes`
   through `Sensor` skips the summary and enters the common exit path.
   After the summary acknowledgement, or after an `Abort`/Ctrl-C during a
   cancelable step after `yes`, enter the common exit path: restore the seven
   user parameters to build defaults, clear and reset the runtime learned
   floors to 0/false, call `fan_control::set_parameters` and
   `temperature_control::set_parameters` with that runtime copy, reset the
   staging table to build defaults, re-enable temperature control and trigger
   the recovery self-test. At `Exit` the Option A suppression ends: temperature
   control and sensors operate normally during recovery and may publish
   `SensorWarning`, `SensorSevere` or `Overtemperature`, while the recovery
   self-test itself updates only fan faults, not learned floors or the
   recorder, and retained `FactoryTest` entries and `StorageSevere` are
   preserved. The recovery self-test counts as factory-test execution and is
   non-cancelable: both terminals remain held, `abort` is `FAILED,E_STATE`,
   Ctrl-C is ignored, normal commands and `reboot` are `FAILED,E_BUSY`, and
   READY blinks during `Exit` recovery until `TestDone`, then returns `On`.
   After `TestDone`, cleanup clears the active prompt and factory flag, clears
   the normal UV mask with a fresh normal 1 ms PA15 debounce resample,
   restores both sessions and normal command service, and posts
   `FactoryFinished{}` to both terminals; the control terminal processes that
   completion and releases its RAII token guard last. Failed `FactoryTest`
   entries stay retained until the next confirmed factory run (`yes`) clears
   all entries or reset; a cancellation with no failed step publishes one
   `FactoryTest` entry with device `none`. Factory exit performs no
   `recorder::update` or record write. READY is `On` during factory
   confirmation, steps and `Summary`; FAULT is `Off` unless a failed-format
   `StorageSevere` or summary/abort `FactoryTest` entries are active. After
   recovery, a passing summary with no recovery-time fault entries ends with
   READY `On` and FAULT `Off`; recovery-time sensor or overtemperature entries
   update FAULT normally, and a failing summary keeps FAULT solid for its
   retained `FactoryTest` entries. [C]

Prompt tokens:

| Token | Question | `yes` | `no` |
| --- | --- | --- | --- |
| `confirm` | Run the factory hardware test? | Proceed | Cancel before any change |
| `ready_led` | Did the READY LED pass the 1 Hz blink test? | Pass | Fail this LED |
| `fault_led` | Did the FAULT LED pass the 1 Hz blink test? | Pass | Fail this LED |
| `uart0`, `uart1` | Did the fixed test string appear on that port? Asked on the control console | Pass | Fail this port |
| `uv_low` | Was the 24 V supply lowered slightly below the undervoltage threshold? Asked on the control console | Check `POWER_LOW` low within 1 s | Fail UV step, skip restore prompt |
| `uv_restore` | Was the 24 V supply restored? Asked on the control console | Check `POWER_LOW` continuous high for `T_recover` within 2 s | Fail UV step |

No prompt is active between an accepted answer and the next `FactoryPrompt`;
`yes` or `no` without an active control prompt returns `FAILED,E_STATE`.
`abort` and Ctrl-C are accepted on both terminals during confirmation and
every hardware step through `Sensor`; once `Summary` is entered they are not:
`abort` returns `FAILED,E_STATE` and Ctrl-C is ignored through the recovery
self-test. An accepted
answer clears the active prompt and advances the state before its `OK`
response is written; `abort` returns a framed `OK` and Ctrl-C
may not produce a response. [C]


- Factory execution masks the normal undervoltage supervisor completely from
  factory token acquisition through the recovery self-test: PA15 EXTI/ISR fan
  cutting, flag/event, undervoltage hold, gate, abort, recovery,
  `Undervoltage`/`BlockedUndervoltage` entries and the factory-format blocked
  path are all masked/suppressed (Section 2.11). The mask is set in the same
  atomic interrupt-masked and scheduler-critical transition that grants the
  factory token and revalidates `Run`/`FaultFull`; a pending unconfirmed PA15
  event is discarded when the mask activates, while a confirmed undervoltage
  state fails revalidation with the mask never set. The dedicated UV test
  step samples the raw `POWER_LOW` level directly to check the 1 ms-debounced
  low trigger and `T_recover` continuous-high recovery, records only its
  pass/fail as a factory step with device `Power`, and never enters the
  undervoltage state or changes fans, temperature, LEDs, recorder or system
  state. All other factory steps and parameters continue through any PA15 low
  level; outside the UV step a low during factory is manual bench adjustment,
  not a power loss, and there is no undervoltage abort, recovery gate or
  separate undervoltage re-enable. The mask is cleared during cleanup on a
  confirmed decline or pre-change abort, or after recovery `TestDone`, before
  `FactoryFinished{}` is posted: the prompt and factory flag are cleared, the
  mask is cleared with a fresh normal 1 ms PA15 debounce resample, both
  sessions and normal service are restored, and the control terminal processes
  `FactoryFinished{}` and releases the token guard last. Clearing starts a
  fresh normal 1 ms PA15 debounce so a still-low input enters normal
  undervoltage. [C]
- The watchdog remains armed throughout factory execution and is never
  disabled. Every factory wait, including waiting for a host answer, the UV
  poll loops and every long factory step, is built from timed waits of at most
  `HEARTBEAT_INTERVAL` (500 ms), with `watchdog::feed()` after every wait
  return. A long operator pause therefore does not reset the board, the
  factory format and sensor steps feed between their operations, and a hung
  task still causes a reset. [C]
- The factory test is a bench procedure. Temperature protection, normal
  undervoltage protection and normal fan fault handling are suspended; only
  the UV step's raw input check verifies the undervoltage signal. Do not run
  it in a hot cabinet without external cooling. [P]

### 2.16 Watchdog

`watchdog` is a taskless service module that owns the GD32F330 free watchdog
timer (`FWDGT`), one freshness slot for every non-idle registered worker task,
a permanent failure latch and the one-way PreReboot state. It has no task,
stack, timer, polling loop, allocation or log token: the FWDGT peripheral is
the timer, `start()` arms it once, and every monitored task calls `feed()` in
its own context after waits and flash operations. `schedule` provides the
current task identity and the registered-task table used to create and check
slots, `clock` provides the paused `SteadyClock`, `platform::init` sets
`DBG_CTL0.FWDGT_HOLD`, and `platform` decodes the reset cause. [C]

#### 2.16.1 Hardware configuration and timeout

- `FWDGT` is clocked by the internal 40 kHz RC oscillator (`IRC40K`, 20-60 kHz
  over tolerance) and uses a 12-bit downcounter with registers `CTL` at
  `+0x00`, `PSC` at `+0x04`, `RLD` at `+0x08` and status flags `PUD`/`RUD` in
  `STAT`. Writing `0x5555` to `CTL` unlocks `PSC` and `RLD`, `0xCCCC` starts
  the counter and `0xAAAA` reloads it; after the configuration unlock a
  reload needs no further unlock. The counter cannot be stopped by software
  once started; only a reset releases it. [C]
- `init()` clears the module state and programs prescaler `/32` (`PSC`) and
  reload `2499` (`RLD`) without writing `0xCCCC`. `start()` writes `0xCCCC`
  and immediately writes `0xAAAA`, so the first interval uses the configured
  reload rather than the reset default `0xFFF`. The nominal timeout is
  `(2499 + 1) * 32 / 40000 Hz = 2.0 s`; over the 20-60 kHz `IRC40K` range
  the actual timeout is approximately `1.33-4.0 s`. The shortest bound is
  what sizes the margins below; the hardware's maximum `/256` and reload
  `4095` give about 26.2 s nominal but is not used. [C]
- The option bytes leave `FWDGT` in software-start mode rather than hardware
  auto-start. The design relies on this and the first board bring-up verifies
  it together with the measured timeout and reset-cause decoding (OI-50). [P]
- `platform::init()` sets `DBG_CTL0.FWDGT_HOLD` (bit 8), which freezes FWDGT
  while a debugger has the core halted, so a debug session and the CPU fault
  halt of Section 1.4.1 are not reset by the watchdog; it has no effect while
  the core runs. [C]

#### 2.16.2 Lifecycle and monitored slots

The public API is declared in Section 4: `watchdog::init()`, `start()`,
`feed()`, `prereboot()` and `HEARTBEAT_INTERVAL` = 500 ms. There is no
`stop()` and no restart: once started, FWDGT runs until the next reset. [C]

- `init()` runs in the boot sequence after the startup gate and all module
  initialization, when `executor::init()` has registered the task set. It
  clears slots, latch and state and configures `PSC`/`RLD` without starting
  the counter.
- `start()` runs once from `main` with interrupts masked, immediately before
  `schedule::start_tasks()` in startup step 10, after the gate, module
  initialization, parameter loading and task registration are complete. It
  stamps one slot per non-idle registered worker with the current
  `SteadyClock` time: `recorder`, `one_wire`, `fan`, `led`, `temperature`,
  `system_task`, `terminal0` and `terminal1`. `idle` is not monitored and
  `watchdog` has no slot of its own. The slot set is fixed for the rest of
  the boot; tasks are not registered after `start_tasks()`. Then it arms
  FWDGT. Boot work before `start()` (including the startup gate and the
  initial flash scan) is intentionally outside watchdog coverage. From
  `start()` onward the watchdog covers the power-on self-test, normal
  operation, undervoltage recovery, factory execution and every normal wait until
  reset. [C]
- `feed()` derives the caller's task identity from `schedule`; it takes no
  task-id argument. It is valid in any monitored task's context and in a
  callback dispatched in that task's context, such as a `one_wire` completion
  callback, because the watcher dispatches with locks released. A call from
  an ISR, the idle or boot context, or an unregistered task is a caller
  defect. Before `start()` it performs no hardware write. [C]
- In the Running state, each `feed()` checks every existing slot timestamp,
  including the caller's previous timestamp, against the 1 s freshness window
  before refreshing the caller's slot. If any slot is stale it permanently
  latches failure and withholds the hardware reload; later feeds cannot clear
  the latch or reload in Running. Otherwise it updates the caller's slot to
  the current `SteadyClock` time and writes `0xAAAA` while every slot is
  fresh. The slot update, latch check and reload run in one short priority-2
  `BASEPRI` save/restore critical section that leaves the priority-0 PA15
  undervoltage interrupt and SysTick unmasked, so feeding never delays the
  undervoltage cutoff. [C]
- Every monitored task's wait is timed to at most `HEARTBEAT_INTERVAL`
  (500 ms) while any business deadline stays an absolute `SteadyClock`
  time point, and the task calls `feed()` after every wait return before
  dispatching callbacks or retrying. A long periodic interval such as 5 s is
  therefore a loop of at most 500 ms waits ending at the original deadline.
  The 1 s freshness window is measured on `SteadyClock`, which pauses during
  an FMC stall: frozen time consumes no lease, so a flash operation does not
  make a task appear stale. [C]
- A single worst-case 322 ms FMC operation plus a maximum 500 ms wait is
  about 822 ms, leaving about 0.5 s margin inside the 1.33 s shortest FWDGT
  timeout. Multi-operation flash sequences cannot rely on that single-op
  margin: `recorder` calls `feed()` immediately after every
  `flashrom::Writer::erase()` or `write()` return in save, format and
  recovery, before verification, retry, candidate skip, old-cluster recycle
  or any error/failure branch (Sections 2.13.5, 2.13.6 and 2.13.9).
  `flashrom` itself never feeds because it also runs during boot loading
  before `start()`. Format erases pages one by one with a feed in each gap;
  sixteen 300 ms erases would take about 4.8 s unfed and would otherwise
  exceed the timeout. [C]
- While the FMC is busy no code runs: the scheduler, flash-resident tasks and
  PA15 ISR all stop until the operation completes, and the pending
  undervoltage edge is serviced at the end of the operation (Section 1.4)
  unless factory execution is active, where the normal PA15 undervoltage path
  is masked completely from factory token acquisition through recovery and only
  the dedicated UV step's timed poll reads raw `POWER_LOW` (Section 2.15).
  The freeze delays SysTick and pauses the uptime; the first
  SysTick after the operation adds one tick, so deadlines expire late by up
  to the freeze length and `SteadyClock` pauses (Section 2.1, requirements
  NFR-016). CPU usage counts that one busy tick instead of the frozen span,
  accepted for a statistic. [C]

#### 2.16.3 Failure, debug freeze and reset

- If a task stops feeding, any other task's next `feed()` observes the stale
  slot, latches failure and stops reloading; if no task feeds at all, FWDGT
  expires by itself. The latch is permanent in Running, so recovery after a
  witnessed miss cannot cancel the reset; the reset occurs when the hardware
  timeout expires. [C]
- A watchdog reset returns the EN pins to high-Z, so the fans turn off, and
  the MCU restarts through the startup gate and self-test. The reset cause is
  decoded from `RCU_RSTSCK` and reported in `status.reset_cause` as
  `power_on`, `software`, `watchdog`, `fault` or `other`; a watchdog timeout
  reports `watchdog`, `reboot` reports `software`, and a CPU fault reset
  reports `fault` through the retained marker of Section 1.4.1. The watchdog
  writes no log entry and has no log token; the reset cause is its only
  report. [C]

#### 2.16.4 Normal reboot and PreReboot

The `reboot` command is admitted as an exclusive `Reboot` command, writes its
complete `OK` response including the terminating blank line and waits for
`tx_idle()` before shutdown starts. During factory execution or recovery it is
unavailable and rejected with `E_BUSY`. It has no cancel or bypass path.
`schedule::reboot()` posts the exit service and wakes every sleeper;
each monitored task handles the shutdown and calls one final normal
`watchdog::feed()` immediately before returning from its entry while its
task identity is still valid. Any timed wait used while a provider retires
also feeds on return. The fan cut and interface destruction follow the
shutdown paragraph in Section 1.7. [C]

- When the last registered task retires, the idle loop masks interrupts and
  returns from `schedule::idle_task()`. `main` calls `watchdog::prereboot()`,
  which one-way enters the PreReboot state and directly writes `0xAAAA`,
  ignoring all slots and the failure latch. No API returns to Running. `main`
  then walks `.fini_array` in reverse order and calls `watchdog::feed()`
  once more immediately before `platform::reboot()`; in PreReboot, `feed()`
  is a direct hardware reload and also ignores slots and the latch. The
  reset is requested by `platform::reboot()` (`SYSRESETREQ`) and reports
  cause `software`. [C]
- If a task never exits, the idle return never happens and `prereboot()` is
  never called; Running supervision latches the stale slot and the hardware
  timeout resets the MCU. If `main` or a destructor hangs after `prereboot()`
  and the last reload, FWDGT times out and the reset reports `watchdog`.
  [C]
- A failure latch already set during shutdown is ignored once `prereboot()`
  runs. That normal reboot can therefore complete with reset cause `software`
  and no diagnostic record even though a slot had gone stale; this is
  accepted because the shutdown is already rebooting the MCU and leaving
  reset cause as the only reliable report. [C]

### 2.17 Log

- Purpose: forward leveled diagnostic lines live to registered output streams,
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
  `executor`, `fan_control`, `sensors`, `temperature_control`, `console` or
  `recorder`. There is no central module enum or token table. An event
  carries the token of the namespace that logs it, so undervoltage, self-test
  and factory events use their owning module's token (`recorder`,
  `fan_control` or `executor`) instead of separate `power`, `selftest` or
  `factory` tokens:

  | Namespace | Owned constant | Wire token |
  | --- | --- | --- |
  | `executor` | `executor::LOG_MODULE_NAME` | `executor` |
  | `fan_control` | `fan_control::LOG_MODULE_NAME` | `fan_control` |
  | `sensors` | `sensors::LOG_MODULE_NAME` | `sensors` |
  | `temperature_control` | `temperature_control::LOG_MODULE_NAME` | `temperature_control` |
  | `console` | `console::LOG_MODULE_NAME` | `console` |
  | `recorder` | `recorder::LOG_MODULE_NAME` | `recorder` |

  The six tokens above are the settled set. There is no boot entry or `boot` token: the reset cause is reported
  only by `status.reset_cause`. There is no `led` tag and `log` has no relation to the
  `led` module; the tag names the source of an event, not a display target.
  The taskless `watchdog` module logs nothing and has no log token; it also
  has no `error_status` entry.
  The executor logs its system, parameter, self-test, factory and command
  state changes under its own token; `fan_control` and `recorder` log their
  own state changes, and the console module logs its I/O-level events under
  its token from the owning terminal task.
- Init and workspace: `log::init()` runs once at startup in task context
  before any log call or device registration, and reserves one fixed
  workspace buffer from the `base` allocator: the entry's `text`
  `base::LinearBuffer` with capacity `LOG_TEXT_CAPACITY` (512 bytes). Its
  capacity never changes after `log::init()`, so no log call allocates. The
  fixed module-private workspace holds the `LogEntry` and its buffer; it is
  static module state reused by every call, not a per-call stack buffer. A
  log call resets the used length to 0 before formatting; the capacity stays
  fixed. The entry holds 8-byte time (`clock::SteadyClock::TimePoint`), 4-byte
  `sequence`, the level, a `base::StringView module` and the
  `base::LinearBuffer text`. The message keeps at most `LOG_TEXT_CAPACITY`
  bytes in the buffer's used length (`data_size()`); no terminator byte is
  stored. The bounded message sink replaces CR, LF and NUL bytes in the input
  with spaces and stops storing after 512 bytes, so overlong `write` or
  `writef` output is truncated; it checks the accepted count returned by the
  nonblocking `LinearBuffer::write` and stops when the buffer is full. The cap
  is 512 bytes: it holds a complete diagnostic message while
  keeping the fixed workspace within the RAM budget. There is no separate row
  buffer; rows are formatted directly into each matching output stream. The
  types and constants are in Section 4.
- Sequence: every call consumes one value from a 32-bit counter, including a
  call with no matching device, one filtered out by every device's level and
  one every matching device refuses. The counter starts at 0 at reset; a call
  stamps its current value and increments it modulo 2^32. The sequence stays
  in `LogEntry`; it is not a column of the CSV row.
- Devices: `log::register_device(device, minimum_level)` takes a
  `base::OutputStream&` device and returns a move-only RAII `DeviceHandle`;
  destroying or move-assigning the handle unregisters at most one slot.
  Registration runs after `log::init()`. Multiple devices may be registered
  at once, up to `LOG_DEVICE_CAPACITY` (4 proposed); a registration when the
  table is full returns an empty handle and registers nothing. Registration
  and handle destruction run in task context under the same bounded critical
  section. The device object must outlive its handle. A device receives
  entries whose severity is at or above its `minimum_level`: `debug` receives
  every level, `error` only errors.
- Device contract: the output stream is written in the logging caller's task
  context under the bounded log critical section, once per matching registered
  device, with one complete CSV row through `base::format_to`. It must be a
  nonblocking `base::OutputStream` whose `write` accepts bytes promptly
  without blocking, allocating, calling `log`, changing a registration or
  retaining the written memory. When formatting succeeds, `log` calls
  `device.flush()` to mark the end of the row; the device uses that call to
  append its framing and attempt the whole-line commit. A short write or
  failed flush drops the row for that device only without retry, queue,
  partial output or blocking; the device owns how an incomplete row is
  discarded. During an active `log` command the executor supplies a framing
  view over the issuing Tty's `console::OutputStream`; the view enables line
  checksum tracking, writes the row into the Tty pending line workspace,
  appends the checksum and CRLF, and calls `flush()` once without waiting. The
  Tty commits the complete framed row only when its TX ring can hold every
  byte; otherwise the view calls `discard_line()` and drops the whole row,
  never a partial row, and an in-flight UART segment does not by itself drop
  it. The view's `flush()` returns true once the complete row is committed to
  the TX ring and false when the row was discarded. The framed worst-case log
  row is 1078 bytes (1067 raw + `#CRC32` + CRLF) and fits the 1152-byte
  pending workspace and TX ring. The executor registers the view for the
  command and keeps the returned handle in its per-terminal session; output
  on that Tty is exclusive to the view while the command is active.
- Formatting: `log::write(LogLevel, module, text)` and `log::writef(LogLevel,
  module, format, args...)` take `module` and `text` as `base::StringView`
  and take no `char*` argument; they use the `base` `format_to` and `Formatter`
  facility over a bounded message sink wrapped around the workspace
  `base::LinearBuffer`, with no bespoke printf subset. Each call runs in task
  context, never allocates and uses the one fixed message workspace instead of
  caller stack storage. It runs under one bounded interrupt-mask critical
  section at the priority-2 `BASEPRI` threshold used by the 1-wire bit
  sections: the priority-0 PA15 undervoltage EXTI and priority-1 SysTick stay
  live, while PendSV and the priority-3/4 interrupts wait. Inside that section
  it samples `clock::SteadyClock::now()`, consumes the sequence and scans the
  device table; if no registered device accepts the level, it returns without
  formatting. Otherwise it fills the workspace entry, renders the sanitized,
  truncated message into `entry.text`, and then for every matching registered
  device formats the row directly into that stream (the prefix is at most 41
  bytes and a fully quoted 512-byte message is at most 1026 bytes, so the
  unframed row is at most 1067 bytes) and calls `flush()`. The section is
  bounded by the
  512-byte message, one row formatting per matching device and at most four
  prompt device calls, so task switches and the lower-priority interrupts wait
  only for that work. The Tty ring updates reachable from the view and the
  watcher callbacks use short priority-2 `BASEPRI` critical sections; formatting runs
  outside those inner sections. A log call is never made from an ISR, the CPU
  fault routine or the 1 ms paths.
- Line format: one complete CSV data row `time_ms,level,module,message` with
  no column-name row, checksum or CRLF from the module itself; the console
  view adds the checksum and CRLF before its one-shot whole-line flush.
  `time_ms` is the entry's uptime in
  milliseconds, `level` is the lowercase severity token and `module` is the
  source namespace's `LOG_MODULE_NAME` token above; `message` is RFC4180
  quoted when it contains a comma, a double quote or leading or trailing
  whitespace, with embedded double quotes doubled. The row never contains CR
  or LF. For a `log` command the executor first writes the framed `OK` header,
  then the framed `time_ms,level,module,message` column-name row, then admits
  each live log row through the framing view; the executor owns the stream
  framing and termination framing, and there is no row buffer or staging.
- What is logged: application modules record significant transitions plus the
  two periodic decision logs. Covered events are system state transitions,
  fault set and clear, undervoltage entry and release, self-test results,
  per-fan `min_pwm` changes, parameter updates, factory steps, reboot requests
  and overtemperature latch set and clear. `sensors` logs its group status
  transitions under its own token; `executor` logs self-test, factory,
  parameter and system transitions under its token; `temperature_control`
  logs its overtemperature latch transitions under its own token and, every
  enabled 5 s PID evaluation, one `debug` decision row containing the inputs,
  state, error, trend, floor, deadband, aggressiveness, PID terms, requested
  delta, saturation, anti-windup state, output command, fallback and
  adaptation changes before and after that evaluation. `fan_control` writes
  one `debug` row per channel after each 100 ms loop decision as specified in
  Section 2.7.2. Both decision rows use the nonblocking log device contract
  and drop the whole row when the stream cannot accept it (the whole framed
  row is admitted or dropped, never partially transmitted). Drivers return
  status to their callers; the caller logs. The fan loop and sensor cycles
  write nothing while the state is unchanged, and an ordinary temperature
  evaluation that neither changes the latch nor runs the decision log writes
  nothing. [P]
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

- Purpose: own the current active warnings, protections and faults, the
  `errors` command body and the automatic FAULT LED update derived from those
  entries. It is the only source for `errors`; it keeps no history, timestamps
  or sequence, writes no log entry and is never persisted. Every reset clears
  the list. Section 2.17 defines the separate log.
- Command: `errors` takes no argument and is a `Read` command. Its body is a
  `type,level,device,message` column-name row followed by one row per active
  condition in list order (oldest insertion first; an updated condition keeps
  its position); with no active condition it has only the column-name row.
  `type`, `level` and `message` are fixed by the
  `error_status::ErrorType` variant; `device` is fixed by
  `error_status::ErrorDevice`:

  | `error_status::ErrorType` variant(s) | `type` | `level` | Full speed | `message` |
  | --- | --- | --- | --- | --- |
  | `FanMissing` | `fan_missing` | `severe` | yes | `fan missing or no tach feedback` |
  | `UnderSpeedWarning`, `UnderSpeedSevere` | `under_speed` | `warning`, `severe` | no / yes | `fan speed below target` |
  | `EarlyAging` | `early_aging` | `warning` | no | `below 95% of nominal speed` |
  | `ReplaceWarning` | `replace` | `warning` | no | `below 90% of nominal speed` |
  | `ReplaceSevere` | `replace` | `severe` | yes | `below 70% of nominal speed or cannot start` |
  | `Unstable` | `unstable` | `severe` | yes | `speed did not stabilize` |
  | `OutOfRange` | `out_of_range` | `severe` | yes | `full-speed RPM out of range` |
  | `SensorWarning`, `SensorSevere` | `sensor` | `warning`, `severe` | no / yes | `sensor group degraded`, `sensor group failed` |
  | `Undervoltage` | `undervoltage` | `protection` | no | `24 V input below threshold` |
  | `Overtemperature` | `overtemperature` | `protection` | yes | `temperature at or above overheat threshold` |
  | `StorageWarning`, `StorageSevere` | `storage` | `warning`, `severe` | no | `recorder storage needs attention` |
  | `FactoryTest` | `factory_test` | `severe` | no | `factory test canceled` for device `none`, otherwise `factory test step failed` |

  The full-speed bit is a fixed property of the condition type, exposed as
  `bool error_status::full_speed_enabled(ErrorType type) noexcept`; it is not
  stored per entry and does not follow the severity of an unrelated variant.
  A severe condition forces `Full` only when its bit is true, with one
  exception: a severe `FanMissing` (`NoFg`) channel is driven `Off` and kept
  stopped instead of going `Full`, while every other non-`NoFg` channel is
  forced `Full`; multiple `NoFg` channels stay `Off` and all five `NoFg`
  leaves every channel stopped. Both storage variants and `FactoryTest` have
  the bit clear, so storage problems and the factory-test fault never force
  full speed; `Overtemperature` has it set but is driven through the
  temperature layer, not the severe-fault arbitration. The bit does not
  affect the FAULT LED pattern, which still follows the severity level. [C]

  `device` names the affected device or subsystem: `none`, `power`, `fan1`
  to `fan5`, `sensor_ctrl`, `sensor_env`, `flash`, `ready_led`, `fault_led`,
  `usart0` or `usart1`. The fields are operator-facing text, not firmware
  identifiers and not a way to locate source code. The command never prints
  history or a cleared condition. The executor calls `error_status::snapshot()`
  in the issuing terminal task, adds the common header, CSV quoting and
  per-line CRC and writes the framed response through its Tty output stream. [C]
- Ownership: a module publishes and clears the entries for the conditions it
  owns; `error_status` only stores them, derives the fixed level, token and
  message and updates the automatic FAULT state through `led::set`; it makes no
  fault detection, arbitration or recovery decision. Every condition has
  exactly one owner and no module publishes or clears another module's
  entries. `fan_control` publishes each channel's active fan fault (warning
  variants `UnderSpeedWarning`, `EarlyAging`, `ReplaceWarning`; severe variants
  `FanMissing`, `UnderSpeedSevere`, `ReplaceSevere`, `Unstable`, `OutOfRange`;
  device `Fan1` to `Fan5`), clears the channel entry when its self-test starts
  and sets the result or restored fault at completion or cancel. `sensors`
  publishes and clears each sensor group's `SensorWarning` or `SensorSevere`
  condition (device `SensorCtrl` or `SensorEnv`) at the completed cycle that
  changes the group status; a group `Warning` includes the extra-device-only
  case (`PublicationFlag::ConsensusWarning` clear), while a consensus
  degradation has `PublicationFlag::ConsensusWarning` set (Section 2.5).
  `temperature_control` publishes and clears the protection `Overtemperature`
  entry (device `Power`) at the latch transition that changes its overheat
  state. The executor publishes only its
  own protection `Undervoltage` entry (device `Power`) and the severe
  `FactoryTest` entries for failed factory steps (failed item as device,
  including device `Power` for the factory UV step) or cancellation with no
  failed step (device `None`). The executor's system_task
  task aggregates `SystemStatus` and `FaultState` and observes sensor and
  temperature status to arbitrate system state and self-test abort, but never
  calls `error_status::set` or `clear` on behalf of another module. `sensors`
  logs its own group status transitions under its token,
  `temperature_control` logs its overtemperature latch transitions and enabled
  decision rows under its token, and the executor logs undervoltage, self-test,
  factory and system transitions under the `executor` token. `recorder`
  publishes its active storage condition as `StorageWarning` or
  `StorageSevere` (device `Flash`). The level rules are fixed: a clean empty
  region or a successful load/rewrite raises no fault; a damaged region with
  no usable record and a failed recovery rewrite raise `StorageWarning`;
  update failure raises `StorageWarning`; a format that cannot establish a usable
  good-cluster layout or leaves a residual valid record accessible raises
  `StorageSevere`; a successful update or format clears the active storage
  condition; undervoltage blocking is not a storage fault (Section 2.13.8).
  OI-04 is resolved by these rules.

- Factory suppression: factory entry is one atomic interrupt-masked and
  scheduler-critical transition that grants the exclusive execute token,
  revalidates `Run`/`FaultFull`, and sets the factory execution flag and
  normal UV mask together; an invalid state releases the token with the mask
  never set, a pending unconfirmed PA15 event is discarded when the mask
  activates, and a confirmed undervoltage state fails revalidation. Clear all
  entries only after a `confirm` answer of `yes`, before any factory step
  runs, so an earlier retained `FactoryTest` entry and every other active
  entry stay visible through confirmation and remain untouched on a confirmed
  decline (`no`, or `abort`/Ctrl-C before `yes`). During confirmation normal
  control remains active and nothing is cleared. After `yes` and through
  `Summary`, or an abort entering `Exit`, before recovery begins (Option A),
  there is no central error-status gate and producers stay quiet naturally:
  `temperature_control` is disabled with sensor cycles stopped and abandoned,
  so the temperature task publishes no `Overtemperature` entry; sensor cycles
  do not run, so no `SensorWarning`/`SensorSevere` is published; the
  `fan_control` factory path suspends normal fan fault arbitration and
  publication, so no fan fault is published; and the normal undervoltage
  supervisor is masked completely from token acquisition through recovery, so
  the executor publishes no `Undervoltage` entry and a factory format never
  returns `BlockedUndervoltage`. The UV test step samples raw `POWER_LOW`
  directly and can only record its own step failure with device `Power`,
  never an `Undervoltage` entry, hold or gate. At `Exit`, temperature control
  is re-enabled and temperature and sensor modules operate normally during
  recovery, so they may publish `SensorWarning`, `SensorSevere` or
  `Overtemperature`; the recovery self-test itself updates only fan faults,
  not learned floors or the recorder, and retained `FactoryTest` entries and
  `StorageSevere` are preserved. Recorder storage reporting is suppressed
  during factory execution except that `recorder::format()` itself publishes
  `StorageSevere` on `Failed` before returning it; the control terminal only
  returns `FactoryFormatResult` and the executor never publishes a storage
  entry. The executor publishes severe `FactoryTest` entries only at the
  factory `Summary` or an execution abort: one per failed step with that
  step's failed device (`format` → `flash`, `ready_led` → `ready_led`,
  `fault_led` → `fault_led`, `uart` → the tested `usart0`/`usart1`, `uv` →
  `power`, `fan1`..`fan5` → `fan1`..`fan5`, `sensor_ctrl` → `sensor_ctrl`,
  `sensor_env` → `sensor_env`), or one with device `None` when canceled with
  no failed step; a passing factory test publishes none. The framed summary
  output adds no entry and `overall` has no device. The failed entries are
  published on entering `Summary` or on an execution abort; `Summary` and the
  recovery self-test are non-cancelable (`abort` `E_STATE`, Ctrl-C ignored)
  and normal commands and `reboot` stay `E_BUSY`. A confirmed decline
  (`no`/`abort`/Ctrl-C before `yes`) publishes no factory entry, preserves
  every existing entry, changes no hardware, parameters, defaults, learned
  values or recovery, and preserves the staging table; its cleanup clears the
  active prompt and factory flag, clears the UV mask with a fresh normal 1 ms
  PA15 debounce resample, restores both sessions and normal service, and then
  posts `FactoryFinished{}` to both terminals; the control terminal keeps
  `test factory` active and holds its RAII token guard until it processes that
  completion and releases the guard last. An abort or Ctrl-C during a
  hardware step after `yes` through `Sensor` skips the summary and enters the
  common exit path. After summary pass/fail or such an abort the common exit
  path restores build-default parameters and resets learned floors, resets the
  staging table to build defaults, re-enables temperature and runs the
  recovery self-test with the terminals held until its `TestDone`. The
  recovery self-test preserves the retained `FactoryTest` entries and updates
  only fan faults, while temperature and sensor modules may publish their own
  entries during recovery; READY blinks during `Exit` recovery until
  `TestDone` and then returns `On`, while direct factory steps and `Summary`
  use READY `On`. FAULT follows active entries: it is `Off` during steps
  unless a failed-format `StorageSevere` makes it solid from the Format step
  onward or summary/abort `FactoryTest` entries are active, and after
  recovery a passing summary with no recovery-time fault entries ends `Off`.
  After recovery `TestDone`, cleanup clears the active prompt and factory
  flag, clears the normal UV mask with a fresh normal 1 ms PA15 resample,
  restores both sessions and normal service, and posts `FactoryFinished{}` to
  both terminals; the control terminal processes it and releases the token
  guard last. Failed `FactoryTest` entries are retained until the next
  confirmed factory run (`yes`) clears all entries or reset. No factory exit
  cleanup clears them. A normal reset still starts with an empty list. A
  producer updates `error_status` at the same transition that changes its
  fault or status state and clears the entry when the condition ends; when the
  transition is also logged, the producer calls `log` separately in the same
  task context.
- Relation to `FaultState`: `FaultState` and `SystemStatus` continue to serve
  fault arbitration and `status`; `error_status` does not replace them and
  `errors` does not read them directly. Producers update `error_status` from
  the same owned transitions so the two views agree without a second decision
  path in `error_status`. The automatic FAULT LED state is derived from the
  `error_status` entries rather than from `FaultState`, and is applied through
  `led::set` in the same priority-2 critical section as each list change.
  Severe-fault full-speed arbitration consults
  `error_status::full_speed_enabled(type)` so a severe entry with the bit clear
  (storage severe, factory test) keeps the normal fan command.
- Entry and identity: each active condition is one element of the module's
  non-intrusive `base::LinkedList`; the list node stores only
  `error_status::ErrorType` and `error_status::ErrorDevice` and supplies the
  links, so the values contain no list fields and no text, level or timestamp
  is stored. The pair of wire `type` token and `device` identifies one logical
  condition, ignoring the warning/severe variant: `UnderSpeedWarning` and
  `UnderSpeedSevere` are the same logical condition, as are
  `ReplaceWarning`/`ReplaceSevere`, `SensorWarning`/`SensorSevere` and
  `StorageWarning`/`StorageSevere`. `set(type, device)` searches the list: a
  present logical condition is updated in its existing node, including a
  severity change, without moving it; an absent condition is appended at the
  tail, so new rows follow older rows. `clear(type, device)` unlinks the
  matching node regardless of variant and is a no-op when absent.
  `clear_all()` empties the list. The list has no fixed capacity; its length
  is the active condition count. `snapshot` returns the active rows in list
  order.

- Storage and allocation: one heap node per active condition holds
  `ErrorType`, `ErrorDevice`, a previous link and a next link (12 bytes of node
  payload on this target plus the `base` allocator block); the module-static
  list header holds head, tail and count (12 bytes). There is no static entry
  array or fixed capacity. Normal operation bounds the active conditions to 10
  entries (five fan faults, two sensor groups, undervoltage, overtemperature
  and recorder storage). A factory failure has at most 12 `FactoryTest` entries
  (five fans, two sensor groups, flash/format, two LEDs, one tested UART port
  and the UV `Power` step) at `Summary`. A failed format's separate
  `StorageSevere` makes at most 13 entries (416 B of snapshot rows at 32 B per
  row) at `Summary`; retained `FactoryTest` entries coexist with up to 10
  normal entries for an absolute maximum of 22 entries (704 B). During `Exit`
  recovery the UV supervisor is masked and cannot publish, so the maximum is
  21 entries (672 B: 12 `FactoryTest` + `StorageSevere` + five fans + two
  sensor groups + overtemperature); after exit the absolute maximum returns
  to 22 entries (704 B). The list holds at most 22 nodes; `errors` snapshot
  rows are 32 B each. `base::LinkedList` owns node allocation and release:
  `create_node` allocates one detached node into a move-only `NodeHandle`
  outside the critical section, `attach_back` links it, `detach` unlinks into
  a `NodeHandle`, and destroying a `NodeHandle` releases the node outside the
  section. Critical sections only search, link, unlink or read the list size.
  Allocation exhaustion is the `base` allocator defect, so `set` has no
  failure return. The list is volatile and empty after reset. The node size
  and memory budget follow the RAM budget.
- Automatic FAULT update: after each `set`, `clear` or `clear_all`,
  `error_status` recomputes the automatic FAULT state from the resulting
  list and calls `led::set(led::Id::Fault, pattern)`: `On` when any active
  entry is severe, `Blink` when at least one is a warning and none is severe,
  and `Off` otherwise. Protection entries (`Undervoltage`, `Overtemperature`)
  do not contribute. An absent `clear` makes no `led` call; `clear_all` calls
  it with `Off`. `error_status` never touches GPIO. `led` owns the pins, the
  pattern timing, the per-LED test blinks and the factory LED test;
  `error_status` does not manage LED tests. The automatic pattern is stored
  even while the FAULT test blink is enabled and becomes visible immediately
  when `led::disable_test` disables that test. [C]
- Calls: `set(type, device)`, `clear(type, device)` and `clear_all()` run in
  task context only and update the list under one short critical section at
  the priority-2 `BASEPRI` threshold, leaving the priority-0 PA15 EXTIs and
  priority-1 SysTick live (Section 2.17). The `led::set` call that applies the
  automatic FAULT pattern runs inside that same priority-2 section; its
  nested save/restore section at the same threshold keeps the active-list
  update and the FAULT target atomic and is valid because restoring an already
  raised threshold does not unmask anything. Node allocation and release
  happen outside the section through the `base::LinkedList` detached-node
  operations:
  an in-place `set` allocates nothing, while an absent condition creates one
  node outside the section, rechecks the list under the section and attaches
  it at the tail, releasing the unused `NodeHandle` outside the section if
  another task inserted the same condition first. `clear` detaches the
  matching node into a `NodeHandle` under the section and releases it outside
  the section; `clear_all` moves the whole list into a local list under the
  section and lets the local destructor release its nodes outside it.
  `snapshot()` also runs in task context only; it has no fixed staging array
  and never allocates in a critical section. It reads the list size under a
  short critical section and returns a default empty `error_status::ErrorList`
  without allocating when none are active; otherwise it allocates one
  `base::UniquePtr<error_status::ErrorRow[]>` array of that count outside the
  section, then reenters the section to fill the rows from the fixed static
  tables. If the list grew past the allocated count between the two sections,
  it releases the array outside the section and retries; otherwise it fills
  one row per current entry and returns a list with that count. Every row view
  refers to a static literal owned by `error_status`. The returned move-only
  list owns its rows and stays valid across later list changes; the executor's
  terminal task obtains it with `snapshot()`, formats and sends the rows in
  list order outside the critical section and frees the list when the
  response finishes.
  Allocation exhaustion is the `base` allocator defect. No public `ErrorEntry`, `ErrorLevel` or row renderer
  exists; callers pass `error_status::ErrorType` and
  `error_status::ErrorDevice` to `set` and `clear` and receive ready-rendered
  `error_status::ErrorRow`s only from `snapshot()`. No ISR and no fault
  routine sets, clears or snapshots error status. [P]

### 2.19 Command executor

- Purpose and split: `executor` owns system/business flows, factory control and
  the console command service; every command execution and every factory
  step/answer belongs to it. It registers three tasks: `system_task`
  (priority 7, system and business flows), and one terminal task per console,
  `terminal0` (USART0) and `terminal1` (USART1), both at priority 8. The
  taskless `watchdog` module supervises every non-idle worker task and owns
  FWDGT (Section 2.16). The system_task owns the system state machine, global
  fault arbitration, self-test and factory sequencing, command admission and
  the per-terminal slots, `SystemStatus`/`FaultState` publication and its own
  `Undervoltage`/`FactoryTest` `error_status` entries. It does not own a
  parameter manager or a published runtime parameter copy; active settings
  live in the owning modules and staged settings live in the executor's shared
  seven-field staging table. It reads the integer temperature status on demand through
  `temperature_control::get_status()` for self-test abort, status output and
  fault decisions; it does not poll temperature status and has no factory
  display polling. The system_task also executes startup: it loads module
  parameters, runs the power-on self-test, constructs and initializes both
  `console::Tty` objects by placement new in the executor's two module-static
  aligned storage slots using the parked terminal watchers, and releases both
  terminal tasks only after both Ttys are initialized; each terminal task
  starts parked without a Tty, waits until both Ttys are initialized and the
  system_task releases it, then owns its `console::Tty` and watcher, assembles lines from the Tty
  input stream with the 96-byte limit, validates
  the optional `#<CRC32>`, performs lexical parsing and semantic validation,
  handles local echo, submits requests, gathers integer/string query data,
  formats all responses, prompts, the framed factory summary and log rows
  with base formatting, and adds
  CSV quoting, per-line CRC, CRLF and framing through the Tty output stream.
  There is no MCU line editing, backspace or history. The `console` module owns
  only the two taskless `console::Tty` objects over `uart::Port`: it buffers,
  echoes by the byte rule and moves bytes and never parses, formats, checksums
  or interprets a line. The executor never accesses UART registers directly.
  [C]
- Console has no task: each `uart::Port` needs one owning `Tty`, one watcher
  and one event dispatcher, and its terminal task supplies that watcher. A Tty
  has no timer, poll loop or autonomous work; RX data and TX completion post
  port events to the owning terminal task, which dispatches them and wakes the
  stream waiters. A third console task would add a stack and wait context with
  nothing of its own to run, so `console` registers no task (Section 1.5). [C]
- Cross-task coordination and state: the system_task and terminals communicate
  through two nullary work ports, `SystemTaskPort::Event::Work` and
  `TerminalPort::Event::Work`, registered in the watchers of the target task;
  payloads never travel in callback arguments but stay in fixed shared slots
  picked up under short priority-2 `BASEPRI` critical sections. Each terminal has a
  `TerminalShared` record:
  `SessionMode mode` (`Disabled`, `Normal`, `ControlFactory`,
  `PassiveFactory`), `CommandKind active`, `bool token_held`, `Request
  request` with `bool request_pending`, `Message message` with
  `bool message_pending`, and `U16 next_sequence`. Coordination shared state
  holds the execute-token class state (the classes currently held by active
  commands), the control terminal, the factory phase, the startup release
  flag set only after both Ttys are initialized, the fixed factory summary
  snapshot filled at `Summary`, and the seven-field console staging table.
  The executor owns the two module-static aligned `console::Tty` storage
  slots; neither holds a constructed object until startup step 12. [C] The staging table is
  always fully populated, is read and modified only in short critical
  sections, and is never a published runtime copy: active values are read
  from the owning modules. There is no waiting list, FIFO, queue slot or queue order: a terminal that
  cannot acquire the token keeps its desired class and its waiting state in
  its own task and does not hold a shared command slot. Per-terminal parser, line
  assembly, Tty and watcher, echo switch, log view handle and open response
  stream are touched only by the owning terminal task. A terminal submits a
  request by filling its `Request` slot under the critical section, marking
  `request_pending` and posting `SystemTaskPort::Event::Work`; the system_task
  copies the request, clears
  `request_pending` and posts `Reply` or progress messages back. A reply or
  progress message is written to the terminal's single `Message` slot and
  `message_pending` is set; the terminal copies and processes it, and clears
  `message_pending` only after the message has been fully processed and any
  output committed or dropped, then posts `SystemTaskPort::Event::Work` so a
  waiting message can follow. A full slot is never overwritten and provides
  backpressure; the fixed slot plus pending flag avoids any loss from wait-bit
  or callback coalescing. Critical sections only copy or pick up bounded state:
  they never block, never allocate and never call a recorder or other module
  service. Normal waiting happens in the waiting task's watcher on UART
  events, the nullary work ports, progress messages and timer or module
  events. [C]
- Requests and messages:
  - `Request` variants: `TestFanStart{fan}` (0 means all or 1-5),
    `TestFanCancel{}`, `TestLed{led id, on}`, `FactoryStart{}`,
    `FactoryAnswer{Yes|No}`, `FactoryAbort{}`,
    `FactoryFormatResult{recorder::FormatResult}`, and
    `FactorySummaryDone{}` (the control terminal acknowledges that the whole
    summary frame including the terminating blank line has been committed).
    The issuing terminal calls `schedule::reboot()` directly after its
    exclusive token and flush sequence; there is no `RebootRequest`. There
    are no parameter staging, reset, discard, update-prepare or update-commit
    request variants: `set`/`reset`/`discard`/`update` are executed directly by
    the issuing terminal task against the shared staging table, the owning
    modules and `recorder::update()`. [C]
  - `Message` variants: `Reply{seq, code, flags}` for a completed request,
    `TestRow{fan, result, detail, rpm, start_pwm}`, `TestDone{}` (terminating
    blank line and release, no save), `FactoryTakeover{}`,
    `FactoryPrompt{prompt id}`, `FactoryUartTest{}`, `FactoryFormat{}` (the
    control terminal calls `recorder::format()` once and returns
    `FactoryFormatResult` with only a silent acknowledgement; `recorder::format()`
    itself publishes `StorageSevere` on `Failed` before returning it, and the
    system_task records the failed step), `FactorySummary{}` (the control
    terminal copies the fixed summary snapshot under a short critical section,
    emits the complete framed summary block of Section 2.3.2 through its Tty
    output stream, and posts `FactorySummaryDone{}`), and `FactoryFinished{}`
    sent to both terminals after cleanup on a confirmed decline or pre-change
    abort, or after the recovery `TestDone`; the control terminal keeps the
    factory command active and holds its token guard until it processes this
    completion. [C]

- Lifetime: `executor::init()` runs during step 8 of startup, clears the
  shared state and registers `system_task`, `terminal0` and `terminal1`; the
  command service stays disabled until step 12 makes the consoles available
  (Section 1.7). The executor owns two module-static storage slots, each
  aligned and sized for `console::Tty`, with no constructed object initially.
  The system_task's initial startup calls `fan_control::load_parameters()` and
  `temperature_control::load_parameters()` before the power-on self-test, runs
  `Tester::test_all()`, constructs and initializes both `console::Tty` objects
  by placement new in those slots with the port watchers registered by the
  parked terminal tasks (each constructor creates and enables its `uart::Port`),
  and only after both constructions complete sets the startup release flag and
  releases both terminal tasks. Each terminal task begins parked with its
  watcher registered and has no Tty; it waits until both Ttys are initialized
  and the system_task releases it, and before release it drains and discards
  received input, produces no response and touches neither slot. After release
  each terminal discards any RX bytes buffered before release with no response,
  takes ownership of its constructed Tty through the pointer to its slot and
  enables the command service on its console. The system_task obtains copies of
  both `one_wire::Bus` objects at task entry for the factory direct sensor step
  (Section 2.15) and holds them until it exits. On a normal shutdown the
  system_task releases its `Tester` pointer before the fans are cut (Section
  1.7); each terminal task cancels its log stream, releases its `log` device
  handle while the Tty output stream is still alive, explicitly invokes the
  destructor of its constructed Tty exactly once (unregistering its watch
  handles before releasing the port and ring buffers) and returns; the static
  storage is not freed, the system_task never destroys a Tty, no destructor
  runs for an unconstructed slot, and an abnormal exit never runs this path.
  [C]
- Boundary with the console I/O streams: `Tty` owns the port, RX ring,
  committed TX ring, pending line workspace, nonblocking streams, echo and
  line CRC state; it delivers received bytes and transmits ring segments
  through the port. The executor builds and formats every line, writes it to
  the pending workspace and calls the stream's whole-line `flush()`; for every
  normal output line it retries `flush()` with bounded `WriteReady` waits and
  `watchdog::feed()` until the complete line is committed, while the `log`
  view calls `flush()` once and calls `discard_line()` on failure. The
  executor never touches `uart::Port` or the wire registers. A
  line rejected by checksum or lexical parse is formatted as `FAILED` with
  `E_CHECKSUM`, `E_SYNTAX` or `E_UNKNOWN_COMMAND` by the same terminal task
  without execution. The executor's output-formatting sources are the only
  place that converts integer snapshots to `F32`; its system_task and its
  parser, command, lock and request/event sources are integer-only, and no
  formatted value crosses tasks. [C]
- Command classes, sessions and admission: there is no global write lock.
  Every command carries a `CommandClass`: `Read`, `Set`, `Update`, `Test` or
  `Reboot`; `echo` is local. `Read` commands are mutually non-exclusive and
  compatible with `Set`; `Set` commands are mutually exclusive; `Update`,
  `Test` and `Reboot` are exclusive with every other command. Admission is a
  lock-like blocking token, for example
  `auto result = acquire_execute_token(command_class); if (result) { /* Run
  the command while result is held. */ }`. The result is a move-only RAII
  token guard that releases the token from its destructor when the command
  completes, is canceled or its response stream ends; an empty guard means
  acquisition failed. If the class is incompatible with the classes currently
  held, `acquire_execute_token` blocks that terminal task in its watcher.
  When another command successfully acquires the token, every other thread
  currently blocked in acquisition fails it and returns an empty guard; that
  terminal does not execute the command and replies `FAILED,E_CANCELED`,
  except during reboot shutdown where the canceled wait ends without a
  response.
  A token release posts the terminal work ports so blocked tasks retry
  compatibility, and each wait uses bounded timed waits with
  `watchdog::feed()` on return. There is no FIFO, waiting slot, queue order
  or reservation, and a waiting command does not create a central entry;
  with two terminals a waiting terminal is occupied and cannot submit a
  second command. A terminal has at most one command active or waiting for
  the token; a further request on the same terminal is rejected immediately
  with `E_BUSY`, and only Ctrl-C is accepted while the terminal has an
  active command or token wait. Ctrl-C on the waiting terminal withdraws
  its own acquisition and replies `FAILED,E_CANCELED` without executing the
  command. The token is a short
  critical-section class state, not a task lock: only one task updates it at
  a time, and no critical section blocks, allocates or calls a module
  service. `Read` commands and the local `echo` setting need no system_task
  request once the token is acquired: `Read` bodies are gathered, formatted
  and written by the issuing terminal task, and their response streams are
  per-terminal so both terminals may hold independent reads or logs while a
  `Set` runs on either terminal. [C]
- Bypass rules: fault handling, overtemperature, undervoltage and Ctrl-C
  bypass command admission. Fault and undervoltage events go directly through
  the modules that own them; the executor persists no command wait in front of
  them. Ctrl-C is a control character detected in the receiving terminal task,
  not a parsed line command: it withdraws that terminal's own token wait
  with `FAILED,E_CANCELED` or requests cancellation of its own active command
  (`TestFanCancel`, `FactoryAbort` or closing its own log), without taking an
  execute token. Ctrl-C during a non-cancelable active command (`update`, a
  read response, `test led`, `reboot` and the like) is ignored until that
  command completes; it cancels only a token wait, `test fan`, factory
  execution while cancelable or an active `log`; Ctrl-C is ignored in the
  non-cancelable factory `Summary` and recovery self-test.
  The only cross-terminal cancellation is factory `abort`/Ctrl-C from either
  terminal during factory confirmation or a hardware step through `Sensor`.
  The system_task cancels an active self-test or aborts factory execution on
  its own authority for overtemperature or non-fan severe faults as defined
  in Section 3.5. A
  low-voltage event never waits for a token or active command. [C]

- Factory acquisition and sessions: `test factory` waits for the exclusive
  execute token through the same blocking acquisition as every other command.
  Factory entry is one atomic interrupt-masked and scheduler-critical
  transition that grants the exclusive token, revalidates `Run`/`FaultFull`,
  and sets the factory execution flag and normal UV mask together, so no PA15
  ISR or recorder task can interleave; an invalid state releases the token
  with the mask never set and replies `FAILED,E_STATE`. A pending unconfirmed
  PA15 event is discarded when the mask activates, while a confirmed
  undervoltage state fails revalidation. Because an exclusive holder overlaps
  no active command or stream, the issuing terminal enters
  `SessionMode::ControlFactory` and the other enters
  `SessionMode::PassiveFactory` through `FactoryTakeover{}` without any
  cleanup, cancellation or `passive_ready` handshake; any other terminal
  command already blocked in token acquisition fails acquisition when
  `test factory` gets the token, does not execute and replies
  `FAILED,E_CANCELED`. From then the factory flow masks the normal PA15
  undervoltage supervisor completely as Section 2.15 specifies; its dedicated
  UV step polls raw `POWER_LOW` through `gpio::read_pin()` without unmasking
  that path, and normal requests from either terminal other than the accepted
  prompt answers and `abort`/Ctrl-C during confirmation and the hardware steps
  through `Sensor` are rejected with `E_BUSY`; `reboot` is likewise rejected.
  A control terminal's bare answer is parsed before normal command parsing,
  validated as control-only `yes`/`no` or either-terminal `abort`, sent as
  `FactoryAnswer`/`FactoryAbort`, and the accepted answer clears the prompt
  and advances state before the framed `OK` reply is written; Ctrl-C may
  produce no response. A confirmed decline (`no`/`abort`/Ctrl-C before `yes`)
  ends the test without hardware, parameter, default, learned or recovery
  change, summary or factory fault; its cleanup clears the active prompt and
  factory flag, clears the UV mask with a fresh normal 1 ms PA15 debounce
  resample, restores both sessions to `Normal`, and posts `FactoryFinished{}`
  to both terminals; the control terminal keeps `test factory` active and
  holds its RAII token guard until it processes that completion, and the guard
  releases the token last. On entry to `Summary` the system_task fills the
  fixed summary snapshot, publishes failed `FactoryTest` entries, posts
  `FactorySummary{}` to the control terminal and waits for `FactorySummaryDone{}`
  before `Exit`; `Summary` is non-cancelable (`abort` `FAILED,E_STATE`,
  Ctrl-C ignored) and an abort after `yes` before `Summary` skips the summary
  and enters the common exit path. At `Exit` temperature control is re-enabled
  and temperature and sensor modules operate normally during recovery, so they
  may publish `SensorWarning`, `SensorSevere` or `Overtemperature`; the
  recovery self-test itself updates only fan faults, not learned floors or the
  recorder, and retained `FactoryTest` entries and `StorageSevere` are
  preserved. READY blinks during `Exit` recovery until `TestDone` and then
  returns `On`; after `TestDone`, cleanup clears the active prompt and factory
  flag, clears the normal UV mask with a fresh normal 1 ms PA15 resample,
  restores both sessions to `Normal`, and posts `FactoryFinished{}` to both
  terminals; the control terminal processes it and the token guard releases
  the token last. [C]
- Command flows:
  - `set`, `reset`, `discard`: the issuing terminal task parses, validates
    and executes the operation directly against the shared seven-field
    staging table under short critical sections, then formats the header-only
    result; it submits no system_task request. Only the staging table changes
    and no flash or layer setter is called. `discard` always copies active
    values back and returns a header-only `OK`; there is no no-staged case or
    message row. [C]
  - `get`: admitted as a `Read`; the terminal task snapshots the active seven
    settings from `fan_control` and `temperature_control`, the staged seven
    settings from the shared staging table, and the live statistics
    (`schedule::cpu_usage_permille()` and `base::ram_stats()`), formats the
    integer/string fields in the requested order and writes the framed rows
    through its Tty output stream. [C]
  - `update`: admitted as an exclusive `Update` command and executed entirely
    by the issuing terminal task while it holds the token; it submits no
    system_task request. It validates the whole staging table, builds
    `Parameters next` from `fan_control::get_parameters()` preserving the
    learned tail and overwriting the seven user fields from the staging
    table, calls `fan_control::set_parameters(next)`,
    `temperature_control::set_parameters(next)` and
    `recorder::update(next)` once in that order, then reports `OK`,
    `FAILED,E_STORAGE` or `FAILED,E_STATE`. There is no equality/no-change
    skip and the staging table is not cleared or changed. `Failed` publishes
    `StorageWarning`; no failure rolls back the module setters or reverts the
    recorder read snapshot (Sections 2.13.8 and 2.14). [C]
  - `test fan`: admitted as an exclusive `Test` command. The system_task starts
    the asynchronous `Tester` and posts one `TestRow` per completed row; the
    issuing terminal formats the `OK` header and each committed row, ending on
    `TestDone` with the terminating blank line and command release. Only a
    qualifying completed console row (Section 2.8.3) updates that channel's
    runtime learned `min_pwm[i]`/`min_pwm_learned[i]`, and the system_task
    then refreshes the temperature runtime copy via
    `fan_control::get_parameters()` and
    `temperature_control::set_parameters()`; automatic power-on, recovery and
    factory tests never learn or touch the recorder. There is no persistence
    threshold, no recorder write and no synthetic `save_failed` row.
    Ctrl-C sends `TestFanCancel`; rows completed before cancellation stay
    committed, the in-progress channel gets its `Canceled` row unless it has
    already committed severe `NoFg`, in which case the `NoFg` row stays final
    and the channel stays `Off`; untested channels get no rows, and
    `TestDone` releases the command. A command on the other terminal blocks in
    token acquisition while this exclusive test runs; after release it retries
    compatibility, and it fails with `E_CANCELED` without executing if another
    command acquires the token first. [C]

  - `test factory`: admitted as an exclusive `Test` command through the
    atomic entry (token grant, `Run`/`FaultFull` revalidation, factory flag
    and UV mask set, with a pending unconfirmed PA15 event discarded) and the
    control/passive session handoff described above and in Section 2.15. The
    system_task drives the factory phase and sends prompts to the control
    terminal and the fixed UART test string to the passive terminal; each
    target terminal formats and writes through its own Tty output stream. For
    the format step the system_task posts `FactoryFormat{}` to the control
    terminal task, which calls `recorder::format()` once and returns
    `FactoryFormatResult`; `recorder::format()` itself publishes
    `StorageSevere` on `Failed` before returning it, the control terminal
    publishes no storage entry, the system_task records the failed step, and
    hardware tests continue. After the UART step the UV step prompts on the
    control terminal, polls raw `POWER_LOW` through `gpio::read_pin()` for
    the debounced low trigger and `T_recover` high recovery, and records only
    a UV step failure with device `Power` without entering the normal
    undervoltage path. The fan step calls `Tester::test_factory()`, posting
    `FactoryFanTested` rows and ending with `FactoryTestDone`; a channel with
    no FG or FG loss is disabled immediately (EN high, PWM 0), fails with
    `NoFg`, and skips its remaining checks while later channels continue, and
    cancellation disables the in-progress channel immediately; the sensor step
    runs the direct cycle on the system_task's held `one_wire::Bus` copies.
    On entering `Summary`, the system_task fills the fixed summary snapshot,
    publishes one retained severe `FactoryTest` entry per failed step with its
    mapped device (or none on pass), posts `FactorySummary{}` to the control
    terminal and waits for `FactorySummaryDone{}`; the control terminal formats
    and writes the complete framed summary block (Section 2.3.2) from a
    snapshot copy and never sends it to the passive terminal. `Summary` and the
    recovery self-test reject `abort` with `FAILED,E_STATE` and ignore Ctrl-C.
    After the summary acknowledgement or an execution abort after `yes` before
    `Summary`, enter the common exit: restore seven build defaults, reset the
    staging table to build defaults, clear runtime learned floors to 0/false,
    apply the runtime copy to both layers, re-enable temperature control and
    trigger the recovery self-test; temperature and sensor modules then
    operate normally during recovery and may publish `SensorWarning`,
    `SensorSevere` or `Overtemperature`, while the recovery self-test itself
    updates only fan faults, not learned floors or the recorder, and retained
    `FactoryTest` entries and `StorageSevere` are preserved. READY blinks
    during `Exit` recovery until its `TestDone` and then returns `On`. Both
    terminals remain held and the token remains held until cleanup; after
    recovery `TestDone`, cleanup clears the active prompt and factory flag,
    clears the normal UV mask with a fresh normal 1 ms PA15 resample, restores
    both sessions to `Normal`, and posts `FactoryFinished{}` to both terminals;
    the control terminal keeps the command active and holds its guard until it
    processes that completion, then releases the token last. A confirmed
    decline (`no`/`abort`/Ctrl-C before `yes`) follows the no-change cleanup in
    Section 2.15 with the same teardown, `FactoryFinished{}` and last token
    release. Failed `FactoryTest` entries are retained until the next
    confirmed factory run (`yes`) clears all entries or reset. The system_task
    never polls temperature status for factory display, and `status` has no
    factory fields (Section 2.3.7). Factory execution masks the normal
    undervoltage supervisor completely from token acquisition through
    recovery, so PA15 edges never trigger the ISR/recorder path, abort, alter
    factory steps, publish `Undervoltage` or block format; only the dedicated
    UV step's direct raw poll records its own `FactoryTest` `Power` step
    result. [C]
  - `test led`: admitted as an ordinary exclusive `Test` command through the
    same token acquisition, with no special cancellation and no write lock.
    The system_task validates the state after acquisition: factory execution
    including the summary and recovery rejects with `E_BUSY`, and undervoltage,
    the undervoltage-recovery self-test or any service state other than
    `Run`/`FaultFull` rejects with `E_STATE`; otherwise it
    calls `led::enable_test(Id)` for `on` or `led::disable_test(Id)` for
    `off`, and replies with the result. [C]
  - `errors`: admitted as a `Read`; the terminal task calls
    `error_status::snapshot()`, formats the rows, writes the framed response
    and destroys the move-only list in the same task. [C]
  - `log`: admitted as a `Read`; the terminal task creates a framing view
    over its Tty output stream, enables its line checksum tracking, writes
    the framed `OK` header and the framed `time_ms,level,module,message`
    column-name row, then calls `log::register_device(view, minimum_level)`
    and keeps the returned handle in its session. The view writes each live
    row into the Tty pending line workspace, appends the checksum and CRLF in
    `flush()` and explicitly calls the console stream's `flush()` once; the
    Tty commits the row only when the TX ring can hold the entire framed row,
    otherwise the view calls `discard_line()` and drops the whole row, never a
    partial row, with no queue, staging, retry or blocking, and an in-flight
    UART segment does not by itself drop it. Ctrl-C
    terminates the log response with its terminating blank line and releases
    the command. Both terminals may hold independent log streams; an
    exclusive command from the other terminal blocks in token acquisition
    until the log ends, while compatible `Read`/`Set` commands may proceed; if
    another command acquires the token when the log ends, the still-waiting
    exclusive command fails with `E_CANCELED` without executing. `test factory`
    also waits for the exclusive token, so it never closes a passive
    terminal's log. [C]
  - `status`: admitted as a normal-state `Read`; the terminal task gathers the
    system_task's published `SystemStatus`/`FaultState` snapshot (which no
    longer carries parameters or staged flags), the active seven settings
    directly from the owning modules, the seven staged values from the staging
    table, the live temperature status from
    `temperature_control::get_status()`, the CPU/RAM statistics, the live
    `led::test_enabled(Id)` flags and the live `recorder::get_state()` value,
    formats the complete `key,value` body in the whitelisted output formatter
    and writes it. `staged` is `1` iff a staged user value differs from its
    active value. There is no factory field, record count row or status
    polling loop. [C]
  - `version`, `help`: admitted as a `Read`; the executor owns the command
    metadata and formats the CMake-generated static version rows or help text
    lines in the issuing terminal task, adding checksums and framing before
    sending. `help` lists commands in table order, accepts full two-word
    commands only, rejects `help test` as `E_UNKNOWN_COMMAND`, rejects extra
    arguments as `E_SYNTAX`, and emits no blank body lines. [P]
  - `echo`: local to the issuing terminal and never waits for an execute
    token; the terminal task calls `Tty::set_echo_enabled` on its own Tty and
    returns success, and the setting applies to its own raw-byte input echo
    only. [C]
  - `reboot`: waits for the exclusive execute token like any other command; a
    fresh request during factory execution including the summary and recovery
    is rejected with `E_BUSY`. Once the token is held, the terminal waits for whole-line
    commit of the complete `OK` response including the terminating blank line,
    both terminals stop accepting commands, so any other thread blocked in
    token acquisition fails it and ends unexecuted without a response, both
    terminal output streams are flushed to wire idle through `tx_idle()`, and
    the issuing terminal calls `schedule::reboot()`. Once the token is held
    there is no cancel or bypass path; Ctrl-C is ignored until reset. Normal
    shutdown retires the system_task, both terminal tasks and every other
    task, `fan_control` cuts the channels and `main` runs the destructors; any
    still-open stream ends at reset. The RAM staging table is discarded and
    never saved. [C]
- Logging: the executor logs its system, parameter, self-test, factory and
  command-induced state changes under its `executor` token from the task that
  owns the transition. `fan_control`, `sensors`, `temperature_control` and
  `recorder` log their own state changes; the console module logs its
  I/O-level events under its `console` token from the owning terminal task.
  The executor publishes only
  its own `Undervoltage` and `FactoryTest` entries through
  `error_status::set` and `clear`; it never publishes or clears sensor,
  overtemperature, fan or storage entries on another module's behalf.
  `recorder::format()` itself publishes `StorageSevere` before returning
  `Failed`. The
  terminal tasks' only `log` calls are the issuing `log` subscription, and
  they never call `error_status::set` or `led::set` outside the command paths
  above. [P]
- Interface note: the `console::Tty`/stream interface is settled in
  Section 2.3.1 and Section 4; the shared slot layout, execute-token class
  state, nullary work ports, `Request` and `Message` variants, session modes
  and command admission rules above are normative. OI-47 is resolved by this
  layout. [C]

---

## 3. State machines

### 3.1 System state

| State | Entry | Exit | Actions |
| --- | --- | --- | --- |
| `Reset` | Power-on, watchdog reset or software reset (including the CPU fault reset of Section 1.4.1) | Startup assembly completes | All EN and PWM pins high-Z; fans off |
| `SafeInit` | `main` starts | Clock, SysTick, scheduler core, log workspace/heap, LED pins, flashrom region and recorder PA15 input/EXTI are initialized | `platform::init()` switches the core to 84 MHz; `led::init()` opens its pins; `flashrom::init()` configures the region; `recorder::init()` enables the GPIOA port clock, configures PA15 as a floating input, registers the PA15 ISR and arms both EXTI edges, clears the caches and registers its task; no central fan pin setup, so EN and PWM pins remain high-Z; READY off before `led::init()`, then `Blink` |
| `PowerGate` | `SafeInit` done | Gate period passes | Keep fans off; READY `Blink` (boot gate toggles it through `led::set`); wait in 1 ms steps; no further peripheral init beyond the LED, flashrom and recorder setup already done; cold startup gate `T_charge = 100 ms` [C]; undervoltage-recovery gate `T_recover = T_charge + 500 ms`, about 600 ms [C] |
| `Init` | Gate passes | All remaining module `init()` calls and `.init_array` global constructors complete | Each remaining module enables the port clocks it needs with `gpio::enable_port_clock()` and initializes its own pins: timers, UART (ports not enabled), 1-wire, all remaining module `init()` calls (each builds its defaults and zero/false runtime learned tail with no flash access or dependency on dynamically constructed globals), `executor::init()`, `watchdog::init()` configuring FWDGT `/32` reload `2499` without starting it; no parameter self-load and no recorder flash access during `init()`; `.init_array` global constructors run after every module `init()` and before any worker task (no task start or wait on task-serviced modules); console command service disabled; READY `Blink` |
| `SelfTest` | Step 10 starts tasks after `Init` (startup), or undervoltage release gate passes (UV recovery) | Startup: `TestDone` then step 12 completes `Tty` initialization and release; UV recovery: `TestDone` restores normal state | Step 10 arms `watchdog::start()` with interrupts masked immediately before `schedule::start_tasks()`; on startup the system_task first calls both module `load_parameters()` (first recorder access scans and recovers under the armed watchdog; empty keeps module build defaults with no executor defaults and no write), then runs the automatic power-on self-test while temperature stays disabled with no sensor cycles; no `Tty` exists yet, command service is unavailable and pre-release input is discarded with no response; at `TestDone` READY becomes `On`, temperature is enabled, staging is seeded, the system_task constructs and initializes both `Tty` objects by placement new in the executor's static aligned slots using the parked terminal watchers and releases both terminal tasks only after both are initialized; on UV recovery temperature is enabled first and both consoles stay available as in Section 3.1.1; READY `Blink` until `TestDone`; a console `test fan` keeps READY `On` |
| `Run` | Self-test done | Undervoltage or reset | Normal control; both consoles available and executor enabled per Section 3.1.1; watchdog armed and fed by every non-idle worker after waits and flash operations; READY `On` |
| `Undervoltage` | PA15 low, debounced by the recorder | Release gate passes | Fans forced off by the ISR then held off; temperature output masked with sensor cycle cancelled/abandoned; no new flash writes; LED test blinks cleared; READY `Blink`; FAULT shows other faults; both consoles stay available with the command restrictions of Section 3.1.1 |
| `FaultFull` | Severe fault whose full-speed bit is set | Fault recovery | Non-`NoFg` fans `Full`, while a severe `NoFg` channel stays `Off`; READY `On`; FAULT solid; both consoles available per Section 3.1.1; a severe storage fault with the bit clear stays in `Run` with normal fan command and FAULT solid |
| `FactoryTest` | `test factory` enters atomically from `Run` or `FaultFull`: one interrupt-masked/scheduler-critical transition grants the exclusive execute token, revalidates state, sets the factory flag and masks the normal UV supervisor, then switches sessions to control/passive before confirmation; includes confirmation, hardware steps (including the direct raw-input UV test), `Summary` and the exit recovery self-test | Confirmed decline (`no`/`abort`/Ctrl-C before `yes`) cleans up (clear prompt/factory flag, clear UV mask with fresh normal 1 ms PA15 resample, restore sessions/service), posts `FactoryFinished{}` to both terminals, and the control terminal holds the token guard until it processes that completion and releases the guard last; `abort`/Ctrl-C after `yes` through `Sensor` skips the summary and enters `Exit`; after summary pass/fail or such an abort, recovery `TestDone` leads to cleanup (clear prompt/factory flag, clear UV mask with fresh resample, restore sessions/service) and `FactoryFinished{}` to both terminals, with the control terminal releasing the token guard last | Fans stop before steps or on exit; temperature disabled after `yes` with sensor cycles stopped/abandoned, then re-enabled at `Exit` with temperature and sensors operating normally during recovery (Option A: suppression after `yes` through `Summary`/abort before recovery); READY `On` during confirmation, steps and `Summary`, and `Blink` during `Exit` recovery until `TestDone`, then `On`; FAULT follows active entries (`Off` during steps unless failed-format `StorageSevere` makes it solid from `Format` onward or summary/abort `FactoryTest` entries are active); interactive prompts over the terminals with no status polling; format, UV and fan factory tests executed by the executor; passive terminal rejects normal commands and `reboot` with `E_BUSY`; normal undervoltage supervisor masked completely from token acquisition through recovery while the UV step only reads raw `POWER_LOW`; at `Summary` the system_task fills the fixed summary snapshot, publishes one retained severe `FactoryTest` entry per failed step (mapped devices, at most 12 entries plus separate `StorageSevere`, 13 entries/416 B at Summary), and sends the framed summary block of Section 2.3.2 to the control terminal only, waiting for `FactorySummaryDone` before `Exit`; `Summary` and recovery are non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored) and both terminals/token stay held through recovery `TestDone`; recovery self-test itself updates only fan faults, preserves retained `FactoryTest`/`StorageSevere`, and temperature/sensor modules may publish entries during recovery; watchdog remains armed and fed by bounded timed waits |

`FaultFull` is a convenience view of `Run` with a severe fault whose fixed
full-speed bit (`error_status::full_speed_enabled`) is set. The system can
still serve consoles and run self-test in this state. `StorageSevere` and
`FactoryTest` do not enter it because their bit is clear.

State notes:

- The `system_task` task owns the system state machine and runtime fault
  arbitration; the taskless `watchdog` module supervises every non-idle
  worker slot's freshness and reloads FWDGT (Section 2.16). The `recorder`
  supervisor reports its gate transitions
  (`PowerGate`/`Undervoltage`) to the `system_task`; the PA15 ISR still cuts
  the fans directly, before any state update.
- Undervoltage can be entered from any normal state; factory execution masks
  the normal undervoltage supervisor completely from token acquisition through
  recovery and never enters this state; its UV step only polls raw
  `POWER_LOW` directly (Section 2.15). The ISR cuts the fans
  before the state machine updates; a sub-1 ms low glitch is rejected and the
  prior outputs are restored without entering the state.
- After undervoltage release, the system returns to `PowerGate`; the
  `T_recover = T_charge + 500 ms` (about 600 ms) [C] release wait satisfies
  the gate, so it does not wait twice, then the system_task releases the fan
  hold with `fan_control::release_undervoltage()`, calls
  `temperature_control::enable()` first for a fresh `Off` loop whose first
  evaluation selects `Full` until a valid new cycle, and reruns the automatic
  `SelfTest`. Both consoles stay in normal command service throughout
  undervoltage and the recovery self-test with the restrictions of
  Section 3.1.1. The temperature task had stopped and abandoned its previous
  sensor cycle; the previous speed, sensor cycle, interrupted test and loop
  history are not restored. [C]

- `FactoryTest` entry is one atomic interrupt-masked and scheduler-critical
  transition that grants the exclusive execute token from `Run` or
  `FaultFull`, revalidates the state, and sets the factory flag and normal UV
  mask together; an invalid state releases the token with the mask never set,
  a pending unconfirmed PA15 event is discarded when the mask activates, and
  a confirmed undervoltage state fails revalidation. It switches both
  terminals to control/passive without cleanup, and disables temperature
  output with `temperature_control::disable()` only after `yes` (sensor cycles
  stopped and the in-flight cycle abandoned). It suspends normal command
  service and fan-fault handling, masks the normal undervoltage supervisor
  completely from token acquisition through the recovery self-test (the UV
  step samples raw `POWER_LOW` directly without unmasking it), and uses the
  executor's control/passive terminal sessions and prompt validation for
  factory steps (Section 2.19). The system_task remains the only owner of the
  system state, test and factory state machines. A confirmed decline
  (`no`/`abort`/Ctrl-C before `yes`) stops factory execution without changing
  hardware, parameters, defaults, learned values or recovery, and without a
  summary or factory fault; its cleanup clears the active prompt and factory
  flag, clears the normal UV mask with a fresh normal 1 ms PA15 debounce
  resample, restores both terminals and the previous `Run`/`FaultFull` state,
  and posts `FactoryFinished{}` to both terminals; the control terminal holds
  the token guard until it processes that completion and releases the guard
  last. After `Summary` pass/fail, the system_task has published one retained
  severe `FactoryTest` entry per failed step (mapped devices; at most 12
  entries plus separate `StorageSevere` for a failed format) and waited for
  `FactorySummaryDone` from the control terminal, which alone emitted the
  framed summary block of Section 2.3.2; the passive terminal received no
  summary. An `abort`/Ctrl-C after `yes` through `Sensor` skips the summary
  and enters the common exit path. `Summary` and the recovery self-test are
  non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored); normal commands
  and `reboot` stay `FAILED,E_BUSY` on both terminals. The common exit path
  restores build defaults, clears runtime learned floors to 0/false, applies
  the runtime copy to both layers, re-enables temperature control and triggers
  the recovery self-test; temperature and sensor modules then operate normally
  during recovery and may publish `SensorWarning`, `SensorSevere` or
  `Overtemperature`, while the recovery self-test itself updates only fan
  faults, not learned floors or the recorder, and retained `FactoryTest`
  entries and `StorageSevere` are preserved. READY blinks during `Exit`
  recovery until its `TestDone`, then returns `On`; after `TestDone`, cleanup
  clears the active prompt and factory flag, clears the normal UV mask with a
  fresh normal 1 ms PA15 resample, restores both sessions and normal service,
  and posts `FactoryFinished{}` to both terminals; the control terminal
  processes it and releases the token guard last. Failed `FactoryTest` entries
  remain retained until the next confirmed factory run (`yes`) clears all
  entries or reset. [C]
- A watchdog reset always starts at `Reset`.

#### 3.1.1 State availability matrix

This matrix is the consolidated view of console command service across the
system states; the sections named above remain normative for each command's
details. "Both consoles" means normal command service on USART0 and USART1
after the startup release of Section 1.7 step 12. Token admission (same
terminal `E_BUSY`, token-wait cancellation `E_CANCELED`, compatibility of
`Read`/`Set`/`log`/`echo`, exclusive `update`/tests/`reboot`) applies in every
row where the command service is available. [C]

| State or phase | Console service | Normal commands and `reboot` | `update` | `test fan`, `test factory`, `test led` | `yes` / `no` / `abort` and Ctrl-C |
| --- | --- | --- | --- | --- | --- |
| `Reset`, `SafeInit`, `PowerGate`, `Init`, startup `SelfTest` before `Tty` release | Unavailable: no `Tty` exists and no command is accepted | Input discarded with no response | Input discarded with no response | Input discarded with no response | Input discarded with no response; Ctrl-C discarded |
| `Run`, `FaultFull` | Both consoles | Available subject to admission | Available subject to admission | Available subject to admission | `yes`/`no`/`abort` outside factory `FAILED,E_STATE`; Ctrl-C cancels this terminal's token wait, `test fan` or active `log`, ignored during a non-cancelable active command |
| `Undervoltage` | Both consoles | Available subject to admission | `FAILED,E_STATE` (`BlockedUndervoltage`; no flash write) | Each `FAILED,E_STATE` | `yes`/`no`/`abort` `FAILED,E_STATE`; Ctrl-C follows the normal cancelable-command rule |
| UV-recovery `SelfTest` after the release gate, before recovery `TestDone` | Both consoles | Available subject to admission | Available; executes normally (no undervoltage block) | Each `FAILED,E_STATE` | `yes`/`no`/`abort` `FAILED,E_STATE`; Ctrl-C follows the normal cancelable-command rule |
| `FactoryTest` `Confirm` and hardware steps through `Sensor` | Control and passive factory sessions; no normal command service | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | On control, `yes`/`no` accepted only with an active control prompt and cleared/advanced before the framed `OK` reply (no active prompt `FAILED,E_STATE`); passive `yes`/`no` `FAILED,E_BUSY`; `abort` returns framed `OK` and Ctrl-C may return no response on either terminal; invalid prompt answer `FAILED,E_SYNTAX` |
| `FactoryTest` `Summary` | Control and passive factory sessions; normal commands blocked; control emits the framed summary response of Section 2.3.2 | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | `abort` `FAILED,E_STATE`; Ctrl-C ignored; control `yes`/`no` `FAILED,E_STATE`; passive `yes`/`no` `FAILED,E_BUSY`; invalid answer `FAILED,E_SYNTAX` |
| `FactoryTest` `Exit` recovery self-test | Control and passive factory sessions; normal commands blocked | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | `FAILED,E_BUSY` on both terminals | `abort` `FAILED,E_STATE`; Ctrl-C ignored; control `yes`/`no` `FAILED,E_STATE`; passive `yes`/`no` `FAILED,E_BUSY`; invalid answer `FAILED,E_SYNTAX` |

Notes:

- Before startup release, both terminal tasks are parked without a `Tty`
  until the `system_task` reports that both Ttys are initialized; input is
  drained and discarded with no response, and no command, prompt token or
  Ctrl-C effect exists. After release, each terminal discards any RX bytes
  buffered before release with no response and then enables command service;
  commands are accepted only from that point. [C]
- During `Undervoltage` the normal read/set commands and `reboot` remain
  available, while `update` is blocked at the recorder gate with
  `BlockedUndervoltage`; all three test commands fail with `E_STATE`. During
  the UV-recovery self-test the recorder gate has passed, so `update` runs
  normally, while the three test commands still fail with `E_STATE` because
  the service state is outside `Run`/`FaultFull`. [C]
- `FactoryTest` masks the normal PA15 undervoltage supervisor completely from
  token acquisition through the recovery self-test, so the `Undervoltage`
  row cannot occur during factory execution; the dedicated UV step samples
  raw `POWER_LOW` without changing system state. A command already blocked in
  token acquisition when `test factory` acquires the token fails with
  `FAILED,E_CANCELED` without executing. Factory `Summary` and recovery are
  non-cancelable; `abort` and Ctrl-C are accepted only during confirmation
  and the hardware steps through `Sensor`. A confirmed decline (`no`/`abort`/
  Ctrl-C before `yes`) takes the no-change cleanup path; an `abort`/Ctrl-C
  after `yes` through `Sensor` skips the summary frame and enters the common
  exit path. During `Exit` recovery temperature and sensor modules operate
  normally and may publish entries while the recovery self-test itself updates
  only fan faults. [C]
- A rejected test command still follows ordinary token admission before its
  state check: a same-terminal active command rejects the new line with
  `E_BUSY`, and a token waiter can fail with `E_CANCELED` if another command
  acquires the token; only after acquisition does the state check return
  `E_STATE`. In `FactoryTest`, the factory holds the terminals and all
  normal commands receive `E_BUSY` instead. [C]

### 3.2 Fan channel state

| State | Meaning | EN | PWM | FG supervision |
| --- | --- | --- | --- | --- |
| `Off` | Channel disabled | High | 0% | None |
| `Zero` | Enabled, zero target | Low | 0% | None |
| `Starting` | Enabled, holding the start floor and waiting for first valid FG | Low | Effective floor, then bottom-layer steps | Startup grace |
| `Running` | Closed-loop speed control | Low | Applied duty from the bottom-layer scheduler | Yes |
| `Full` | Open-loop `Full` target | Low | Bottom-layer scheduler toward 100% | Damage detection only |
| `Damaged` | Latched severe `NoFg` | High | 0% | None; stays stopped |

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
- `Starting` -> `Full`: valid FG and the target is `Full`.
- `Starting` -> `Damaged`: the startup grace expires with severe `NoFg`; the
  channel is driven `Off` immediately.
- `Running` -> `Zero`: effective `Percent(0)`.
- `Running` -> `Full`: effective `Full`, including fault-forced or
  overtemperature `Full`.
- `Full` -> `Running`: effective `Percent(p > 0)` with bumpless handoff and
  immediate downward changes allowed.
- `Full` -> `Zero`: effective `Percent(0)`.
- `Running`/`Full`/`Zero` -> `Off`: effective `Off`, or undervoltage.
- `Running`/`Full` -> `Damaged`: FG loss while commanded; severe `NoFg`
  drives that channel `Off` immediately and keeps it stopped.
- `Damaged` remains stopped regardless of setter commands, global `Full`,
  overtemperature, sensor-severe or other fan faults; undervoltage keeps its
  outputs off without clearing the fault. It recovers only through a
  completed `test fan` or restart self-test, which clears the fault when the
  test starts and lets the completed result determine the new state.
- `Damaged` -> `Starting`: self-test after replacement or a new start
  attempt; a failed test with no FG ends `Damaged` again.

A severe `NoFg` channel is never re-driven; every other non-`NoFg` channel is
forced `Full` through the bottom-layer anti-inrush scheduler (Section 2.7.5).
Other severe fan faults resolve the effective command to `Full` for all
non-`NoFg` channels and are not a per-channel `Damaged` latch.

A speed request on a channel with no valid detection data resolves to `Full`
and is stored as `Full` until the next setter call; the channel follows the
normal start path into `Full` and is not a `Damaged` fault by itself
(Section 2.7.1).

### 3.3 Sensor cycle state

The sensor cycle, one step at a time, as a `TemperatureReader` advances it in
the task that owns the operation (Section 2.5.1). Normal `Mode::Normal`
readers run in the `temperature` task while temperature control is enabled;
the factory sensor step creates fresh `Mode::Direct` readers in the
system_task for one cycle on each bus. Any in-flight cycle can be
cancelled through `TemperatureReader::cancel()` and `one_wire::Bus::cancel()`
(factory `yes` or undervoltage); it then returns to `Idle`
discarding all results.

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No cycle in flight | In normal mode the enabled `temperature` code calls `read()` → `Search`; factory direct step calls `read()` once |
| `Search` | `search` on both groups; a stuck-low search or an absent reset marks that group `Severe` | Both groups past the search → `Convert`; cancel → `Idle` |
| `Convert` | reset and skip-ROM `Convert T` on each group; each `WriteDone` arms that reader's 750 ms deadline watch | Last `Convert T` written → `Wait`; cancel → `Idle` |
| `Wait` | Other events are dispatched; the previous normal-cycle readings stay published | The later deadline watch callback runs → `Read`; cancel → `Idle` |
| `Read` | Per group and used ROM ID: reset, match ROM, scratchpad read, CRC8, at most one immediate retry | All devices done → `Publish`; cancel → `Idle` |
| `Publish` | Consensus per group; normal cycles update the filter and post `ReadingDone` and the group status-transition log; direct factory cycles bypass the filter and update no failure counter, `error_status` entry, log, snapshot or `cycle_count` | Normal: once both groups delivered `ReadingDone`, the `temperature` task updates the integer snapshot and `cycle_count` and, while still enabled, starts the next cycle. Direct factory: judge the cycle's `SensorGroupReading` per group and return to `Idle`; cancel/disable → `Idle` with no updates |

### 3.4 Self-test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No test | The `system_task` task calls `Tester::test_one()` or `test_all()` |
| `Prepare` | Save latest commands and pre-test faults; select channel set; check undervoltage/overtemperature/severe full-speed non-fan aborts | Abort or next fan |
| `Search` | Detach one fan from speed control and clear its fan fault; stop it without waiting for FG coast-down; start at 5% while that channel is unlearned or `max(5, min_pwm[i] - 10)` when learned through direct test control, which bypasses the normal command start-floor clamp and `running_floor`; search upward through the bottom-layer scheduler (1 point/s while FG is absent, runtime FG-adaptive once present) | FG found, 100% reached or severe |
| `Ramp` | Step to 100% through the bottom-layer scheduler/direct test control (runtime FG-adaptive with valid FG, 1 percentage point/s fallback; every upward step still uses the scheduler) | Stable or timeout |
| `Settle` | Wait for 1 s change <2% `nominal_rpm`, hold 2 s | Measure |
| `Measure` | Validate 100-20000 RPM range, start-only-at-100 and thresholds against `nominal_rpm`; emit `FanTested` and commit that fan's result | Next fan |
| `Restore` | Restore the fan's latest saved command through the bottom layer and reattach speed control; a channel whose result is severe `NoFg` ends `Off` and stays stopped instead | Next fan or done |
| `Done` | Summarize completed rows; apply committed fan faults and, for a console-triggered test, per-fan runtime `min_pwm[i]`/`min_pwm_learned[i]` updates only; post `TestDone` (terminal writes the terminating blank line and releases the command; no recorder save) | Idle |
| `Canceled` | Ctrl-C, overtemperature, severe full-speed non-fan fault or undervoltage; completed rows stay committed; emit the in-progress `Canceled` row; restore latest saved commands and pre-test faults (a severe `NoFg` channel stays `Off`); leave in-progress learned values unchanged; post `TestDone` | Idle |

Single-channel and all-channel tests use the same per-fan states and fault
rule and the same direct test-control bypass of the normal command
start-floor clamp and `running_floor`, so the normal search can start at 5%
and the factory fan test at its 100% build-default floor while every upward
step still passes the bottom-layer anti-inrush scheduler; a console-triggered
test also updates runtime learned floors, while a power-on, recovery or
factory test does not update learned values or touch the recorder. An incomplete channel's `min_pwm` and `min_pwm_learned` are
unchanged; completed console-triggered rows keep their runtime updates. A
completed test with severe `NoFg` ends that channel `Off`; a failed test does
not restore a re-drivable command to a `NoFg` channel. [P]

A console-triggered test is requested through the executor as an exclusive
`Test` command; the system_task starts and sequences the `Tester`, posts
`TestRow` messages, and the issuing terminal task formats and writes the rows
and `TestDone` blank line through its Tty output stream. Power-on, recovery
and factory tests are started by the system_task directly and produce no
console rows. Each qualifying completed console test row updates runtime learned
values in `fan_control`, and the system_task refreshes the temperature runtime
copy/shared floor via `fan_control::get_parameters()` and
`temperature_control::set_parameters()` (Section 2.8.3). No console test row
writes flash, and there is no persistence threshold or synthetic `save_failed`
row; runtime learned values are lost on reboot or factory exit. Automatic,
recovery and factory tests never update learned values, the recorder read
snapshot or the persisted record. [C]

### 3.5 Command arbitration

The fan control layer receives requests from several sources. The effective
command is selected in this order:

1. Undervoltage: `Off` (hardware path; aborts a running self-test).
2. Overtemperature or a severe non-fan fault whose full-speed bit is set
   (sensor group): `Full`; aborts a
   running self-test with a `Canceled` row for the fan in progress while
   completed rows remain committed. A severe storage fault has the bit clear
   and does not enter this level; the normal command keeps running with FAULT
   solid.
3. Self-test: the tested channel is detached from speed-control logic and has
   its fan fault cleared; the other four channels continue with levels 4 and
   5, including any global `Full` from a severe fan fault or overtemperature
   on another channel. The completed result determines the tested channel's
   new fault and control-parameter adjustment; cancel restores its pre-test
   fault, and a severe `NoFg` result ends the channel `Off`.
4. Fan-related severe fault: a severe `NoFg` channel is driven `Off` (EN
   high, PWM 0) and cannot be re-driven by any command, global `Full`,
   overtemperature, sensor-severe or other fault; all non-`NoFg` channels are
   forced `Full` through the bottom-layer scheduler. Multiple `NoFg` channels
   stay `Off` and all non-`NoFg` channels go `Full`; all five `NoFg` leaves
   every channel stopped. Other severe fan faults (under-speed below 70% of
   the target, or `nominal_rpm` in `Full`, self-test severe/out-of-range)
   force `Full` on every non-`NoFg` channel through the scheduler. A warning
   does not force `Full`.
5. Normal stored command: `Off` or `Percent(p)`; a channel without valid
   detection data materializes `Percent` requests as `Full` with status
   `DefaultFull` until the next setter call.


`test factory` is a separate mode, not part of this arbitration. It waits for
the exclusive execute token and enters atomically: one interrupt-masked and
scheduler-critical transition grants the token, revalidates `Run`/`FaultFull`,
and sets the factory flag and normal UV mask together, discarding a pending
unconfirmed PA15 event; an invalid state releases the token with the mask
never set, and a confirmed undervoltage state fails revalidation. It cannot
start while a self-test is running because the exclusive token excludes every
active command. After `yes` its fan step uses the bottom-layer anti-inrush
scheduler through `Tester::test_factory()`, temperature output is disabled
(`temperature_control::disable()`, with sensor cycles stopped and abandoned)
through `Summary` or an abort before `Exit` (Option A), normal fan-fault
handling is suspended, and the normal undervoltage supervisor is masked
completely from token acquisition through the exit recovery self-test while
the UV step only reads raw `POWER_LOW` directly. At `Exit`, build-default
seven parameters are restored, runtime learned floors cleared, temperature
control re-enabled and the recovery self-test triggered; temperature and
sensor modules then operate normally and may publish their own entries, while
the recovery self-test itself updates only fan faults and retained
`FactoryTest`/`StorageSevere` entries are preserved. An `abort`/Ctrl-C after
`yes` through `Sensor` enters this common exit path and skips `Summary`. The
cleanup after `Exit` recovery `TestDone` clears the active prompt and factory
flag, clears the normal UV mask with a fresh normal 1 ms PA15 resample,
restores both sessions and normal service, and posts `FactoryFinished{}` to
both terminals; the control terminal holds the token guard until it processes
that completion and releases the guard last. A confirmed decline
(`no`/`abort`/Ctrl-C before `yes`) takes the no-change cleanup path with the
same teardown, `FactoryFinished{}` and last token release, returning directly
to the previous normal state without recovery, defaults or a fault. Factory
execution including recovery rejects `reboot` with `E_BUSY` and is unavailable
until `FactoryFinished`. The severe `FactoryTest` entry has the full-speed bit
clear, so its fault state never commands fans to `Full`; retained entries stay
until the next confirmed factory run (`yes`) clears all entries or reset. [C]

If two conditions produce the same fan command, the higher-priority condition
still determines the LED and recovery behavior. The detached test control on
the channel under test is the only case where a higher-priority source does
not drive that channel during the test; undervoltage, overtemperature and
non-fan severe faults whose full-speed bit is set still win and abort the test.

### 3.6 Factory test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No factory test | `test factory` atomically acquires the exclusive execute token, revalidates `Run`/`FaultFull`, and sets the factory flag and normal UV mask |
| `Takeover` / `Confirm` | After the atomic entry (token grant, state revalidation, factory flag and UV mask set; pending unconfirmed PA15 event discarded; confirmed UV state fails revalidation with mask never set) the issuing terminal is control and the other passive through `FactoryTakeover{}` with no cleanup; both terminals are in factory sessions: normal commands, `update`, tests and `reboot` reject `FAILED,E_BUSY`, passive `yes`/`no` rejects `FAILED,E_BUSY`, `yes`/`no` on control with an active prompt are accepted and clear/advance the prompt before the framed `OK`, invalid answer is `FAILED,E_SYNTAX`, `abort` returns framed `OK` and Ctrl-C may return no response on either terminal; any other command blocked in token acquisition when factory gets the token fails and replies `FAILED,E_CANCELED` without executing; send control complete `OK` frame and `confirm` prompt; no hardware changed | Confirmed decline (`no`, or `abort`/Ctrl-C before `yes`) cleans up without change: clear active prompt and factory flag, clear UV mask with fresh normal 1 ms PA15 resample, restore previous normal state/terminals/service, then post `FactoryFinished{}` to both terminals; control keeps `test factory` active and releases its RAII token guard after processing that completion, last; preserves staging and all prior errors, with no defaults, learned reset, recovery, summary, hardware change or fault; `yes` discards staged, disables temperature, aborts self-test, clears LED tests/blinks, stops fans, clears all errors including retained `FactoryTest`, and enters `Format` |
| `Format` | Post `FactoryFormat{}` to control terminal; it calls `recorder::format()` once and returns `FactoryFormatResult` with silent ack only; `recorder::format()` itself publishes `StorageSevere` before returning `Failed`, and system_task records the failed step; `Formatted` leaves recorder empty; normal UV supervisor masked; failed-format `StorageSevere` makes FAULT solid from this step onward | `Led` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Led` | 1 Hz/50% test on READY then prompt, disable test after answer; same for FAULT; `no` records failed step | `Uart` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Uart` | Passive terminal prints fixed string three times CRLF and waits TX ring/wire idle; control terminal prompted `uart0`/`uart1` and answered | `Uv` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Uv` | Normal UV supervisor stays masked; system_task polls raw `POWER_LOW` through `gpio::read_pin()` every 1 ms, prompts `uv_low`, checks a sampled low debounced for 1 ms within 1 s, then always prompts `uv_restore` after `uv_low` `yes` and checks a sampled continuous high for `T_recover` within 2 s; `no` or failed check records one failed UV step with device `Power`, no UV state or side effects, remaining steps continue | `Fan` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Fan` | `Tester::test_factory()` runs F1-F5 sequentially under direct test control (bypasses the normal command start-floor clamp and `running_floor`, every upward step still passes the bottom-layer scheduler): starts at `FAN_DEFAULT_START_PWM` (100%) [C], EN on, valid FG up to 10 s, FG-adaptive to 100%, measure, direct 50%, measure, EN off, FG stop check 1 s; rows `FactoryFanTested`, single failure doesn't stop rest, `FactoryTestDone` leaves fans off | `Sensor` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Sensor` | system_task runs one direct cycle with fresh `Mode::Direct` `TemperatureReader` objects on both held buses (bypassing filter/status counts/log) and judges integer `SensorGroupReading`: three valid devices per bus; extra-device-only `Warning` (`PublicationFlag::ConsensusWarning` clear) passes, consensus `Warning` or `Severe` fails | `Summary` or execution `abort`/Ctrl-C to `Exit` (skipping `Summary`) |
| `Summary` | Fill the fixed summary snapshot in shared state; set summary pass/fail; each failed step publishes one retained severe `FactoryTest` entry with its fixed mapped device and `overall` publishes none (no entry on pass; none active during steps); at most 12 `FactoryTest` entries plus separate `StorageSevere` for a failed format (13 entries/416 B at Summary); fans off; temperature disabled; no parameter record write; post `FactorySummary{}` to the control terminal and wait for `FactorySummaryDone{}`; control alone emits the complete framed summary block of Section 2.3.2 (second complete response frame, `OK` header echo of the original `test factory` line, 13 data rows, per-line CRC, blank terminator, never dropped) before `Exit`; passive receives no summary; `Summary` is non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored) and normal commands and `reboot` reject `FAILED,E_BUSY` on both terminals; summary is skipped on a confirmed decline or an abort/Ctrl-C after `yes` before `Summary` | `FactorySummaryDone` acknowledged → `Exit` |
| `Exit` | Restore seven build-default user parameters, clear runtime learned floors to 0/false, reset the staging table to build defaults, apply runtime copy to both layers, re-enable temperature control, trigger the recovery self-test; Option A ends here: temperature and sensors operate normally during recovery and may publish `SensorWarning`/`SensorSevere`/`Overtemperature`, while the recovery self-test itself updates only fan faults, not learned floors, staging or recorder, and retained `FactoryTest`/`StorageSevere` are preserved; calls no `recorder::update` or parameter record write; READY `Blink` until recovery `TestDone`, then `On`; FAULT follows active entries; both terminals and the execute token stay held with normal commands and `reboot` rejecting `FAILED,E_BUSY`; recovery is non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored) | Recovery `TestDone` then cleanup clears active prompt and factory flag, clears the normal UV mask with fresh normal 1 ms PA15 resample, restores both sessions and normal service, and posts `FactoryFinished{}` to both terminals; the control terminal processes it and the guard releases the token last; failed entries retained until next confirmed factory run (`yes`) or reset |


The format step leaves the recorder empty with its record caches cleared and
its superblock cache invalidated, and no factory step writes a parameter
record. A failed format's `StorageSevere` is published by `recorder::format()`
itself before returning `Failed`, while the control terminal only returns
`FactoryFormatResult` and the system_task records the failed step; the hardware
tests continue. On entry to `Summary` the system_task publishes one retained
severe `FactoryTest` entry per failed step with the fixed mapping `format` ->
`flash`, `ready_led` -> `ready_led`, `fault_led` -> `fault_led`, `uart` -> the
tested passive `usart0` or `usart1`, `uv` -> `power`, `fan1` to `fan5` -> the
matching `fan1` to `fan5` device, and `sensor_ctrl`/`sensor_env` -> the same
named device; `overall` produces no entry and a passing test publishes none.
There are at most 12 `FactoryTest` entries (five fans, two sensors, failed
format, two LEDs, tested UART and UV power), plus the separate `StorageSevere`
entry when format fails, for at most 13 entries (416 B of snapshot rows) at
`Summary`. Execution `abort`/Ctrl-C after `yes` through `Sensor` skips the
summary block, enters `Exit`, and publishes the same per-failed-step entries or
one with device `none` when no step failed; a confirmed decline
(`no`/`abort`/Ctrl-C before `yes`) publishes none, changes nothing, and takes
the no-change cleanup path. At `Summary` and through the recovery self-test
`abort` returns `FAILED,E_STATE`, Ctrl-C is ignored, and normal commands and
`reboot` return `FAILED,E_BUSY` on both terminals while the summary frame is
emitted only on the control terminal and the system_task waits for
`FactorySummaryDone`. The summary header stays `OK` even when `overall` is
`fail`; the complete frame contract, column schema, row order and checksum
rules are in Section 2.3.2 and summarized in Section 2.15. Factory execution
from token acquisition and confirmation through the recovery self-test
completely masks the normal undervoltage supervisor: PA15 produces no ISR cut,
flag or event, hold, gate, abort, `Undervoltage` entry or format
`BlockedUndervoltage`, and no undervoltage cleanup or return-to-normal branch
exists. The UV step reads raw `POWER_LOW` directly with local 1 ms low debounce
and `T_recover` high checks and records only its own failed step with device
`Power`; it never enters UV state or changes fans, temperature, LEDs, recorder
or system state. At `Exit` the suppression of `Summary`/steps ends:
temperature control is re-enabled and temperature and sensor modules operate
normally during recovery, so they may publish `SensorWarning`, `SensorSevere`
or `Overtemperature`; the recovery self-test itself updates only fan faults and
retained `FactoryTest`/`StorageSevere` entries are preserved. READY blinks
during `Exit` recovery until `TestDone` and then returns `On`; FAULT follows
active entries, so it is `Off` during steps unless a failed-format
`StorageSevere` makes it solid from `Format` onward or summary/abort
`FactoryTest` entries are active, and after recovery a passing summary with no
recovery-time fault entries ends `Off`. Cleanup on a confirmed decline, a
pre-change abort or after recovery `TestDone` clears the active prompt and
factory flag, clears the normal UV mask with a fresh normal 1 ms PA15 resample,
restores both sessions and normal service, and posts `FactoryFinished{}` to
both terminals; the control terminal holds the factory command and its token
guard until it processes that completion and releases the guard last. Sensor
cycles are stopped and abandoned after `yes`; the sensor step uses a direct
one-shot cycle that does not depend on temperature status or `cycle_count` and
updates no failure counter, error, log, snapshot or count. [C]

Factory control belongs to the executor: its system_task owns the factory
phase and prompts; terminal tasks parse bare `yes`/`no`/`abort` and Ctrl-C,
validate control/passive ownership and active prompt state, forward accepted
answers, execute the format call on the control terminal when requested, and
format every prompt, line and response. There is no status polling interface
for factory state. The console I/O module only buffers, echoes and transmits
bytes through each Tty. [C]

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
 * @brief Event posted when an input stream has data to read.
 */
enum class InputEvent : U16
{
    ReadReady, ///< At least one byte can be read or a line is complete.
};

/**
 * @brief Event posted when an output stream can accept data.
 */
enum class OutputEvent : U16
{
    WriteReady, ///< The stream has room for at least one byte.
};

/**
 * @brief Nonblocking byte input interface.
 *
 * @note Every method returns immediately; no method blocks or waits for data.
 * A caller that gets no progress waits for readiness on an
 * `AsyncInputStream` before retrying.
 */
class InputStream
{
public:
    /**
     * @brief Reports the next byte without consuming it.
     *
     * @return The next byte as 0-255, or -1 when no byte is available.
     */
    virtual S32 peek() noexcept = 0;
    /**
     * @brief Consumes one byte.
     *
     * @return The byte as 0-255, or -1 when no byte is available.
     */
    virtual S32 read_byte() noexcept = 0;
    /**
     * @brief Copies available bytes into `out`.
     *
     * @param[in, out] out Destination; the first `return` bytes are written.
     *
     * @return Copied byte count, or 0 when no byte is available.
     */
    virtual Size read(Span<Byte> out) noexcept = 0;
    /**
     * @brief Reads one line from the stream without waiting.
     *
     * @note Returns 0 with nothing consumed when no complete line is
     * available and `out` is not full. When a line terminator is reached, the
     * bytes before it are copied, the terminator (CRLF or lone LF) is
     * consumed and stripped, and the copied count is returned; the remainder
     * stays in the stream. When `out` fills before a terminator, the copied
     * count is returned immediately and the remainder stays; the caller must
     * read it with further calls. A complete empty line consumes its
     * terminator and returns 0.
     *
     * @param[in, out] out Destination for the line bytes, without terminator.
     *
     * @return Copied byte count, or 0 when no complete line is available and
     * the span is not full.
     */
    virtual S32 read_line(Span<Byte> out) noexcept = 0;
};
/**
 * @brief Nonblocking byte output interface.
 *
 * @note Every method returns immediately; no method blocks or waits for room.
 * Partial writes are allowed, and a caller that cannot make progress waits
 * for readiness on an `AsyncOutputStream` before retrying.
 */
class OutputStream
{
public:
    /**
     * @brief Writes one byte when the stream has room.
     *
     * @param[in] value Byte to append.
     *
     * @return 1 when accepted, 0 when the stream has no room.
     */
    virtual Size write(Byte value) noexcept = 0;
    /**
     * @brief Appends as many bytes as the stream accepts.
     *
     * @param[in] bytes Bytes to append.
     *
     * @return Accepted byte count, from 0 through `bytes.size()`.
     */
    virtual Size write(Span<const Byte> bytes) noexcept = 0;
    /**
     * @brief Attempts to commit buffered output.
     *
     * @note The stream defines its commit granularity; no method blocks or
     * waits. When commit cannot finish, buffered bytes are retained for a
     * later call.
     *
     * @return True when no buffered output remains, false when buffered output
     * remains for a later attempt.
     */
    virtual bool flush() noexcept = 0;
};

/**
 * @brief Nonblocking input stream with readiness notification.
 */
class AsyncInputStream : public InputStream, public IWatched<InputEvent>
{
};

/**
 * @brief Nonblocking output stream with readiness notification.
 */
class AsyncOutputStream : public OutputStream, public IWatched<OutputEvent>
{
};

/**
 * @brief An owning linear byte buffer with a capacity and a used length.
 *
 * @note Implements `OutputStream`: `write` appends up to the remaining
 * capacity and returns the accepted count, and `flush` is always true.
 */
class LinearBuffer : public OutputStream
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

    Size write(Byte value) noexcept override;
    Size write(Span<const Byte> bytes) noexcept override;
    bool flush() noexcept override;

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
 * @brief An owning wrap-around byte ring implementing both stream interfaces.
 *
 * @note One writer and one reader context; ring updates shared across task
 * contexts use a short priority-2 `BASEPRI` critical section. `write` accepts up to the
 * free space and returns the count; `flush` is always true. `read_line`
 * follows the `InputStream` contract and leaves an overlong remainder in the
 * ring.
 */
class RingBuffer : public InputStream, public OutputStream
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

    S32 peek() noexcept override;
    S32 read_byte() noexcept override;
    Size read(Span<Byte> out) noexcept override;
    S32 read_line(Span<Byte> out) noexcept override;
    Size write(Byte value) noexcept override;
    Size write(Span<const Byte> bytes) noexcept override;
    bool flush() noexcept override;
};

/**
 * @brief A non-intrusive doubly linked list owning heap-allocated nodes.
 *
 * @note `T` contains no list links; each element lives in a separate node
 * allocated through the `base` heap. Copying is deleted; moving transfers the
 * nodes and leaves the source empty. Element references and iterators stay
 * valid across moves and until the element is erased or detached, or its node
 * is freed by clear, move assignment or list destruction. Allocation
 * exhaustion is the `base` allocator defect.
 */
template <typename T>
class LinkedList
{
    struct Node;

public:
    /**
     * @brief Move-only owner of one detached list node.
     *
     * @note `create_node` and `detach` produce a handle, and `attach_back`,
     * `attach_front` and `insert_before` consume it. Destroying or assigning
     * over a non-empty handle frees its node without allocating; that release
     * must run outside a critical section.
     */
    class NodeHandle
    {
    public:
        /**
         * @brief Creates an empty handle.
         */
        NodeHandle() noexcept;
        NodeHandle(const NodeHandle&) = delete;
        NodeHandle& operator=(const NodeHandle&) = delete;

        /**
         * @brief Transfers the held node and leaves the source empty.
         *
         * @param[in, out] other Handle to move from.
         */
        NodeHandle(NodeHandle&& other) noexcept;

        /**
         * @brief Frees the held node, then takes the source's node.
         *
         * @note Frees this handle's node when non-empty; must run outside a
         * critical section.
         *
         * @param[in, out] other Handle to move from; left empty.
         *
         * @return A reference to this handle.
         */
        NodeHandle& operator=(NodeHandle&& other) noexcept;

        /**
         * @brief Frees the held node when non-empty.
         *
         * @note Frees one node; must run outside a critical section.
         */
        ~NodeHandle() noexcept;

        /**
         * @brief Reports whether a detached node is held.
         *
         * @return True when a node is held.
         */
        explicit operator bool() const noexcept;

        /**
         * @brief Returns the held node's value.
         *
         * @note A node must be held.
         *
         * @return Mutable reference to the stored value.
         */
        T& value() noexcept;

        /**
         * @brief Returns the held node's value.
         *
         * @note A node must be held.
         *
         * @return Const reference to the stored value.
         */
        const T& value() const noexcept;

    private:
        friend class LinkedList;

        Node* m_node; ///< Detached node; null when empty.
    };

    /**
     * @brief Mutable iterator over the list elements.
     *
     * @note Traversal is in list order. The iterator refers to its list element
     * until that element is erased or detached, or its node is freed; `end` is
     * represented by a null node.
     */
    class Iterator
    {
    public:
        /**
         * @brief Creates an end iterator.
         */
        Iterator() noexcept;

        /**
         * @brief Returns the current element.
         *
         * @note The iterator must not be at the end.
         *
         * @return Mutable reference to the current element.
         */
        T& operator*() const noexcept;

        /**
         * @brief Returns a pointer to the current element.
         *
         * @note The iterator must not be at the end.
         *
         * @return Mutable pointer to the current element.
         */
        T* operator->() const noexcept;

        /**
         * @brief Advances to the next element.
         *
         * @return A reference to this iterator.
         */
        Iterator& operator++() noexcept;

        /**
         * @brief Advances to the next element.
         *
         * @return A copy of the iterator before the advance.
         */
        Iterator operator++(int) noexcept;

        /**
         * @brief Compares two iterators.
         *
         * @param[in] other Iterator to compare with.
         *
         * @return True when both refer to the same node.
         */
        bool operator==(Iterator other) const noexcept;

        /**
         * @brief Compares two iterators.
         *
         * @param[in] other Iterator to compare with.
         *
         * @return True when the iterators refer to different nodes.
         */
        bool operator!=(Iterator other) const noexcept;

    private:
        friend class LinkedList;

        Node* m_node; ///< Current node; null at the end.
    };

    /**
     * @brief Const iterator over the list elements.
     *
     * @note Traversal is in list order. The iterator refers to its list element
     * until that element is erased or detached, or its node is freed; `end` is
     * represented by a null node.
     */
    class ConstIterator
    {
    public:
        /**
         * @brief Creates an end iterator.
         */
        ConstIterator() noexcept;

        /**
         * @brief Returns the current element.
         *
         * @note The iterator must not be at the end.
         *
         * @return Const reference to the current element.
         */
        const T& operator*() const noexcept;

        /**
         * @brief Returns a pointer to the current element.
         *
         * @note The iterator must not be at the end.
         *
         * @return Const pointer to the current element.
         */
        const T* operator->() const noexcept;

        /**
         * @brief Advances to the next element.
         *
         * @return A reference to this iterator.
         */
        ConstIterator& operator++() noexcept;

        /**
         * @brief Advances to the next element.
         *
         * @return A copy of the iterator before the advance.
         */
        ConstIterator operator++(int) noexcept;

        /**
         * @brief Compares two iterators.
         *
         * @param[in] other Iterator to compare with.
         *
         * @return True when both refer to the same node.
         */
        bool operator==(ConstIterator other) const noexcept;

        /**
         * @brief Compares two iterators.
         *
         * @param[in] other Iterator to compare with.
         *
         * @return True when the iterators refer to different nodes.
         */
        bool operator!=(ConstIterator other) const noexcept;

    private:
        friend class LinkedList;

        Node* m_node; ///< Current node; null at the end.
    };

    /**
     * @brief Creates an empty list.
     */
    LinkedList() noexcept;
    LinkedList(const LinkedList&) = delete;
    LinkedList& operator=(const LinkedList&) = delete;

    /**
     * @brief Transfers all nodes and leaves the source empty.
     *
     * @param[in, out] other List to move from.
     */
    LinkedList(LinkedList&& other) noexcept;

    /**
     * @brief Frees the current nodes, then transfers the source's nodes.
     *
     * @note Frees every node of this list; must run outside a critical
     * section. The source is left empty.
     *
     * @param[in, out] other List to move from.
     *
     * @return A reference to this list.
     */
    LinkedList& operator=(LinkedList&& other) noexcept;

    /**
     * @brief Frees every node when the list is destroyed.
     *
     * @note Frees all nodes; must run outside a critical section.
     */
    ~LinkedList() noexcept;

    /**
     * @brief Reports whether the list has no elements.
     *
     * @return True when the list is empty.
     */
    bool empty() const noexcept;

    /**
     * @brief Returns the element count.
     *
     * @return Number of linked elements.
     */
    U32 size() const noexcept;

    /**
     * @brief Returns the first element.
     *
     * @return Mutable pointer to the first element, or null when empty.
     */
    T* front() noexcept;

    /**
     * @brief Returns the first element.
     *
     * @return Const pointer to the first element, or null when empty.
     */
    const T* front() const noexcept;

    /**
     * @brief Returns the last element.
     *
     * @return Mutable pointer to the last element, or null when empty.
     */
    T* back() noexcept;

    /**
     * @brief Returns the last element.
     *
     * @return Const pointer to the last element, or null when empty.
     */
    const T* back() const noexcept;

    /**
     * @brief Returns the first iterator.
     *
     * @return Iterator to the first element, or `end()` when empty.
     */
    Iterator begin() noexcept;

    /**
     * @brief Returns the past-the-end iterator.
     *
     * @return End iterator.
     */
    Iterator end() noexcept;

    /**
     * @brief Returns the const first iterator.
     *
     * @return Const iterator to the first element, or `end()` when empty.
     */
    ConstIterator begin() const noexcept;

    /**
     * @brief Returns the const past-the-end iterator.
     *
     * @return Const end iterator.
     */
    ConstIterator end() const noexcept;

    /**
     * @brief Allocates one detached node holding `value`.
     *
     * @note Allocates one node through the `base` heap; must run outside a
     * critical section.
     *
     * @param[in] value Value stored in the new node.
     *
     * @return Handle owning the detached node.
     */
    static NodeHandle create_node(T value) noexcept;

    /**
     * @brief Allocates one node and appends it.
     *
     * @note Allocates one node through the `base` heap; must run outside a
     * critical section.
     *
     * @param[in] value Value stored in the new node.
     */
    void push_back(T value) noexcept;

    /**
     * @brief Allocates one node and prepends it.
     *
     * @note Allocates one node through the `base` heap; must run outside a
     * critical section.
     *
     * @param[in] value Value stored in the new node.
     */
    void push_front(T value) noexcept;

    /**
     * @brief Appends one detached node and clears its handle.
     *
     * @note Never allocates or releases. `node` must hold a detached node; it
     * becomes empty.
     *
     * @param[in, out] node Detached node to link at the tail.
     */
    void attach_back(NodeHandle&& node) noexcept;

    /**
     * @brief Prepends one detached node and clears its handle.
     *
     * @note Never allocates or releases. `node` must hold a detached node; it
     * becomes empty.
     *
     * @param[in, out] node Detached node to link at the head.
     */
    void attach_front(NodeHandle&& node) noexcept;

    /**
     * @brief Inserts one detached node before `position`.
     *
     * @note Never allocates or releases. `position` must be an iterator of
     * this list, including `end()`; `node` must hold a detached node and
     * becomes empty.
     *
     * @param[in] position Iterator before which to insert; `end()` appends.
     * @param[in, out] node Detached node to link.
     *
     * @return Iterator to the inserted element.
     */
    Iterator insert_before(Iterator position, NodeHandle&& node) noexcept;

    /**
     * @brief Unlinks one node and frees it immediately.
     *
     * @note Frees one node; must run outside a critical section. `position`
     * must not be `end()`.
     *
     * @param[in] position Iterator to the element to erase.
     *
     * @return Iterator following the erased element, or `end()`.
     */
    Iterator erase(Iterator position) noexcept;

    /**
     * @brief Unlinks one node without freeing it.
     *
     * @note Never allocates or releases. `position` must not be `end()`; the
     * returned handle owns the node.
     *
     * @param[in] position Iterator to the element to detach.
     *
     * @return Handle owning the detached node.
     */
    NodeHandle detach(Iterator position) noexcept;

    /**
     * @brief Unlinks and frees every node.
     *
     * @note Frees all nodes; must run outside a critical section. The list
     * becomes empty.
     */
    void clear() noexcept;

private:
    struct Node
    {
        T value;        ///< Stored element.
        Node* previous; ///< Previous node; null at the head.
        Node* next;     ///< Next node; null at the tail.
    };

    Node* m_head; ///< First node; null when empty.
    Node* m_tail; ///< Last node; null when empty.
    U32   m_size; ///< Linked node count.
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
 * `bool write(OutputStream& out, const T& value) const`; `write` returns
 * false as soon as the stream accepts fewer bytes than requested.
 */
template <typename T>
struct Formatter;

/**
 * @brief Formats one validated format expansion into an output stream.
 *
 * @note Expands through a fold expression into nonblocking `write` calls.
 * Stops at the first short write: no retry, rollback or allocation. Returns
 * true when the stream accepted every byte.
 *
 * @tparam Args Argument types accepted by the format string.
 * @param[in, out] out Destination stream.
 * @param[in] format Compile-time-checked format string.
 * @param[in] args Arguments to format.
 *
 * @return True when every formatted byte was accepted, false after a short
 * write.
 */
template <typename... Args>
bool format_to(OutputStream& out,
               FormatString<typename TypeIdentity<Args>::Type...> fmt,
               Args&&... args) noexcept;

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
    using Type = EventCallback<>; ///< Nullary callback for events without data.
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
        static_cast<typename EventCallbackRegister<Event>::Type>(
            static_cast<F&&>(callable));
    };

} // namespace base

namespace console
{

/**
 * @brief Console output stream with TX line checksum controls.
 *
 * @note Nonblocking `base::AsyncOutputStream` whose `write` appends to a
 * pending whole-line workspace and whose `flush()` atomically copies that
 * complete pending line into the Tty committed TX ring only when the ring
 * has room for every byte; otherwise `flush()` returns false and retains the
 * complete pending line, with no byte in the ring (Section 2.3.1). Written
 * bytes feed a CRC-32/ISO-HDLC accumulator for the current pending line while
 * tracking is enabled; commit or `discard_line()` resets it. Normal callers
 * wait for `WriteReady` and retry; only the `log` framing view calls
 * `flush()` once and `discard_line()` when it fails.
 */
class OutputStream : public base::AsyncOutputStream
{
public:
    /**
     * @brief Atomically commits the complete pending line to the TX ring.
     *
     * @return True when the whole pending line was committed, clearing it and
     * resetting its CRC; false when the ring cannot hold the whole line, with
     * the complete pending line retained for retry.
     */
    bool flush() override;
    /**
     * @brief Clears the pending line workspace without committing.
     *
     * @note Resets the pending line length and CRC; no byte enters the TX
     * ring.
     */
    void discard_line() noexcept;
    /**
     * @brief Reports whether line CRC tracking is on.
     *
     * @return True when written bytes feed the CRC accumulator.
     */
    bool checksum_enabled() const noexcept;
    /**
     * @brief Turns line CRC tracking on or off.
     *
     * @note Set before the first byte of a line; the accumulator is not
     * recomputed.
     *
     * @param[in] enabled Track or stop tracking.
     */
    void set_checksum_enabled(bool enabled) noexcept;
    /**
     * @brief Appends the checksum suffix when tracking is on.
     *
     * @note Appends `#` and the eight uppercase hexadecimal digits of the
     * CRC-32 over the current line's bytes; the suffix is not covered.
     * Tracking off does nothing.
     */
    void append_checksum() noexcept;
    /**
     * @brief Reports whether all committed output has left the UART.
     *
     * @return True when no committed bytes remain in the ring, no segment is
     * in flight and the wire is idle.
     */
    bool tx_idle() const noexcept;
};

/**
 * @brief Taskless owner of one console's UART, rings, streams and echo.
 *
 * @note The executor reserves two module-static storage slots, each aligned
 * and sized for `Tty`, with no constructed object initially. The system_task
 * constructs and initializes both Tty objects by placement new in those slots
 * after the startup self-test using the watchers registered by the parked
 * terminal tasks; both parked terminal tasks wait until the system_task
 * reports that both Ttys are initialized and then releases them, handing
 * ownership of each Tty to its terminal task. Before that release neither
 * terminal touches either slot or opens a port. The Tty registers the port's
 * `RxData` and `TxDone` callbacks on its watcher, so callbacks and ordinary
 * stream calls run in the owning terminal task's context. The owning terminal
 * task explicitly calls the destructor of its constructed Tty exactly once
 * during normal shutdown; the static storage is not freed, the system_task
 * never destroys a Tty, no destructor runs for an unconstructed slot, and
 * abnormal reset runs none. A `log`
 * framing view writes the TX ring from the logging caller's context under the
 * log critical section; ring updates reachable from more than one context use
 * short priority-2 `BASEPRI` critical sections. It owns both the provisionally 1152 B
 * committed TX ring and the provisionally 1152 B pending line workspace; echo
 * commits bytes directly into the TX ring, bypassing the pending line
 * workspace and dropping bytes when the ring is full. The Tty input stream
 * carries raw input bytes; `read_line` consumes and strips CRLF or lone LF,
 * and returns 0 with nothing consumed when no complete line is available and
 * the span is not full. Echo is enabled by default and echoes subsequent
 * input bytes with Linux terminal behavior, bypassing line CRC.
 */
class Tty
{
public:
    /**
     * @brief Creates the Tty and its port on the given watcher.
     *
     * @param[in] which Console served by this Tty.
     * @param[in, out] watcher Terminal task watcher for port callbacks.
     */
    Tty(uart::Which which, base::Watcher& watcher) noexcept;
    /**
     * @brief Unregisters watch handles, then releases port and rings.
     */
    ~Tty() noexcept;

    Tty(const Tty&) = delete;
    Tty& operator=(const Tty&) = delete;
    Tty(Tty&&) = delete;
    Tty& operator=(Tty&&) = delete;

    /**
     * @brief Returns the nonblocking input stream.
     *
     * @return Input stream over the Tty RX ring.
     */
    base::AsyncInputStream& input() noexcept;
    /**
     * @brief Returns the console output stream.
     *
     * @return Output stream over the pending whole-line workspace and TX ring.
     */
    OutputStream& output() noexcept;
    /**
     * @brief Reports the echo switch.
     *
     * @return True when subsequent input bytes are echoed.
     */
    bool echo_enabled() const noexcept;
    /**
     * @brief Changes the echo switch for subsequent input bytes.
     *
     * @param[in] enabled Enable or disable echo.
     */
    void set_echo_enabled(bool enabled) noexcept;
};

} // namespace console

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

namespace base::misc
{

/**
 * @brief Bit mask over one enumeration marked by `DECLARE_FLAGS`.
 *
 * @note Layout matches the enumeration and its underlying integer;
 * multi-byte flag enumerators specify target order in their initializers and
 * `Flags` never converts byte order again (Section 1.2.2).
 */
template <typename Enum>
    requires base::traits::IsFlagType<Enum>
class Flags
{
public:
    using Underlying = base::traits::UnderlyingType<Enum>;

    constexpr Flags() noexcept;
    constexpr Flags(Enum flag) noexcept;
    constexpr Flags& operator=(Enum flag) noexcept;

    [[nodiscard]] constexpr Underlying mask() const noexcept;
    [[nodiscard]] constexpr Underlying to_integer() const noexcept;
    [[nodiscard]] static constexpr Flags
    from_integer(Underlying value) noexcept;
    [[nodiscard]] constexpr bool test(Enum flag) const noexcept;
    [[nodiscard]] constexpr bool test(Flags flags) const noexcept;

    constexpr void clear() noexcept;
    constexpr void set(Enum flag) noexcept;
    constexpr void set(Flags flags) noexcept;
    constexpr void clear(Enum flag) noexcept;
    constexpr void clear(Flags flags) noexcept;

    constexpr Flags& operator|=(Flags flags) noexcept;
    constexpr Flags& operator|=(Enum flag) noexcept;
    constexpr Flags& operator&=(Flags flags) noexcept;
    constexpr Flags& operator&=(Enum flag) noexcept;
    constexpr Flags& operator^=(Flags flags) noexcept;
    constexpr Flags& operator^=(Enum flag) noexcept;
};

// DECLARE_FLAGS(Enum) is invoked in the enum's namespace and declares
// `using Enums = base::misc::Flags<Enum>` plus the IsFlagType ADL marker.

} // namespace base::misc

// Global operator templates constrained by base::traits::IsFlagType:
// `|`, `&` and `^` for (Flags, Flags), (Flags, Enum), (Enum, Flags) and
// (Enum, Enum), returning Flags<Enum>; unary `~` for Flags<Enum> and Enum,
// returning Flags<Enum>.

namespace base::bits
{

/**
 * @brief Whether `T` is a non-bool 1/2/4/8-byte integral, enumeration, or
 * flag-set value accepted by the byte-order helpers; an enumeration or flag
 * set must be trivially copyable and have a same-size non-bool underlying
 * type selected by UnderlyingType.
 */
template <typename T>
concept EndianValue =
    detail::IntegralEndianValue<T> ||
    detail::UnderlyingEndianValue<T>;

template <typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T to_little_endian(T value) noexcept;
template <typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T to_big_endian(T value) noexcept;
template <typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T from_little_endian(T value) noexcept;
template <typename T>
    requires EndianValue<T>
[[nodiscard]] constexpr T from_big_endian(T value) noexcept;

} // namespace base::bits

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

namespace watchdog
{

inline constexpr base::chrono::Milliseconds HEARTBEAT_INTERVAL =
    base::chrono::Milliseconds(500); ///< Maximum task wait interval and heartbeat period; 500 ms.

/**
 * @brief Clears the watchdog state and configures FWDGT without starting it.
 *
 * @note Boot context once after the startup gate and module initialization,
 * before start(). Programs prescaler `/32` and reload `2499` and leaves the
 * counter stopped until start(). Requires option bytes that leave FWDGT in
 * software-start mode rather than hardware auto-start.
 */
void init() noexcept;

/**
 * @brief Stamps every non-idle worker slot and starts FWDGT with an initial reload.
 *
 * @note Boot context once, with interrupts masked, after init(), the startup
 * gate, module initialization and task registration, and immediately before
 * schedule::start_tasks(). Writes `0xCCCC` and immediately `0xAAAA`, so the
 * first interval uses the configured reload.
 */
void start() noexcept;

/**
 * @brief Updates the calling worker's freshness slot and reloads FWDGT when every slot is fresh.
 *
 * @note Task context of a monitored task or a callback dispatched in that
 * task; an ISR, idle or boot context, or an unregistered task is a caller
 * defect. Before start() it writes no hardware. In Running mode it first
 * checks every existing slot timestamp, including the caller's previous one,
 * against the 1 s freshness window measured on the paused SteadyClock, then
 * permanently latches failure and withholds the reload if any slot is stale;
 * otherwise it stamps the caller and writes `0xAAAA`. Call after every timed
 * wait return and immediately after every `flashrom::Writer` erase or write
 * return, including retries and failures. In PreReboot mode it writes
 * `0xAAAA` directly, ignoring slots and the failure latch.
 */
void feed() noexcept;

/**
 * @brief One-way enters PreReboot and reloads FWDGT directly.
 *
 * @note Called only by main after `schedule::idle_task()` returns with all
 * tasks retired and interrupts masked. Ignores every slot and the failure
 * latch and writes `0xAAAA`. No API returns to Running; later feed() calls in
 * PreReboot are direct hardware reloads until reset.
 */
void prereboot() noexcept;

} // namespace watchdog

namespace led
{

/**
 * @brief One panel LED.
 */
enum class Id : U8
{
    Ready, ///< Front-panel READY LED on PF7, active-low.
    Fault, ///< Front-panel FAULT LED on PF6, active-low.
};

/**
 * @brief One automatic LED pattern.
 */
enum class Pattern : U8
{
    Off,   ///< Output high, LED off.
    On,    ///< Output low, LED solid on.
    Blink, ///< 1 Hz, 50%: 500 ms on then 500 ms off.
};

/**
 * @brief Initializes both LED pins and registers the private pattern task.
 *
 * @note Boot context before tasks start. Writes both output latches high
 * before configuring the pins as outputs; sets READY to `Blink` with its
 * first half-cycle on and FAULT to `Off`.
 */
void init() noexcept;

/**
 * @brief Sets one LED's automatic pattern.
 *
 * @note Task context, or the boot context before tasks start for the boot
 * gate's READY toggles; runs in a short priority-2 `BASEPRI` save/restore
 * critical section that allocates nothing and blocks nowhere. The automatic
 * pattern is stored even while a test is enabled on that LED, but the test
 * blink masks it; without an enabled test the pattern applies immediately,
 * including the output latch write. Entering `Blink` resets its phase to on;
 * writing the same effective pattern does not reset it.
 *
 * @param[in] id LED to update.
 * @param[in] pattern Automatic pattern to store and, without a test, apply.
 */
void set(Id id, Pattern pattern) noexcept;

/**
 * @brief Enables the fixed 1 Hz, 50% test blink on one LED only.
 *
 * @note Task context only; runs in a short priority-2 `BASEPRI` save/restore
 * critical section that allocates nothing and blocks nowhere. The test blink
 * starts on and hides that LED's automatic pattern; updates stored while it
 * is enabled appear after `disable_test()`. The two LEDs are independent.
 *
 * @param[in] id LED whose test blink is enabled.
 */
void enable_test(Id id) noexcept;

/**
 * @brief Disables the test blink on one LED only.
 *
 * @note Task context only; runs in a short priority-2 `BASEPRI` save/restore
 * critical section that allocates nothing and blocks nowhere. Immediately
 * shows that LED's latest automatic pattern, including updates received while
 * the test was active.
 *
 * @param[in] id LED whose test blink is disabled.
 */
void disable_test(Id id) noexcept;

/**
 * @brief Reports whether one LED's test blink is enabled.
 *
 * @note Task context only; reads the module-static flag in the same short
 * priority-2 `BASEPRI` save/restore critical section as the setters.
 *
 * @param[in] id LED to query.
 *
 * @return True while that LED's test blink is enabled.
 */
bool test_enabled(Id id) noexcept;

} // namespace led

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
 * @brief Publication flags of one completed sensor cycle.
 */
enum class PublicationFlag : U8
{
    HasValue         = 1u << 0, ///< The last cycle published a value.
    ConsensusWarning = 1u << 1, ///< Consensus degradation caused the warning.
};
DECLARE_FLAGS(PublicationFlag);

/**
 * @brief Integer reading of one sensor group.
 */
struct SensorGroupReading
{
    SensorGroupStatus status;      ///< Status of the last completed cycle.
    S16               average;     ///< 1/16 degC; valid only with `HasValue`.
    U8                valid_count; ///< Devices with a valid reading, 0 to 3.
    U8                total_count; ///< Enumerated devices, 0 to 8.
    PublicationFlags  flags;       ///< Publication outcomes of the last cycle.
};

/**
 * @brief Integer status read from the temperature control module.
 *
 * @note Returned by `temperature_control::get_status()`. `enable()` resets this
 * snapshot to the empty pre-sampling state (no values and all counts 0);
 * `disable()` freezes the last completed snapshot with `enabled` false.
 */
struct TemperatureStatus
{
    SensorGroupReading ctrl;             ///< Latest CTRL group reading.
    SensorGroupReading env;              ///< Latest ENV group reading.
    U32                cycle_count;      ///< Completed normal sensor cycles since `enable()`.
    bool               over_temperature; ///< Overtemperature latch active.
    bool               enabled;          ///< Temperature output enabled.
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
 * @brief Internal phase of the factory sequence.
 */
enum class FactoryStep : U8
{
    Idle,
    Takeover,
    Confirm,
    Format,
    Led,
    Uart,
    Uv,
    Fan,
    Sensor,
    Summary,
    Exit,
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
    UvLow,
    UvRestore,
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
inline constexpr U32 LOG_DEVICE_CAPACITY = 4;    ///< Registered output-stream slots.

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
 * @brief Reserves the fixed log message workspace once at startup.
 *
 * @note Startup only, in task context before any log call or device
 * registration; allocates `LOG_TEXT_CAPACITY` bytes once. The buffer capacity
 * never changes afterwards, so no log call allocates.
 */
void init() noexcept;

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
 * @brief Registers an output stream for live rows.
 *
 * @note Task context only; the stream must outlive the returned handle and be
 * a nonblocking `base::OutputStream` that does not block, allocate, call
 * `log`, change a registration or retain written memory. Each matching row is
 * formatted into the stream with `base::format_to`, then `flush()` is called
 * to mark its end; a short write or failed flush drops the whole row for
 * this stream only without retry, queue, partial output or blocking; the
 * stream owns how an incomplete row is discarded (Section 2.17). When
 * `LOG_DEVICE_CAPACITY` slots are occupied, returns an empty handle and
 * registers nothing.
 *
 * @param[in, out] device Stream receiving each matching row.
 * @param[in] minimum_level Lowest severity received, inclusive.
 *
 * @return Move-only handle that unregisters the stream on destruction.
 */
DeviceHandle register_device(base::OutputStream& device,
                             LogLevel minimum_level) noexcept;

/**
 * @brief Submits one diagnostic line at the given level and module.
 *
 * @note Task context only; never called from an ISR, the CPU fault routine
 * or the 1 ms paths, and only after `log::init()`. Never allocates or blocks.
 * Uses the fixed module workspace and one bounded critical section
 * (Section 2.17). Every call consumes one sequence value even when no device
 * receives the row. CR, LF and NUL in the message become spaces; output
 * longer than `LOG_TEXT_CAPACITY` bytes is truncated. A registered stream
 * that cannot accept the complete formatted row drops that row for that
 * stream only, with no partial output, retry or queue. `module` must remain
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
 * @note Same context, delivery and message-length rules as `write`.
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

namespace error_status
{

/**
 * @brief Kind and fixed severity of one active condition.
 *
 * @note Variants sharing a wire type token name the same logical condition;
 * the variant fixes the severity and the fixed message mapping
 * (Section 2.18).
 */
enum class ErrorType : U8
{
    FanMissing,        ///< Fan missing or no tach feedback; severe.
    UnderSpeedWarning, ///< Fan speed below target; warning.
    UnderSpeedSevere,  ///< Fan speed below target; severe.
    EarlyAging,        ///< Self-test early-aging warning.
    ReplaceWarning,    ///< Self-test degradation; warning.
    ReplaceSevere,     ///< Self-test degradation; severe.
    Unstable,          ///< Self-test speed did not stabilize; severe.
    OutOfRange,        ///< Full-speed RPM outside 100-20000 RPM; severe.
    SensorWarning,     ///< Sensor group degraded; warning.
    SensorSevere,      ///< Sensor group failed; severe.
    Undervoltage,      ///< 24 V input below threshold; protection.
    Overtemperature,   ///< Temperature at or above overheat; protection.
    StorageWarning,    ///< Recorder storage condition; warning.
    StorageSevere,     ///< Recorder storage condition; severe.
    FactoryTest,       ///< Failed or canceled factory test or step; severe.
};

/**
 * @brief Device or subsystem named by one active condition.
 */
enum class ErrorDevice : U8
{
    None,       ///< No single device; wire token `none`.
    Power,      ///< 24 V input or thermal protection; wire token `power`.
    Fan1,       ///< Fan channel 1; wire token `fan1`.
    Fan2,       ///< Fan channel 2; wire token `fan2`.
    Fan3,       ///< Fan channel 3; wire token `fan3`.
    Fan4,       ///< Fan channel 4; wire token `fan4`.
    Fan5,       ///< Fan channel 5; wire token `fan5`.
    SensorCtrl, ///< Control-temperature group; wire token `sensor_ctrl`.
    SensorEnv,  ///< Ambient-temperature group; wire token `sensor_env`.
    Flash,      ///< Internal flash recorder; wire token `flash`.
    ReadyLed,   ///< Front-panel READY LED; wire token `ready_led`.
    FaultLed,   ///< Front-panel FAULT LED; wire token `fault_led`.
    Usart0,     ///< USART0 console port; wire token `usart0`.
    Usart1,     ///< USART1 console port; wire token `usart1`.
};

/**
 * @brief Wire fields of one rendered `errors` row.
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

class ErrorList;

/**
 * @brief Sets or replaces one active condition.
 *
 * @note Task context only; never called from an ISR, the CPU fault routine or
 * the 1 ms paths. The wire type token and device identify the logical
 * condition regardless of variant; a present condition is updated in its
 * existing node, including a severity change, and a new condition creates one
 * detached `base::LinkedList` node outside the critical section, attaches it
 * at the tail, and releases an unused handle outside the section if another
 * task inserted the condition meanwhile.
 * Updates the automatic FAULT state through the `led` module interface;
 * `error_status` never touches GPIO. Allocation exhaustion is the `base`
 * allocator defect (Section 2.18).
 *
 * @param[in] type Kind and fixed severity of the condition.
 * @param[in] device Affected device or subsystem.
 */
void set(ErrorType type, ErrorDevice device) noexcept;

/**
 * @brief Clears one active condition.
 *
 * @note Task context only; never called from an ISR, the CPU fault routine or
 * the 1 ms paths. Matches the wire type token and device regardless of
 * variant; an absent condition is a no-op. Detaches the matching
 * `base::LinkedList` node into a `NodeHandle` under the critical section and
 * releases it outside the section; when a condition was cleared, updates the
 * automatic FAULT state through the `led` module interface.
 *
 * @param[in] type Kind of the condition; severity variant is ignored.
 * @param[in] device Affected device or subsystem.
 */
void clear(ErrorType type, ErrorDevice device) noexcept;

/**
 * @brief Clears every active condition.
 *
 * @note Task context only; never called from an ISR, the CPU fault routine or
 * the 1 ms paths. Moves the whole `base::LinkedList` into a local list under
 * the critical section and releases its nodes outside it. Updates the
 * automatic FAULT state to off through the `led` module interface.
 */
void clear_all() noexcept;

/**
 * @brief Reports the fixed full-speed property of a condition type.
 *
 * @note Task and fault-free call context. The bit is a fixed table property
 * (Section 2.18): true for `FanMissing`, `UnderSpeedSevere`, `ReplaceSevere`,
 * `Unstable`, `OutOfRange`, `SensorSevere` and `Overtemperature`; false for
 * warnings, `Undervoltage`, both storage variants and `FactoryTest`. A severe
 * storage fault or factory-test fault therefore never forces `Full`. A severe
 * `FanMissing` channel is driven `Off` and kept stopped while every other
 * channel is forced `Full` (Section 2.7.5).
 *
 * @param[in] type Condition variant to query.
 *
 * @return True when a severe condition of this type forces full speed.
 */
bool full_speed_enabled(ErrorType type) noexcept;

/**
 * @brief Snapshots the active conditions as rendered rows.
 *
 * @note Task context only; never called from an ISR or fault routine. Reads
 * the active list size under one short priority-2 `BASEPRI` critical section,
 * releases the section, and allocates one `ErrorRow` array outside it when
 * non-empty; it then fills the rows under a second short critical section and
 * retries if the list grew past the allocation (Section 2.18). Returns a
 * default empty list without allocating when no condition is active.
 * Allocation exhaustion is the `base` allocator defect; the returned list
 * owns its rows and stays valid across later list changes.
 *
 * @return Move-only list of rows in list order.
 */
ErrorList snapshot() noexcept;

/**
 * @brief Move-only owning list of rendered active-condition rows.
 *
 * @note A default-constructed list is empty. Only
 * `error_status::snapshot()` creates a non-empty list; the list owns its row
 * array, and every `base::StringView` in each row refers to static literals
 * owned by `error_status` (Section 2.18).
 */
class ErrorList
{
public:
    /**
     * @brief Creates an empty list that owns no rows.
     */
    ErrorList() noexcept;

    /**
     * @brief Copying is deleted because one row array has one owner.
     */
    ErrorList(const ErrorList&) = delete;

    /**
     * @brief Copy assignment is deleted because one row array has one
     * owner.
     */
    ErrorList& operator=(const ErrorList&) = delete;

    /**
     * @brief Transfers the row array and leaves the source empty.
     *
     * @param[in, out] other List to move from.
     */
    ErrorList(ErrorList&& other) noexcept;

    /**
     * @brief Releases this array, then takes the source's row array.
     *
     * @param[in, out] other List to move from; left empty.
     *
     * @return A reference to this list.
     */
    ErrorList& operator=(ErrorList&& other) noexcept;

    /**
     * @brief Frees the owned row array when non-empty.
     */
    ~ErrorList() noexcept;

    /**
     * @brief Returns the row array, or null when empty.
     */
    const ErrorRow* data() const noexcept;

    /**
     * @brief Returns the start iterator; equals `end()` when empty.
     */
    const ErrorRow* begin() const noexcept;

    /**
     * @brief Returns the past-the-end iterator.
     */
    const ErrorRow* end() const noexcept;

    /**
     * @brief Returns the number of rows at snapshot time.
     */
    U32 size() const noexcept;

    /**
     * @brief Returns the row at `index`.
     *
     * @note `index` must be below `size()`.
     *
     * @param[in] index Zero-based row index.
     *
     * @return The selected row.
     */
    const ErrorRow& operator[](U32 index) const noexcept;

private:
    friend ErrorList snapshot() noexcept;

    /**
     * @brief Takes ownership of `rows` for `count` rendered rows.
     *
     * @note Called by `snapshot()` only.
     *
     * @param[in] rows Owned row array.
     * @param[in] count Number of initialized rows.
     */
    ErrorList(base::UniquePtr<ErrorRow[]> rows, U32 count) noexcept;

    base::UniquePtr<ErrorRow[]> m_rows; ///< Owned row array; null when empty.
    U32                         m_count; ///< Number of rows.
};

} // namespace error_status

/**
 * @brief Device name stored as a bounded visible-ASCII string.
 *
 * @note `length` is authoritative; bytes at and beyond `length` are zero in a
 * serialized record. The empty name (`length == 0`) exists only as the build
 * default and after `reset name`.
 */
struct DeviceName
{
    U8   length;   ///< Number of valid bytes in `text`, 0-16.
    char text[16]; ///< Visible ASCII bytes; unused bytes are zero.
};

/**
 * @brief The tunable parameter record: seven persisted user fields plus the
 * runtime fan floors.
 *
 * @note The recorder persists and validates only the seven user fields `name`,
 * `nominal_rpm`, `max_rpm`, `min_speed_percent`, `target_temp`, `stop_temp`
 * and `overheat_temp`. The runtime `min_pwm` and `min_pwm_learned` tail lives
 * in `fan_control` RAM, starts at zero/false at boot, is updated only by
 * qualifying completed console-triggered self-test rows, is cleared on reboot
 * or factory exit, and is never serialized or validated by the recorder. Each
 * parameter-owning module owns its fields and build defaults; `init()`
 * installs build defaults and a zero/false runtime tail without flash access,
 * and the system_task's initial startup calls each module's
 * `load_parameters()` to load the seven persisted fields from
 * `recorder::load()`, using build defaults when the pointer is empty; the
 * recorder supplies no defaults and `load()` returns a zero/false runtime
 * tail. Serialized field by field to the recorder record (Section 2.13.2);
 * callers never copy a raw structure image to flash.
 */
struct Parameters
{
    DeviceName name;               ///< Device name; 1-16 visible ASCII bytes.
    U16  nominal_rpm;              ///< Nameplate speed, RPM, 500-20000.
    U16  max_rpm;                  ///< Maximum closed-loop speed, RPM, 500-20000.
    U8   min_speed_percent;        ///< Minimum running target speed, 0-100 percent of
                                   ///< max_rpm.
    S16  target_temp;              ///< 1/16 degC.
    S16  stop_temp;                ///< 1/16 degC.
    S16  overheat_temp;            ///< 1/16 degC.
    U8   min_pwm[5];               ///< Runtime per-channel learned floor, 0-100 percent.
    bool min_pwm_learned[5];       ///< Whether that channel's runtime floor is learned.
};

namespace recorder
{

inline constexpr base::StringView LOG_MODULE_NAME =
    "recorder"; ///< Log module token.

/**
 * @brief Recorder storage availability state.
 */
enum class State : U8
{
    Ready,      ///< Current read snapshot present and no storage fault active.
    Empty,      ///< No current read snapshot and no storage fault active.
    Formatting, ///< A `format()` call is in progress.
    Error,      ///< Storage fault active or layout unusable.
};

/**
 * @brief Outcome of one `update()` call.
 */
enum class UpdateResult : U8
{
    Updated,              ///< Fresh record verified and snapshot installed.
    BlockedUndervoltage,  ///< Stopped before record consistency; no fault; unchanged.
    Failed,               ///< Storage write failed; `StorageWarning` raised; unchanged.
};

/**
 * @brief Outcome of one `format()` call.
 */
enum class FormatResult : U8
{
    Formatted,          ///< Usable layout installed and empty.
    BlockedUndervoltage, ///< Generic non-factory caller stopped before new writes; no new fault.
    Failed,             ///< No usable layout or residual record; `StorageSevere`.
};

/**
 * @brief Opens the undervoltage input, clears the read snapshot,
 *        invalidates the superblock cache and registers its task.
 *
 * @note Init phase only, after `flashrom::init`, before the startup gate and
 * before the first access; touches no flash. Enables the GPIOA port clock,
 * configures `POWER_LOW` (PA15) as a floating input, registers the PA15
 * handler on `platform::Irq::Exti15` and arms its both-edge EXTI line. The
 * first `load`, `update` or `format` loads the superblock cache and runs
 * scan/recovery lazily.
 */
void init() noexcept;

/**
 * @brief Returns the current immutable parameter record snapshot.
 *
 * @note The first access scans and recovers the region, may perform repair
 * writes under the recorder write lock, and returns an empty pointer when no
 * valid record exists; it never substitutes defaults, a clean empty layout
 * raises no storage fault, and a damaged layout publishes `StorageWarning`.
 * It validates only the superblock layout identifier, record magic, schema
 * version 2 and block CRC; decoded seven user fields are trusted without
 * range, ordering or padding checks. The returned record has a zero/false
 * runtime `min_pwm`/`min_pwm_learned` tail. Later calls copy the read
 * `base::SharedPtr` under a short critical section without flash access or
 * allocation. Every returned pointer keeps its snapshot alive for the caller
 * even after a later `update()`; callers that need defaults supply their own
 * module behavior.
 *
 * @return Shared immutable record with zero/false runtime tail, or an empty
 * pointer when none is valid.
 */
base::SharedPtr<const Parameters> load() noexcept;

/**
 * @brief Persists one fresh record and publishes the read snapshot.
 *
 * @note Executor terminal task context only, as part of a console `update`;
 * serializes with `format()` and first-access recovery through the recorder
 * write lock. Validates the seven persisted user fields of `Parameters`
 * against the requirements ranges, name rules and cross-field ordering; the
 * runtime `min_pwm`/`min_pwm_learned` tail is ignored, neither validated nor
 * used. An invalid argument is a caller defect ending in the abnormal reboot
 * without changing flash or the read snapshot. Persists exactly the seven
 * user fields and zero/false tail as one fresh record through the write
 * sequence, verifying read-back and bitmap consistency; there is no equality
 * check or no-change skip. On `Updated` allocates and installs an immutable
 * snapshot of those seven user fields with zero/false tail under a short
 * critical section, clears the storage fault and reports `State::Ready`,
 * even if undervoltage became active during the commit. `Failed` publishes
 * `StorageWarning`, reports `State::Error` and leaves the previous read
 * snapshot and superblock cache unchanged. `BlockedUndervoltage` raises no
 * storage fault, returns before the record became valid, and leaves the
 * previous read snapshot and superblock cache unchanged. No rollback of executor module setters occurs here, and no
 * allocation or deallocation runs in a critical section.
 *
 * @param[in] parameters Parameter set whose seven persisted fields are
 * written; the runtime tail is ignored.
 *
 * @return Update outcome.
 */
UpdateResult update(const Parameters& parameters) noexcept;

/**
 * @brief Formats the recorder region for the factory test.
 *
 * @note Factory format runs in the control terminal task context: the
 * system_task posts `FactoryFormat{}`, the control terminal calls `format()`
 * once and returns `FactoryFormatResult`. Clears the read snapshot and
 * invalidates the superblock cache immediately once started; there is no
 * write cache. Invalidates old superblock sequences to `0x0000` first, then
 * erases and verifies the layout, writes the current `layout` identifier,
 * computes the cluster skip fields and writes them by bit-clearing word
 * updates. Leaves the recorder empty with no parameter record and no
 * defaults. `Formatted` clears the storage fault and reports `State::Empty`;
 * `Failed` when no usable layout can be established or a residual valid
 * record remains publishes `StorageSevere` during factory execution and
 * reports `State::Error`. Factory execution masks the normal undervoltage
 * supervisor completely, so the factory format call never returns
 * `BlockedUndervoltage`; for a generic non-factory caller,
 * `BlockedUndervoltage` returns unchanged before any format write, or after
 * starting finishes the invalidation phase and current FMC operation, stops
 * new writes, reports `State::Empty` and raises no new storage fault.
 *
 * @return Format outcome.
 */
FormatResult format() noexcept;

/**
 * @brief Reports the live recorder storage state.
 *
 * @note Task context; reads the module state without flash access, lock or
 * allocation. There is no record count.
 *
 * @return Current recorder state.
 */
State get_state() noexcept;

} // namespace recorder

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
    FaultState                    faults;
    TestKind                      test_kind;
    TestState                     test_state;
    U8                            test_current_fan; ///< 0 = none, else 1-5.
    bool                          test_active;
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
 * @brief Outcome of one channel in a factory fan test.
 *
 * @note Factory fan testing has no normal fan-fault mapping and never updates
 * learned floors or the recorder.
 */
enum class FactoryFanOutcome : U8
{
    Pass,          ///< Full-speed RPM and 50% drop and stop all passed.
    NoFg,          ///< No valid tach feedback appeared within 10 s.
    OutOfRange,    ///< Stable full-speed RPM outside 100-20000 RPM.
    UnderSpeed,    ///< Stable full RPM below 70 percent of nominal_rpm.
    Unstable,      ///< Speed did not stabilize during the full- or half-speed step.
    NoDrop,        ///< 50 percent duty produced no measurable RPM drop.
    StillRunning,  ///< FG remained active past the 1 s EN-off stop timeout.
    Canceled,      ///< Test canceled while this channel was in progress.
};

/**
 * @brief Events posted by the tester.
 */
enum class Event : U16
{
    FanTested,        ///< One normal test result row is ready.
    TestDone,         ///< A normal test has finished and posted all rows.
    FactoryFanTested, ///< One factory fan result row is ready.
    FactoryTestDone,  ///< A factory fan test has finished and left all fans off.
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
 * @brief Called when one factory fan test step commits a result.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). A canceled in-progress channel
 * reports zero for measurements not obtained, and untested channels emit no
 * row at all.
 *
 * @param[in] fan Fan number, 1 to 5.
 * @param[in] outcome Outcome class of the fan.
 * @param[in] full_rpm Stable full-speed RPM, or 0 when not measured.
 * @param[in] half_rpm Stable 50 percent RPM, or 0 when not measured.
 */
using FactoryFanTestedCallback =
    base::EventCallback<U8, FactoryFanOutcome, U16, U16>;

/**
 * @brief Called when the whole factory fan test sequence has finished.
 *
 * @note Runs in the consuming task's dispatch context with the watcher lock
 * released; must not block (Section 1.3.1). Posted after the last
 * `FactoryFanTested` or after a cancel with no further rows; all fans are
 * left off and `busy()` is false once it is posted.
 */
using FactoryTestDoneCallback = base::EventCallback<>;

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
 * @note Created by `init()` and handed to the executor through
 * `get_tester()`; calls come from the `system_task` task, events are posted from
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
     * @brief Starts an asynchronous factory test of all five fans.
     *
     * @note Shares `busy()` and `cancel()` with `test_one` and `test_all`.
     * Runs channels F1 to F5 sequentially under direct test control, which
     * bypasses the normal command start-floor clamp and `running_floor` while
     * every upward step still passes the bottom-layer scheduler. Each channel
     * sets PWM to the build-default starting floor `FAN_DEFAULT_START_PWM`
     * (100 percent) while EN is off, enables EN, waits up to 10 s for valid
     * FG (`NoFg`), runs the FG-adaptive bottom-layer scheduler to 100 percent
     * and measures stable full RPM, steps directly to 50 percent and measures
     * stable half RPM, then disables EN and waits up to 1 s for FG to stop
     * (`StillRunning`). No valid FG within 10 s or FG loss
     * during the ramp, full-speed or half-speed measurement immediately
     * drives that channel `Off` (EN high, PWM 0), reports the matching
     * failure, skips the channel's remaining checks and leaves it off while
     * later channels continue. Pass requires full RPM in 100-20000 RPM and
     * at least 70 percent of build-default `nominal_rpm`, a measurable RPM
     * drop at 50 percent, and no FG after stop; stability and drop thresholds
     * are bench-tuned [P]. A channel failure does not stop the remaining
     * channels. Cancel immediately disables the in-progress channel, emits
     * `Canceled` only for it and no rows for untested channels. Completion
     * posts `FactoryFanTested` rows and then `FactoryTestDone`, leaves all
     * fans off, and performs no normal restore, learning or fault
     * publication.
     *
     * @return False when a test is already active.
     */
    bool test_factory() noexcept;

    /**
     * @brief Requests cancellation of the active test.
     *
     * @note Applies to normal and factory fan tests. The fan in progress
     * reports `Canceled` with rpm 0 (or the factory outcome row) and untested
     * channels emit no row; the normal test restores its saved command
     * (Section 2.8.4) except that a committed severe `NoFg` channel stays
     * `Off`, a factory test immediately disables the in-progress channel and
     * leaves all fans off, then the matching completion event follows.
     *
     * @return False when no test is active or cancellation is already pending.
     */
    bool cancel() noexcept;

    /**
     * @brief Reports whether a test sequence is active.
     *
     * @return True from an accepted `test_one`/`test_all`/`test_factory`
     * until its completion event is posted.
     */
    bool busy() const noexcept;
};

/**
 * @brief Replaces the runtime parameter copy used by the fan layer.
 *
 * @note Called by the executor's issuing terminal task after validation on
 * `update`, preserving the runtime learned tail carried in `parameters`, and
 * by the system_task on factory exit with build-default user fields and
 * zero/unlearned floors. Never called at boot: `init()` installs build
 * defaults and a zero/false runtime tail without flash access, and the
 * system_task's initial startup calls `load_parameters()` to load the seven
 * persisted fields from `recorder::load()`. The complete copy is replaced atomically under a short
 * critical section and takes effect on the next fan task step. A qualifying
 * completed console `test fan` row updates the fan layer's own runtime copy
 * in place before the system_task snapshots it for the temperature layer;
 * `set_parameters` is not called for that row.
 *
 * @param[in] parameters Runtime parameter copy; the fan layer uses
 * `nominal_rpm`, `max_rpm`, and the RAM-only per-channel `min_pwm` and
 * `min_pwm_learned`.
 */
void set_parameters(const Parameters& parameters) noexcept;

/**
 * @brief Returns the current runtime parameter copy.
 *
 * @note Task context only. The system_task uses this snapshot after a
 * completed `test fan` row to refresh `temperature_control::set_parameters`
 * with the new runtime floor without touching the recorder. The returned
 * copy includes the seven persisted user fields and the RAM-only
 * `min_pwm`/`min_pwm_learned` tail.
 *
 * @return Consistent runtime parameter copy.
 */
Parameters get_parameters() noexcept;

/**
 * @brief Enters the undervoltage hold and turns all fans off.
 *
 * @note Called immediately by the recorder task after undervoltage is
 * confirmed. Forces all five channels `Off`, cancels or overrides any active
 * test and normal fan command, and keeps all five channels stopped until
 * `release_undervoltage()` is called. The hold cannot be overridden by
 * temperature, fan-fault or self-test commands; the FG fault path does not
 * report while stopped.
 */
void hold_undervoltage() noexcept;

/**
 * @brief Leaves the undervoltage hold.
 *
 * @note Called by the system_task before the post-undervoltage
 * temperature re-enable and automatic self-test. Fan commands remain stopped
 * until normal arbitration issues new ones.
 */
void release_undervoltage() noexcept;

/**
 * @brief Re-applies the current effective fan outputs after a rejected glitch.
 *
 * @note Called by the recorder task after a low pulse shorter than the 1 ms
 * undervoltage debounce is rejected. The PA15 ISR already forced the pins off
 * on the low edge; this request makes the fan task rewrite the EN and PWM
 * outputs for its current logical command and state without changing any
 * command, fault, test or scheduler state. Task context only.
 */
void reapply_outputs() noexcept;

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
 * @brief Loads the seven persisted user parameters into the runtime copy.
 *
 * @note Called once by the `system_task` in its initial startup, after the
 * module init and task start and before the power-on self-test; task context
 * only. Calls `recorder::load()` (the first access may scan/recover flash
 * under the armed watchdog) and keeps the module's build defaults when it
 * returns null. Does not seed the recorder, write flash or call
 * `set_parameters()`. The runtime learned tail stays zero/false.
 */
void load_parameters() noexcept;

/**
 * @brief Initializes the fan channels and creates the tester.
 *
 * @note Init phase only; opens EN, PWM handover and FG resources, registers
 * the fan task and the FG edge interrupts, and installs build-default
 * parameters with a zero/false runtime learned tail and no flash access.
 * Persisted parameter loading happens later in `load_parameters()`.
 */
void init() noexcept;

} // namespace fan_control

/**
 * @brief Maps `fan_control::Event::FanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FanTested>
{
    using Type = fan_control::FanTestedCallback; ///< Fan result callback.
};

/**
 * @brief Maps `fan_control::Event::FactoryFanTested` to its callback type.
 */
template <>
struct base::EventCallbackRegister<fan_control::Event::FactoryFanTested>
{
    using Type = fan_control::FactoryFanTestedCallback; ///< Factory row callback.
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

`base::sync::SpinLock` and its RAII `SpinLockGuard` serialize short sections
against task switching and interrupts by saving `PRIMASK` and executing
`cpsid i`; `unlock(State)` restores the saved mask, so nested locks share the
core mask and unwind in order. `base::sync::CriticalSection` saves `BASEPRI`
and raises it to priority 2, leaving priority-0 EXTI and priority-1 SysTick
unmasked for bounded driver sections. Neither primitive allocates, blocks or
waits; a guard cannot be copied or moved and must be released in the context
that acquired it.

`base::diagnostics::abort()` is the single fatal exit for a caller-defect
invariant violation: a `[[noreturn]] [[gnu::always_inline]] constexpr` wrapper
over `__builtin_trap()` that emits `udf #255` at the call site on the target
and raises `SIGILL` on the host. It runs no cleanup, destructor, logging or
recovery. On the target the undefined-instruction fault enters the platform
fault handler (Section 1.4.1), which executes `BKPT #0` when
`DHCSR.C_DEBUGEN` reports an attached debugger and otherwise restores the safe
pin states, writes the retained fault marker and requests `SYSRESETREQ`, so a
later boot reports `ResetCause::Fault`. `base` takes no platform dependency;
the shared hardware fault vector is the linkage. [C]

`base::misc::Result<T, E>` is a tri-state outcome: `ResultStatus` is
`NoValue`, `Success` or `Failure`, `status()` reports it, and the explicit
`operator bool` is true only in `Success`. The default constructor creates
`NoValue`; `make_success()` and `make_error()` build the two active states,
with no `has_value`/`is_*` queries and no Rust-style combinators (`map`,
`unwrap`, `ok`/`err`). Each factory has a no-argument `void` overload, object
overloads that copy or move, and reference overloads; object payloads live in
place, `void` payloads hold no storage, and a template parameter that is an
lvalue or rvalue reference is stored as a pointer to the referent, so
`Result<T&, E>` and `Result<T&&, E>` remain copyable, movable and assignable
and the referent must outlive every access. Arrays and functions by value are
rejected. `success()` and `error()` return const and non-const references to
the payload or referent, or nothing for `void`, and trap when the status is
not the matching active state. Copy and move construction and assignment
destroy any active object payload and rebuild the new payload with its copy
or move constructor rather than its assignment operator; the operations are
constrained to copy or move constructible object payloads, while `void` and
reference payloads copy and move trivially. Move leaves the source status
active with its moved-from payload. `base::misc::Optional<T>` is the
STL-like single-value optional for an object type: the default and
`nullopt` constructors are disengaged, value constructors copy or move,
`in_place` and `emplace` construct in place, and copy/move construction and
assignment rebuild the stored value with the matching constructor after
destroying the old one, with self-assignment guards; `reset`, `has_value`,
explicit `operator bool`, `value`, `value_or`, `operator*` and `operator->`
complete the interface, and disengaged access traps. [C]

`base::SharedPtr<T>` owns one object and a reference-counted control block;
strong and weak counts are atomic, the last strong reference destroys the
object, and the last weak reference frees the control block and its
allocation. `WeakPtr<T>` observes without owning, and `lock()` atomically
promotes it without allocating, returning empty after the object has died;
converting copies of `SharedPtr<U>` and `WeakPtr<U>` are available when `U*`
converts to `T*`. `make_shared` allocates the control block and the object
storage in one `base` allocator block. When the object derives publicly from
`EnableSharedFromThis<T>`, `make_shared` binds that base's internal weak
reference after construction, so `shared_from_this()` recovers a strong
reference and traps when no owner exists, and `weak_from_this()` returns a
weak observer; copying the base starts unbound and assigning it leaves the
object's own binding unchanged.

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

`base::LinkedList<T>` is a non-intrusive doubly linked list: each element
lives in a separate heap node holding the `T` value and the previous and next
links, so `T` itself contains no list fields. The list owns its nodes and
frees them in `erase`, `clear`, move assignment and destruction; copying is
deleted, and moving transfers the head, tail and count and leaves the source
empty. `front` and `back` return null when empty, `size` is the element
count, and iterators traverse in list order; element references and iterators
stay valid across moves and until that node is erased or detached, or freed by
clear, move assignment or list destruction. `push_back` and `push_front`
allocate one node and link it. `create_node` allocates one detached node into
a move-only `NodeHandle`; `attach_back`, `attach_front` and `insert_before`
link a detached node and clear its handle, `detach` unlinks a node into a
`NodeHandle` without freeing it, and `erase` unlinks and frees a node and
returns the next iterator. A `NodeHandle` frees any held node on destruction
or move assignment. `create_node`, `push_back` and `push_front` allocate;
`erase`, `clear`, list destruction and move assignment, and `NodeHandle`
destruction or move assignment release; the remaining operations, including
`attach_back`, `attach_front`, `insert_before` and `detach`, never allocate
or release. Every call that allocates or releases must run outside a critical
section; allocation exhaustion is the `base` allocator defect.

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
`IsReference`, `IsLValueReference`, `IsFlagType`, `IsConvertible` and
`IsTriviallyCopyable`) and the transforms
are UpperCamelCase alias templates (`RemoveCv`, `RemoveReference`,
`RemoveCvref`, `Conditional` and `UnderlyingType`), with no `_v` or `_t`
suffix, plus the class template `TypeIdentity<T>`, whose nested `Type` names
`T` unchanged and makes a template argument non-deduced; the `requires`
clauses of the formatter, the `EventCallback` argument pack,
`MatchesEventCallback` and `Watcher::add` are written over these names.
`UnderlyingType<T>` yields `__underlying_type(T)` for an enumeration and
`Flags<Enum>::Underlying` for a `Flags<Enum>` set. `IsFlagType<T>` is true
only for an enumeration marked by `DECLARE_FLAGS` in its own namespace,
detected through the macro's ADL-visible marker, and false for an unmarked
enumeration. One constraint judges a callable instead of a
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
`constexpr StringView to_text(E value) noexcept` beside its declaration, with
its definition inline in the module's `.hpp` included at the end of that
header, and the `Formatter<E>` partial specialization for `IsEnum` types calls
it through argument-dependent lookup. The text is a view, so the formatter
needs no length search; the `constexpr` definition also lets a compile-time
constant argument fold to the literal name and lets callers use the mapping in
constant expressions.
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
so validation and rendering cannot disagree. `write` takes an
`OutputStream&` and returns false as soon as the stream accepts a short
write. `base::format_to` expands through a fold expression into straight-line
nonblocking writes: no type-erased argument array, no function pointer, no
allocation and no runtime recursion. It returns true when the stream accepted
every byte. The price is code, not data: each argument type combination
instantiates its own conversion code. There is no `base::Writer`; `format_to`
is the only formatting front end in the firmware. Raw quoting and escaping
use `OutputStream::write` directly, and `LinearBuffer` and `RingBuffer`
implement `OutputStream`, so responses, help text, prompts and log rows format
directly into their destination stream. `LinearBuffer::write` accepts up to
its remaining capacity and returns the accepted count.

The console output stream carries the per-line checksum as a property. With
tracking on, every byte written through it feeds a CRC-32/ISO-HDLC
accumulator; `append_checksum` appends `#` and the eight uppercase hexadecimal
digits of the current line, without covering the suffix itself. The
accumulator starts with the ISO-HDLC initial value and resets after the line
is committed; the switch persists across lines and is read with
`checksum_enabled` or changed with `set_checksum_enabled`. The executor
enables tracking in the issuing terminal task for every response line,
including body rows and `help` lines, and local echo bypasses the accumulator
and is not a framed line.

Every linear byte buffer in the firmware is a `base::LinearBuffer`; its
wrap-around sibling is `base::RingBuffer`. Both implement the nonblocking
stream interfaces; ring windows, DMA staging windows and fixed-layout records
keep their own storage.

Interfaces:

- `fan_control::set_stop()`, `set_speed(percent)` and `set_full()` are the
  only normal command inputs; each updates all five stored commands and
  returns the per-channel effective commands and setting statuses.
  `fan_control::set_parameters(parameters)` is called by the executor's
  issuing terminal task after a validated `update` with the preserved runtime
  learned tail and by the system_task on factory exit with build-default
  seven user fields and zero/unlearned floors, never at boot or on entry into
  a factory run; `init()` installs build defaults and a zero/false runtime
  tail without flash access, and the system_task's initial startup calls
  `fan_control::load_parameters()` to load the seven persisted fields from
  `recorder::load()`. A qualifying
  completed console `test fan` row updates its runtime copy in place, and the
  system_task snapshots `fan_control::get_parameters()` to refresh the
  temperature copy with `temperature_control::set_parameters()`; automatic
  and factory tests never learn or touch the recorder. The fan task handles
  every channel loop, the bottom-layer anti-inrush staircase and the output
  state machine (Section 2.7).
- `base::SharedPtr<fan_control::Tester> fan_control::get_tester()` returns a
  copy of the module-private interface pointer created in `init`. The
  `system_task` task obtains it when its task begins and keeps the copy for
  its lifetime; `test_one`, `test_all`, `cancel` and `busy` operate
  asynchronously and results arrive as `FanTested`/`TestDone` events. The
  `fan` task retires only after the `system_task` has exited, and it cuts the five
  channels at that point (Section 1.5). Every task-serviced module follows
  the same `SharedPtr` getter pattern, for example the `one_wire::Bus` copies
  handed out by `one_wire::get_bus`.
- The system_task publishes the `SystemStatus` and `FaultState` snapshot for
  the executor's read-query path; the issuing terminal task formats it.
- `flashrom::init(base_address, size)` runs once at startup before
  `recorder::init()` and the startup gate, sets `FMC_WSEN.BPEN`, creates the
  reader and leaves the FMC locked (Section 2.12.2).
  `flashrom::storage_size()`, `reader()` and `writer()` expose the
  region at virtual address 0: `Reader::read(address, size)` returns
  `base::misc::Result<base::collection::Span<const base::types::Byte>, Error>` over the flash bytes
  without copying, and `writer()` returns the single `Writer`, which holds
  the FMC unlocked for its lifetime, relocks at destruction and reports each
  erase and program in its returned `StatusFlags`. The calls block until the
  operation completes and post no event.
- `recorder::init()`, `recorder::load()`, `recorder::update(parameters)`,
  `recorder::format()`, `recorder::get_state()` and `recorder::State`,
  `UpdateResult`, `FormatResult` expose persistence (Sections 2.13.8 and 4).
  `init` runs before the startup gate after `flashrom::init()`, enables the
  GPIOA port clock, configures `POWER_LOW` (PA15) as a floating input,
  registers the PA15 handler on `platform::Irq::Exti15`, arms its both-edge
  EXTI line, clears the read snapshot and registers the task without touching
  flash; the first `load`, `update` or `format` access loads the superblock
  cache and runs scan/recovery lazily. `load` returns a
  `base::SharedPtr<const Parameters>` immutable read snapshot, or null when
  there is no usable current record; it never supplies defaults. There is one
  immutable read snapshot and no write cache, candidate or RAM-only `set`.
  `update` is called by the executor's issuing terminal task after it
  validated the seven user fields and applied both module setters; an invalid
  field is a caller defect ending in abnormal reboot without flash or snapshot
  change. `update` acquires the recorder write lock, writes one fresh record
  with a zero/false runtime tail through the complete-record, read-back and
  bitmap-consistency sequence with no equality skip, then installs a fresh
  immutable snapshot of the seven user fields with zero/false tail, clears the
  storage fault and reports `State::Ready` as `Updated` even if undervoltage
  became active during commit. `Failed` publishes `StorageWarning`, reports
  `State::Error` and leaves the previous read snapshot and superblock cache
  unchanged;
  `BlockedUndervoltage` raises no storage fault and leaves them unchanged.
  `format` invalidates old superblock sequences, erases the region, writes the
  superblocks with the current layout identifier, computes the per-cluster skip
  chain and fails severely when no usable layout can be established or a
  residual record remains accessible; it clears the read snapshot and
  invalidates the superblock cache immediately once started. The superblock
  cache also invalidates immediately when a new block or cluster is activated.
  Each parameter-owning module installs its build defaults and zero/false
  runtime tail in `init()` with no flash access; the system_task's initial
  startup calls each module's `load_parameters()` to load the seven persisted
  fields from `recorder::load()` under the armed watchdog and keeps the
  module's build defaults when the pointer is empty. No boot recorder write
  runs, and step 12 then seeds the executor's always-populated seven-field
  staging table from the active module values with no flash access. Console `get` reads active settings directly from the owning modules
  and staged settings from the staging table; `update` builds a complete
  `Parameters next` from `fan_control::get_parameters()` preserving its
  learned tail, overwrites the seven user fields from staging, calls
  `fan_control::set_parameters(next)`, `temperature_control::set_parameters(next)`
  and `recorder::update(next)` once in that order, with no rollback on
  recorder failure or undervoltage block and with staging unchanged. Factory
  confirmation calls neither setter and no `recorder::update`, resets the
  staging table to build defaults on `yes` and preserves it on `no`/`abort`;
  factory exit restores seven build defaults with zero/unlearned floors and
  calls both setters and resets staging, with no recorder write. `get_state()`
  reports the live state without flash access or allocation; there is no
  record count and no `is_busy`.
- `uart::init()` configures both USARTs and DMA channels without enabling
  either port; `uart::usart0()` and `uart::usart1()` return weak-handle
  `SharedPtr<uart::Port>` copies. `Port(which, rx_ring)` enables the port and
  takes a Tty-owned RX ring, `send(TxSegment&&)` starts one contiguous TX ring
  segment and `take_sent()` returns the completed handle as the release
  credential; `TxDone` means the wire is idle. `console::Tty(which, watcher)`
  owns its port, RX ring, provisional 1152 B committed TX ring plus 1152 B
  pending whole-line workspace, nonblocking `AsyncInputStream`/console
  `OutputStream` pair with whole-line `flush()` and `discard_line()`, echo and
  line CRC state; its constructor creates and enables the port and its
  destructor unregisters watch handles before releasing the port and rings.
  The executor reserves two module-static aligned storage slots sized for
  `console::Tty` with no constructed object initially. After the startup
  self-test the system_task constructs and initializes both Ttys by placement
  new in those slots using the watchers registered by the parked terminal
  tasks; both terminal tasks wait until both constructions complete and the
  system_task releases them. Each terminal then becomes the sole owner,
  dispatcher, submitter/reclaimer and eventual destroyer of its constructed
  Tty, explicitly calling its destructor once at normal shutdown; the static
  storage is not freed, the system_task never destroys a Tty, no destructor
  runs for an unconstructed slot, and commands are accepted only after that
  release (Sections 1.7 and 2.3.1).
- `temperature_control` exposes the minimal interface `init()`,
  `load_parameters()`, `set_parameters()`, `get_parameters()`, `get_status()`,
  `enable()` and `disable()`; there is no `StatusSource`, `StatusChanged` or
  callback type. `init()` installs build defaults and a zero/false runtime
  tail with no flash access, registers the `temperature` task and starts
  disabled with no sensor cycle; the system_task's initial startup calls
  `load_parameters()` to load the seven persisted fields from
  `recorder::load()` with its own build defaults on an empty pointer.
  `get_status()` returns the integer
  `TemperatureStatus` snapshot copied under a short priority-2 `BASEPRI`
  critical section; the snapshot carries both `SensorGroupReading` values
  with their `PublicationFlags` (`HasValue`/`ConsensusWarning`), `cycle_count`,
  the overheat latch and `enabled`.
  The executor reads `get_status()` on demand when producing `status` output
  and examining fault/self-test decisions; it does not poll it and has no
  factory display polling. It never publishes sensor or overtemperature
  entries on another module's behalf (Section 2.9). `temperature_control`
  publishes and clears its own `Overtemperature` entry at the latch transition
  and logs its overheat-latch transitions and one `debug` row per enabled 5 s
  evaluation under its own token; `sensors` owns its group entries and logs.
  `set_parameters()` is called by the issuing terminal task after a validated
  `update` with preserved runtime learned floors, by the system_task after
  each qualifying completed console `test fan` row refresh, and on factory
  exit with build defaults; it takes
  effect on the next 5 s evaluation without resetting PID history or adapted
  gains. `enable()` starts a fresh `Off` loop and fresh sensor cycle at
  startup, after undervoltage recovery and at factory exit, and clears the
  overheat latch;
  until the first completed post-enable usable readings from both groups each
  evaluation selects `Full` without overheat latch or sensor fault.
  `disable()` is nonblocking, atomically masks output, clears the overheat
  latch, cancels and abandons the in-flight cycle through
  `TemperatureReader::cancel()` and `one_wire::Bus::cancel()`, and issues no
  fan command (never `fan_control::set_stop()`); callers stop fans explicitly.
  It leaves the last completed snapshot frozen with `enabled` false. Sensor
  cycles run only while enabled. `temperature_control` never calls `executor`
  or writes the recorder.
- The `temperature` task creates one normal `sensors::TemperatureReader` per
  group when it begins, hands each the task's watcher so it registers its own
  `one_wire` completion callbacks and one-shot conversion deadline watches,
  and receives every completed enabled cycle as a `ReadingDone` event whose
  callback takes an `F32` value and a `SensorGroupStatus` as direct arguments
  (Section 2.5.3). After `ReadingDone` it reads the reader's
  `valid_count()`, `total_count()` and `consensus_warning()` and fills the
  integer `TemperatureStatus` fields: `PublicationFlag::HasValue` is set when
  the cycle delivered a value (`Ok` or `Warning`), and
  `PublicationFlag::ConsensusWarning` is set from `consensus_warning()`.
  `cancel()` interrupts and abandons an in-flight
  cycle with no `ReadingDone` and no filter, consensus, failure-counter,
  `error_status`, log, snapshot or `cycle_count` update. For the factory
  sensor step the `system_task` task creates fresh `Mode::Direct` readers
  over the `one_wire::Bus` copies it holds, runs one direct cycle on both
  groups and judges their counts and consensus without those side effects.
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
  only records entry, priority and stack size. `schedule` also exposes the
  current task identity and registered-task set to `watchdog` so it can map
  one freshness slot to each non-idle worker and ignore `idle`.
  `schedule::start_tasks()`, called by `main` after `watchdog::start()` and
  with interrupts still masked as the last boot step, paints the
  stacks, marks the registered tasks ready and pends the first switch; the
  caller unmasks, and the pending PendSV performs the hand-over before the
  boot context reaches `schedule::idle_task()`, the idle loop: WFI only.
- `schedule::reboot()` is the normal reboot, the only scheduler-mediated
  reboot (Sections 1.7 and 2.3.3). It sets the shutdown state, posts the
  scheduler-owned exit service `IWatched`, wakes every sleeper with an
  immediate expiry and returns to its caller, which exits like every other
  task at its next wait or loop check. As each task returns from its entry,
  it calls one final normal `watchdog::feed()` while its task identity is
  still valid and the scheduler retires it; a provider retires only after
  its interface objects have been destroyed and its `Released` event has
  woken it (Section 1.5). When the last registered task has been retired, the
  idle loop masks interrupts and returns from `schedule::idle_task()`, and
  `main` calls `watchdog::prereboot()`, runs the destructors, calls
  `watchdog::feed()` once immediately before the terminal
  `platform::reboot()`.
- `watchdog::init()`, `start()`, `feed()`, `prereboot()` and
  `HEARTBEAT_INTERVAL` are the whole interface (Section 2.16). The module is
  taskless and owns FWDGT without a task or stack. `init()` configures `/32`
  and reload `2499` without starting; `start()` runs with interrupts masked
  immediately before `schedule::start_tasks()`, stamps all eight non-idle
  worker slots and writes `0xCCCC` then `0xAAAA`; `feed()` takes no task
  argument, checks all existing slots against the 1 s paused-`SteadyClock`
  freshness window under a short priority-2 `BASEPRI` section, refreshes the
  caller and writes `0xAAAA` only while all slots are fresh, and
  permanently withholds reloads after any stale slot is seen; `prereboot()`
  is the one-way shutdown entry that ignores slots and latch and directly
  reloads FWDGT, and `feed()` in that state does the same until reset.
  `HEARTBEAT_INTERVAL` is the 500 ms maximum timed-wait period every
  monitored task uses before feeding. `watchdog` has no log token and no
  error-status entry; reset cause reports a timeout as `watchdog`.
- `schedule::cpu_usage_permille()` returns the last completed 1 s statistic
  (Section 1.3.3), in per-mille of busy ticks. `base::ram_stats()` recomputes
  a `RamStats` from the linker symbols, the heap wrapper and the stack ranges
  registered by the scheduler. The executor reads both live for every
  `get`/`status` request in the issuing terminal task and passes the integers
  to its output formatter; neither is part of the `SystemStatus` snapshot.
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
  plan needs one, writes the AHB/APB prescalers while the core still runs
  from the reset IRC8M, programs and enables the PLL, waits for PLL lock,
  switches the core to PLL at 84 MHz and waits for the switch (Section 2.1).
  It configures no pin and opens no peripheral clock gate. It leaves
  `AIRCR.PRIGROUP` at its reset value; the IRQ priorities follow the fixed
  table of Section 1.4.
- `[[noreturn]] platform::reboot()` is the terminal step of a normal
  reboot: it drives every output latch high, returns every GPIO port to its
  power-on configuration and resets through `AIRCR.SYSRESETREQ` (interrupts
  are already masked by the idle loop). It needs no pin map and touches no
  driver, allocator or scheduler state. Only `main` calls it, after the
  scheduler shutdown has retired every task, `watchdog::prereboot()` and the
  destructors have run and the final `watchdog::feed()` has reloaded FWDGT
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
  system_task publishes its cause in `status`. A `ResetCause::Fault` carries
  the retained `CFSR`, `HFSR` and stacked PC (Section 1.4.1); an FWDGT
  timeout reports `ResetCause::Watchdog`, decoded from `RCU_RSTSCK`
  (Section 2.16).
- `extern "C" [[noreturn]] void platform::start()` is the power-on entry. No
  module calls it: the reset vector points at it by name, and its body is the
  startup assembly `source/platform/start.S`. It hands `main` the idle stack,
  with MSP left as the interrupt stack, and never returns; `main`, in the root
  `source/main.cpp`, runs the orchestration of Section 1.7, calls
  `watchdog::start()` immediately before `schedule::start_tasks()`, becomes
  the idle task at `schedule::init()` and ends in
  `schedule::idle_task()`. Only a normal shutdown returns `main` from the
  idle loop; it then calls `watchdog::prereboot()`, runs the global
  destructors, performs the final `watchdog::feed()` and the terminal
  `platform::reboot()`.
- `log::init()` reserves the fixed message `base::LinearBuffer` once at
  startup; `log::write(LogLevel, base::StringView, base::StringView)`,
  `log::writef(...)`, `log::register_device(base::OutputStream&,
  LogLevel)` and the RAII `log::DeviceHandle` stamp and format complete CSV
  rows directly into each matching registered output stream in the caller's
  task context, using one fixed module-private entry/message workspace under
  one bounded interrupt-mask critical section; `format_to` writes the row and
  `flush()` marks its end. A stream that cannot accept the complete formatted
  row drops the whole row for that stream only, with no partial output, retry
  or queue; with no matching device the row is dropped without formatting
  (Section 2.17). `module` is the source namespace's
  `LOG_MODULE_NAME` `base::StringView`. The module keeps no ring, row buffer,
  staging, cache or history and is outside the `SystemStatus` snapshot; only
  its device table, sequence counter and fixed message workspace are volatile
  state and its workspace buffer is allocated only in `log::init()`.
- `led::init()`, `led::set(led::Id, led::Pattern)`, `led::enable_test(Id)`,
  `led::disable_test(Id)` and `led::test_enabled(Id)` are the module's whole
  interface; `Id` selects `Ready` or `Fault` and `Pattern` selects `Off`,
  `On` or `Blink` (1 Hz, 50%). The module keeps module-static state, allocates
  nothing and owns a private priority-5 task with no exposed entry or step
  (Section 2.10). The setters and query run in a short priority-2 `BASEPRI`
  save/restore critical section that updates the state and, when the
  effective pattern changes, writes one output latch; only `led` writes the
  LED pins. A test blink is per LED, masks the stored automatic pattern while
  enabled and releases it on `disable_test`; the executor reads
  `led::test_enabled()` live for `led_ready_test` and `led_fault_test` in the
  issuing terminal task and its formatter renders the tokens; they are not
  fields of the `SystemStatus` snapshot. `test led` and factory LED tests drive each LED
  test through the same `enable_test`/`disable_test` calls.
- `error_status::set` and `error_status::clear` take
  `error_status::ErrorType` and `error_status::ErrorDevice`;
  `error_status::clear_all()` and `error_status::snapshot()` complete the
  interface. The module owns the active-condition non-intrusive
  `base::LinkedList` and its `errors` rows (Section 2.18). Each list element
  stores one `error_status::ErrorType` and `error_status::ErrorDevice` with
  the list node supplying the links; the pair of wire type token and device
  identifies one logical condition regardless of severity variant. `set`
  updates a present condition in its existing node or appends a new node at
  the tail, creating the detached node outside the critical section; `clear`
  ignores the variant, detaches the matching node and releases it outside the
  critical section; `clear_all` moves the whole list into a local list under
  the critical section and releases its nodes outside it. The list has no
  fixed capacity. Each `set`, `clear` or `clear_all` calls
  `led::set(led::Id::Fault, pattern)` inside the same priority-2 `BASEPRI`
  critical section as the list change; an absent `clear` does not.
  `snapshot` returns a move-only `error_status::ErrorList` owning
  ready-rendered `error_status::ErrorRow` views into static literals; it
  reads the list size and fills rows under short priority-2 `BASEPRI`
  critical sections, allocates the row array outside them only when non-empty
  and retries if the list grew past the allocation. `full_speed_enabled(type)`
  reads the fixed per-type full-speed bit: true for `FanMissing`,
  `UnderSpeedSevere`, `ReplaceSevere`, `Unstable`, `OutOfRange`,
  `SensorSevere` and `Overtemperature`, false for `UnderSpeedWarning`,
  `EarlyAging`, `ReplaceWarning`, `SensorWarning`, `Undervoltage`,
  `StorageWarning`, `StorageSevere` and `FactoryTest`. A severe result forces
  `FaultFull` only when the bit is set; storage faults are warnings or severe
  storage conditions owned by `recorder` and never force `Full`. For a severe
  `FanMissing`, every channel reporting `NoFg` is driven `Off` and kept
  stopped while every other channel is forced `Full`; multiple `NoFg`
  channels all stay `Off`, and five `NoFg` channels leave all fans stopped.
  The full-speed bit stays set for `FanMissing`; the fan layer applies the
  per-channel `Off` resolution. The executor
  calls `snapshot()` in the issuing terminal task for the `errors` command, frames
  the header, CSV rows and CRC there and destroys the list in the same
  task. `led` owns the pins, pattern timing,
  per-LED test blinks and LED tests. The list is volatile and outside the
  `SystemStatus` snapshot; it holds no history and exposes no public
  `ErrorEntry`, `ErrorLevel` or renderer.
- `executor::init()` clears the shared state and registers three tasks:
  `system_task` at priority 7 (system and business flows), and
  `terminal0`/`terminal1` at priority 8; the executor owns the task stacks
  and no heap beyond transient command snapshots (Section 2.19). The
  taskless `watchdog` owns FWDGT, one freshness slot per non-idle worker
  task and the failure latch, with no task or stack (Section 2.16). The
  system_task owns the system, test and factory state machines, initial
  startup (module `load_parameters()` calls, power-on self-test,
  construction/initialization of both `console::Tty` objects using the parked
  terminal watchers, then release of both terminal tasks), supplies build
  defaults on factory exit, and holds the shared terminal slots, startup
  terminal release flag, fixed factory summary snapshot, execute-token class
  state, status and `error_status` publication, the `Tester` copy and the two
  `one_wire::Bus` copies for the factory sensor step; each terminal task
  starts parked without a Tty, performs blocking token acquisition and
  release after handoff, and then solely owns, dispatches,
  submits/reclaims and destroys its `console::Tty` over `uart::Port`.
  `console` owns no task and only supplies the taskless Tty/stream objects.
  The system_task emits no console output; the terminal tasks own line
  assembly with the 96-byte limit, echo control, parsing, checksum
  validation, local `Read` output, response/prompt/log-row formatting,
  framing and CRC, the complete framed factory summary block on the control
  terminal, the `FactorySummaryDone` acknowledgement after its blank line is
  committed, and the command bookkeeping; they use the Tty input/output
  streams, `recorder::update` and `format` (factory format once for the
  control terminal), `error_status::snapshot`, `log::register_device`,
  `schedule::reboot`, `version`/`help` and the scheduler/base statistics
  getters, as well as both layer setters and `fan_control::get_parameters()`
  for `update`. The system_task applies `fan_control::get_parameters()` and
  `temperature_control::set_parameters()` for qualifying `test fan` rows,
  both layer setters on factory exit, and `led::enable_test`/`disable_test`
  through its typed requests. The system_task and
  terminal tasks communicate through the nullary work ports
  `SystemTaskPort::Event::Work` and `TerminalPort::Event::Work` with
  payloads in the fixed per-terminal `Request`/`Message` slots; shared state
  transitions use short priority-2 `BASEPRI` critical sections that never block,
  allocate or call a service. `test fan` writes only runtime learned floors
  and has no recorder write, `save_failed` row or persistence threshold; `status` reads
  `recorder_state` live from `recorder::get_state()` with no record count and
  no factory fields. The Tty/stream API, shared slot layout, execute-token
  class state, request/message variants and session modes are settled in
  Sections 2.3.1 and 2.19; OI-47 is resolved.

---

## 5. Resource and timing budget

| Resource / timing | Value | Status |
| --- | --- | --- |
| Core clock | 84 MHz | C |
| Arithmetic | Integer and Q16 fixed point outside the `temperature` task and the executor's output-formatting sources; the whitelisted sources of the `temperature` task (sensor reading and filter, temperature algorithm) and the whitelisted executor output-formatting sources (run in `terminal0`/`terminal1`) use single-precision hardware floating point under a hard-float ABI with lazy stacking; the executor parser/command/request-slot sources, the system_task and terminal business sources, the taskless `watchdog` and `console` modules and all other code are integer-only; no `F64` anywhere | C |
| Executor state | `system_task` priority 7 and two terminal tasks `terminal0`/`terminal1` priority 8, each with its own stack counted in the stack budget; no heap allocation beyond the transient `ErrorList` and command snapshots counted elsewhere; per-terminal parser, line assembly, echo switch, log framing view and handle, open-response bookkeeping, token-wait state and `TerminalShared` slots (session mode, active kind, token-held flag, request/message variants and pending flags, sequence); the executor's two module-static aligned slots sized for `console::Tty` hold no constructed object until the system_task constructs both by placement new and each terminal task then owns and explicitly destroys its constructed Tty once at normal shutdown, with the port, rings and wire buffers owned by the constructed Tty; shared module-static execute-token class state (the classes currently held), factory control terminal/phase, startup release flag set only after both Ttys are initialized, fixed factory summary snapshot and system_task business state guarded by short priority-2 `BASEPRI` critical sections; no FIFO, waiting slot, queue order or summary row buffer beyond the Tty pending-line workspace; `executor` is the system log token | P |
| PWM period | 40 us (25 kHz) | C |
| FG edge time base | TIMER14 free-running at 1 MHz, 1 us per count | C |
| F4 count resolution | 30 RPM at the 1 s window, one pulse of quantization | C |
| 1-wire time base | TIMER16 free-running at 1 MHz, 1 us per count; HXTAL accuracy | C |
| 1-wire bit critical section | at most 100 us; reset low may stretch | P |
| SysTick | 1 ms | C |
| Uptime counter | `clock::SteadyClock` over a 64-bit SysTick tick count in milliseconds; Sleep loses none; an FMC stall pauses it by decision | C |
| Fan speed loop | 100 ms | P |
| Temperature control | 5 s nominal evaluation while enabled, shared by protection and the velocity-form PID; adaptation sign-change window 120 s (24 evaluations) and steady-error window 300 s, gains clamped to 0.25x-4x | P |
| Sensor conversion | 750 ms | C |
| Sensor cycle | About 990 ms per cycle, back to back only while `temperature_control` is enabled; a `disable()` cancels and abandons the in-flight cycle and starts no new cycle until the next `enable()`; factory sensor step runs one fresh direct one-shot cycle on each bus | P |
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
| Effective start floor | Per channel, its learned `min_pwm[i]` when `min_pwm_learned[i]`, otherwise `FAN_DEFAULT_START_PWM` 100% [C]; the outer loop uses the highest channel floor; direct test control bypasses the normal command start-floor clamp and `running_floor` for the normal 5% self-test search and factory 100% start while every upward test step still passes the anti-inrush scheduler | C |
| Minimum running speed | Shared `min_speed_percent`, 0-100 percent of `max_rpm`, default 0; while modulating, the lower limit is the higher of the effective start floor and `min_speed_percent` | C |
| Anti-inrush FG-less default | 1 percentage point per second per fan (10 points in 10 s), fixed-time, applied to every upward change on all five channels including bad-FG and self-test paths | C |
| Anti-inrush FG-feedback adaptation | Step size and interval adapted at runtime from measured FG response for every FG-valid upward path including `Full` and self-test; no fixed step, interval or per-mode profile; adaptive response law, its stability/aggressiveness parameters, response thresholds and fallback window are tuning parameters | P |
| F4 sample sanity | Reject delta above 100 counts per 100 ms sample (20000 RPM is about 67); discard sample and reset counter reference | C |
| Power-on gate | Cold startup gate `T_charge = 100 ms` [C], covering more than eight worst-case `R4`/`C4` time constants (12.1 ms with 10 Ω ±1% and 1000 µF ±20%; nominal 10 ms); `C5` 100 µF sits directly on the `U2` input after `D3` | C |
| Undervoltage recovery gate | `T_recover` = `T_charge` + 500 ms, about 600 ms [C] | C |
| Flash page erase + program | about 322 ms | P |
| Factory LED sequence | Per LED: fixed 1 Hz 50% test blink for 3 s, then a `yes`/`no` prompt; the test blink is disabled after the answer | P |
| Factory UART output | fixed string on the other console; bench-dependent manual confirmation | P |
| Factory UV test | 1 ms raw `POWER_LOW` polls; debounced low trigger within 1 s, `T_recover` continuous-high recovery within 2 s; bench-dependent operator prompts | P |
| Factory per-fan EN/PWM/FG | up to 10 s at 100%, 5 s at 50%, 1 s stop check | P |
| Factory recorder format | 16 pages, about 5 s | P |
| Factory total | bench-dependent; about 2 min plus the UART and UV steps and operator prompts | P |
| CPU fault reaction | `BKPT` halt with a debugger attached; immediate `SYSRESETREQ` reset otherwise; no task involvement | C |
| Watchdog | Taskless `watchdog` with 8 non-idle worker slots (one per monitored task, no own stack or task); `/32` prescaler and reload `2499`, nominal 2.0 s, actual about 1.33-4.0 s over 20-60 kHz `IRC40K`; 1 s freshness window on paused `SteadyClock`; 500 ms maximum task wait and `HEARTBEAT_INTERVAL`; 322 ms single FMC operation plus 500 ms wait is about 822 ms, roughly 0.5 s margin inside the shortest timeout; recorder feeds after every `flashrom::Writer` operation including retries and failures; one-way PreReboot direct reload ignores slots and latch; debugger halt freezes FWDGT through `DBG_CTL0.FWDGT_HOLD` | C |
| Recorder region | initial estimate: last 16 KB (16 clusters, 64 B blocks, 38 B schema-2 records with 22 B padding and CRC at 60-63); introduced by CMake `configure_file` and derived at compile time, recalculated later from actual flash usage | P |
| Log state | device registration table, 32-bit sequence counter and fixed workspace holding one 512 B message `base::LinearBuffer` allocated once by `log::init()`, 512 B of heap plus under 100 B of static state; rows format directly into registered nonblocking output streams with no row buffer, ring, cache, per-call allocation or per-call stack row buffer; a console log framing view formats one row into the Tty pending line workspace, calls `flush()` once to atomically commit the whole framed row only when the TX ring can hold all 1078 worst-case bytes regardless of an in-flight UART segment, and otherwise calls `discard_line()` to drop the whole row with no partial output or retry; one `debug` decision row per enabled 5 s temperature evaluation and one per fan channel per 100 ms loop decision; volatile; follows the RAM budget | P |
| Error status list | One heap node (type, device, previous, next; 12 B node payload plus the `base` allocator block) per active condition and a 12 B static `base::LinkedList` header (head, tail, count): no static entry array; normal operation bounds active entries to 10, Summary to at most 13 (12 `FactoryTest` + separate `StorageSevere`; 416 B of snapshot rows at 32 B/row), Exit recovery to at most 21 (672 B; 12 `FactoryTest` + `StorageSevere` + 5 fan + 2 sensor + 1 overtemperature, with UV masked), and the absolute maximum to 22 entries (704 B; retained `FactoryTest` coexisting with up to 10 normal entries), with at most 22 list nodes; a non-empty `errors` snapshot allocates one move-only `error_status::ErrorList` row array sized to the active count (32 B per row), held only while the response is formatted; list allocation and release run outside critical sections; volatile; node, header and heap budgets follow the RAM budget | P |
| UART port and Tty buffers | Per live console: `uart::Port` 32 B DMA staging window, `console::Tty` 256 B RX `base::RingBuffer`, provisional 1152 B committed TX `base::RingBuffer` and provisional 1152 B pending whole-line workspace, 2,592 B per console, 5,184 B for both, owned by the constructed `console::Tty` object in its executor static aligned slot, created by its placement-new constructor and released by the owning terminal's explicit destructor once at normal shutdown (static storage itself is not freed); worst framed log row 1078 B fits one workspace/ring; no separate wire line buffer or raw log staging buffer | P |
| LED state | Module-static state per LED (automatic pattern, test flag, blink phase) and the private priority-5 task context; no heap allocation and no timer hardware; the 100 ms task tick owns blink advance; follows the RAM budget | P |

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
| OI-01 | Recorder geometry: cluster/block/record sizes and region | Start from the CMake `configure_file` estimate (1 KB clusters, 64 B blocks, 38 B schema-2 records with 22 B padding and CRC at offsets 60-63, last 16 KB, 240 slots); all cluster count, offsets, slots, alignment and range checks are derived at compile time, and the estimate is recalculated from actual flash usage after the first map | Before first build |
| OI-07 | First-build RPM values | 10/27/35 degC accepted; `nominal_rpm` comes from the fan nameplate; `max_rpm` defaults to `nominal_rpm`; both ranges are 500-20000 RPM | Confirm the nameplate RPM for the build |
| OI-13 | Self-test tolerances and ramp tune | Full-speed RPM must be within 100-20000 inclusive; 90% to <95% early aging, 70% to <90% replace, <70% severe, start only at 100% severe `replace`; 30 s no-stability limit; search start at 5% or `max(5, min_pwm[i] - 10)` using that channel's learned value, bounded to about 95 s from 5% at 1 percentage point per second with a shorter bound to tune; a step reaching 100% without valid FG fails immediately as severe `NoFg` and stops the channel; back-off and runtime FG-adaptive response parameters need bench data | Bench tuning |
| OI-14 | Adaptive loop gains and acceptance | 5 s nominal evaluation while enabled for protection and the velocity-form PID; fixed +/-0.5 degC deadband, ENV aggressiveness before `du_max`, conditional anti-windup and gain adaptation (120 s sign-change window, 300 s steady-error window, gains 0.25x-4x); the steady-state acceptance metric is requirements Section 4.2 | Tune base gains, `du_max`, adaptation response and settling time |
| OI-15 | ENV aggressiveness formula | `clamp(1 + max(0, T_env - target)/10, 1, 2)` | Bench tuning |
| OI-16 | Runtime under-speed window | 2% of `max_rpm` peak-to-peak over 10 s, no fixed timeout; warning <95% of target, severe <70% of target (`Full` uses `nominal_rpm`); with `max_rpm` up to 20000 the absolute window reaches 400 RPM, so a low target may need a tighter or target-relative window; consider a long safety cap if a fan never stabilizes | Bench tuning |
| OI-17 | Watchdog timeout and feed policy | Settled in Section 2.16: taskless `watchdog`, one freshness slot per non-idle worker, 1 s paused-clock window, 500 ms wait cap, feed after every wait and after every `flashrom::Writer` operation, permanent Running latch, one-way PreReboot direct reload ignoring slots and latch, no watchdog log token | Settled; board verification is OI-50 |
| OI-19 | Stack sizes and heap budget | Measure from map, `ram_stack_peak` and stack usage, including the FP lazy-stacking margin for the `temperature` task and both terminal tasks; CMake substitutes the values into the generated linker script | After first build |
| OI-21 | Low-voltage response target | 1 ms from PA15 edge to EN high with the flash idle, and at the end of the running FMC operation (322 ms worst case) during a flash erase or program; a low shorter than 1 ms is rejected and `fan_control::reapply_outputs()` restores the pre-edge logical EN/PWM without UV state, hold, abort or LED changes; confirm the F4 100-counts-per-100-ms sample bound and reference reset across a freeze and confirm that TIMER14 keeps counting while the core is frozen, which the FG discard rule of Section 2.6 requires | Verify on board |
| OI-22 | AFC1524DG current rating | Verify the current rating on the actual fan label/datasheet | Hardware check |
| OI-30 | Cold power-on gate | Settled in Sections 1.7 and 3.1: cold startup uses the calculated charge time `T_charge = 100 ms` [C] (worst-case `R4`/`C4` time constant is 12.1 ms with 10 Ω ±1% and 1000 µF ±20%; 100 ms exceeds eight worst-case time constants, and `C5` 100 µF charges directly after `D3`); undervoltage recovery stays `T_recover = T_charge + 500 ms`, about 600 ms [C] | Settled |
| OI-32 | Factory fan test thresholds and timing | `Tester::test_factory()` runs F1-F5 sequentially under direct test control that bypasses the normal command start-floor clamp and `running_floor` while every upward step still uses the anti-inrush scheduler: starts at `FAN_DEFAULT_START_PWM` (100%) [C] with EN off then EN on, valid FG within 10 s, FG-adaptive scheduler to 100% and stable full RPM, direct 50% and measurable drop, EN off and FG stop within 1 s; no valid FG within 10 s or FG loss during any active phase immediately drives that channel `Off` (EN high, PWM 0), fails the channel and skips its remaining checks while later channels continue; full RPM 100-20000 inclusive and >=70% of build-default `nominal_rpm`; no automatic, recovery or factory learning; bench-tune stability, drop thresholds and timings | Bench tuning |
| OI-34 | Factory prompt, summary and abort behavior | Settled in Sections 2.3.2, 2.15, 2.19, 3.1.1 and 3.6: atomic entry grants the exclusive execute token, revalidates `Run`/`FaultFull`, and sets the factory flag and normal UV mask in one interrupt-masked/scheduler-critical transition, discards a pending unconfirmed PA15 event, and leaves the mask unset on invalid state; control/passive sessions with no cleanup and passive `E_BUSY` for normal commands/`reboot`, control complete `OK` frame then `confirm` prompt; prompt tokens `confirm`, `ready_led`, `fault_led`, `uart0`/`uart1`, `uv_low`, `uv_restore` and bare `yes`/`no`/`abort` with control-only answers and either-terminal `abort`/Ctrl-C through `Sensor`; confirmed decline (`no`/`abort`/Ctrl-C before `yes`) leaves hardware/parameters/defaults/learned/recovery unchanged, preserves staging and all prior entries, cleans up (clear prompt/factory flag, clear UV mask with fresh normal 1 ms PA15 resample, restore sessions/service), posts `FactoryFinished{}` to both terminals, and the control terminal processes it and releases the token guard last; `yes` clears all errors including retained `FactoryTest`; dedicated UV step polls raw `POWER_LOW` for 1 ms-debounced low trigger and `T_recover` continuous-high recovery, fails as `FactoryTest` device `Power`, never enters UV state and changes no hardware/temperature/LED/recorder; `Summary` is non-cancelable (`abort` `FAILED,E_STATE`, Ctrl-C ignored, normal commands/`reboot` `FAILED,E_BUSY` both terminals), control-only, and emits one complete framed second response (`OK` header with original accepted `test factory` echo, column row, 13 fixed rows, blank terminator, per-line CRC, bounded `WriteReady` waits with no drop) before `FactorySummaryDone` advances to `Exit`; failed steps publish at most 12 `FactoryTest` entries by the fixed device mapping plus a separate `StorageSevere` published by `recorder::format()` itself on format failure (13 entries/416 B at Summary; absolute max 22 entries/704 B; Exit recovery max 21 entries/672 B with UV masked); `abort`/Ctrl-C after `yes` through `Sensor` skips summary and enters common exit; Option A suppression applies after `yes` through Summary/abort before recovery, and at `Exit` temperature control and sensors operate normally and may publish entries while the recovery self-test itself updates only fan faults and retained `FactoryTest`/`StorageSevere` are preserved; common exit restores defaults, clears learned floors, re-enables temperature and runs the recovery self-test non-cancelable with terminals and token held until `TestDone`, then cleanup clears prompt/factory flag, clears the UV mask with a fresh 1 ms PA15 resample, restores sessions/service and posts `FactoryFinished{}` to both terminals with the control terminal releasing the token guard last; READY `On` during confirmation/steps/Summary and `Blink` during Exit recovery until `TestDone` then `On`; FAULT follows active entries with failed-format `StorageSevere` solid from Format onward and off after passing recovery with no recovery-time entries; watchdog fed by bounded timed waits | Settled; board verification in OI-42/OI-50 |
| OI-37 | Console protocol schema stability | Settled: protocol version starts at 1; additive changes such as new `status` keys, CSV columns or error codes (including `E_CANCELED`) are accepted within version 1; removing, renaming or redefining a key, column, field meaning or CRC rule requires a version bump | Settled |
| OI-38 | 1-wire bit timing under preemption | TIMER16 1 MHz polling with BASEPRI-raising critical sections of at most 100 us that leave the priority-0 EXTI unmasked; verify every slot constant, the stretched edges and the PA15 latency with a logic analyzer | Bench test |
| OI-39 | Per-fan PWM loop gains and deadband | PI with feedforward; bumpless handoff on starting or leaving `Full`; freeze integrator while an upward staircase step is pending; use applied duty for anti-windup and deadband; hold inside 0.5% of the target or 5 RPM with exit at 1.0% or 10 RPM; whole-percent duty steps; F4 holds with a 30 RPM floor and exits at 60 RPM because its 1 s count window quantizes to 30 RPM; tune gains and oscillation detector | Bench tuning |
| OI-41 | Uptime across an FMC stall | Accepted: the tick count pauses while the core is frozen and resumes at completion, so deadlines expire late, never early; the bench check only confirms the pause equals the measured page erase/program duration across a recorder write | Board test |
| OI-42 | Interrupt table and shared-vector bring-up | Confirm on the first board that the `VTOR` switch reaches the SRAM table, that a dedicated vector and the shared IRQ7 dispatch (PA15 checked first) enter the registered handlers, and that a duplicate registration triggers the fatal trap | Bring-up check |
| OI-43 | Sensor cycle timing and retry behavior | Measure a complete three-device cycle (search, `Convert T`, the 750 ms wait, six scratchpad transactions) and confirm the ~990 ms duration, then exercise the immediate retry, the per-ROM-ID failure counter, a device removed and reinserted and the filter across a failed cycle; verify cancellation/abandonment through `TemperatureReader::cancel()` and `one_wire::Bus::cancel()` and the factory direct one-shot cycle | Bench test |
| OI-44 | Anti-inrush adaptive scheduler and floor defaults | Fixed FG-less default of 1 percentage point per second per fan (10 points in 10 s) and `FAN_DEFAULT_START_PWM` 100% [C]; direct test control bypasses the normal command start-floor clamp and `running_floor` so the normal self-test search starts at 5% or `max(5, min_pwm[i] - 10)` and the factory test starts at 100% while every upward step still uses the anti-inrush scheduler; runtime FG-adaptive adaptation applies to every FG-valid upward path including emergency `Full` on all non-`NoFg` channels and single-channel or all-channel self-test, with no fixed per-mode profile; tune the adaptive response law, its stability/aggressiveness parameters, response thresholds and fallback window; verify the FG-less staircase on every upward path and that a severe `NoFg` channel stays `Off` | Bench tuning |
| OI-46 | Acoustic minimum running speed | `min_speed_percent` defaults to 0 and can only raise the shared lower limit above the learned start floors; where a fan model has audible low-duty noise, choose a nonzero value from a bench duty/noise sweep | Bench tuning |
| OI-48 | Console I/O streams and port handles | Settled in Sections 2.3.1, 2.17 and 4: `console::Tty` owns the port, RX ring, provisional 1152 B committed TX ring, provisional 1152 B pending whole-line workspace, nonblocking `AsyncInputStream`/console `OutputStream` with atomic whole-line `flush()` and `discard_line()`, echo and line CRC state; the executor reserves two static aligned `Tty` slots with no constructed object, the system_task constructs and initializes both by placement new after the startup self-test, both terminal tasks wait for both initializations before release, and each terminal task explicitly destroys its constructed Tty once at normal shutdown; normal output waits for bounded `WriteReady` and never drops a line; only the `log` framing view calls `flush()` once and `discard_line()` when the ring cannot hold the complete framed row, dropping the whole row; `uart::Port` uses move-only `TxSegment` handles and `take_sent()` release credentials | Settled |
| OI-49 | `temperature_control` log token | Settled: six tokens (`executor`, `fan_control`, `sensors`, `temperature_control`, `console`, `recorder`); `temperature_control` logs overheat latch set/clear and one `debug` decision row per enabled 5 s PID evaluation under its own token | Settled |
| OI-50 | Watchdog hardware and reset behavior | Verify on the board that the FWDGT option bytes leave the watchdog in software-start mode so it does not run before `watchdog::start()`; measure the `/32`, reload `2499` timeout over the actual `IRC40K` range and confirm reset cause `watchdog`; confirm `DBG_CTL0.FWDGT_HOLD` freezes FWDGT during a debugger halt; exercise a hung task (reset, fans off, startup gate and self-test rerun), a normal `reboot` reported as `software`, a hang in `main` or a destructor reported as `watchdog`, and a 16-page factory format whose progress feeds prevent a watchdog reset | Bring-up check |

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
| 0.26 | 2026-12-09 | Raise the core clock to 84 MHz, the datasheet maximum, as directed: PLL 8 MHz / 2 x 21; AHB 84 MHz, APB1/APB2 42 MHz; SysTick 84,000 clocks; PWM `ARR = 3359`, FG capture `PSC = 839`; update the DWT time base and the flash wait-state note |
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
| 0.65 | 2026-12-11 | Verify the `uart` section against the user manual and the datasheet: PA9/PA10 and PA2/PA3 are AF1 USART0/USART1 pins on the xB/8/6 parts; the gates are USART0EN (APB2EN bit 14), USART1EN (APB1EN bit 17), `DMAEN` (AHBEN bit 0) and `PAEN` (AHBEN bit 17); `USART0SEL` keeps its reset 00 on APB2; USART0 keeps DMA channels 1/2 while the `SYSCFG_CFG1` remap bits 9/10 stay clear, and USART1 has channels 3/4; the USART0/1 vectors are IRQ 27/28, the DMA channel pairs IRQ 10/11, and `USART_STAT`/`USART_INTC`/`USART_CTL2`/`USART_BAUD` bit layouts match the design; correct the gate name from "DMA0EN" to `DMAEN`, name the AF number, add `UEN` and the `DENT`/`DENR` DMA request enables to the init list, widen the longest line to about 220 B, replace the fault-path second writer with the factory prompt path, add `schedule` to the `uart` dependencies for the enqueue critical section, and update the console task wake sources; record the unassigned factory prompt sender and the line-atomic versus frame-contiguous output as an open point |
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
| 1.07 | 2026-12-16 | Apply the `error_status` interface directives: store active conditions in a singly-linked list of heap nodes, one per condition with `ErrorType`, `ErrorDevice` and a next link and no fixed capacity or occupancy mask, updating a matching logical condition in place, appending a new one at the tail, unlinking on clear and releasing nodes outside the priority-2 `BASEPRI` critical section; rename the missing-tach condition to `FanMissing` (`fan_missing`); scope `ErrorType`, `ErrorDevice`, `ErrorRow` and `ErrorList` inside `namespace error_status` and comment every device enumerator with its meaning and wire token; split `ErrorType` into fixed-severity variants with the fixed type/level/message table, remove `ErrorLevel`, `ErrorEntry` and the public renderer; make `set` return void with allocation exhaustion as a `base` allocator defect; return a move-only `ErrorList` from `snapshot()`, counting and filling under short critical sections, allocating the row array outside them when non-empty and retrying if the list grew; recompute the automatic FAULT state after each `set`/`clear`/`clear_all` (solid for severe, blink for warning only, off otherwise, protection entries ignored; an absent `clear` makes no `led` call) and apply it through the `led` module interface without touching GPIO, leaving pins, pattern task, overrides and tests in `led`; define factory clearing/suppression and undervoltage cleanup; update Sections 1.1, 1.5, 1.6, 1.8, 2.15, 2.18, 4, 5, Appendix A and `docs/requirements.md` FR-004, FR-027, NFR-017 and acceptance tests |
| 1.08 | 2026-12-16 | Add the non-intrusive `base::LinkedList<T>` container as directed: separate heap nodes hold the `T` value and previous/next links, so `T` carries no list fields; the move-only list owns its nodes, exposes `empty`/`size`/`front`/`back` and mutable/const iterators, and provides `push_back`/`push_front`, `erase`, `clear` and moving transfer; `create_node` returns a move-only `NodeHandle`, `attach_back`/`attach_front`/`insert_before` link a detached node, and `detach` unlinks into a `NodeHandle` without freeing, so callers can keep every allocation and release outside a critical section; switch `error_status` to maintain its active conditions in this list while preserving its public interface and ownership rules, with 12 B nodes, a 12 B static list header, detached-node allocation/release outside the critical sections and snapshot sizing from the list count; correct the remaining "successful table change" FAULT text; update Sections 1.1, 1.5, 1.6, 2.18, 4, 5, 6 and `docs/requirements.md` FR-027, NFR-017 and acceptance tests |
| 1.09 | 2026-12-16 | Complete the LED module review and simplify its interface to `led::init`, `led::set(Id, Pattern)`, `led::enable_test(Id)`, `led::disable_test(Id)` and `led::test_enabled(Id)` with `Id` `Ready`/`Fault` and `Pattern` `Off`/`On`/`Blink`; keep module-static state, no heap and a private priority-5 100 ms task with no exposed entry, setters in a short priority-2 `BASEPRI` section writing the latch immediately and `error_status` calling `led::set(Id::Fault, pattern)` in the same section as its list change; run READY blinking from `led::init()` through the startup gate, power-on self-test, undervoltage and recovery self-test until `TestDone` and solid afterward including faults, factory mode and console `test fan`; derive FAULT only from `error_status` active entries (severe solid, warning-only blink, off otherwise, protections ignored); make test mode a per-LED fixed 1 Hz 50% blink enabled by `test led {ready or fault} on` and disabled by `off` returning the latest stored automatic pattern, read live by `status` as `blink`/`auto`; remove `LedTestMode` and the two `SystemStatus` LED fields; make each factory LED test a per-LED 1 Hz blink and prompt; update Sections 1.1, 1.5, 1.6, 1.7, 1.8, 2.3, 2.8, 2.10, 2.11, 2.15, 2.18, 3.1, 3.6, 4, 5 and Appendix A and `docs/requirements.md` FR-003, FR-004, FR-027, FR-037 and acceptance tests |
| 1.10 | 2026-12-16 | Split the former `control` module into `temperature_control` and `controller` as directed: `temperature_control` owns only temperature control (DS18B20 cycles through the taskless `sensors` module, filtered reading consumption, the 30 s adaptive outer loop, thermal and sensor-severe `Full` protection and the `Off`/`Percent`/`Full` requests to `fan_control`) and has no self-test, factory, console, parameter-manager, persistence, status-error or logging logic; it publishes the integer `TemperatureStatus` through a module-private `StatusSource` (`ctrl`/`env` readings, `cycle_count`, `over_temperature` latch and `enabled`) and posts `StatusChanged` after every completed cycle, overheat-latch change and enable/disable change, never calls `controller` and logs nothing; rename its task to `temperature` at priority 6 and add the `controller` task at priority 7 (console 8, idle 9), with `fault` at priority 1 reduced to watchdog check-in collection and FWDGT feed; `controller` owns the system state machine, fault arbitration, self-test and factory sequencing, parameter manager, console and system coordination, `SystemStatus`/`FaultState`/`error_status` publication and watchdog check-ins, consumes `StatusSource`, supplies parameters through `temperature_control::set_parameters` after boot, a successful `update`, factory defaults and a learned-row reload, and starts/restores temperature output with `enable()`; `disable()` clears the overheat latch and output flag first under the command-application priority-2 `BASEPRI` section, calls `fan_control::set_stop()`, is invoked by the recorder task on undervoltage and by the controller on factory entry, and `enable()` always restarts from a fresh `Off` loop without restoring the previous speed; sensor cycles run continuously back to back through self-test, factory and undervoltage with the next cycle started after both `ReadingDone` callbacks; the factory sensor step waits for the next completed `cycle_count`; the temperature task is the only module task besides `console` allowed floating point and `controller` (including both its tasks, parameter manager, self-test, factory and status/error publication) is integer-only; `sensors` logs its own group status transitions and `controller` publishes and logs overtemperature, self-test, factory, parameter and system transitions with no new log token; add `TemperatureReader::valid_count()`/`total_count()` for the integer snapshot; update Sections 1.1, 1.2.1, 1.5, 1.6, 1.7, 1.8, 2.3, 2.4, 2.5, 2.7, 2.8, 2.9, 2.11, 2.13.8, 2.14, 2.15, 2.16, 2.17, 2.18, 3.1, 3.3, 3.4, 3.5, 3.6, 4, 5, 6 and `docs/requirements.md` v0.63 |
| 1.11 | 2026-12-16 | Add the taskless `executor` module inside the `console` task to execute console commands as directed: the console keeps line transport/echo, checksum and lexical parsing, response formatting/framing and its `log` line device, while `executor` owns the global write lock and bounded FIFO, the active command and originating-console record, every command flow (`set`/`reset`/`discard`/`get`/`update`, `test fan`, `test factory`, `test led`, `reboot`, `errors`, `log`, `status`, `version`, `help`, `echo`) and factory prompt-answer validation/routing; `update` and qualifying self-test end use the executor as the sole `recorder::save` caller; controller posts command/self-test/factory progress events to the console task, the executor relays rows/prompts and routes the fixed UART test string to the other console session, and the console task remains the sole UART submitter; `executor` runs integer-only, has no task/stack/heap/new scheduler registration and no log token, and the factory control console is recorded by the executor at `test factory`; add Section 2.19, update Sections 1.1, 1.2.1, 1.3.3, 1.4, 1.5, 1.6, 1.7, 2.3, 2.8.1, 2.8.3, 2.10, 2.13.8, 2.14, 2.15, 2.17, 2.18, 3.1, 3.4, 3.6, 4, 5, 6 and Appendix A, and `docs/requirements.md` v0.64 |
| 1.12 | 2026-12-16 | Move command-line parsing and execution into the `executor` module and give the two consoles two terminal tasks as directed: `executor` now owns `terminal0` and `terminal1` (both priority 8, one per USART), including line assembly, echo, Ctrl-C, CRLF and 96-byte limits, optional checksum validation, lexical parsing, semantic validation, every command and factory prompt answer, output formatting and wire framing (CSV quoting, checksums, help, version, error text, prompt and log rows); `console` degrades to a taskless I/O-only module exposing one endpoint per console over `uart::Port` (byte receive, complete wire-line/raw-echo transmit with ownership/reclaim, per-port line buffer) plus a raw log line device per console that stages a whole row and notifies the owning terminal task, with no task, timer, parsing, formatting, framing or command semantics; the console module needs no thread because each port already has its single consumer/submitter/`TxDone` watcher in its terminal task and the endpoint has no autonomous work, so adding a console task would only duplicate stack and wait context and force TX handoff; per-terminal parser/echo/output/log-handle/endpoint state is owned by its terminal task, while the write lock, bounded FIFO, active command, originating and factory control console, startup enable and event routing are shared module state guarded by short scheduler critical sections and cross-task wakeups; responses, prompts, log streams and factory UART strings are formatted and sent only by the target terminal task through its own console endpoint, and reboot flushes its header in the issuing terminal task before `schedule::reboot()`; startup enables the executor command service on both terminals at step 12 and each terminal task releases its log handle, endpoint and port copies on normal shutdown; the executor output-formatting sources join the `temperature` task on the `F32` whitelist and run in the terminal tasks, while executor parser/command/lock/relay code and the `console` module are integer-only with no FP crossing tasks; update Sections 1.1, 1.2, 1.3.3, 1.4, 1.5, 1.6, 1.7, 2.3, 2.8.1, 2.10, 2.13.8, 2.17, 2.18, 2.19, 3.4, 3.6, 4, 5, 6 and Appendix A, and `docs/requirements.md` v0.65 |
| 1.13 | 2026-12-16 | Complete the `recorder` review: geometry starts from a CMake `configure_file` estimate with all layout-derived constants at compile time and later recalculation from actual flash usage (OI-01); `load()` returns a `base::SharedPtr<const Parameters>` or null with no defaults (each owning module supplies its own), `set` updates the write cache and a fresh immutable read cache, `save` persists the current snapshot with no count or deduplication, success clears the storage fault and failure publishes `StorageWarning`, and only `executor` calls `save`/`format` with console save commands returning success or failure; dual copies with shared read snapshots, first-access lazy load, superblock cache invalidation after block/cluster activation and format, and no allocation inside critical sections; superblock gains a `u8` skip field with unary encoding and a per-cluster bad-skip chain computed by format, bitmap write retry once then whole-cluster skip, every abnormal block skipped and rewritten fresh, recovery fallback rewrite, and format no-good-cluster `StorageSevere`; add a fixed per-`ErrorType` full-speed bit (`error_status::full_speed_enabled`) with storage conditions and `FactoryTest` not forcing Full, `test fan` synthetic `save_failed` row, `update` result mapping without auto-revert, live recorder state with no record count, and factory format invoked through the executor; update Sections 1.1, 1.2, 1.6, 1.7, 1.8, 2.3, 2.7, 2.8, 2.12-2.15, 2.18, 2.19, 3.1, 3.4-3.6, 4, 5, 6 and Appendix A, resolving OI-04 and OI-33 |
| 1.14 | 2026-12-16 | Widen the superblock `skip` field from `u8` to `u16` as directed: offsets 10-11 carry the field with 52 reserved bytes at 12-63, the unary encoding spans 0-16 (`0xFFFF` = 0 through `0x0000` = 16), torn decoding caps at 16, runtime increments and the usable-chain check cover `skip <= 16`, and the whole-word `BPEN` update still touches only the aligned word at offsets 8-11 (bitmap copy B plus `skip`) leaving bytes 12-63 unprogrammed; update Sections 2.13.1, 2.13.4, 2.13.5 and 2.13.9 and `docs/requirements.md` FR-020 and acceptance test |
| 1.15 | 2026-12-16 | Apply the remaining `recorder` review directives: automatic power-on and recovery self-tests update only fan faults and never learned parameters, recorder caches or the persisted record, while only user-initiated console `test fan` rows and `update` change and persist parameters; the read/write caches are the single current recorder image, so the read snapshot is both save candidate and later `load()` value with no separate last-saved copy; `recorder::set` validates the complete `Parameters` against all requirements ranges and cross-field rules including learned fields and treats an invalid set as a caller defect, while `load` and recovery trust decoded fields after layout identifier, magic, schema and CRC checks only; add a compile-time `layout` identifier at superblock offsets 12-13 (reserved 14-63, 50 B) derived from geometry and schema with compile-time cluster bound 2-18, reject mismatched layouts and require at least two good clusters forming a distinct reachable skip chain; add sequence `0x0000` as invalid/reserved and make format invalidate every old superblock sequence to `0x0000` under `BPEN` before erasing, complete that consistency phase and the current FMC operation under undervoltage, and fail severely when no usable layout can be established or a residual valid record remains; define undervoltage blocking at superblock/record consistency so a verified record completes its bitmap and stale-copy consistency writes and returns `Saved`, while consistency-write failure returns `Failed` with `StorageWarning`, a block before record validity returns `BlockedUndervoltage` with unchanged caches and no fault, and recovery stale-copy repair completes but abnormal-block retirement or fallback rewrite stops under undervoltage; update Sections 1.1, 1.2, 1.7, 1.8, 2.3.5, 2.8.1, 2.8.3, 2.13.1-2.13.9, 2.14, 2.15, 2.18, 3.6, 4, 5, Appendix A and `docs/requirements.md` v0.68 |
| 1.16 | 2026-12-17 | Merge `controller` into `executor` as directed: `executor` owns system state and fault arbitration, self-test/factory sequencing, the parameter manager, status/error publication, watchdog check-ins and the console command service, registering four tasks — `fault` priority 1, `system_task` priority 7 and `terminal0`/`terminal1` priority 8; the system/business task is named `system_task` and `controller` is removed from the layers, task table, module map, startup, state machines, interfaces and requirements; terminal tasks submit parameter, self-test, factory and reboot requests to the system_task and handle bounded progress, prompt and format events, while the system_task never formats console output or touches UART; only issuing terminal tasks call `recorder::save`/`format` for `update`, qualifying `test fan` and the factory format request, and format responses, prompts and log rows; the `controller` log token becomes `executor`, which logs its system, parameter, self-test, factory and command-induced transitions; executor `fault`/`system_task` tasks, business flows, parser, command, lock and request/event sources are integer-only, and only terminal-task output formatters are on the `F32` whitelist; update Sections 1.1, 1.2.1, 1.4-1.8, 2.3, 2.7-2.9, 2.13-2.19, 3.1, 3.4, 3.6, 4, 5, 6, Appendix A and `docs/requirements.md` v0.69; the `fault` watchdog task remains registered under `executor`, correcting the initial three-task proposal |
| 1.17 | 2026-12-18 | Apply the `executor` factory/command ownership directive and synchronize stream, Tty and own-fault ownership (design v1.17, requirements v0.70): factory control belongs to the `executor` system_task and every command and prompt answer is executed by the issuing terminal task; `console::Tty` owns one `uart::Port`, RX ring, provisional 1152 B line-buffered TX ring, nonblocking `AsyncInputStream`/console `OutputStream`, echo, line CRC and `WatchHandle`s, while only the owning terminal submits/reclaims port segments and a `log` framing view may write the shared TX ring from a logging caller under short scheduler critical sections; `log` formats rows directly into registered nonblocking output streams and flushes, with no history, row buffer, staging, cache or raw line device, one 512 B message workspace, and a nonbuffering framing view over `tty.output()` for the `log` command; each producer publishes and clears its own `error_status` entry (`sensors` groups, `temperature_control` `Overtemperature`, `fan_control` fan faults, `recorder` storage and `executor` only `Undervoltage`/`FactoryTest`) and the system_task only aggregates `SystemStatus`/`FaultState`, observes status and never proxies another owner's entries; update Sections 1.1, 1.4-1.8, 2.3.1-2.3.7, 2.5, 2.8.1, 2.9, 2.11, 2.14-2.19, 3.4, 3.6, 4, 5, 6 and Appendix A; mark OI-48 settled and add OI-49 for the unresolved `temperature_control` log token |
| 1.18 | 2026-12-20 | Synchronize the settled temperature, fan-safety, undervoltage, parameter, factory and console-log design decisions (design v1.18, requirements v0.71): `temperature_control` exposes only `init`/`set_parameters`/`get_parameters`/`get_status`/`enable`/`disable` with no `StatusSource`, events or callbacks, self-loads its shared parameter fields in `init()`, starts disabled with no cycle, runs a 5 s protection+PID evaluation while enabled with a fixed +/-0.5 degC deadband, velocity-form PID, seeding/anti-windup/aggressiveness/rounding, adaptation windows 120 s/300 s and gains 0.25x-4x, and logs overheat transitions plus one `debug` decision row per enabled evaluation; `enable()` starts a fresh `Off` loop/cycle and selects `Full` fallback until a valid new cycle, while nonblocking `disable()` masks output, clears the latch, cancels/abandons the in-flight cycle through `TemperatureReader::cancel()`/`one_wire::Bus::cancel()`, issues no fan command and freezes the last completed snapshot; `SensorGroupReading`/`TemperatureReader` add `consensus_warning`, and the factory sensor step runs one fresh direct one-shot cycle on both buses with no filter, counters, error, log, snapshot or `cycle_count` side effects; a severe `NoFg` channel is driven `Off` and kept stopped while all non-`NoFg` channels are forced `Full`; the recorder rejects sub-1 ms PA15 glitches and calls `fan_control::reapply_outputs()`, while confirmed undervoltage holds the fans, aborts normal work, disables temperature, publishes `Undervoltage`, stops new flash writes and recovers by releasing the hold, enabling temperature first and rerunning automatic self-test without restoring prior state; factory mode ignores undervoltage completely and suppresses normal error production naturally with only failed format `StorageSevere` and summary/abort `FactoryTest` entries; one complete shared `Parameters` record is owned by the recorder with module self-loading, terminal-only `set_parameters()`, module-owned learned self-test record RMW and terminal temperature refresh; `log` has six tokens including `temperature_control`, logs fan 100 ms and temperature 5 s decision rows, and drops a console log row whole only when the TX ring cannot hold the complete framed row regardless of an in-flight UART segment; update Sections 1.1, 1.5, 1.6, 1.7, 1.8, 2.3.1, 2.3.4, 2.3.7, 2.4.2, 2.5, 2.7, 2.8, 2.9, 2.10, 2.11, 2.13.8, 2.13.9, 2.14, 2.15, 2.16, 2.17, 2.18, 2.19, 3.1-3.6, 4, 5, 6 and Appendix A; mark OI-49 settled and update OI-14, OI-21, OI-43, OI-44 and OI-48 |
| 1.19 | 2026-12-21 | Synchronize the settled taskless `watchdog` design (design v1.19, requirements v0.72): remove the executor `fault` task and all per-task watchdog check-in language, leaving `executor` with three tasks (`system_task` priority 7, `terminal0`/`terminal1` priority 8); add the taskless `watchdog` service with `init`, `start`, `feed`, `prereboot` and `HEARTBEAT_INTERVAL` 500 ms, one freshness slot per non-idle worker, `init` programming FWDGT `/32` and reload `2499` unstarted, `start` stamping all slots and writing `0xCCCC` then `0xAAAA` with interrupts masked immediately before `start_tasks()`, 2.0 s nominal timeout (about 1.33-4.0 s over `IRC40K`), 1 s freshness window on paused `SteadyClock`, priority-2 `BASEPRI` slot check/latch/reload, permanent Running failure latch, 500 ms timed waits with feed on return, progress feed after every `flashrom::Writer` erase/write including retries and failures (recorder only; `flashrom` never feeds), one-page-at-a-time format feeding, direct PreReboot reload ignoring slots and latch, final normal feeds per task, idle masked return then prereboot, destructors, final feed and `platform::reboot()`, `FWDGT_HOLD` debug freeze, reset-cause decoding and no watchdog log token; update Sections 1.1, 1.2.1, 1.3, 1.4, 1.4.1, 1.5, 1.6, 1.7, 2.12.4, 2.12.6, 2.13.5, 2.13.6, 2.13.9, 2.15, 2.16, 2.17, 2.19, 3.1, 4, 5, 6 and `docs/requirements.md` v0.72; update OI-17, OI-34 and OI-47 and add OI-50 |
| 1.20 | 2026-12-21 | Synchronize the settled console, factory, executor and parameter design (design v1.20, requirements v0.73): replace the executor global write lock with command classes (`Read`, `Set`, `Update`, `Test`, `Reboot` and local `echo`), mutual non-exclusion of Reads and Read/Set compatibility, exclusive Update/Test/Reboot, a system_task FIFO of at most two waiting commands (one per terminal), same-terminal `E_BUSY` with only Ctrl-C accepted, Ctrl-C withdrawal of queued commands and waiting exclusive commands blocking later arrivals; define concrete per-terminal `TerminalShared` slots, `Request`/`Message` variants, nullary `SystemTaskPort`/`TerminalPort` `Work` ports and fixed-slot backpressure with no coalescing loss; make output line-atomic not frame-contiguous, remove MCU line editing/backspace/history, cap input at 96 bytes with discard-to-terminator `E_SYNTAX` and first-96-byte header echo, escape control bytes in Tty local echo and return `discard` no-staged as a full `OK` with a `message` row; split persisted `Parameters` into seven user fields plus runtime-only per-fan learned floors, make `recorder` record 38 B schema 2 (22 B 0xFF padding, CRC at 60-63) persisting and validating only the seven user fields with zero/false tail and empty-load no-default behavior, update `update` prepare/commit to preserve runtime learned floors on save and retain runtime/staged/candidate on failure, and make console `test fan` rows update runtime learned floors only with no save/threshold/`save_failed` row, `TestDone` blank release and cancel rows only for in-progress fans; settle `Tester` factory API with `FactoryFanOutcome`, `FactoryFanTestedCallback`, `FactoryFanTested`, `FactoryTestDone`, `test_factory()` outcome sequence and no learn/fault/recorder effect; settle `test factory` lifecycle with immediate takeover from `Run`/`FaultFull`, passive cleanup and `passive_ready`, control complete `OK` frame and prompts, bare whole-line `yes`/`no`/`abort`/Ctrl-C handling, confirm decline restoring prior state with no hardware/default/recovery/fault, format/LED/UART/fan/direct-sensor steps, failed entries retained until next factory entry/reset, common exit restoring defaults plus learned reset, applying both layers, re-enabling temperature and triggering recovery self-test with terminals held until `TestDone` and `FactoryFinished`, no factory fields in `status` and no polling, and complete undervoltage ignore through recovery; move log startup to framed `OK` header then framed column-name row then live rows with Ctrl-C blank termination, independent terminals and factory closure; make `reboot` exclusive with complete frame plus blank line and `tx_idle()` before `schedule::reboot()` and unavailable during factory/recovery; update Sections 1.3, 2.3.1-2.3.7, 2.7.1, 2.8, 2.9, 2.10, 2.11, 2.13, 2.14, 2.15, 2.16.4, 2.17, 2.18, 2.19, 3.1, 3.4-3.6, 4, 5, 6 and Appendix A; resolve OI-45 and OI-47 and update OI-01, OI-32 and OI-34 |
| 1.21 | 2026-12-26 | Apply the owner's command-token, factory, reboot and undervoltage directives (design v1.21, requirements v0.74): replace the executor FIFO/waiting-slot model with a lock-like blocking execute token (`acquire_execute_token(CommandClass)`) held in system_task shared state, returning a move-only RAII token guard on success whose destructor releases the token and an empty guard on failure, with no waiting list, queue order or reservation; when any command acquires the token every other thread still blocked in acquisition fails it without executing and replies `FAILED,E_CANCELED`, except reboot shutdown where its wait ends without a response; terminal wait state is local, the same terminal rejects further input `E_BUSY` except Ctrl-C, its own Ctrl-C withdraws its wait with the same `FAILED,E_CANCELED` reply or cancels its own active test/log, add the stable `E_CANCELED` code distinguishing token-wait cancellation from terminal-occupancy `E_BUSY`, token release posts work and bounded timed waits feed the watchdog; `echo` stays local and factory `abort`/Ctrl-C from either console is the sole cross-terminal cancellation; `test factory` waits for the exclusive token and revalidates `Run`/`FaultFull`, with no bypass, passive cleanup, cancellation list or `passive_ready` handshake, passive rejects normal commands and `reboot` `E_BUSY` while accepting only `abort`/Ctrl-C, any other command blocked in token acquisition when factory acquires the token fails acquisition and replies `FAILED,E_CANCELED` without executing; normal commands and `reboot` during factory incl. recovery use `E_BUSY`, with `E_STATE` only for available-service state mismatch; `reboot` waits for the token, then any other thread blocked in token acquisition fails it and ends unexecuted without a response, stops accepting on both terminals, sends the complete `OK` frame, flushes both terminal outputs to wire idle through `tx_idle()`, and calls `schedule::reboot()` directly with no `RebootRequest`; factory `yes` clears staged values and all `error_status` entries including retained `FactoryTest`, while confirmation decline preserves staged values and every existing error entry, clears the UV mask and resamples PA15; remove the dead factory query-view build-defaults clause; failed `FactoryTest` entries stay retained until the next confirmed factory run (`yes`) clears all entries or reset; mask undervoltage processing completely from factory token acquisition through recovery, with PA15 lows during factory treated as manual bench adjustment, clearing the mask with a normal 1 ms debounce resample on confirmed decline or at `FactoryFinished`, and align every live UV-mask, error-clearing, log, `test fan`, `test led`, factory, executor, requirement and acceptance text with these rules |
| 1.22 | 2026-12-26 | Apply the owner's parameter staging, whole-line output, no-FG, validation, error-mapping and version/help directives (design v1.22, requirements v0.75): replace the recorder write cache/candidate state and system_task parameter manager with one executor-owned always-populated seven-field staging table seeded at startup step 12 from active module values with no flash access, direct active reads from owning modules and staged reads from the staging table, staging-only `set`/`reset`/`discard`, `reset` writing build defaults and `discard` always copying active values with header-only `OK` and no no-staged message; `update` validates the whole table, builds `Parameters next` preserving the learned tail, calls `fan_control::set_parameters(next)`, `temperature_control::set_parameters(next)` and `recorder::update(next)` once in order with no equality skip, no rollback on failure/undervoltage block and unchanged staging; simplify the recorder API to `UpdateResult`/`update`/one immutable read snapshot with no `set`/`save`/write cache/candidate, validated seven user fields with invalid caller defect, commit readback/bitmap consistency and `Updated` even if undervoltage became active during commit, `Failed` publishing `StorageWarning` and leaving prior snapshot/caches; give Tty a committed TX ring plus separate pending whole-line workspace (provisional 1152 B each, 2,592 B per console/5,184 B total) with atomic `flush()` and `discard_line()`, normal output never dropped through bounded `WriteReady` waits and only the active `log` view dropping one whole row via one-shot flush/discard; enforce no-FG immediate channel `Off` on missing/lost FG across normal control, self-test and factory with skip of remaining checks, committed severe `NoFg` not cancel-convertible or redriven and remaining channels `Full`, recovery only by completed test or restart, and learning only on qualifying completed console rows; define unsigned/optional-decimal numeric syntax with exact 1/16 degC half-away rounding, absolute set ranges, update cross-field gaps, uniform `E_SYNTAX`/`E_ARGUMENT`/`E_RANGE` mapping, log missing-level `E_SYNTAX`/invalid-level `E_ARGUMENT`, `get` no-arg `E_SYNTAX`, and ignored Ctrl-C on non-cancelable commands; define `version` static CMake fields, `help` order/topics/blank-line and human-readable contracts, and settle OI-37 with additive protocol v1 changes; update Sections 1.6, 1.7, 2.3, 2.7-2.9, 2.13-2.15, 2.17, 2.19, 3.1, 3.4, 4, 5, Appendix A and `docs/requirements.md` v0.75 |
| 1.23 | 2026-12-26 | Add the interactive factory undervoltage test and keep the normal PA15 undervoltage supervisor completely masked throughout factory execution: add `FactoryStep::Uv` between `Uart` and `Fan` and prompt tokens `uv_low`/`uv_restore` (`FactoryPrompt::UvLow`/`UvRestore`); the system_task reads raw `POWER_LOW` through `gpio::read_pin()` in 1 ms timed polls, checks a 1 ms-debounced low trigger within 1 s after `uv_low` `yes`, always sends `uv_restore` to have the supply restored after `uv_low` `yes`, and checks continuous-high recovery for `T_recover` within 2 s; `no` or a failed check records one failed UV step with `FactoryTest` device `Power` while remaining hardware steps continue; the UV step never unmasks the ISR/recorder supervisor, never enters UV state, cuts fans, changes LEDs/temperature/recorder/system state or publishes `Undervoltage`/`BlockedUndervoltage`, and a low outside the UV step remains manual bench adjustment; add `gpio` to the executor module-map dependencies, update the factory prompt table, flow, state tables, resource bounds (12 factory-failure entries, 384 B), OI-34 and Appendix A, and synchronize `docs/requirements.md` v0.76 |
| 1.24 | 2026-12-27 | Apply the owner's 100% default floor, post-self-test console activation, framed factory summary, calculated cold gate and consolidated state matrix (design v1.24, requirements v0.77): set `FAN_DEFAULT_START_PWM` and the factory test starting floor to 100% [C] and let direct test control bypass the normal command start-floor clamp and `running_floor` for the normal 5% self-test search and factory 100% start while every upward test step keeps the anti-inrush scheduler; only console `test fan` qualifying rows still learn runtime-only floors, and automatic, recovery and factory tests never learn; order startup as all module `init()` (build defaults, zero/false runtime tail, no flash, no dynamic-global dependency) then `.init_array` constructors then watchdog start and worker starts then idle, with system_task initial startup calling `fan_control::load_parameters()`/`temperature_control::load_parameters()` (recorder lazy scan under the armed watchdog, empty storage keeps defaults with no seeding or boot write), running the automatic power-on self-test with no console service, constructing and initializing both `console::Tty` objects from parked terminal watchers (each constructor creates and enables its port), then releasing both terminal tasks, which discard buffered pre-release input and accept commands only after release; emit a control-only complete framed second response at factory `Summary` before `Exit` (`OK` header echoing the exact accepted `test factory` line, `item,result,detail,full_rpm,half_rpm` column row, 13 fixed rows, blank terminator, per-line CRC, normal no-drop whole-line output with bounded waits and watchdog feeds), with a fixed summary snapshot and `FactorySummary`/`FactorySummaryDone` acknowledgement handshake, a maximum of 12 mapped `FactoryTest` entries plus separate `StorageSevere` on format failure, non-cancelable `Summary` and recovery (`abort` `FAILED,E_STATE`, Ctrl-C ignored, normal commands/`reboot` `FAILED,E_BUSY`), and no summary on confirm decline or early abort; set the cold power-on gate to the calculated `T_charge = 100 ms` [C] and keep recovery `T_recover = T_charge + 500 ms` about 600 ms [C]; add the consolidated Section 3.1.1 state-availability matrix and synchronize Sections 1.1, 1.2, 1.5-1.8, 2.3, 2.7-2.9, 2.13.8, 2.14, 2.15, 2.18, 2.19, 3.1, 3.4, 3.6, 4, 5, 6 and Appendix A, and `docs/requirements.md` v0.77 |
| 1.25 | 2026-12-27 | Apply the factory, error-status and console-lifetime review (design v1.25, requirements v0.78): make factory entry one atomic interrupt-masked/scheduler-critical transition granting the exclusive token, revalidating `Run`/`FaultFull`, and setting the factory flag and normal UV mask while discarding a pending unconfirmed PA15 event, with invalid state releasing the token with mask clear; define Option A suppression after `yes` through `Summary`/abort before recovery and re-enable temperature/sensors at `Exit` so they may publish `SensorWarning`/`SensorSevere`/`Overtemperature` during recovery while the recovery self-test itself updates only fan faults and retained `FactoryTest`/`StorageSevere` are preserved; split confirmed decline (`no`/`abort`/Ctrl-C before `yes`) from abort after `yes`, with cleanup clearing prompt/factory flag, clearing UV mask with a fresh normal 1 ms PA15 resample, restoring sessions/service, posting `FactoryFinished{}` to both terminals and releasing the token guard last; generalize `FactoryFinished{}` as completion for recovery `TestDone`, confirmed decline and pre-change abort; make `recorder::format()` itself publish `StorageSevere` before returning `Failed` while the control terminal returns only `FactoryFormatResult`; set READY `On` during factory confirmation/steps/`Summary`, `Blink` during `Exit` recovery until `TestDone` then `On`, and qualify FAULT off with failed-format `StorageSevere` from Format onward and recovery-time entries; set error bounds to 10 normal, 13 (416 B) at Summary, 21 (672 B) during Exit recovery and 22 absolute (704 B) with at most 22 list nodes; reserve two executor module-static aligned slots for `console::Tty`, construct both by placement new from `system_task` after startup self-test using parked terminal watchers, have both terminal tasks wait until both are initialized before release, have each terminal task explicitly destroy its constructed Tty once at normal shutdown, and never destroy an unconstructed slot; rename `coordinator` to `system_task` throughout; synchronize Sections 1.4, 1.5, 1.6, 1.7, 1.8, 2.3.1, 2.3.4, 2.3.6, 2.8.1, 2.11, 2.13.9, 2.15, 2.18, 2.19, 3.1, 3.1.1, 3.5, 3.6, 4, 5, 6, Appendix A and `docs/requirements.md` v0.78 |
| 1.26 | 2026-12-28 | Add the base flag-set and byte-order facilities and migrate existing flags (design v1.26, requirements v0.79): add `base::misc::Flags<Enum>`, `DECLARE_FLAGS(Enum)` with an ADL marker and `Enums` alias, `IsFlagType`, public `Underlying` and `UnderlyingType` support, constexpr construction/conversion/assignment, `mask`/`to_integer`/`from_integer`/`test`/`set`/`clear` operations and `IsFlagType`-constrained global bitwise operators with no per-enum `using` declarations; require layout to match the flag enum and underlying integer; add `base::bits` constexpr `to_little_endian`, `to_big_endian`, `from_little_endian` and `from_big_endian` for 1/2/4/8-byte non-bool integrals and keep native and explicit target byte order separate; require every multi-byte persisted, protocol, flash-word and register value to use the matching helper at exact width, and every multi-byte flag enumerator to wrap its mask in one same target-order helper at the enum's exact underlying width while `Flags` never reconverts; migrate `flashrom::Status` to `StatusFlag`/`StatusFlags` and `SensorGroupReading` booleans to `PublicationFlag`/`PublicationFlags`; specify little-endian DS18B20 scratchpad decoding, flashrom span/word byte order, recorder record/block/superblock field encoding and CRC storage, and skip-word construction; update Sections 1.2.2, 2.5, 2.12, 2.13, 3.4, 4 and `docs/requirements.md` FR-005/006/020, NFR-018, Section 5.1 and acceptance |
| 1.27 | 2026-12-28 | Accept enumerations in `base::bits::EndianValue` (design v1.27, requirements v0.80): accept non-bool enumerations whose underlying type is a non-bool 1/2/4/8-byte integral, preserve the enumeration type through `to_little_endian`, `to_big_endian`, `from_little_endian` and `from_big_endian`, byte-swap at the same width through the object representation, and keep rejecting `bool` and bool-underlying enumerations; update Sections 1.2.2 and 4, `docs/requirements.md` NFR-018 and compile-time byte-order acceptance |
| 1.28 | 2026-12-28 | Extend `base::bits::EndianValue` to `base::misc::Flags` sets through the `base::traits::UnderlyingType` specialization (design v1.28, requirements v0.81): accept trivially copyable enumerations and flag sets with a same-size non-bool 1/2/4/8-byte underlying integer, preserve the source type through all four byte-order helpers, reject bool-underlying flag sets, and use the generic `byte_swap` object-representation path; update Sections 1.2.2 and 4, `docs/requirements.md` NFR-018 and compile-time byte-order acceptance |
| 1.29 | 2026-12-29 | Make the `base` heap arena initialization lazy: the first `base::memory::allocate()` call initializes the linker-defined SRAM arena through `ta_init()`, `main` has no heap initialization step, and `used_bytes()` returns zero while `total_bytes()` reports the configured arena size before that first allocation; update Sections 1.2, 1.3.3 and 1.7 |
| 1.30 | 2026-12-29 | Correct the clock and GPIO/startup ownership documentation and add the GPIO port-clock helper: record the live 84 MHz plan as HXTAL 8 MHz / 2 x 21, AHB 84 MHz and APB1/APB2 42 MHz (including USART0 on APB2 at 42 MHz), state the safe switch order (AHB/APB prescalers written while the core still runs from reset IRC8M, PLL programmed/enabled and locked, then the core switched to PLL and the switch awaited), and correct the USART0/1 interrupts to IRQ 27/28 (vectors 43/44) and DMA channel pairs IRQ 10/11; add `gpio::enable_port_clock(GPIOPin)` and require each module to enable the port clock and open its own pins while `gpio` owns no pin; move `flashrom::init` and `recorder::init` before the startup gate and give `recorder::init()` ownership of PA15 (GPIOA port clock, floating input, both-edge EXTI, `platform::Irq::Exti15` handler, cache reset and task registration without flash); update Sections 1.4, 1.6, 1.7, 2.1, 2.2, 2.3.1, 2.11, 2.13.8, 3.1 and 4 and correct the historical 0.26 clock and 0.65 IRQ entries |
| 1.31 | 2026-12-30 | Record the settled `base` implementation interface (design v1.31): `Result<T, E>` exposes only the default, copy and move constructors, copy and move assignment and destructor, with payload construction through static `make_success()` and `make_error()` factories that copy or move an object payload, const and non-const reference accessors, a default constructor only for a non-reference default-constructible `T`, traps on reading the missing alternative, and lvalue-reference payloads stored as pointers in the storage union while rvalue-reference payloads are rejected; add `EnableSharedFromThis<T>` with `make_shared` binding its internal weak reference after construction, `shared_from_this()` trapping without an owner and `weak_from_this()` returning an observer, with base copies unbound and assignment preserving the own binding; cache the watcher lock port on `IWatchedImpl` and update it under the watcher lock so `post_event` never dereferences an unguarded node before taking the lock; add `IsLValueReference` and the `base` freestanding C runtime helpers (`memset`, `memcpy`, `memmove`, `memcmp`, `__cxa_pure_virtual`) with loop-distribution prevention; update Sections 1.2, 1.6 and 4 |
| 1.32 | 2026-12-30 | Extract the lock primitives into `base::sync`: add `SpinLock`/`SpinLockGuard` (saving `PRIMASK` and masking configurable interrupts through `cpsid i`) and move the priority-2 `BASEPRI` critical section from `schedule` into `base::sync::CriticalSection`; the allocator and watcher take module-private spinlocks instead of local or scheduler-supplied locks, `WaitPort` keeps only time, parking and wakeup, and `IWatchedImpl` drops its cached port; update Sections 1.1, 1.3, 1.3.1, 1.3.2, 1.6, 1.7 and 4 |
| 1.33 | 2026-12-30 | Redesign the `base` result and add the optional (design v1.33): move `Result` to `base::misc` as a tri-state outcome with `ResultStatus` (`NoValue`, `Success`, `Failure`), `status()`, an explicit `operator bool` true only for `Success`, and no `has_value`/`is_*`, `map`/`unwrap` or `ok`/`err`; add `void` payloads and store lvalue and rvalue reference payloads as pointers when the template parameter is a reference; destroy old payloads and rebuild with copy or move construction on assignment, with self-assignment guards and move leaving the source active; trap on wrong-branch accessors; add `base::misc::Optional<T>` with `nullopt`, `in_place`, value/copy/move constructors, destroy-and-reconstruct assignment, `emplace`, `reset`, `has_value`, explicit `operator bool`, `value`, `value_or`, `operator*` and `operator->`; update the `flashrom` reader return type and Sections 1.6 and 4 |
| 1.34 | 2026-12-30 | Add `base::diagnostics::abort()` as the single fatal caller-defect helper (design v1.34): a `[[noreturn]] [[gnu::always_inline]] constexpr` wrapper over `__builtin_trap()` that emits `udf #255` at the call site on the target and raises `SIGILL` on the host, preserving the recorded stacked PC at the caller's check; the undefined-instruction fault enters the existing platform fault handler, which stops at `BKPT #0` when `DHCSR.C_DEBUGEN` reports an attached debugger and otherwise restores the safe pin states, records the retained fault marker and requests `SYSRESETREQ` so the next boot reports `ResetCause::Fault`, while `base` keeps no platform dependency; replace every direct `__builtin_trap()` in `base` and `platform` with it and update Sections 1.4.1, 1.6 and 4 |

---

## Appendix A. Console command reference

Sections 2.3, 2.19 and the module sections they reference are the normative
definition. The executor parses every line, executes each command and frames
every response in the issuing terminal task; the console I/O module only moves
the bytes. The table lists the fifteen commands, their
usage and the success body shape; the fenced blocks after it are complete
framed exchanges. Every response uses CRLF and a terminating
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
| `discard` | `discard {NAME\|all}` | Header only; copies active value or values back into staging with no message row |
| `reset` | `reset {all\|NAME}` | Header only |
| `update` | `update` | Header only |
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | `fan,result,detail,rpm,start_pwm` column-name row, then one row per completed fan and the terminating blank line after `TestDone`; only qualifying completed rows update runtime learned floors, with no recorder write or save step |
| `test factory` | `test factory` | Initial complete `OK` frame, plain-text prompts on the control console, then one complete framed summary response on the control console only at `Summary` before `Exit`; atomically acquires the exclusive execute token, revalidates `Run`/`FaultFull`, and sets the factory flag and normal UV mask; no `status` polling; both terminals and the token stay held until cleanup posts `FactoryFinished{}` after recovery self-test `TestDone` or after a confirmed decline/pre-change abort, with the control terminal releasing the token last |
| `test led` | `test led {ready\|fault} {on\|off}` | Header only |
| `reboot` | `reboot` | Header only; waits for the exclusive execute token; the complete `OK` frame including the blank line is sent, both terminals stop accepting and both output streams flush to wire idle before fans turn off, pins reset and the MCU restarts |
| `version` | `version` | `key,value` column-name row and the `fw_version`, `build_date`, `build_id`, `protocol` rows |
| `status` | `status` | `key,value` column-name row and every key in Section 2.3.7 |
| `errors` | `errors` | `type,level,device,message` column-name row and one row per active condition; only the column-name row when none is active |
| `log` | `log {error\|warning\|info\|debug}` | Framed `OK` header, then `time_ms,level,module,message` column-name row, then rows received live at or above the level while the stream is active; no replay; Ctrl-C sends the terminating blank line |
| `help` | `help [COMMAND]` | Plain text, one `<text>#<CRC32>` line per entry, no column-name row |
| `echo` | `echo {on\|off}` | Header only; per console and not persisted |

The `log` body is a live stream: the framed `OK` header and framed
column-name row are sent first, then rows arrive only while the subscription is
active, no past entries are replayed, and the executor registers a framing
view over the issuing console's Tty output stream that formats each row into
the Tty pending line workspace, appends the line checksum and CRLF, and calls
`flush()` once. The Tty atomically commits the complete framed row to its TX
ring only when the ring can hold all bytes, independent of an in-flight UART
segment; when it cannot, the view calls `discard_line()` and the whole row is
dropped with no partial output, queue or retry. Normal output outside the live
log is never dropped: the terminal task retries `flush()` with bounded
`WriteReady` waits and feeds the watchdog until the whole line commits. The
two terminals can hold independent log streams; any command exclusive with an
active log blocks in token acquisition until the log ends. Ctrl-C ends the
stream with the terminating blank line; `test factory` also waits for the
exclusive token and never closes a passive terminal's log. The six module tokens are
`executor`, `fan_control`, `sensors`, `temperature_control`, `console` and
`recorder`.

`set` accepts the seven user parameters `name`, `nominal_rpm`, `max_rpm`,
`min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`; `get` also
accepts `fan1_min_pwm` to `fan5_min_pwm`, `fan1_min_pwm_learned` to
`fan5_min_pwm_learned`, `ctrl_temp`, `env_temp`, `fan1_rpm` to `fan5_rpm` and
`all`; `reset` and `discard` accept `all` or one user parameter and reject
every read-only name. `set`, `reset` and `discard` edit the executor's shared
seven-field staging table only; active values always come from the owning
modules and staged values from the staging table. Numbers are unsigned decimal
digits (temperatures may have a leading `-` and an optional decimal fraction;
the exact value is rounded half away from zero to 1/16 degC before range
checking); malformed or overflowing numbers are `E_ARGUMENT`, representable
out-of-range values are `E_RANGE`. Section 2.3.4 has the full matrix and
Section 2.3.3 the syntax and error mapping.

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

`update` validates the whole staging table, builds a complete `Parameters`
from the fan layer preserving the runtime learned tail, overwrites the seven
user fields from staging, calls both module setters and then
`recorder::update()` once, and returns `OK` with no body. There is no equality
check, no no-change skip and no clearing or changing of the staging table;
even identical values are applied and written as one fresh record. A storage
failure returns `FAILED` with `E_STORAGE` and publishes `StorageWarning`; an
undervoltage block returns `FAILED` with `E_STATE`; neither rolls back the
module setters or reverts the recorder read snapshot, and the staging table
stays as it was for retry. `discard all` and `discard NAME` always copy the
active module value or values back into staging and return a header-only `OK`;
there is no no-staged message row. `test fan`, `test factory` and
`test led` are exclusive commands; a same-terminal request while a command is
active or waiting for the execute token returns `E_BUSY`. A command that waits
for the execute token either acquires it and executes or fails acquisition
when another command acquires the token first, in which case it does not
execute and returns `FAILED,E_CANCELED`; a successful acquisition holds a
move-only RAII token guard whose destructor releases the token. `test factory`, `test fan` and `test led` return `E_BUSY` during factory execution
including `Summary` and the recovery self-test, and `E_STATE` during
undervoltage or a UV-recovery self-test; they are available only in `Run` or
`FaultFull` subject to token admission, and before console release startup
input is discarded without a response (Section 3.1.1). `status` is a
normal-state `Read` command and has no factory step, prompt or result fields;
no host polling drives the factory test. `errors` is a `Read` snapshot of
current conditions; failed factory entries stay retained until the next
confirmed factory run (`yes`) clears all entries or reset. `reboot` waits for
the exclusive execute token, a fresh request is rejected `E_BUSY` while
factory execution including `Summary` and recovery is active, and once the token is held there is
no cancel or bypass path; it stops command acceptance on both terminals, any
other blocked token acquisition fails and ends unexecuted without a response,
flushes both terminal outputs to wire idle and calls `schedule::reboot()`;
staged values are discarded on reboot.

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

OK,USART0,test led fault on#FB7F1583
<empty line>
```

The `test factory` initial `OK` frame, the intermediate plain-text prompts
(omitted above after `confirm`) and the final summary frame share one control
session; the summary is a second complete framed response emitted once on the
control console only at `Summary` before `Exit`. Its header echoes the exact
accepted `test factory` line with any optional checksum suffix removed and
stays `OK` even when `overall` is `fail`:

```text
OK,USART0,test factory#F96E7158
item,result,detail,full_rpm,half_rpm#941C1C94
overall,pass,ok,0,0#DBD1E78A
format,pass,ok,0,0#4E55C213
ready_led,pass,ok,0,0#A33707F0
fault_led,pass,ok,0,0#4B02C108
uart,pass,ok,0,0#3BFA1E23
uv,pass,ok,0,0#5D91C33E
fan1,pass,ok,7700,3850#F7C78756
fan2,pass,ok,7650,3820#8542B801
fan3,pass,ok,7750,3880#64E5D04D
fan4,pass,ok,7690,3840#89647EE0
fan5,pass,ok,7720,3860#A21DC85E
sensor_ctrl,pass,ok,0,0#48E1D028
sensor_env,pass,ok,0,0#4A8F4FCE
<empty line>
```

The summary row order is fixed: `overall`, `format`, `ready_led`,
`fault_led`, `uart`, `uv`, `fan1` to `fan5`, `sensor_ctrl`, `sensor_env`.
Every row has result `pass` or `fail`; `detail` is `ok` or `failed` for
`overall` and the non-fan rows, and one of `ok`, `no_fg`, `out_of_range`,
`under_speed`, `unstable`, `no_drop` or `still_running` for a fan row
(`canceled` never appears because an abort skips the summary). `overall`
passes only when all 12 step rows pass. `full_rpm` and `half_rpm` are plain
unsigned decimal RPM integers measured in the factory fan step, or 0 when
unmeasured and on `overall` and every non-fan row. Normal output waits for
bounded `WriteReady` and feeds the watchdog until every line including the
blank terminator commits; no summary line is dropped and no extra error entry
is produced.

A test row's `detail` is `ok`, `early_aging`, `replace`, `no_fg`, `unstable`,
`out_of_range`, `undervoltage` or `canceled`. A canceled or aborted test keeps
completed rows committed and emits a canceled row only for the fan in progress,
with no rows for untested fans. Only qualifying completed console test rows (valid FG, a stable
start below 100% and full RPM within 100-20000) update that channel's runtime
`min_pwm` and `min_pwm_learned` in `fan_control` and refresh the runtime
parameter copies, including `temperature_control::set_parameters`; failed
rows, start only at 100%, unstable, no-FG and out-of-range rows leave learned
values unchanged. A missing or lost FG drives the channel `Off` immediately
to avoid a locked rotor; a committed severe `NoFg` stays stopped and cannot be
changed to `canceled` by a later cancel. No row writes the recorder. `test
fan` has no save step, no persistence threshold and no `save_failed` row. When the system_task posts `TestDone`, the
issuing terminal appends the terminating blank line and releases the command;
the runtime learned values stay in effect without automatic revert and are lost
on reboot or factory exit. Automatic power-on, recovery and factory self-tests update
only fault results and never learned floors or the recorder; factory fan rows
never learn floors.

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
early_aging,warning,fan2,below 95% of nominal speed#D3D775DC
<empty line>

OK,USART0,log info#2501D020
time_ms,level,module,message#F2FACF2E
12500,warning,fan_control,fan3 FG lost#F5D4765E
43020,info,executor,all fans passed#BFBD2C4D
<empty line>

OK,USART0,help#FADBA6DF
set NAME VALUE - stage one parameter value#BFB0CA57
get {NAME...|all} - print parameters#39A7494C
<empty line>

OK,USART0,echo off#48191916
<empty line>
```

`version` fields are static CMake `configure_file` strings containing no comma
or newline: `fw_version` is the semantic firmware version, `build_date` is
`YYYY-MM-DD`, `build_id` is a short Git identifier or `dev`, and `protocol` is
`1`. `help` lists entries in the same order as the Appendix A table, uses the
full two-word command names, has no blank body lines (the blank line is only
the terminator), rejects unknown topics such as `help test` with
`E_UNKNOWN_COMMAND`, and rejects extra arguments with `E_SYNTAX`; its text is
human-readable, not a host contract. Protocol version 1 accepts additive
changes such as new `status` keys, CSV columns or error codes (including
`E_CANCELED`); removing, renaming or redefining a key, column, field meaning or
CRC rule requires a protocol version bump (OI-37).


Factory execution masks the normal undervoltage supervisor completely from
factory token acquisition through the recovery self-test: no ISR cut, flag or
event, hold, abort, recovery gate, `Undervoltage` entry or
`BlockedUndervoltage` result participates. Entry is one atomic
interrupt-masked and scheduler-critical transition that grants the exclusive
execute token, revalidates `Run`/`FaultFull`, and sets the factory flag and
normal UV mask together; a pending unconfirmed PA15 event is discarded when
the mask activates, while a confirmed undervoltage state fails revalidation
with the mask never set. Only the dedicated UV step samples raw `POWER_LOW`
directly for its interactive trigger/recovery check, records its pass/fail as
a `FactoryTest` step with device `Power`, and never enters UV state or changes
hardware, temperature, LEDs, recorder or system state. The only persistence
write is `recorder::format()` requested once after confirmation, and all
`error_status` entries including retained `FactoryTest` are cleared only after
`yes`. The `confirm` prompt is answered on the control console. A confirmed
decline (`no`, or `abort`/Ctrl-C before `yes`) changes no hardware, parameters,
defaults, learned values or recovery, emits no summary or factory error, and
preserves the staging table and all prior `error_status` entries; its cleanup
clears the active prompt and factory flag, clears the normal UV mask with a
fresh normal 1 ms PA15 debounce resample, restores both terminal sessions and
the previous normal running state/service, then posts `FactoryFinished{}` to
both terminals; the control terminal keeps `test factory` active and releases
its RAII token guard after processing that completion, last. An `abort` or
Ctrl-C during a cancelable hardware step after `yes` through `Sensor` skips
the summary and enters the common exit path. Only the control console receives
the framed summary; the passive console receives none.

After `yes`, temperature output is disabled, self-test aborted, LED test
blinks cleared, and all fans stopped. After `yes` and through `Summary`, or an
abort entering `Exit`, before recovery begins (Option A), temperature and
sensor modules publish nothing by their own logic and normal fan-fault
arbitration is suspended; a failed format's `StorageSevere` is published by
`recorder::format()` itself before returning `Failed`, and the executor's
`FactoryTest` entries are published at `Summary` or an execution abort. The
format, LED, UART (passive console fixed string three times, prompt back on
control), UV (prompt to lower the supply below the ~20 V threshold, then
restore it), fan and direct sensor steps follow Section 2.15, with no `status`
polling. On entering `Summary`, the system_task fills the fixed summary
snapshot, sets overall pass/fail, and publishes at most 12 retained severe
`FactoryTest` entries with the fixed device mapping (`format` to `flash`,
`ready_led`/`fault_led` to the same LED, `uart` to the tested passive
`usart0`/`usart1`, `uv` to `power`, `fan1` to `fan5` to the matching fan
device, and `sensor_ctrl`/`sensor_env` to the same device; `overall` produces
no entry), plus the separate `StorageSevere` entry when format fails, for at
most 13 entries at `Summary`; then the control terminal alone emits the
complete framed summary block and posts `FactorySummaryDone` after the blank
line is committed; the system_task waits for that acknowledgement before
`Exit`. `Summary` and the recovery self-test are non-cancelable: `abort`
returns `FAILED,E_STATE`, Ctrl-C is ignored, and normal commands and `reboot`
return `FAILED,E_BUSY` on both terminals. The summary pass/fail result, or an
abort/Ctrl-C after `yes` during a cancelable step before `Summary` (which
skips the summary), enters the common exit path: restore the seven user
parameters to build defaults, reset runtime learned floors to 0/false, apply
both layers, re-enable temperature control and trigger the recovery
self-test. At `Exit` temperature control and sensors operate normally during
recovery and may publish `SensorWarning`, `SensorSevere` or `Overtemperature`;
the recovery self-test itself updates only fan faults, not learned floors or
the recorder, and retained `FactoryTest` entries and `StorageSevere` are
preserved. Recovery counts as factory-test execution: both terminals and the
token remain held, no normal command or `reboot` is accepted and normal
commands return `E_BUSY`; READY blinks during `Exit` recovery until `TestDone`
and then returns `On`. After recovery `TestDone`, cleanup clears the active
prompt and factory flag, clears the normal UV mask with a fresh normal 1 ms
PA15 resample, restores both sessions and normal service, and posts
`FactoryFinished{}` to both terminals; the control terminal processes it and
the token guard releases the token last. Failed `FactoryTest` rows stay
retained until entry into the next confirmed factory run (`yes`) clears all
entries or reset; an abort after `yes` with no failed step publishes one with
device `none`. A failed factory format's `StorageSevere` makes FAULT solid from
the Format step onward and lets the hardware tests continue; during steps
FAULT otherwise stays off; a passing summary leaves READY solid and, with no
recovery-time fault entries, FAULT off after recovery. [C]

A rejected command uses a `FAILED` header and exactly one code row; there is no
column-name row:

```text
FAILED,USART1,set max_rpm 99999#E7560800
E_RANGE,value out of range#C585EF5D
<empty line>
```

```text
FAILED,USART1,get#DD50CBA2
E_SYNTAX,get needs names or all#BE605E98
<empty line>
```

Commands are echoed byte for byte, so a line that needs CSV quoting is quoted
in the header. Tty local echo is separate: with echo on it prints printable
bytes unchanged, control bytes as `^X`, and line endings as CRLF; the firmware
does no line editing or backspace handling and keeps no command history.
Input lines are limited to 96 bytes excluding the terminator; an overlong line
is discarded to its terminator and fails with `E_SYNTAX` while the header echo
carries the first 96 accepted bytes. Output is line-atomic, not frame-contiguous:
a whole prompt or log line may appear between lines of an open response frame.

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
`E_RANGE`, `E_STATE`, `E_BUSY`, `E_CANCELED`, `E_CHECKSUM` and `E_STORAGE`.
Malformed shape or wrong arity (missing or extra arguments) is `E_SYNTAX`;
unknown command or help topic is `E_UNKNOWN_COMMAND`; an invalid enum, name,
read-only name, duplicate or `all` mixed with a name, malformed numeric or
numeric overflow is `E_ARGUMENT`; a representable value outside its absolute
range or a cross-field range violation at `update` is `E_RANGE`; a service
state or undervoltage mismatch is `E_STATE`; same-terminal occupancy, factory
occupancy or a wrong-console request is `E_BUSY`; token-wait cancellation is
`E_CANCELED`; a bad command checksum is `E_CHECKSUM`; a storage failure is
`E_STORAGE`. `E_CANCELED` reports a command canceled before execution while
waiting for the execute token, either by its own Ctrl-C or by another command
acquiring the token; during reboot shutdown such a wait ends without a response.
Ctrl-C on a non-cancelable active command (`update`, a read response,
`test led`, `reboot`, factory `Summary` and recovery self-test, and the like)
is ignored until that command completes. The header
CRC covers the status through the echo field; a body CRC covers the row text
before its final `#`. The CRC-32 check value for `123456789` is `CBF43926`.
The `help` text in the examples is illustrative; the installed help text is
authoritative.

`set`, `get`, `discard`, `reset` and `update` use `E_ARGUMENT` and `E_RANGE`,
and `update` can also return `E_STORAGE`. `test fan`, `test factory` and
`test led` use `E_BUSY`, `E_STATE` and `E_CANCELED` as described in Sections
2.3.5, 2.3.6 and 2.10. `help <unknown>` returns `E_UNKNOWN_COMMAND`.
