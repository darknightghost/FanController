# Fan Controller Firmware - Requirements and Design

**Status:** Draft v0.2 for review. This document does not approve implementation.
**Date:** 2026-12-06
**Target board:** `BoardController`, GD32F330CBT6
**Scope:** controller firmware only. Hardware changes are out of scope.

## Decision tags

This draft separates confirmed decisions from proposals and open items:

- **[C]** Confirmed in design review.
- **[P]** Proposed baseline. It is written down so it can be reviewed, but it is
  not approved yet.
- **[O]** Open. A decision or a hardware measurement is still required.

Descriptive text without a tag is context taken from the schematic, the MCU
documentation or the project instructions.

## Contents

- [1. Purpose and scope](#1-purpose-and-scope)
- [2. System context](#2-system-context)
- [3. Requirements](#3-requirements)
- [4. Architecture](#4-architecture)
- [5. Detailed design](#5-detailed-design)
- [6. State machines](#6-state-machines)
- [7. Interfaces and data structures](#7-interfaces-and-data-structures)
- [8. Resource and timing budget](#8-resource-and-timing-budget)
- [9. Verification and acceptance](#9-verification-and-acceptance)
- [10. Open issues](#10-open-issues)
- [11. Change log](#11-change-log)

---

## 1. Purpose and scope

The firmware runs on the `BoardController` main board. It reads two independent
temperature-sensor groups, controls five 24 V four-wire fan channels, provides
two identical serial consoles, reports state through the front-panel LEDs,
persists its parameters in the internal flash, and protects the fans and the
flash write path against input undervoltage.

The fans under control are standard four-wire PC/server fans. The firmware
targets the de facto four-wire fan interface rather than specific fan models;
the interface properties it relies on are listed in Section 2.2.

The firmware is a bare-metal C++26 application with GNU as ARM assembly for
startup and low-level code. It does not use an MCU SDK, CMSIS, newlib, libstdc++
or the host STL. The `base` module supplies the freestanding types, containers,
memory management and smart pointers that the rest of the firmware uses.

This document is the first consolidated requirements and design baseline. It
contains several explicit proposals that still need owner confirmation before
any source file is written.

---

## 2. System context

### 2.1 Hardware baseline

| Item | Baseline |
| --- | --- |
| MCU | GD32F330CBT6, LQFP48, Cortex-M4F, 128 KB flash, 16 KB SRAM |
| Clock | 8 MHz HXTAL; firmware target 80 MHz |
| Flash | 128 pages x 1 KB; page erase is the cluster erase unit |
| Fan channels | Five channels, `FAN1`-`FAN5`, 24 V, four-wire PWM + FG |
| Fans | One model per build; any four-wire standard-compliant fan (Delta AFB1224VHE and AFC1524DG are examples) |
| Temperature buses | Two independent 1-wire buses, ENV on PB6, CTRL on PB5 |
| Sensors | At least three DS18B20Z per group; external powered, no parasite power |
| Consoles | USART0 PA9/PA10 and USART1 PA2/PA3, RS232 through SP3232 |
| LEDs | READY on PF7, FAULT on PF6, both active-low |
| Undervoltage input | `MCU_POWER_LOW` on PA15, active-low, threshold about 20 V |
| Debug | SWD on PA13/PA14; BOOT0 on pin 44 |

The board has no ADC, no current sensing, no external EEPROM and no external
watchdog. Fan current, fan voltage and fuse state are not measured directly.
Fan damage is inferred from missing FG edges.

### 2.2 Four-wire fan standard baseline

The firmware targets fans that implement the de facto four-wire PC/server fan
interface (the Intel 4-wire PWM fan specification). The design relies only on
properties defined by that interface:

| Property | Standard behavior | Firmware reliance |
| --- | --- | --- |
| PWM input | 25 kHz nominal, 21-28 kHz accepted; 3.3 V / 5 V logic; open input commands 100% | 25 kHz output; PWM pin pulled to 100% at reset, so duty is set before EN |
| Tachometer output | Open-collector/open-drain, two pulses per revolution | Rising-edge capture; `RPM = 60 * f_FG / 2` |
| Connector | GND, supply, tach, PWM control | The board's fan headers use the same order, with a 24 V supply |
| Low duty | Minimum reliable duty varies by model; some fans stop at 0% | Self-test learns the minimum start duty; `Zero` is an explicit state |

The standard defines the signal interface only; it does not define the supply
voltage, fan size or rated current. This board supplies 24 V. Fans that do not
follow the interface (different tach pulse count, non-PWM speed input or a
non-compatible connector) are out of scope. The Delta AFB1224VHE and AFC1524DG
models are examples of compliant fans, not a firmware dependency.

### 2.3 Fan-channel electrical semantics

All five channels have the same topology. The MCU-side signals behave as
follows:

| Signal | Pins | Active level | Reset default | Firmware rule |
| --- | --- | --- | --- | --- |
| `MCU_EN_F1` | PB11 | Low = fan VCC on | High-Z, 10 k pull-up = off | Drive high first, then low to enable |
| `MCU_EN_F2` | PB10 | Low = fan VCC on | High-Z = off | Same |
| `MCU_EN_F3` | PB9 | Low = fan VCC on | High-Z = off | Same |
| `MCU_EN_F4` | PA12 | Low = fan VCC on | High-Z = off | Same |
| `MCU_EN_F5` | PB8 | Low = fan VCC on | High-Z = off | Same |
| `MCU_PWM_F1` | PA6 | High = fan PWM high | High-Z, 10 k pull-up = 100% | Set duty before enabling |
| `MCU_PWM_F2` | PA0 | High = fan PWM high | High-Z = 100% | Same |
| `MCU_PWM_F3` | PA1 | High = fan PWM high | High-Z = 100% | Same |
| `MCU_PWM_F4` | PA11 | High = fan PWM high | High-Z = 100% | Same |
| `MCU_PWM_F5` | PA8 | High = fan PWM high | High-Z = 100% | Same |
| `MCU_FG_F1` | PA7 | High pulse = fan FG low | Input | Capture rising edges |
| `MCU_FG_F2` | PA4 | High pulse = fan FG low | Input | Capture rising edges |
| `MCU_FG_F3` | PB0 | High pulse = fan FG low | Input | Capture rising edges |
| `MCU_FG_F4` | PB4 | High pulse = fan FG low | Input | Capture rising edges |
| `MCU_FG_F5` | PB1 | High pulse = fan FG low | Input | Capture rising edges |

Two consequences are safety-critical:

1. After reset the P-FET enable path is off, so the fans do not spin, but the
   PWM input is pulled to 100%. Firmware must drive the PWM pin to its intended
   start duty before it pulls any EN pin low.
2. The EN pins are power switches, not PWM stages. All speed control uses the
   fan's four-wire PWM input.

### 2.4 Pin and timer allocation

PWM outputs:

| Channel | Pin | Timer / channel | Notes |
| --- | --- | --- | --- |
| FAN1 | PA6 | TIMER15_CH0 | 25 kHz |
| FAN2 | PA0 | TIMER1_CH0 | 25 kHz |
| FAN3 | PA1 | TIMER1_CH1 | 25 kHz |
| FAN4 | PA11 | TIMER0_CH3 | Advanced timer; main output must be enabled |
| FAN5 | PA8 | TIMER0_CH0 | Advanced timer; main output must be enabled |

FG inputs:

| Channel | Pin | Timer / channel |
| --- | --- | --- |
| FAN1 | PA7 | TIMER2_CH1 |
| FAN2 | PA4 | TIMER13_CH0 |
| FAN3 | PB0 | TIMER2_CH2 |
| FAN4 | PB4 | TIMER2_CH0 |
| FAN5 | PB1 | TIMER2_CH3 |

TIMER2 channels 0-3 share one counter. They must use the same prescaler and
counting mode. TIMER13 is independent. TIMER0 is an advanced timer; its
`POEN`/main-output enable must be set before CH0/CH3 can drive the pins.

FAN1 PWM uses TIMER15 rather than TIMER2_CH0 because TIMER2_CH0 is needed for
FG F4 on PB4. This avoids the PA6/PB4 alternate-function conflict.

Other firmware-relevant pins:

| Function | Pin | Direction / mode |
| --- | --- | --- |
| `MCU_POWER_LOW` | PA15 | Input, EXTI both edges |
| `MCU_LED_READY` | PF7 | Output, active-low |
| `MCU_LED_FAULT` | PF6 | Output, active-low |
| `MCU_TEMP_SENSOR_CTRL` | PB5 | 1-wire, open-drain with 4.7 k pull-up |
| `MCU_TEMP_SENSOR_ENV` | PB6 | 1-wire, open-drain with 4.7 k pull-up |
| `MCU_UART0_TX` | PA9 | USART0 TX, alternate function |
| `MCU_UART0_RX` | PA10 | USART0 RX, alternate function |
| `MCU_UART1_TX` | PA2 | USART1 TX, alternate function |
| `MCU_UART1_RX` | PA3 | USART1 RX, alternate function |
| `MCU_SWDIO` | PA13 | Reserved for SWD |
| `MCU_SWCLK` | PA14 | Reserved for SWD |
| `MCU_NRST` | NRST | Reset |
| `MCU_BOOT0` | BOOT0 | Boot strap, normally low |

PA0, PA1 and PA6 are not 5 V tolerant. All signals on the MCU side of the
optocouplers are 3.3 V; no 5 V signal is connected to those pins.

### 2.5 Power, undervoltage detection and hold-up

The 24 V input is protected by a main fuse holder, a SMBJ24A TVS and bulk
capacitance. The 5 V and 3.3 V rails are generated by two LM2596S regulators.
There is no ADC and no hardware undervoltage hysteresis.

The `MCU_POWER_LOW` signal is generated by a TL431 comparator:

- 24 V normal, above about 20.0 V: TL431 conducts, the TLP2362 output is low,
  Q1 is off, PA15 is high.
- 24 V low, below about 20.0 V: TL431 turns off, Q1 turns on, PA15 is low.

The threshold is approximately `2.495 V * (33 k + 4.7 k) / 4.7 k = 20.0 V`.
There is no hysteresis; firmware must debounce the signal.

The hold-up energy is intended to keep the MCU and the flash controller alive
long enough to finish the current write. It is not a fan ride-through: the fans
are commanded off immediately, and the 24 V rail is not maintained as an
operating rail. Relevant capacitors:

- C4 1000 uF / 50 V on the 3.3 V regulator input path, charged through R4 10 ohm.
- C5 100 uF / 50 V on the same regulator input path.
- C2 100 uF / 50 V on the 24 V input.
- Five 100 uF / 50 V fan-bus capacitors.

The R4/C4/C5 charge time constant is about 11 ms. A 100 ms continuous high level
on `POWER_LOW` is used as the release gate (`T_charge`). This is longer than the
5 tau point (about 55 ms) and leaves margin for tolerances.

A rough hold-up budget is 0.33 J for C4 + C5 + C2, and about 0.47 J when the
five fan-bus capacitors are included. At a 3.3 V load of 100 / 150 / 200 mA and
80% regulator efficiency this is roughly 0.8 / 0.53 / 0.40 s without the fan-bus
capacitors, and 1.14 / 0.76 / 0.57 s with them. The 5 V rail also draws from the
same input, so the real margin is lower. One 1 KB page erase plus program is
budgeted at about 322 ms. The margin is adequate on paper but must be measured
on the board. See Section 10.

---

## 3. Requirements

### 3.1 Functional requirements

| ID | Requirement | Status |
| --- | --- | --- |
| FR-001 | Provide two functionally identical command consoles on USART0 and USART1. | C |
| FR-002 | Serialize console write commands with a write lock; a second writer waits in FIFO order. Read commands take no lock and use immutable snapshots. | C |
| FR-003 | READY LED: off before LED initialization; blinking when the power state is uncertain or the input is low; solid when the firmware is ready. Active-low. | C |
| FR-004 | FAULT LED: off when normal; 1 Hz 50% blink for a warning; solid for a severe fault. Active-low. A severe fault forces all fans to `Full`. | C |
| FR-005 | Read two independent temperature groups, ENV and CTRL. Each group contains at least three DS18B20Z devices on one 1-wire bus. Enumerate ROM IDs, use CRC8 and 12-bit conversions. | C |
| FR-006 | Apply the sensor consensus rules in Section 5.5: 1 degC tolerance, average when all agree, warning for one outlier, severe for two or more outliers or an insufficient consistent set. A missing device is immediately severe for the whole group; CRC/read failures are retried before the group is declared damaged. | C |
| FR-007 | Drive five fan channels with 25 kHz PWM and FG tach feedback. The P-FET enable is on/off only and is never used as a PWM stage. | C |
| FR-008 | Expose exactly three fan commands to the temperature layer: `Off`, `Percent(p)` and `Full`. `Percent(0)` is not `Off`; `Percent(100)` is not `Full`. | C |
| FR-009 | Close the speed loop per fan from FG-derived RPM and adjust that fan's PWM. All fans share one target speed percentage and one `max_rpm`. | C |
| FR-010 | Limit inrush on upward changes by raising the five fans sequentially in small steps. Downward changes are applied immediately; no sequential down-ramp and no PWM slope limit on the way down. | C |
| FR-011 | Provide a fan self-test triggered automatically at power-on and by console command. Test all five fans, sequentially, with the anti-inrush rules. A console-triggered test is cancelable. | C |
| FR-012 | Learn the minimum reliable start PWM during self-test and persist it when it changes materially. | C |
| FR-013 | Regulate temperature with an adaptive outer loop. There is no fixed temperature-to-RPM curve; the controller learns from feedback. ENV temperature also influences how aggressive the loop is. | C |
| FR-014 | `stop_temp` turns all fans off; `overheat_temp` bypasses the temperature loop and drives all fans to `Full`. Both use 2 degC hysteresis. | C |
| FR-015 | Arbitrate commands by priority: undervoltage, severe fault, overtemperature, self-test, normal temperature command. Fault-induced `Full` overrides normal `Off`/`Percent`; undervoltage overrides `Full`. | C |
| FR-016 | Treat a fan with no valid FG edges while commanded to run as damaged. Any damaged fan forces all five fans to `Full`. Recovery requires a successful self-test after replacement. | C |
| FR-017 | On undervoltage, cut all five fan VCCs immediately by driving all EN pins high and all PWM duties to 0, without waiting for the scheduler. Do not report FG faults while stopped. | C |
| FR-018 | After undervoltage release, require `POWER_LOW` continuously high for `T_charge` = 100 ms, then rerun the startup gate, automatic self-test and control. Do not restore the pre-undervoltage speed. | C |
| FR-019 | At normal voltage, flash writes do not stop the fans. At undervoltage, cut fan power first, allow the current write to finish, then block new writes until release. | C |
| FR-020 | Store parameters in a fixed-size record inside a block/cluster/superblock structure with a sequence number, a free/used bitmap and a block CRC. | C |
| FR-021 | Recover the newest valid record after a power loss; fall back between blocks within the active cluster; recycle other clusters after the active cluster has valid data. | C |
| FR-022 | Persist `max_rpm`, `target_temp`, `stop_temp` and `overheat_temp`. `min_pwm` is learned, not a user parameter. The tach pulse rate is fixed at two pulses per revolution by the four-wire fan standard and is not a parameter. | C |
| FR-023 | Run an independent watchdog after startup completes. A watchdog reset must leave the fans off until the startup gate and self-test finish. | C |
| FR-024 | Keep the fans off until the firmware has set a safe PWM duty and the startup gate has passed. Enable the watchdog only after initialization is complete. | C |
| FR-025 | Keep the consoles unavailable until startup is complete. The power-on self-test is part of startup and is not cancelable from a console; a later console-triggered self-test is cancelable. | P |
| FR-026 | Report temperatures, fan RPM, PWM, fault state, undervoltage state, parameter values and self-test results through the consoles. | C |
| FR-027 | Store no logs. The recorder stores parameter records only. | C |
| FR-028 | Build with the local CMake and `arm-none-eabi-g++` toolchain; flash and debug with OpenOCD-GD and `arm-none-eabi-gdb -nx`. | C |
| FR-029 | Do not report a firmware change as done until it has been built, flashed and checked on the board. | C |

### 3.2 Non-functional requirements

| ID | Requirement | Status |
| --- | --- | --- |
| NFR-001 | The control path must not block on console output, flash or 1-wire transactions. Long operations run in lower-priority tasks. | C |
| NFR-002 | The undervoltage reaction must be independent of the scheduler. The target is to have all EN pins high within 1 ms of the PA15 falling edge, subject to the flash-fetch behavior in Section 10. | P |
| NFR-003 | The hold-up path must cover one page erase plus program (about 322 ms) with margin at the worst-case 3.3 V load. | P |
| NFR-004 | The watchdog must reset a hung firmware and leave the fans off. | C |
| NFR-005 | The firmware must fit in 128 KB flash and 16 KB SRAM. Stack sizes and the heap budget must be measured, not guessed. | C |
| NFR-006 | Follow the repository `.clang-format`, `.clang-tidy`, naming and Doxygen rules. | C |
| NFR-007 | All tracked text is English: comments, identifiers, documentation and commit messages. | C |
| NFR-008 | Keep hardware access behind the `platform`, `gpio`, `timer`, `uart`, `1wire` and `flashrom` modules so the control code is testable and reviewable. | C |
| NFR-009 | Provide deterministic, reviewable state machines for startup, fans, self-test, sensors and fault handling. | C |
| NFR-010 | No dynamic allocation in ISRs, timer callbacks or the fan control fast path. Prefer static objects; tinyalloc is allowed only through the `base` allocator. | C |

### 3.3 Parameter requirements

User-facing parameters:

| Parameter | Type / unit | Range | Default | Notes |
| --- | --- | --- | --- | --- |
| `max_rpm` | u16, RPM | 1000-10000 [P] | Per build [O] | Nominal maximum speed at normal temperature and 100% PWM |
| `target_temp` | i16, 1/16 degC | -20 to 100 degC [P] | Per build [O] | Control target |
| `stop_temp` | i16, 1/16 degC | -20 to `target_temp` [P] | Per build [O] | Fans turn off at or below this value |
| `overheat_temp` | i16, 1/16 degC | `target_temp` to 125 degC [P] | Per build [O] | Fans go to `Full` at or above this value |

Learned values:

| Parameter | Type / unit | Range | Source | Notes |
| --- | --- | --- | --- | --- |
| `min_pwm` | u8, percent | 0-100 | Self-test | Minimum reliable start PWM with margin |

The tach pulse rate is not stored. The four-wire fan standard defines two
tachometer pulses per revolution, so the firmware uses a compile-time constant
`FAN_FG_PULSES_PER_REV = 2`.

Validation rules:

- `stop_temp < target_temp < overheat_temp`.
- Recommend at least 2 degC between `stop_temp` and `target_temp`, and between
  `target_temp` and `overheat_temp`, so the 2 degC hysteresis bands do not
  overlap. [P]
- `max_rpm` is a nominal reference, not a hard speed limit. A fan that exceeds
  it at 100% PWM is acceptable; the control target is temperature, and the
  self-test only checks that the fan reaches the lower thresholds.
- All five fans must be the same standard-compliant model. One `max_rpm`
  applies to all channels.

### 3.4 Out of scope

- Bootloader, firmware update and flash partitioning beyond the recorder region.
- Persistent logging or telemetry history.
- Fan model auto-detection.
- Fans that do not implement the four-wire PC/server fan interface, including
  non-standard tach pulse counts and non-PWM speed inputs.
- Current sensing, fuse-state sensing or fan-voltage sensing.
- Hardware changes, including new sensors, new connectors or a different MCU.
- Safety certification and mains-related isolation arguments. The optocouplers
  are ground-referenced level shifters, not a safety barrier.

---

## 4. Architecture

### 4.1 Layer model

```text
+--------------------------- application ----------------------------+
| controller: system state, temperature control, fault arbitration   |
| console | led | sensors | fan_control | recorder                   |
+---------------------------- services ------------------------------+
| schedule: tasks, WaitSet reactor, time base                        |
| base: types, containers, memory, smart pointers                    |
+---------------------------- drivers -------------------------------+
| uart | 1wire | timer | gpio | flashrom | clock                    |
+---------------------------- platform ------------------------------+
| GD32F330 register definitions, startup, vector table, linker      |
+--------------------------------------------------------------------+
```

Dependency rules:

- Drivers do not call application code directly. They post events.
- `fan_control` owns the fan-channel state and the per-fan speed loops.
- `controller` owns the temperature loop and the global fault/command
  arbitration.
- `recorder` owns the flash layout and write sequencing; `flashrom` only
  performs FMC operations.
- `console` reads published snapshots and submits write requests; it never
  touches hardware directly.
- `base` has no hardware dependencies.

### 4.2 Build and runtime environment

| Item | Decision |
| --- | --- |
| Language | C++26 for firmware; GNU as ARMv7E-M Thumb-2 for startup and low-level code; C only for third-party code such as tinyalloc |
| Compiler | `arm-none-eabi-g++` / `arm-none-eabi-gcc` 16.2.0 |
| CMake | CMake 4.5.1, cross-compiling with `CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY` |
| C++ flags | `-std=c++26 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -fno-unwind-tables -fno-asynchronous-unwind-tables -fdata-sections -ffunction-sections` |
| Link | `-nostdlib`, own linker script, `-Wl,--gc-sections`, `-lgcc` |
| Libraries | No newlib, no libstdc++, no libsupc++, no host STL |
| SDK | No CMSIS and no GD32 firmware library; pure register definitions in C++26 |
| FPU | Open: soft-float baseline or hard-float with CP10/CP11 enabled. Hard-float is recommended for the M4F, but all code must use the same ABI. [O] |

`firmware/CMakeLists.txt` is currently empty. The build system is part of the
implementation phase and requires owner approval, because the project rules
forbid adding a build system without confirmation. This document does not add
one.

tinyalloc is the only third-party allocator. It is compiled as C11, keeps its
upstream license notice, and is wrapped by `base`. The wrapper must guard
against the known edge cases (zero heap blocks, multiplication overflow in
`ta_calloc`) and serialize access. The control path must not allocate.

### 4.3 Scheduling and concurrency

- Fully preemptive, pure-priority scheduler.
- SysTick runs at 1 ms and is used for sleep deadlines and timekeeping.
- Each task has its own PSP stack; exceptions use MSP. PendSV performs the
  context switch.
- A task waits on a `WaitSet`: a set of event flags, timers and queue
  notifications. There are no callbacks, no coroutines and no `std::function`.
- ISRs acknowledge hardware and post events. Deferred work runs in tasks.
- Critical sections are short and disable interrupts. They must not call flash,
  UART, 1-wire or the allocator.
- Parameter reads use RCU: the writer takes a write lock, builds an immutable
  snapshot, publishes it, and read-side critical sections disable preemption.
  On a single core the old snapshot can be reused immediately after the
  read-side section ends.
- Static allocation is the default. tinyalloc may back the `base` allocator for
  objects that cannot be statically sized. It is never used in ISRs or the fan
  fast path.
- Global dynamic constructors are avoided. Startup code copies `.data`, zeroes
  `.bss` and calls `main`; the firmware uses constant initialization or
  `consteval` where possible. If `.init_array` is used, startup must walk it
  explicitly.

### 4.4 Interrupt model

| Source | ISR action | Deferred action |
| --- | --- | --- |
| PA15 EXTI, both edges | On low: force all EN high and PWM duty 0; set an atomic undervoltage flag; post event | Confirm debounce, stop control and self-test, block recorder writes |
| SysTick | Increment time base; wake expired sleepers | Scheduler decides |
| PWM timers | Update/compare events if needed | Fan task handles ramps |
| FG capture timers | Capture period; on overflow/timeout mark stale | Fan task computes RPM and runs the speed loop |
| USART DMA TX/RX | Complete/IDLE; post console event | Console task parses and formats |
| FMC | Operation complete (`ENDF`); post recorder event | Recorder task continues the write sequence |
| FWDGT | No interrupt; reset on timeout | Startup detects reset cause |

DMA is used only for the two USART consoles. PWM, FG capture and all other
timers/counters use interrupts. No timer uses DMA.

The PA15 ISR is the one exception to the "ISR only posts" rule because fan
power must be cut before any task can run. If board testing shows that flash
erase/program stalls instruction fetch long enough to delay the ISR, the vector
table and the PA15 ISR plus its EN/PWM register writes must be relocated to
SRAM. This is an open verification item. [O]

### 4.5 Task decomposition

This is a proposed baseline, not a frozen task list. Priorities are lower
number = higher priority. Stack sizes are deliberately omitted until the map
and stack-usage reports are available.

| Task | Priority | Wake sources | Responsibilities |
| --- | --- | --- | --- |
| `system` | 1 | Undervoltage events, startup timer, fault events | Startup gate, system state machine, fault aggregation, watchdog monitor |
| `fan` | 2 | 100 ms timer, FG events, command changes | Fan channel state machines, per-fan speed loops, sequential ramps, self-test ramp/measure |
| `control` | 3 | 5 s timer, sensor results, fault events | Temperature filter, adaptive outer loop, `Off`/`Percent`/`Full` request |
| `sensor` | 4 | 1 s timer, 1-wire completion | ROM enumeration, convert/read cycles, consensus, group status |
| `console` | 5 | USART DMA/IDLE events | Line parsing, command execution, status formatting |
| `recorder` | 6 | Write requests, FMC completion | Block/cluster writes, recovery, parameter persistence |
| `led` | 7 | 100 ms timer | READY/FAULT blink patterns |
| `idle` | 8 | Always ready | Sleep/WFI when no task is ready |

The scheduler must handle equal-priority tasks deterministically. The exact
policy (FIFO or round-robin within a priority) is open. [O]

### 4.6 Module map

| Module | Responsibility | Depends on |
| --- | --- | --- |
| `start` | Startup assembly, vector table, `.data`/`.bss`, FPU enable, `main` call | platform, linker script |
| `platform` | Register definitions, MCU initialization, reset-cause decoding | none |
| `clock` | HXTAL, PLL, AHB/APB prescalers, peripheral clocks | platform |
| `gpio` | Pin mode, output latch, EXTI configuration | platform |
| `timer` | PWM, capture, timeouts, SysTick support | platform, clock |
| `uart` | USART0/1, DMA TX/RX, ring buffers | platform, clock, gpio |
| `1wire` | Bit-banged 1-wire master, reset/presence, read/write bits | gpio, timer |
| `sensors` | DS18B20 enumeration, conversion, CRC8, consensus, filtering | 1wire, timer, base |
| `fan_control` | EN/PWM/FG channel driver, per-fan speed loop, ramps, self-test support | gpio, timer, base |
| `led` | READY/FAULT patterns | gpio, timer |
| `console` | Command parser, status formatting, write-lock client | uart, controller, recorder, base |
| `recorder` | Record/block/cluster/superblock layout, write and recovery | flashrom, base |
| `flashrom` | FMC page erase/program, `ENDIE` interrupt, status | platform |
| `controller` | System state, temperature control, fault arbitration, parameter snapshot | sensors, fan_control, recorder, led, base |
| `schedule` | Tasks, WaitSet reactor, sleep, critical sections | platform, base |
| `base` | Freestanding types, containers, allocator, smart pointers, utility code | none |
| `3rdparty/tinyalloc` | C11 heap allocator, wrapped by `base` | none |

The existing placeholder directory is named `shedule`; it should be renamed to
`schedule` before implementation. [P]

Header and source layout: [C]

- `firmware/include/<module>/*.h` contains public declarations: types,
  constants and function prototypes. It does not contain ordinary function
  bodies.
- `firmware/source/<module>/*.hpp` contains private declarations and the
  inline/template implementations that must be visible in a translation unit.
- `firmware/source/<module>/*.cpp` contains out-of-line implementations.
- Startup and low-level assembly lives in `.S` files under `source/start` and
  the relevant low-level module.
- `base` and the third-party wrapper follow the same split.

This matches the project rule that declarations go in `.h` and implementations
go in `.hpp`/`.cpp`.

Code style follows the checked-in `.clang-format` and `.clang-tidy`; naming
follows `AGENTS.md`: `snake_case` functions/variables, `UpperCamelCase` types,
`UpperCamelCase` enum constants, `SCREAMING_SNAKE_CASE` constants/macros and
`snake_case` files. Every public/internal function gets a Doxygen block with
`@brief`, `@param`, `@return` and `@note` where caller requirements (locking,
call order, pointer lifetime) or units need to be stated.

### 4.7 Startup sequence

1. Reset. All EN pins are high-Z and all PWM pins are high-Z. The P-FETs are
   off, but the fan PWM inputs are pulled to 100%.
2. Startup assembly configures the main stack, copies `.data`, zeroes `.bss`,
   enables the FPU if hard-float is selected, and calls `main`.
3. Early platform initialization: clock tree, then GPIO. Before any pin is
   switched to output mode, set the EN output latches high and the PWM output
   latches low. Then configure the pins as outputs. This prevents a glitch that
   could enable a fan at 100%.
4. Initialize the LEDs. READY starts blinking because the power state is not
   confirmed yet.
5. Initialize the undervoltage EXTI and the system timer.
6. Startup gate: treat the board as undervoltage until `POWER_LOW` has been
   continuously high for 100 ms. If it is low, keep all fans off and keep READY
   blinking. Any low level restarts the 100 ms timer. This is a blocking
   startup step: do not initialize the remaining peripherals or start the
   self-test before it passes.
7. Initialize the timers, UARTs, 1-wire buses and flash recorder. The consoles
   are initialized at the driver level but the command service remains
   disabled.
8. Load the newest valid parameter record. If none is valid, use build
   defaults and raise a warning.
9. Run the automatic self-test. All fans are off at this point. The test follows
   the sequential procedure in Section 5.8.
10. If the self-test passes or only warns, mark the system ready, make the
    consoles available, enable the watchdog and enter the control loop. If it
    fails severely, keep the fans at `Full`, light FAULT solid, make the
    consoles available, enable the watchdog, and remain in the fault state.
11. If undervoltage occurs at any point, abort the current operation, cut all
    fans, and return to the gate after release. Do not resume the previous
    speed or the interrupted self-test.

### 4.8 Fault model and priority

| Priority | Condition | Fan command | READY | FAULT | Recovery |
| --- | --- | --- | --- | --- | --- |
| 1 | Undervoltage | `Off` (hardware path) | Blink | Shows other faults; off if none | `POWER_LOW` high for 100 ms, then gate and self-test |
| 2 | Severe fault: sensor group damaged, fan damaged, self-test severe | `Full` | Solid | Solid | Sensor: next valid complete read; fan: successful self-test; self-test: successful retest |
| 3 | Overtemperature | `Full` | Solid | Solid [P] | Temperature falls below `overheat_temp - 2 degC` |
| 4 | Self-test running | Test override, otherwise `Full` | Solid | Existing fault pattern | Test completes, is canceled or aborts on undervoltage |
| 5 | Normal temperature command | `Off` or `Percent(p)` | Solid | Warning blink if a warning exists | Warning clears on the next consistent read or successful test |

Fault details:

- A warning does not stop normal control. It only blinks FAULT.
- A severe fault overrides a normal `Off` or `Percent` command with `Full`.
- Undervoltage overrides a fault-induced `Full` with `Off`.
- Fault state is retained while the cause is present. It clears only by the
  recovery rule above.
- A self-test is allowed to temporarily override a fault-induced `Full` so a
  replaced fan can be verified. The fault state is retained and re-applied
  afterwards. [C]
- Overtemperature is treated as a severe protection condition and lights FAULT
  solid. [P]
- A sensor warning is not a severe fault. A sensor group is severe only after
  the consensus or missing-device rules in Section 5.5.

---

## 5. Detailed design

### 5.1 Clock and time base

| Item | Value |
| --- | --- |
| HXTAL | 8 MHz |
| PLL | 8 MHz x 10 = 80 MHz |
| AHB | 80 MHz |
| APB1 | 40 MHz maximum |
| APB2 | 80 MHz |
| Timer clock | 80 MHz when the APB prescaler is greater than 1 and the timer clock doubler is active |
| SysTick | 1 ms = 80,000 core clocks |
| PWM | 25 kHz = 80 MHz / 3200; `PSC = 0`, `ARR = 3199` |
| FG capture | 100 kHz = 80 MHz / 800; `PSC = 799`; 10 us resolution; 16-bit period up to 655 ms |
| Console | 115200 8N1 [P] |

Flash wait states at 80 MHz must be set according to the datasheet and verified
on the board. The local notes state that the datasheet claims zero wait at
84 MHz; do not rely on that without checking the actual device. [O]

### 5.2 GPIO and safe states

Initialization order is safety-critical:

1. Set the EN output latches high (fans off).
2. Set the PWM output latches low (0% duty).
3. Set the LED output latches high (LEDs off).
4. Configure the pins as push-pull outputs.
5. Configure the FG pins as inputs. The external 10 k pull-ups define the idle
   level; an internal pull-up is optional. [P]
6. Configure PA15 as an input with EXTI on both edges.
7. Configure the 1-wire pins as open-drain outputs with the external 4.7 k
   pull-ups.

The firmware must never write EN low before the corresponding PWM channel is
configured and its compare value is set to the intended start duty.

### 5.3 UART console

- Two identical consoles: USART0 on PA9/PA10 and USART1 on PA2/PA3.
- 115200 8N1, no flow control. [P]
- DMA for TX and RX. The DMA completion/IDLE interrupt posts an event; the
  console task drains the ring buffer.
- Line-based command parser with echo and a prompt. The exact line-editing
  features are open. [O]
- Write commands acquire a single global write lock. A second writer waits in
  FIFO order. Read commands take no lock; they read an RCU snapshot.
- Fault handling and undervoltage status bypass the lock. A low-voltage event
  must never wait for a console command.
- The console service is unavailable until startup completes. The power-on
  self-test is part of startup and is not cancelable from a console. A
  console-triggered self-test later is cancelable. [P]
- Proposed command set:

| Command | Purpose |
| --- | --- |
| `help` | List commands |
| `status` | System state, temperatures, fan RPM/PWM, faults, undervoltage |
| `temp` | Sensor group details and per-device readings |
| `fan` | Per-channel state and measured RPM |
| `param get <name>` | Read one parameter |
| `param set <name> <value>` | Validate and update one parameter in RAM |
| `param save` | Persist the current parameter record |
| `param load` | Reload the newest valid record |
| `selftest` | Start a console-triggered self-test |
| `selftest cancel` | Cancel the console-triggered self-test |
| `version` | Firmware version and build information |
| `reset` | Request a system reset |

The exact syntax and the `param set`/`param save` split are open. [O]

### 5.4 1-wire and DS18B20

- Two independent buses: CTRL on PB5, ENV on PB6. Each has a 4.7 k pull-up to
  3.3 V on the main board.
- Bit-banged 1-wire master. Timing is generated from a timer or the DWT cycle
  counter. Do not use a TIMER2 capture channel for 1-wire delays; TIMER2 is
  fully occupied by FG capture.
- Standard 1-wire sequence: reset/presence, ROM search, match ROM, skip ROM,
  convert T, read scratchpad, CRC8.
- DS18B20Z devices are externally powered from 3.3 V. No parasite power and no
  strong pull-up are required.
- 12-bit conversion takes up to 750 ms. The sensor task starts a conversion,
  waits, then reads all enumerated devices.
- Enumerate ROM IDs at startup. At least three devices per group are required.
  A provisional maximum of eight devices per bus keeps the ROM table bounded.
  [P]
- If a bus is stuck low, reinitialize the GPIO and report a bus failure. A
  stuck bus that persists counts as a group failure. [P]
- If a new device appears after enumeration, the behavior is open. A safe
  baseline is to re-enumerate on the next full scan and treat a changed device
  set as a warning until a complete valid read. [O]

### 5.5 Sensor group consensus

Each group produces a result with a status (`Ok`, `Warning`, `Severe`), the
average temperature and the valid/total device counts.

Baseline algorithm for exactly three devices:

1. Read every enumerated device. Apply CRC8 to each scratchpad.
2. A device that was enumerated but does not respond (no presence/ROM) is
   missing. A missing device is immediately severe for the whole group. A
   device that responds but fails CRC or a scratchpad read is retried: one or
   two consecutive failures raise a warning; three consecutive failures mark
   the whole group damaged and severe. [P for the CRC retry threshold]
3. Compute the median of the valid readings. The consistent set is every device
   within 1 degC of the median.
4. If all valid devices are in the consistent set, average them. Status is
   `Ok`.
5. If exactly one device is outside the consistent set and the set has at least
   two devices, average the set. Status is `Warning`.
6. If the consistent set has fewer than two devices, or two or more devices are
   outside it, the group is `Severe`.
7. A missing group, a bus failure or fewer than three enumerated devices is
   `Severe`.

The median-based set removes the ambiguity that arises when the pairwise
distances straddle the 1 degC tolerance. The consensus rule is confirmed; the
median implementation detail is a proposal. [P]

For more than three devices, the same median-based set applies, but the
definition of "one outlier" and the warning threshold are open. [O]

Filtering: the group average is filtered with an exponential moving average.
A 10 s time constant is proposed. [P]

Recovery:

- A sensor group fault clears on the next valid complete read.
- A sensor warning clears on the next consistent read.
- ENV severe and CTRL severe both force `Full` through the fault layer. [C]

The overtemperature and stop thresholds currently use the CTRL group only. ENV
high increases the adaptive aggressiveness and can trigger its own severe
fault, but does not directly change `stop_temp` or `overheat_temp`. [P] This is
an open decision; see Section 10.

### 5.6 Fan channel driver

Low-level channel driver responsibilities:

- Configure EN as a push-pull output, initially high.
- Configure PWM as a timer alternate-function output, initially 0% duty.
- Configure FG as a timer input-capture input on the rising edge.
- Never use EN as a PWM signal.

PWM:

- 25 kHz, edge-aligned, 0-100% duty.
- `duty = compare / (ARR + 1)`; `ARR = 3199` at 80 MHz.
- Use the timer's shadow/preload register so a duty update takes effect at the
  next period boundary.
- TIMER0 CH0/CH3 require the advanced-timer main output enable (`POEN`).

FG:

- Capture rising edges. The MCU-side signal is inverted relative to the fan's
  open-collector FG, so a rising edge corresponds to the fan pulling FG low.
- 100 kHz capture clock, 10 us resolution. Compute the period from successive
  captures; handle counter overflow.
- A channel with no capture for `max(1 s, 5 * last period)` while commanded to
  run is stale. During startup, use a grace period of 3 s, or 5 s for a 150 mm
  fan. [P]
- Convert period to RPM with `RPM = 60 * f_FG / 2`, using the two pulses per
  revolution defined by the four-wire fan standard.

Safe state:

- EN high, PWM compare 0.
- On disable, set PWM to 0 and EN high. The order is not critical because the
  P-FET is off, but PWM 0 first avoids a latent 100% command.

### 5.7 Fan control layer

#### 5.7.1 Interface

The temperature layer sees only:

```cpp
enum class FanMode : uint8_t
{
    Off,
    Percent,
    Full,
};

struct FanCommand
{
    FanMode mode;
    uint8_t  percent; // 0..100, valid only for FanMode::Percent
};
```

Semantics:

- `Off`: EN off, PWM 0, no FG supervision.
- `Percent(0)`: EN remains enabled, PWM 0, no FG fault. The fan may stop.
- `Percent(1..min_pwm-1)`: while the fan is running, clamp the target to
  `min_pwm`. If the fan is stopped, stay stopped until the command reaches
  `min_pwm + 5` percentage points. [P]
- `Percent(100)`: closed-loop target `max_rpm`.
- `Full`: 100% PWM open loop, bypass the speed loop; FG is used only for damage
  detection.

`Percent(0)` is not `Off`: the enable stays on so the next start can be
controlled, but the PWM is 0. `Percent(100)` is not `Full`: the closed loop may
settle below or at 100% PWM, while `Full` always drives 100%.

#### 5.7.2 Target and per-fan loop

The global target percentage is the same for all fans. Each fan has its own
measured RPM and its own PWM, because fan-to-fan variation and aging are real.
The target RPM is:

```text
target_rpm = percent * max_rpm / 100
```

Baseline per-fan loop, every 100 ms [P]:

```text
feedforward = 100 * target_rpm / max_rpm
error       = target_rpm - measured_rpm
pwm         = feedforward + Kp * error + Ki * integral
```

- Clamp `pwm` to `[min_pwm, 100]` while running.
- Freeze the integrator when the output is saturated in the direction of the
  error (anti-windup).
- If the measured RPM is stale during startup, use the open-loop start ramp
  until valid FG edges are available.
- The exact `Kp`/`Ki` values and the loop period are tuning parameters. [P]

#### 5.7.3 Start, stop and restart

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

#### 5.7.4 Anti-inrush sequential ramp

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
- Downward changes are not sequenced and have no PWM slope limit. The TVS on
  each fan node absorbs the inductive kick. [C]

The 5%/2 s profile is a starting point. It can make a large upward change slow.
The emergency profile and the exact settle criterion need bench tuning. [O]

#### 5.7.5 FG loss and fan damage

- While a channel is commanded to run (`Percent > 0` or `Full`), a missing FG
  for `max(1 s, 5 * last period)` means the channel is damaged. [P]
- During the startup grace period, FG loss is ignored.
- While `Off` or `Percent(0)`, FG loss is not a fault.
- Any damaged fan puts all five fans into `Full`, including the damaged
  channel. [C]
- The fan-damage fault clears only after a successful self-test that includes
  the replaced fan. [C]

### 5.8 Self-test

#### 5.8.1 Trigger and scope

- Automatic at power-on, after the startup gate. [C]
- Console command during normal operation. [C]
- Tests all five fans. [C]
- Sequential: the next fan is tested after the previous fan has reached a
  stable speed and has been measured. [C]
- A console-triggered test is cancelable. The power-on test is part of startup
  and is not cancelable from a console because the console is not available
  yet. [P]
- Undervoltage aborts the test immediately. [C]
- A self-test may temporarily override a fault-induced `Full`. The fault state
  is retained. [C]

#### 5.8.2 Per-fan procedure

For each fan, while the other channels keep their current command or their
fault-induced `Full` [P]. The alternative of stopping all five fans during the
test is not selected because it would remove cooling; confirm this choice.

1. Save the fan's prior command.
2. Stop the fan under test: PWM 0, EN high.
3. Set PWM to the stored `min_pwm`; pull EN low.
4. Wait for valid FG. If no FG appears, increase PWM in 1% steps, with a short
   settle time, until FG appears or 100% is reached. Record the first PWM that
   produced stable FG. [P]
5. Ramp to 100% PWM using the sequential step rules. The fan under test is the
   only channel changing.
6. Wait for speed stability: the change over 1 s is less than 2% of `max_rpm`,
   held for 2 s. [P]
7. Measure RPM for the stability window.
8. Classify:
   - At least 85% of `max_rpm`: pass.
   - 70% to 85%: warning.
   - Below 70%: severe.
   - No FG, or never reaches a stable speed within 10 s: severe. [P]
9. Restore the fan's prior command and move to the next fan.

#### 5.8.3 Learning `min_pwm`

After all five fans:

```text
min_pwm_new = max(first_start_pwm[1..5]) + 5
```

- The +5 percentage-point margin and the 1% search step are proposals. [P]
- Clamp to 0-100.
- Persist only if the change is at least 2 percentage points. [P]
- If a fan required 100% to start, that is a severe failure; do not persist a
  meaningless value.
- On first boot, if no learned value exists, use a conservative default. [P]

#### 5.8.4 Result mapping

- Pass: no new fault.
- Warning: warning fault, FAULT blinks, normal control continues.
- Severe: severe fault, FAULT solid, all fans `Full`.
- The worst failure across all five fans determines the result.
- Cancel: restore prior commands; do not create a new fault from the canceled
  test; retain pre-existing faults.

### 5.9 Temperature control

#### 5.9.1 Inputs and outputs

Inputs:

- `T_ctrl`: filtered CTRL group average.
- `T_env`: filtered ENV group average.
- `target_temp`, `stop_temp`, `overheat_temp`, `max_rpm`, `min_pwm`.

Output: one `FanCommand` for the fan control layer.

There is no temperature-to-RPM table and no fixed curve. [C]

#### 5.9.2 Baseline state machine

The temperature layer runs every 5 s. [P]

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

`u` is the target speed percentage. In `Modulate`:

```text
error = T_ctrl - target_temp
trend = T_ctrl - T_ctrl_previous
if abs(error) <= 0.5:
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

- `dt` is the 5 s control period.
- The deadband is +/-0.5 degC. [C]
- `stop_temp` and `overheat_temp` hysteresis is 2 degC. [C]
- `min_pwm` is the learned lower clamp. The fan control layer also clamps.
- Anti-windup: if `u` is at 0 or 100 and the error pushes further, freeze the
  integrator.
- The exact `Kp`, `Ki`, `Kd` and `du_max` values are tuning parameters. [P]
- `max_rpm` maps `u` to target RPM in the fan layer.

#### 5.9.3 Adaptation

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
- `Full` due to overtemperature bypasses adaptation and sets `u = 100`.
  After the overheat hysteresis clears, modulation resumes from the current
  `u` (100% or the last value), then adapts down.
- `Off` due to `stop_temp` resets `u` to 0. On restart, the loop begins at
  `min_pwm` and adapts up.

The adaptation must be validated against step responses and sustained-load
tests. There is no acceptance metric yet. [O]

#### 5.9.4 ENV role

- ENV is not only a display value. It increases the aggressiveness factor when
  it is above `target_temp`. [C]
- An ENV group severe fault forces `Full` through the fault layer. [C]
- ENV high alone does not change `stop_temp` or `overheat_temp`. [P]
- Whether the overheat/stop source should be `max(CTRL, ENV)` instead of CTRL
  only is open. [O]

### 5.10 LEDs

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
- Both LEDs are driven by a 100 ms LED task. The blink pattern is one second
  total (500 ms on, 500 ms off). [C]
- If both a warning and a severe condition are present, the severe pattern wins.
- Set both output latches high before configuring the pins as outputs.

### 5.11 Undervoltage supervisor

Undervoltage is the highest-priority event.

ISR path:

1. PA15 EXTI on both edges.
2. On a low level: force all five EN pins high, force all five PWM compare
   values to 0, set an atomic undervoltage flag and post the undervoltage
   event.
3. On a high level: post a release-observation event; the system task measures
   the continuous high time.

The ISR does not wait for the scheduler, the console or the recorder.

During early startup, before the timers are configured, the PWM pins are still
GPIO outputs latched low. In that window the ISR only needs to force EN high;
the timer compare writes take effect once the timers are running. Event posting
is skipped until the scheduler is running, but the atomic flag is always set.

Task path:

1. Confirm the low level with a short debounce (1 ms proposed). [P]
2. Stop the temperature control and any self-test.
3. If a flash write is in progress, let the FMC operation finish. Do not start
   a new write.
4. Keep all fans off. Do not report FG faults while stopped.
5. Keep READY blinking. Keep FAULT showing other faults.

Release:

1. Wait for `POWER_LOW` continuously high for `T_charge` = 100 ms. Any low
   level restarts the timer.
2. Rerun the startup gate, automatic self-test and control.
3. Do not restore the pre-undervoltage speed.

Normal-voltage flash writes do not stop the fans. Only an undervoltage event
cuts the fans first. [C]

The response-time target and the flash-fetch question are open. See Section 10.

### 5.12 Recorder

#### 5.12.1 Geometry

The geometry below is a proposal sized for the parameters and the 1 KB flash
page. It must be frozen after the firmware flash budget is known. [P]

| Item | Proposed value | Constraint |
| --- | --- | --- |
| Erase unit / cluster | 1 KB (one flash page) | Fixed by the MCU |
| Block | 128 B | Write unit |
| Blocks per cluster | 8 | `cluster = 8 * block` |
| Superblock | Block 0 of each cluster | One block |
| Data blocks | Blocks 1-7 | Seven record slots per cluster |
| Record | 32 B | `record <= block - CRC` |
| Block CRC | CRC-32, 4 B | Covers the block except the CRC field |
| Recorder region | Last 16 pages, 16 KB | 16 clusters, 112 record slots |
| Sequence | 16-bit | Circular comparison |

The last 16 pages are proposed as `0x0801C000`-`0x0801FFFF`. This leaves 112 KB
for code and constants. If the firmware outgrows that, the region must move or
shrink. [P]

#### 5.12.2 Record layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Record magic |
| 4 | 2 B | Record schema version |
| 6 | 2 B | `max_rpm` |
| 8 | 2 B | `target_temp` (1/16 degC) |
| 10 | 2 B | `stop_temp` (1/16 degC) |
| 12 | 2 B | `overheat_temp` (1/16 degC) |
| 14 | 1 B | `min_pwm` |
| 15 | 17 B | Reserved, zero |

The record is 32 B. It has no separate CRC; the block CRC covers it. The user
requirement is that CRC is a property of the block, not of the record. [C]

#### 5.12.3 Block layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 32 B | Record |
| 32 | 92 B | Padding, left erased (`0xFF`) |
| 124 | 4 B | CRC-32 of bytes 0-123 |

Only the record and the CRC are programmed; the padding remains `0xFF` and is
included in the CRC calculation. This keeps the write short and avoids
programming erased bytes.

A block is committed only after:

1. The record and CRC are written.
2. A read-back verifies the CRC.
3. The corresponding bitmap bit is cleared from 1 to 0.

If power is lost before step 3, the block remains free and the previous record
remains valid. If the read-back fails, the bit stays free; the block may be
retried or skipped. Bad-block management is open. [O]

#### 5.12.4 Superblock layout

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 B | Magic |
| 4 | 2 B | Merged state/sequence |
| 6 | 2 B | Data-block bitmap |
| 8 | 120 B | Reserved |

- Sequence values:
  - `0xFFFF`: formatted but not active, or format-complete.
  - `0x0000`: invalid/reserved.
  - `0x0001`-`0xFFFE`: valid.
  - `0xFFFE` wraps to `0x0001`.
- The sequence is compared circularly, not as a numeric maximum. Sixteen bits
  are enough because the flash capacity limits the number of live clusters;
  the width is not tied to lifetime erase/write counts.
- Bitmap: `1` = free, `0` = used. Only data blocks are represented, not the
  superblock. Format leaves all bits `1`; unused high bits remain `1`.
- The bitmap is updated by clearing bits. NOR flash can only clear bits without
  an erase, so this is safe.
- The superblock has no CRC. Validity is established by the magic, a valid
  sequence and a bitmap consistent with the CRC-valid data blocks. A
  superblock CRC would conflict with in-place bitmap updates. [P]

#### 5.12.5 Write sequence

1. Acquire the recorder write lock.
2. If undervoltage is active, refuse the write and wait for release.
3. Select the active cluster:
   - Valid magic.
   - Sequence in `0x0001`-`0xFFFE`.
   - Bitmap has at least one used block (not all bits `1`).
   - At least one CRC-valid data block.
   - Circular-newest sequence wins.
4. Find the first free data block (first `1` bit in the bitmap).
5. If no free data block exists:
   - Choose a formatted inactive cluster (valid magic, sequence `0xFFFF`).
   - If none exists, erase a non-active cluster and immediately write its
     superblock with `0xFFFF` and an all-`1` bitmap.
   - Activate it by writing the next circular sequence.
   - Write the current record to its first data block and commit it.
   - After the new cluster has a committed block, erase and reformat the old
     active cluster. This is the "recycle after active has valid data" rule. [C]
6. Write the record and CRC to the free block; verify the read-back; clear the
   bitmap bit.
7. If undervoltage occurs during step 6, let the FMC operation finish, then stop
   new writes until release.
8. Release the lock.

All non-active clusters are kept formatted (magic valid, sequence `0xFFFF`,
bitmap all `1`). Any cluster that still contains old data is erased and
reformatted as soon as the active cluster has a valid committed block.

The FMC operation uses `ENDIE` and `ENDF`; the recorder task sleeps while the
erase/program runs. It does not busy-wait. [C]

#### 5.12.6 Read and recovery

1. Scan all clusters.
2. Keep clusters with valid magic, a valid sequence and at least one CRC-valid
   data block. A cluster with no valid block is not a candidate.
3. Choose the circular-newest sequence among the candidates. This automatically
   falls back to an older cluster if the newest cluster has no valid block.
4. Within that cluster, choose the highest-index used block with a valid CRC.
   Writes are sequential within a cluster, so the highest valid index is the
   newest record.
5. If the highest block fails CRC, fall back to the next lower used block with
   a valid CRC. This is the block-level rollback rule. [C]
6. After a fallback, rewrite the recovered record to the next free block (or
   to a new cluster if the active cluster has no free block), so the active
   cluster has a fresh committed copy. This rewrite is subject to the write
   lock and the undervoltage write block.
7. If no candidate cluster yields a valid record, use build defaults and raise
   a warning or severe storage fault. The exact level is open. [O]

The previous cluster is not retained once the new active cluster has a valid
record. Rollback is only between blocks inside the active cluster. [C]

#### 5.12.7 Power-loss cases

| Power lost during | Result on next boot |
| --- | --- |
| Data block write, before bitmap clear | Block still free; previous record valid; block may be reused |
| Data block read-back / before bitmap clear | Same |
| After bitmap clear | New record committed; CRC validates it |
| New cluster activation, before first data block | New cluster has no used blocks (all bits `1`) and is ignored; old cluster remains active |
| New cluster first data block, before bitmap clear | Same; old cluster remains active |
| After new cluster commit, before old cluster erase | Two valid clusters; circular-newest sequence wins |
| Old cluster erase/format | New cluster is valid and active |

#### 5.12.8 Write triggers and locking

- Console `param set` updates RAM and publishes a snapshot. `param save`
  writes a record. The exact split is open. [O]
- Self-test persists a changed `min_pwm` if the change is at least 2 percentage
  points. [P]
- A single recorder write lock serializes console writes and self-test
  persistence.
- Status reads do not take the recorder lock; they read the published
  parameter snapshot.
- Undervoltage does not wait for the lock. It cuts the fans first, then lets the
  current FMC operation finish and blocks new writes.

### 5.13 Parameter manager

- Holds the current parameter set and a published immutable snapshot.
- On boot, loads the newest valid record. If none is valid, uses build defaults
  and reports a warning.
- Validates every `param set` before publishing it:
  - `stop_temp < target_temp < overheat_temp`.
  - `max_rpm` in range.
  - Temperatures in the allowed range.
  - `min_pwm` learned value in 0-100.
- Rejects invalid values with a console error; the old value remains active.
- Persists `max_rpm`, `target_temp`, `stop_temp`, `overheat_temp` and the
  learned `min_pwm`. The tach pulse rate is fixed by the fan standard and is
  not stored.
- A factory-default build must define safe values for its fan model. The actual
  defaults are open. [O]

### 5.14 Watchdog

- Use the independent watchdog (`FWDGT`), not the SysTick or a general timer.
- Proposed timeout: 2 s. [P]
- Disabled during startup until the gate and initialization are complete. [C]
- After startup, a monitor task feeds the watchdog only when every critical task
  has checked in within its window. A hung task causes a reset. The exact
  check-in protocol is open. [O]
- On a watchdog reset, the EN pins return to high-Z and the fans turn off. The
  startup gate and self-test run again.
- The 322 ms page erase/program fits inside a 2 s timeout, but the feed policy
  must account for a busy recorder task. Since the recorder runs at low
  priority, the other tasks still run. [P]
- Reading and reporting the reset cause is proposed. [P]

---

## 6. State machines

### 6.1 System state

| State | Entry | Exit | Actions |
| --- | --- | --- | --- |
| `Reset` | Power-on or watchdog reset | Startup assembly completes | EN high-Z, PWM high-Z; fans off |
| `SafeInit` | `main` starts | Clock, GPIO, LEDs, EXTI and system timer initialized | Set EN high and PWM low latches; configure outputs; READY blink |
| `PowerGate` | `SafeInit` done | `POWER_LOW` high for 100 ms | Keep fans off; READY blink; wait; no remaining peripheral init |
| `Init` | Gate passes | Remaining peripherals and parameters loaded | Timers, UART, 1-wire, recorder init; load parameters; console service still disabled |
| `SelfTest` | `Init` done | Test passes/warns/fails or aborts | Sequential fan test; READY solid or blink as appropriate |
| `Run` | Self-test done | Undervoltage or reset | Normal control; console available; watchdog enabled |
| `Undervoltage` | PA15 low | Release gate passes | Fans off; no new writes; READY blink; FAULT other faults |
| `FaultFull` | Severe fault | Fault recovery | Fans `Full`; FAULT solid; console available |

`FaultFull` is a convenience view of `Run` with a severe fault. The system can
still serve consoles and run self-test in this state.

State notes:

- Undervoltage can be entered from any state. The ISR cuts the fans before the
  state machine updates.
- After undervoltage release, the system returns to `PowerGate`, then `Init`
  (or a reduced re-init) and `SelfTest`. It does not restore the previous
  speed. [C]
- A watchdog reset always starts at `Reset`.

### 6.2 Fan channel state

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
  attempt. The fault remains until a successful self-test.

### 6.3 Self-test state

| State | Actions | Exit |
| --- | --- | --- |
| `Idle` | No test | Trigger |
| `Prepare` | Save commands; check undervoltage | Abort or next fan |
| `StartSearch` | Stop one fan, start at `min_pwm`, search upward | FG found or severe |
| `Ramp` | Step to 100% with anti-inrush rules | Stable or timeout |
| `Settle` | Wait for 1 s change <2% `max_rpm`, hold 2 s | Measure |
| `Measure` | Compute RPM and classify | Record result; next fan |
| `Restore` | Restore the fan's prior command | Next fan or done |
| `Done` | Summarize; update `min_pwm`; set fault level | Idle |
| `Aborted` | Undervoltage or cancel; restore commands | Idle |

### 6.4 Command arbitration

The fan control layer receives requests from several sources. The effective
command is selected in this order:

1. Undervoltage: `Off`.
2. Severe fault (sensor group, fan damage, self-test severe): `Full`.
3. Overtemperature: `Full`.
4. Self-test: its per-fan override; other channels keep the underlying command.
5. Normal temperature command: `Off` or `Percent(p)`.

If two conditions produce the same fan command, the higher-priority condition
still determines the LED and recovery behavior. A self-test override is the
only case where a lower-priority source may temporarily change the fan command
while a higher-priority fault remains active.

---

## 7. Interfaces and data structures

These are design-level definitions. Names and layout are not final until the
implementation review.

```cpp
enum class FanMode : uint8_t
{
    Off,
    Percent,
    Full,
};

struct FanCommand
{
    FanMode mode;
    uint8_t  percent;
};

enum class FaultLevel : uint8_t
{
    None,
    Warning,
    Severe,
};

enum class SensorGroupStatus : uint8_t
{
    Ok,
    Warning,
    Severe,
};

struct SensorGroupReading
{
    SensorGroupStatus status;
    int16_t           average;       // 1/16 degC
    uint8_t           valid_count;
    uint8_t           total_count;
};

struct FanTelemetry
{
    uint16_t rpm;
    uint8_t  pwm_percent;
    bool     fg_valid;
    bool     damaged;
};

struct Parameters
{
    uint16_t max_rpm;
    int16_t  target_temp;   // 1/16 degC
    int16_t  stop_temp;     // 1/16 degC
    int16_t  overheat_temp; // 1/16 degC
    uint8_t  min_pwm;
};

struct FaultState
{
    FaultLevel sensor_ctrl;
    FaultLevel sensor_env;
    FaultLevel fan;
    FaultLevel self_test;
    bool       over_temperature;
    bool       undervoltage;
};

struct SystemStatus
{
    SensorGroupReading ctrl;
    SensorGroupReading env;
    FanTelemetry       fans[5];
    Parameters         parameters;
    FaultState         faults;
    uint32_t           uptime_ms;
};
```

Interfaces:

- `fan_control::set_command(FanCommand)` is the only normal control input.
  The fan layer handles per-fan loops and ramps.
- `fan_control::get_telemetry()` returns a snapshot for the console.
- `controller::get_status()` returns a published snapshot for the consoles.
- `recorder::load(Parameters&)` and `recorder::save(const Parameters&)`
  perform the persistent operations. `recorder::is_busy()` reports an active
  FMC operation.
- `sensors::read_group(...)` returns the latest group result; the sensor task
  owns the bus transactions.
- `schedule::WaitSet` is the only waiting primitive. There are no callbacks.

---

## 8. Resource and timing budget

| Resource / timing | Value | Status |
| --- | --- | --- |
| Core clock | 80 MHz | C |
| PWM period | 40 us (25 kHz) | C |
| FG capture resolution | 10 us | C |
| SysTick | 1 ms | C |
| Fan speed loop | 100 ms | P |
| Temperature control | 5 s | P |
| Sensor conversion | 750 ms | C |
| Sensor sample period | 1 s | P |
| Temperature filter | 10 s EMA | P |
| Control deadband | +/-0.5 degC | C |
| Stop/overheat hysteresis | 2 degC | C |
| Startup grace, 120 mm fan | 3 s | P |
| Startup grace, 150 mm fan | 5 s | P |
| Running FG loss | `max(1 s, 5 * last period)` | P |
| Self-test stability | 1 s change <2% `max_rpm`, hold 2 s | P |
| Self-test per-fan timeout | 10 s | P |
| Self-test pass / warn / severe | >=85% / 70-85% / <70% of `max_rpm` | P |
| Restart hysteresis | `min_pwm + 5` percentage points | P |
| Anti-inrush step | 5%, settle or 2 s | P |
| Undervoltage gate | 100 ms continuous high | C |
| Flash page erase + program | about 322 ms | P |
| Watchdog | 2 s | P |
| Recorder region | last 16 KB | P |

Flash and SRAM budgets are not frozen. The implementation must produce a map
file and a stack-usage report, then adjust the task stacks, heap and recorder
region. No dynamic allocation is allowed in the control path.

---

## 9. Verification and acceptance

### 9.1 Build and static checks

- CMake configure and build with the local `arm-none-eabi-g++` 16.2.0.
- Link with `-nostdlib` and `-lgcc`; no undefined symbols.
- `arm-none-eabi-size` reports flash and SRAM usage.
- Map file reviewed; recorder region does not overlap code or data.
- `-fstack-usage` reviewed for every task and ISR.
- `clang-format` and `clang-tidy` clean for new sources.
- No host STL, no libstdc++, no newlib, no CMSIS/GD32 SDK.
- No dynamic allocation in ISRs or the fan fast path (review and grep).

### 9.2 Bench tests

| Test | Acceptance |
| --- | --- |
| Reset safe state | All EN high, all PWM 0 after firmware configures outputs; no fan starts before PWM is set |
| PWM frequency | 25 kHz +/-1% on all five channels |
| PWM duty | 0% and 100% verified at the fan connector |
| EN polarity | Low enables, high disables; no glitch at reset |
| FG capture | Known fan RPM matches within +/-2% using two tach pulses per revolution |
| UART consoles | Both consoles work simultaneously at 115200 8N1 |
| Console locking | Two writers serialize; reads do not block |
| 1-wire enumeration | At least three sensors on each bus, correct ROM IDs and CRC |
| Sensor consensus | All-agree, one-outlier, two-outlier and missing-device cases |
| Self-test pass | All fans >=85% `max_rpm`, pass reported |
| Self-test warning | 70-85% fan produces warning and FAULT blink |
| Self-test severe | <70% or no FG produces severe and `Full` |
| `min_pwm` learning | Stored value changes only when the learned value changes by >=2 points |
| Self-test cancel | Console-triggered test cancels and restores commands |
| Overtemperature | `Full` at threshold, clears at threshold -2 degC |
| Stop temperature | `Off` at threshold, restarts at threshold +2 degC |
| Undervoltage cutoff | All EN high and PWM 0; target <1 ms after PA15 low |
| Undervoltage gate | Release only after 100 ms continuous high; any low resets |
| Undervoltage restart | Gate + self-test rerun; previous speed not restored |
| Writes at normal voltage | Fans keep running during recorder write |
| Recorder power loss | Latest valid record recovered at every interruption point |
| Watchdog | Hung task causes reset; fans off after reset |

### 9.3 Hardware-in-loop tests

- The actual build fan, a standard-compliant four-wire model, at 24 V.
- Start behavior from stop at the learned `min_pwm`; verify no stall.
- Tach frequency at a known RPM matches the two-pulses-per-revolution standard
  within +/-2%; a non-compliant fan is out of scope.
- Low-voltage threshold and hold-up measured with a variable supply.
- Flash erase/program current and fetch-stall behavior measured; decide whether
  the vector table and PA15 ISR must move to SRAM.
- 1-wire bus with three sensors and with two sensor boards (more than three
  devices).
- Thermal response of the adaptive loop in the actual cabinet.
- SWD flash and GDB connection with GDLink V3.

No test suite or CI exists. Firmware changes must be built and flashed locally
before being reported as done.

---

## 10. Open issues

| ID | Issue | Proposed resolution | Needed |
| --- | --- | --- | --- |
| OI-01 | Recorder geometry: cluster/block/record sizes and region | 1 KB cluster, 128 B block, 32 B record, last 16 KB | Freeze after flash budget |
| OI-02 | Recorder CRC polynomial | CRC-32 (ISO-HDLC) | Confirm or choose CRC-32C |
| OI-03 | Superblock has no CRC; bitmap updates cannot refresh a CRC | Validate by magic, sequence and data-block CRC | Confirm |
| OI-04 | Active-cluster corruption / no free cluster | Fall back to next-newest cluster; format a free cluster | Define behavior when all clusters are invalid |
| OI-05 | Bad-block handling | Leave the failed block free; retry or skip | Define policy |
| OI-06 | `param set` vs `param save` persistence split | `set` updates RAM, `save` writes flash | Confirm |
| OI-07 | Parameter defaults and ranges | Table in Section 3.3 | Provide per-build defaults |
| OI-08 | Exact console command syntax and line editing | Section 5.3 baseline | Confirm |
| OI-09 | Power-on self-test cancelability | Not cancelable; console test cancelable | Confirm |
| OI-10 | Overtemperature/stop source | CTRL only; ENV modifies aggressiveness | Confirm or use max(CTRL, ENV) |
| OI-11 | Sensor consensus for more than three devices | Largest mutually-consistent set | Define outlier count and warning rule |
| OI-12 | Transient sensor CRC/read failure threshold | 1-2 failures warning, 3 severe; missing device is immediately severe | Confirm |
| OI-13 | Self-test step profile and settle criterion | 5%/2 s normal; faster emergency profile | Bench tuning |
| OI-14 | Adaptive loop gains and adaptation law | Gain scheduling + oscillation detector | Tune and define acceptance metrics |
| OI-15 | ENV aggressiveness formula | `clamp(1 + max(0, T_env - target)/10, 1, 2)` | Confirm |
| OI-16 | Runtime fan saturation threshold | Detect "cannot reach target" separately from damage | Define threshold/timeout |
| OI-17 | Watchdog timeout and feed policy | 2 s, monitor task with check-ins | Confirm |
| OI-18 | FPU ABI | Hard-float recommended | Confirm; enable CP10/CP11 |
| OI-19 | Stack sizes and heap budget | Measure from map and stack usage | After first build |
| OI-20 | Flash fetch stall during erase/program | Measure; move vector table and PA15 ISR to SRAM if needed | Board test |
| OI-21 | Low-voltage response target | 1 ms from PA15 edge to EN high | Confirm and measure |
| OI-22 | AFC1524DG current rating | Tach PPR is fixed at 2 by the fan standard; verify the current rating on the actual fan label/datasheet | Hardware check |
| OI-23 | Console baud/format | 115200 8N1 | Confirm |
| OI-24 | Fault indication for overtemperature | FAULT solid | Confirm |
| OI-25 | New 1-wire device after enumeration | Re-enumerate and warn | Define policy |
| OI-26 | Self-test behavior of the channels not under test | Keep their current command or fault `Full` | Confirm; alternative is to stop all five |
| OI-27 | Consistent-set definition for three sensors | Median within 1 degC | Confirm median vs max-min/pairwise |

---

## 11. Change log

| Version | Date | Change |
| --- | --- | --- |
| 0.1 | 2026-12-06 | First consolidated requirements and design draft for review |
| 0.2 | 2026-12-06 | State the four-wire fan standard as the purpose; fix the tach rate at two pulses per revolution and remove it from the parameters and record |
