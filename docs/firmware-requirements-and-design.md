# Fan Controller Firmware - Requirements and Design

**Status:** Draft v0.23 for review. This document does not approve implementation.
**Date:** 2026-12-08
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
two identical serial consoles with the owner-specified command set, runs an
interactive factory hardware test, reports state through the front-panel
LEDs, persists its parameters in the internal flash, and protects the fans and
the flash write path against input undervoltage.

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
| Sensors | Exactly three DS18B20Z per group; external powered, no parasite power |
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

The R4/C4/C5 charge time constant is about 11 ms. The charge gate
`T_charge` is 100 ms, longer than the 5 tau point (about 55 ms). After any
undervoltage release, the firmware requires `POWER_LOW` continuously high for
`T_recover = T_charge + 500 ms = 600 ms` before it resumes. A low level
restarts the timer. The 500 ms is a deliberate recovery delay, not part of the
capacitor charge time. The same 600 ms gate is proposed at power-on; a shorter
cold-start confirmation may be preferred. [C for recovery, P for power-on]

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
| FR-002 | Serialize console write commands with a write lock; a second writer waits in FIFO order, except that writes are rejected with `E_BUSY` while the blocking `test fan` holds the lock or factory mode is active, and `reboot` bypasses the lock. Read commands take no lock and use immutable snapshots. | C |
| FR-003 | READY LED: off before LED initialization; blinking when the power state is uncertain or the input is low; solid when the firmware is ready. Active-low. | C |
| FR-004 | FAULT LED: off when normal; 1 Hz 50% blink for a warning; solid for a severe fault. Active-low. A severe fault forces all fans to `Full`. | C |
| FR-005 | Read two independent temperature groups, ENV and CTRL. Each group contains exactly three DS18B20Z devices on one 1-wire bus. Enumerate ROM IDs every cycle, use CRC8 and 12-bit conversions. | C |
| FR-006 | Apply the pairwise sensor consensus rules in Section 5.5 with exactly three devices per group and a 1 degC tolerance. All three pairs consistent: average. One consistent pair: warning, average that pair. Two consistent pairs: warning, use the common device. No consistent pair: severe. A missing device is immediately severe for the whole group; CRC/read failures are retried before the group is declared damaged. | C |
| FR-007 | Drive five fan channels with 25 kHz PWM and FG tach feedback. The P-FET enable is on/off only and is never used as a PWM stage. | C |
| FR-008 | Expose exactly three fan commands to the temperature layer: `Off`, `Percent(p)` and `Full`. `Percent(0)` is not `Off`; `Percent(100)` is not `Full`. | C |
| FR-009 | Close the speed loop per fan from FG-derived RPM and adjust that fan's PWM. All fans share one target speed percentage, one `nominal_rpm` and one `max_rpm`. | C |
| FR-010 | Limit inrush on upward changes by raising the five fans sequentially in small steps. Downward changes are applied immediately; no sequential down-ramp and no PWM slope limit on the way down. | C |
| FR-011 | Provide a fan self-test triggered automatically at power-on and by the console command `test fan {1\|2\|3\|4\|5\|all}`. The power-on test always covers all five fans; a console test may select one channel or all. Tests run sequentially with the anti-inrush rules. A console-triggered test is blocking and cancelable with Ctrl-C; it emits one result row for each fan as that fan completes. | C |
| FR-012 | Learn the minimum reliable start PWM during a five-fan self-test and persist it when it changes materially. A single-channel `test fan` updates only that channel's fault and does not update `min_pwm`. | P |
| FR-013 | Regulate temperature with an adaptive outer loop. There is no fixed temperature-to-RPM curve; the controller learns from feedback. ENV temperature also influences how aggressive the loop is. | C |
| FR-014 | `stop_temp` turns all fans off by opening the EN switches, not only by setting PWM to 0; `overheat_temp` bypasses the temperature loop and drives all fans to `Full`. Both use 2 degC hysteresis. Overtemperature does not light FAULT by itself. | C |
| FR-015 | Arbitrate commands by priority: undervoltage, overtemperature or severe non-fan fault, self-test, fan-related fault, normal temperature command. A self-test overrides fan-related faults because it is the means to clear them; undervoltage overrides all. The factory test is a separate mode that suspends normal arbitration except undervoltage. | C |
| FR-016 | Treat a fan with no valid FG edges while commanded to run as damaged. Any damaged fan forces all five fans to `Full`. A channel's fan fault is cleared only by a successful self-test that includes that channel: `test fan N` clears one channel, `test fan all` or the power-on test can clear all five. Other channels keep their faults. | C |
| FR-017 | On undervoltage, cut all five fan VCCs immediately by driving all EN pins high and all PWM duties to 0, without waiting for the scheduler. Do not report FG faults while stopped. | C |
| FR-018 | After undervoltage release, require `POWER_LOW` continuously high for `T_recover` = `T_charge` + 500 ms, about 600 ms; this wait satisfies the startup gate. Then rerun the automatic self-test and control. Do not restore the pre-undervoltage speed. | C |
| FR-019 | At normal voltage, flash writes do not stop the fans. At undervoltage, cut fan power first, allow the current write to finish, then block new writes until release. | C |
| FR-020 | Store parameters in a fixed-size record inside a block/cluster/superblock structure with a sequence number, a free/used bitmap and a block CRC. | C |
| FR-021 | Recover the newest valid record after a power loss; fall back between blocks within the active cluster; recycle other clusters after the active cluster has valid data. | C |
| FR-022 | Persist `name`, `nominal_rpm`, `max_rpm`, `target_temp`, `stop_temp` and `overheat_temp`. `min_pwm` is learned, not a user parameter. The tach pulse rate is fixed at two pulses per revolution by the four-wire fan standard and is not a parameter. | C |
| FR-023 | Run an independent watchdog after startup completes. A watchdog reset must leave the fans off until the startup gate and self-test finish. | C |
| FR-024 | Keep the fans off until the firmware has set a safe PWM duty and the startup gate has passed. Enable the watchdog only after initialization is complete. | C |
| FR-025 | Keep the consoles unavailable until startup is complete. The power-on self-test is part of startup and is not cancelable from a console; a later console-triggered self-test is cancelable. Input received before the console service starts is discarded and produces no response; no banner or asynchronous output is sent. | C |
| FR-026 | Report temperatures, fan RPM, PWM, fault state, undervoltage state, parameter values and test results through the consoles. `status`, `get`, `errors` and `version` are the telemetry read paths; `help` is the documentation read path. | C |
| FR-027 | Store no logs. The recorder stores parameter records only. `errors` reports only current active warnings, protections and faults, never a history. | C |
| FR-028 | Build with the local CMake and `arm-none-eabi-g++` toolchain; flash and debug with OpenOCD-GD and `arm-none-eabi-gdb -nx`. | C |
| FR-029 | Do not report a firmware change as done until it has been built, flashed and checked on the board. | C |
| FR-030 | Provide exactly the owner-specified console commands: `set`, `get`, `discard`, `reset`, `update`, `test fan`, `test factory`, `test led`, `reboot`, `version`, `status`, `errors`, `help` and `echo`. There is no other command. The factory prompt answers `yes`, `no` and `abort` are console input, not commands. | C |
| FR-031 | `reset {all\|NAME}` replaces staged values with build defaults and has no effect until `update`. `reboot` turns all fans off, returns the pins to their power-on state and resets the MCU, discarding staged values. Its response header is sent and flushed before the reset. | C |
| FR-032 | `test factory` starts the interactive factory hardware test in Section 5.14 and returns immediately. The host polls `status` for `factory_step` and `factory_prompt`, then answers the printed question with the bare tokens `yes`, `no` or `abort`, which are prompt answers and not commands. Only the factory test uses interactive question and answer; it leaves normal control disabled until reboot. It formats the recorder, but it does not write a parameter record and does not require a loopback fixture. | C |
| FR-033 | Frame every console response with CRLF line endings. The first line is `OK,<port>,<echo>#<CRC32>` or `FAILED,<port>,<echo>#<CRC32>`, where `<port>` is `USART0` or `USART1`, `<echo>` is the original input line with the optional command checksum suffix removed and encoded as an RFC4180 field, and `<CRC32>` is eight uppercase hexadecimal digits with no prefix. Unescaping `<echo>` must reproduce that input byte for byte, including case and any leading or trailing whitespace. The CRC is CRC-32/ISO-HDLC over the exact header bytes through the end of the echo field, excluding the final `#` and the CRC field. Every line except the terminating blank line carries exactly one response checksum; a blank line terminates the response. | C |
| FR-034 | CSV response bodies start with one column-name row that names the data fields; the checksum is not a CSV column. The column-name row and every data row end with `#<CRC32>`, and each CRC covers the exact bytes preceding the final `#`. Fields use RFC4180 quoting. A `FAILED` body is one `code,message#<CRC32>` row without a column-name row. A `help` body is plain text with one `#<CRC32>` suffix per line. | C |
| FR-035 | Outside the factory-test questions, send no prompt, boot banner, unsolicited line or broadcast. The host polls `status` for progress. `test fan` blocks only the issuing console and streams one result row per fan; `test factory` returns after starting and is polled, its questions are printed on the control console, and its UART step prints a fixed string on the other console. | C |
| FR-036 | `help [COMMAND]` prints the command overview, or the syntax for one command. `echo {on\|off}` controls local echo separately on each console and is never persisted; the default is on [P]. | C |
| FR-037 | Provide `test led {ready\|fault} {on\|off\|blink\|untest}` to force one front-panel LED for bench testing and return it to automatic control. The override lasts until `untest`, reboot, or entry into self-test, factory mode or undervoltage. | C |
| FR-038 | Accept an optional trailing `#<CRC32>` on every command and factory prompt answer with the same CRC-32/ISO-HDLC rule as responses: after the line terminator is removed as framing, the CRC input is the exact content before the final `#`, byte for byte, with no trimming, case folding or other modification; the eight hex digits are accepted in either case. A mismatch rejects the input with `E_CHECKSUM`; the command is not executed and the prompt answer is not applied. A `#` followed by a different number of hex digits is not a checksum and the line fails normal parsing. A line without a suffix remains valid; the plain form is the human form for terminal use, the checksummed form is the machine form for host software. | C |

### 3.2 Non-functional requirements

| ID | Requirement | Status |
| --- | --- | --- |
| NFR-001 | The control path must not block on console output, flash or 1-wire transactions. Long operations run in lower-priority tasks. | C |
| NFR-002 | The undervoltage reaction must be immediate and independent of the scheduler. The design target is all EN pins high within 1 ms of the PA15 falling edge, subject to the flash-fetch behavior in Section 10. | C |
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
| `name` | string | 0-16 chars, `0x21`-`0x7E`, no `#` [P] | empty, unnamed | Host-assigned device name; case-sensitive; never affects control |
| `nominal_rpm` | u16, RPM | 500-20000 [P] | Fan nameplate, per build [O] | Nameplate rated speed; health and aging reference |
| `max_rpm` | u16, RPM | 500 to `nominal_rpm` [P] | `nominal_rpm` [P] | User-set maximum speed in normal, non-overheat operation; the 100% target of normal control; `Full` bypasses it |
| `target_temp` | i16, 1/16 degC | -20 to 100 degC [P] | 27 degC [C] | Control target; first-build server-intake profile |
| `stop_temp` | i16, 1/16 degC | -20 to `target_temp` [P] | 10 degC [C] | Fans turn off at or below this value |
| `overheat_temp` | i16, 1/16 degC | `target_temp` to 125 degC [P] | 35 degC [C] | Fans go to `Full` at or above this value; FAULT stays off |

Learned values:

| Parameter | Type / unit | Range | Source | Notes |
| --- | --- | --- | --- | --- |
| `min_pwm` | u8, percent | 0-100 | Self-test | Minimum reliable start PWM with margin |

The tach pulse rate is not stored. The four-wire fan standard defines two
tachometer pulses per revolution, so the firmware uses a compile-time constant
`FAN_FG_PULSES_PER_REV = 2`.

Validation rules:

- `stop_temp < target_temp < overheat_temp`.
- The 2 degC hysteresis bands occupy `stop_temp + 2 degC` (restart) and
  `overheat_temp - 2 degC` (overheat release). Keep `target_temp` at least
  2 degC above `stop_temp` and at least 2 degC below `overheat_temp` so the
  target does not sit inside either band. A larger gap is fine and is expected
  for a slow thermal load. [C]
- A server-intake profile of `stop_temp` 10 degC, `target_temp` 27 degC and
  `overheat_temp` 35 degC is the first-build default. [C]
- `max_rpm <= nominal_rpm`. `max_rpm` defaults to `nominal_rpm` unless the
  build deliberately derates normal operation. [P]
- `max_rpm` is the normal-operation 100% target, not a physical speed limit.
  `Full` drives 100% PWM and may exceed `max_rpm`. A fan that exceeds
  `nominal_rpm` at 100% PWM is acceptable; the control target is temperature.
- `nominal_rpm` is the health reference. The self-test and the aging
  classification compare the measured 100% PWM speed against `nominal_rpm`,
  not against `max_rpm`.
- All five fans must be the same standard-compliant model. One `nominal_rpm`
  and one `max_rpm` apply to all channels.
- `name` is a case-sensitive token of 0-16 visible ASCII characters
  (`0x21`-`0x7E`) excluding `#`; `set name` requires 1-16 characters, and
  `reset name` stages the empty default. The name identifies the device to the
  host and never affects control, health or fault decisions. [P]

### 3.4 Out of scope

- Bootloader, firmware update and flash partitioning beyond the recorder region.
- Persistent logging or telemetry history.
- Fan model auto-detection.
- Fans that do not implement the four-wire PC/server fan interface, including
  non-standard tach pulse counts and non-PWM speed inputs.
- Current sensing, fuse-state sensing or fan-voltage sensing.
- Mass production: production-line fixtures, provisioning and factory
  parameter-record writing. `test factory` formats the recorder and uses a
  fixed output string confirmed on the control console instead of a loopback
  fixture.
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
| FPU | Hard-float: `-mfpu=fpv4-sp-d16 -mfloat-abi=hard` for all code; startup enables CP10/CP11 in `SCB->CPACR`. [C] |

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
| `control` | 3 | 30 s timer, sensor results, fault events | Temperature filter, adaptive outer loop, `Off`/`Percent`/`Full` request |
| `sensor` | 4 | 1 s timer, 1-wire completion | ROM enumeration, convert/read cycles, consensus, group status |
| `factory` | 5 | `test factory` request, console input, step timers, prompt answers | Polled factory sequence; owns the fan outputs while factory mode is active |
| `console` | 6 | USART DMA/IDLE events | Line parsing, command execution, status formatting |
| `recorder` | 7 | Write requests, FMC completion | Block/cluster writes, recovery, parameter persistence |
| `led` | 8 | 100 ms timer | READY/FAULT blink patterns |
| `idle` | 9 | Always ready | Sleep/WFI when no task is ready |

The scheduler must handle equal-priority tasks deterministically. The exact
policy (FIFO or round-robin within a priority) is open. [O]

While factory mode is active, the `fan` task hands the fan outputs to the
`factory` task and does not drive them. [P]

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
   continuously high for the gate period. The undervoltage-recovery gate is
   `T_recover = T_charge + 500 ms`, about 600 ms [C]; the cold power-on gate is
   600 ms proposed [P]. If it is low, keep all fans off and keep READY blinking.
   Any low level restarts the timer. This is a blocking startup step: do not
   initialize the remaining peripherals or start the self-test before it
   passes.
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
    fans, and return to the gate state after release. The 600 ms release wait
    satisfies the gate; do not wait twice. Do not resume the previous speed or
    the interrupted self-test.

### 4.8 Fault model and priority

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
| Console | 115200 8N1 [C] |

The 80 MHz core clock is the 8 MHz HXTAL multiplied by the PLL, so its relative
frequency error is the crystal's; the PLL adds no static frequency error. The
board crystal is X1, YXC `X32258MOB4SI` (YSX321SL series): +/-10 ppm at 25 degC
and +/-20 ppm over -40 to +85 degC. At 80 MHz this is +/-800 Hz and +/-1.6 kHz,
or 0.6-1.2 ns over a 60 us 1-wire slot. The internal IRC8M is not used as the
system clock, so the time base has no RC drift. [C]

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

#### 5.3.1 Physical layer and service

- Two identical consoles: USART0 on PA9/PA10 and USART1 on PA2/PA3.
- 115200 8N1, no flow control. [C]
- DMA for TX and RX. The DMA completion/IDLE interrupt posts an event; the
  console task drains the ring buffer.
- Input is line-based. A line ends with CRLF; a lone LF is also accepted for
  bench terminals. Lines are at most 96 characters excluding the terminator.
  Empty and whitespace-only lines are ignored and produce no response.
  Backspace deletes the last character; Ctrl-C clears the current line and
  cancels a running test. There is no command history and no line editing
  beyond backspace. [P]
- A command may optionally end with `#<CRC32>`, using the same checksum rule
  as responses; Section 5.3.2 defines the coverage and the rejection
  behavior. The plain command is the human form for terminal use; host
  software appends the checksum so corrupted input is rejected instead of
  executed. [C]
- Keywords, parameter names and subcommand words are case-insensitive. Tokens
  are separated by whitespace. [C]
- Outside factory mode the firmware sends no prompt, boot banner, unsolicited
  line or broadcast; the host polls `status` for progress. In factory mode only,
  it prints one plain-text question on the control console for each active
  `factory_prompt` and, during the UART step, a fixed test string on the other
  console. Section 5.14 defines these lines. [C]
- The console service is unavailable until startup completes. The power-on
  self-test is part of startup and is not cancelable from a console. Input
  received before the console service starts is discarded and produces no
  response; the host retries later. A console-triggered test later is
  cancelable. [C]
- Write commands acquire one global write lock. A second writer waits in FIFO
  order, except during `test fan` or factory mode, where another writer is
  rejected with `E_BUSY`. The factory prompt answers `yes`, `no` and `abort` in
  Section 5.3.6 are the only writes accepted in factory mode. Read commands and
  console-local settings take no lock; they read an RCU snapshot or local
  state. [C]
- Fault handling and undervoltage status bypass the lock. A low-voltage event
  must never wait for a console command. Ctrl-C is a control character, not a
  command, and is accepted on both consoles without the lock. [C]
- `echo on` and `echo off` are per console and are not persisted. The default
  after reset is on. [P] With echo on, the console echoes printable input,
  backspace and the CRLF; with echo off, it echoes nothing. Local echo is
  separate from the header echo field, which always carries the command text.
  The response is sent in both cases. A host that needs a clean stream sends
  `echo off` first and ignores the echoed command before the first response
  header.

#### 5.3.2 Response framing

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

#### 5.3.3 Command set

| Command | Syntax | Lock | Action |
| --- | --- | --- | --- |
| `set` | `set NAME VALUE` | W | Stage one parameter value; no effect on running control until `update` |
| `get` | `get {NAME...\|all}` | R | Print the named readable values, or the whole set listed in Section 5.3.4 |
| `discard` | `discard {NAME\|all}` | W | Drop the staged value of one parameter, or the whole staged set |
| `reset` | `reset {all\|NAME}` | W | Stage build defaults for all parameters or one parameter; `update` is required |
| `update` | `update` | W | Validate the staged set, write and verify a record, publish it and clear the staged set |
| `test fan` | `test fan {1\|2\|3\|4\|5\|all}` | W | Run the blocking self-test; `all` updates `min_pwm` and all fan faults, a single channel updates only that channel's fan fault |
| `test factory` | `test factory` | W | Start the interactive factory hardware test; its printed questions are answered with `yes`, `no` or `abort`, which are not commands; Section 5.14 |
| `test led` | `test led {ready\|fault} {on\|off\|blink\|untest}` | W | Force one front-panel LED for bench testing, or return it to automatic control; Section 5.10 |
| `reboot` | `reboot` | none | Turn all fans off, return the pins to their power-on state and reset the MCU |
| `version` | `version` | R | Print firmware version and build information |
| `status` | `status` | R | Print the system, settings, temperature, fan, fault, test, factory and recorder state |
| `errors` | `errors` | R | Print current active warnings, protections and faults only |
| `help` | `help [COMMAND]` | R | Print the command overview, or the syntax of one command |
| `echo` | `echo {on\|off}` | local | Enable or disable local echo on this console |

`reboot` is accepted without the write lock because it cuts fan power itself.
It cancels a running test, waits for an in-flight FMC operation to finish,
flushes the response and resets. [C]

Every command in this table may carry the optional `#<CRC32>` suffix defined
in Section 5.3.2; the syntaxes above omit it. [C]

The user parameter names are `name`, `nominal_rpm`, `max_rpm`, `target_temp`,
`stop_temp` and `overheat_temp`. The read-only names accepted only by `get`
are `min_pwm`, `ctrl_temp`, `env_temp` and `fan1_rpm` to `fan5_rpm`. RPM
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
every command. Section 5.3 remains normative.

#### 5.3.4 Parameter commands

`get` returns a `name,value,staged` body. Each row holds the active value and
the staged value, or an empty staged field when none exists; live values never
have a staged field.
`get all` prints the six user parameters in the order `name`, `nominal_rpm`,
`max_rpm`, `target_temp`, `stop_temp`, `overheat_temp`, then the learned
`min_pwm`, then `ctrl_temp`, `env_temp` and `fan1_rpm` to `fan5_rpm` in
channel order.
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
| `all` | `no` | `yes` | `yes` | `yes` | Keyword, not a parameter |

`set` takes exactly one user parameter and one value. `get` takes `all` or one
or more readable names. `reset` and `discard` take `all` or exactly one user
parameter. The read-only names `min_pwm`, `ctrl_temp`, `env_temp` and
`fan1_rpm` to `fan5_rpm` are rejected by `set`, `reset` and `discard`; `all`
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
  `no staged value#<CRC32>`. `discard` without an
  argument, a read-only name such as `min_pwm`, and multiple names are errors. [P]
- Cross-parameter rules are checked at `update`, not at `set` or `reset`, so
  values can be staged in any order. The rules are `max_rpm <= nominal_rpm`,
  `stop_temp < target_temp < overheat_temp` and the 2 degC gaps in Section
  3.3. [C]
- The staged set is global to the controller, not per console. The write lock
  serializes access, and each stage, reset or discard publishes a new snapshot
  for lock-free `get`. [P]

#### 5.3.5 Self-test command

`test fan {1|2|3|4|5|all}` blocks the issuing console until the selected fans have
been tested or the test is aborted. The response is:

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
`errors`, `version`, `help` and `echo`; another write command is rejected with
`FAILED,E_BUSY` instead of waiting behind the test. Ctrl-C on either console
cancels the test. A cancel while a fan is in progress emits a `canceled` row
for that fan and no rows for untested fans. Undervoltage aborts the test,
emits a `canceled` row with detail `undervoltage` if a fan is in progress, and
ends the response. If the command cannot start because factory mode, a pending
factory confirmation, or another test is active, the header is `FAILED` with
`E_BUSY`; if undervoltage is active, it is `FAILED` with `E_STATE`. [C]

Every test updates the tested channels' fan faults: a pass clears them, a
warning or severe sets them. A single-channel test updates only that channel
and never `min_pwm`. `test fan all` updates all five and may update `min_pwm`.
For an all-channel test, the terminating blank line is sent after the
`min_pwm` decision and any resulting recorder write complete, so the host can
read the new value with `get min_pwm` as soon as the response ends. The
power-on test is not a console command and does not produce a response body.
[P]

#### 5.3.6 Factory-test command

`test factory` starts the interactive factory hardware test and returns
immediately with an `OK` header and no body. The start command changes nothing;
after confirmation the test formats the recorder as described in Section
5.12.9. It is rejected with `E_BUSY` while a console
`test fan` or another factory test is active, and with `E_STATE` outside
`Run` or `FaultFull` or during undervoltage. The factory task then enters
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
may read `status` and `errors` but its answers are rejected with
`FAILED,E_BUSY`. `abort` and Ctrl-C are accepted on both consoles. Any other
input is parsed as a normal command and follows the factory-mode rules. This is
the only interactive question-and-answer sequence in the console. [P]

The factory prompt tokens and their answers are defined in Section 5.14. Each
prompt is printed as a plain-text line on the control console, and is also
published in `status` for polling.

#### 5.3.7 Read commands

`status` returns a `key,value` body. It is a complete snapshot: every active
setting, both sensor temperatures and the speed of all five fans are included.
All keys below are always present. A comma-separated key list or a `fanN` range
in the table produces one row per key, in the order shown. Values are decimal
unless stated otherwise.

| Key | Values |
| --- | --- |
| `protocol` | Protocol version, currently `1` |
| `state` | `SafeInit`, `PowerGate`, `Init`, `SelfTest`, `Run`, `FaultFull`, `Undervoltage` or `FactoryTest` |
| `uptime_ms` | Milliseconds since reset, 64-bit decimal |
| `reset_cause` | `power_on`, `software`, `watchdog` or `other` |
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
| `factory_prompt` | `none` or the token from Section 5.14 |
| `factory_result` | `none`, `pass`, `fail` or `canceled` |
| `led_ready_test` | `auto`, `on`, `off` or `blink`; READY bench override |
| `led_fault_test` | `auto`, `on`, `off` or `blink`; FAULT bench override |
| `recorder_state` | `ready`, `empty`, `formatting` or `error` |
| `recorder_records` | Number of valid parameter records |
| `ctrl_temp` | CTRL average, degC, four decimal places, or empty when invalid |
| `ctrl_status` | `Ok`, `Warning` or `Severe` |
| `ctrl_valid` | Valid devices, 0 to 3 |
| `ctrl_total` | Enumerated devices, 0 to 8 |
| `env_temp` | ENV average, degC, four decimal places, or empty when invalid |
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

`version` returns a `key,value` body with `fw_version`, `build_date`,
`build_id` and `protocol` rows. [P]

`get`, `status`, `errors`, `version` and `help` take no write lock. [C]

`help` returns a plain-text body. With no argument it lists every command and
its syntax on one line each. `help COMMAND` prints the syntax, arguments and
effect of that command. A two-word command is written in full, for example
`help test fan`. An unknown topic returns `FAILED,E_UNKNOWN_COMMAND`. [P]

`echo on` and `echo off` change only the issuing console and are never
persisted; a reset returns both consoles to echo on. They do not take the
write lock and are available during a test or factory mode. [P]

`reboot` sends its `OK` header, flushes the UART, cuts all fans, returns the
pins to their power-on state and resets the MCU. Staged values are discarded.
It is available during a self-test or factory test and cancels them. [P]

The command set has no manual fan override. `test fan` and `test factory` are
the only commands that drive fans directly.

### 5.4 1-wire and DS18B20

- Two independent buses: CTRL on PB5, ENV on PB6. Each has a 4.7 k pull-up to
  3.3 V on the main board.
- Bit-banged 1-wire master. Timing is generated from the DWT cycle counter at
  80 MHz (12.5 ns per cycle); the time-base accuracy is the HXTAL's, see
  Section 5.1. Do not use a TIMER2 capture channel for 1-wire delays; TIMER2 is
  fully occupied by FG capture.
- Do not run a whole transaction with interrupts disabled. Protect only each
  timing-critical edge with a bounded critical section of at most 100 us: the
  write-0 low phase, the write-1 low phase, the read-slot low phase plus its
  sample point, and the presence sample after reset release. The reset low
  phase of at least 480 us may be stretched by preemption; the DS18B20
  datasheet gives a minimum reset low time only, and release recovery is
  verified on the bench. Between slots the bus idles high and preemption is
  harmless because 1-wire has no maximum inter-slot time. [P]
- The critical section either masks all maskable interrupts for at most 100 us,
  which stays inside the 1 ms undervoltage budget, or raises BASEPRI to leave
  the PA15 undervoltage EXTI unmasked. The choice and the measured PA15 latency
  are verified with a logic analyzer. [O]
- Standard 1-wire sequence: reset/presence, ROM search, match ROM, skip ROM,
  convert T, read scratchpad, CRC8.
- DS18B20Z devices are externally powered from 3.3 V. No parasite power and no
  strong pull-up are required.
- 12-bit conversion takes up to 750 ms. The sensor task starts a conversion,
  waits, then reads all enumerated devices.
- Enumerate ROM IDs at every sensor cycle, not only at startup, so a sensor
  can be replaced while the controller runs. Exactly three devices are used per
  group. If more than three respond, the three lowest ROM IDs are used and the
  extras raise a warning; if fewer than three respond, the group is severe. A
  search table for eight devices keeps the scan bounded. [C]
- If a bus is stuck low, reinitialize the GPIO and report a bus failure. A
  stuck bus that persists counts as a group failure. [P]
- A device that is replaced between cycles is picked up by the next search.
  The group reports severe while fewer than three devices respond and recovers
  on the next complete valid read. [C]

### 5.5 Sensor group consensus

Each group produces a result with a status (`Ok`, `Warning`, `Severe`), the
average temperature and the valid/total device counts.

Baseline algorithm for the three fixed devices (pairwise rule):

1. Read all three devices. Apply CRC8 to each scratchpad.
2. A device that was enumerated but does not respond is missing: immediately
   severe for the whole group. A device that responds but fails CRC or a
   scratchpad read is retried: one or two consecutive failures raise a warning;
   three consecutive failures mark the whole group damaged and severe. [C]
3. If all three readings are valid, compare every pair: `|a-b|`, `|a-c|`,
   `|b-c|`. A pair is consistent when the difference is at most 1 degC.
4. Three consistent pairs: average all three. Status `Ok`.
5. Exactly one consistent pair: the third device is the outlier; average the
   consistent pair. Status `Warning`.
6. Exactly two consistent pairs: the device common to both pairs is the median;
   the other two straddle it and disagree with each other. Use the common
   device's value. Status `Warning`. This is the chain case.
7. No consistent pair: status `Severe`.
8. Fewer than three devices, a missing group or a bus failure: `Severe`.

The pairwise rule is confirmed. The chain-case handling is a proposal. [P]

Filtering: the group average is filtered with an exponential moving average.
A 30 s time constant is proposed so the control loop sees the thermal lag
rather than tach noise. [P]

Recovery:

- A sensor group fault clears on the next valid complete read.
- A sensor warning clears on the next consistent read.
- ENV severe and CTRL severe both force `Full` through the fault layer. [C]

The overtemperature and stop thresholds use the CTRL group only. ENV high
increases the adaptive aggressiveness and can trigger its own severe fault, but
does not directly change `stop_temp` or `overheat_temp`. [C]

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
- `Full`: 100% PWM open loop, bypass the speed loop and the `max_rpm` cap; FG is
  used only for damage detection. The actual speed may exceed `max_rpm`.
- The self-test also drives 100% PWM and may exceed `max_rpm`; it compares the
  result against `nominal_rpm` for health and aging.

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

#### 5.7.5 FG loss and fan damage

- While a channel is commanded to run (`Percent > 0` or `Full`), a missing FG
  for `max(1 s, 5 * last period)` means the channel is damaged. [P]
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

### 5.8 Self-test

#### 5.8.1 Trigger and scope

- Automatic at power-on, after the startup gate; it tests all five fans. [C]
- Console command `test fan {1|2|3|4|5|all}` during normal operation. `all` tests
  all five; a single number tests that channel. The command blocks the issuing
  console and emits one result row per fan as that fan completes. [C]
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
- `test factory` is a separate factory mode (Section 5.14). It does not run
  this self-test and the two cannot run at the same time. [C]
- A self-test has priority over fan-related faults because it is the means to
  clear them. Fan-related faults do not force `Full` during the test; the test
  drives the fan under test directly. Non-fan faults and overtemperature remain
  above the test. A channel's fan fault is retained unless that channel is
  tested and passes; a passing five-fan test can clear all five. [C]

#### 5.8.2 Per-fan procedure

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

#### 5.8.3 Learning `min_pwm`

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

#### 5.8.4 Result mapping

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

### 5.9 Temperature control

#### 5.9.1 Inputs and outputs

Inputs:

- `T_ctrl`: filtered CTRL group average.
- `T_env`: filtered ENV group average.
- `target_temp`, `stop_temp`, `overheat_temp`, `nominal_rpm`, `max_rpm`,
  `min_pwm`.

Output: one `FanCommand` for the fan control layer.

There is no temperature-to-RPM table and no fixed curve. [C]

#### 5.9.2 Baseline state machine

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
- `stop_temp` and `overheat_temp` hysteresis is 2 degC. [C]
- `min_pwm` is the learned lower clamp. The fan control layer also clamps.
- Anti-windup: if `u` is at 0 or 100 and the error pushes further, freeze the
  integrator.
- The exact `Kp`, `Ki`, `Kd` and `du_max` values are tuning parameters. [P]
- `u` is a percentage of `max_rpm`: the fan layer maps it to
  `target_rpm = u * max_rpm / 100`. `nominal_rpm` is the feedforward and health
  reference, not the normal 100% target.
- `Full` bypasses `u` and drives 100% PWM.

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
- ENV high alone does not change `stop_temp` or `overheat_temp`; both use CTRL
  only. [C]
- The aggressiveness formula is accepted provisionally and will be tuned
  during bench tests. [P]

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
  - Overtemperature does not change FAULT by itself; existing fault patterns
    remain. [C]
- Both LEDs are driven by a 100 ms LED task. The blink pattern is one second
  total (500 ms on, 500 ms off). [C]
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

### 5.11 Undervoltage supervisor

Undervoltage is the highest-priority event.

ISR path:

1. PA15 EXTI on both edges.
2. On a low level: force all five EN pins high, force all five PWM compare
   values to 0, set an atomic undervoltage flag and post the undervoltage
   event.
3. On a high level: post a release-observation event; the system task measures
   the continuous high time.

The ISR does not wait for the scheduler, the console or the recorder. The only
bounded delay it can see from firmware is the 1-wire bit critical section of at
most 100 us (Section 5.4); the 1 ms budget includes it. [P]

During early startup, before the timers are configured, the PWM pins are still
GPIO outputs latched low. In that window the ISR only needs to force EN high;
the timer compare writes take effect once the timers are running. Event posting
is skipped until the scheduler is running, but the atomic flag is always set.

Task path:

1. Confirm the low level with a short debounce (1 ms proposed). The ISR has
   already cut the fans on the edge; the debounce only affects the task-level
   state and the flash write policy. [P]
2. Stop the temperature control and any self-test. Clear both `test led`
   overrides, so READY can blink and FAULT can show the other faults.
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

The 1 ms reaction target is confirmed. The flash-fetch stall risk and the
on-board verification are open. See Section 10.

### 5.12 Recorder

#### 5.12.1 Geometry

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

#### 5.12.2 Record layout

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

#### 5.12.3 Block layout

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

#### 5.12.4 Superblock layout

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
  with 1-to-0 writes only, which NOR flash allows without an erase.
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

#### 5.12.5 Write sequence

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

The FMC operation uses `ENDIE` and `ENDF`; the recorder task sleeps while the
erase/program runs. It does not busy-wait. [C]

#### 5.12.6 Read and recovery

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

#### 5.12.7 Power-loss cases

| Power lost during | Result on next boot |
| --- | --- |
| Data block write, before bitmap clear | No bit cleared; a block whose CRC verifies counts as used and becomes the newest record, a torn block stays free and is retired on the next write; the previous record remains valid |
| Data block read-back / before bitmap clear | Same |
| After the bitmap clear in copy A, before copy B | New record committed; the 0 in copy A wins, and recovery repairs copy B |
| New cluster activation, before first data block | New cluster has no used blocks (both copies all `1`) and is ignored; old cluster remains active |
| New cluster first data block, before bitmap clear | Same as a data block write; old cluster remains active |
| After new cluster commit, before old cluster erase | Two valid clusters; circular-newest sequence wins |
| Old cluster erase/format | New cluster is valid and active |

#### 5.12.8 Write triggers and locking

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

#### 5.12.9 Factory format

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

### 5.13 Parameter manager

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
    Section 3.3). The tighter ordering and `max_rpm <= nominal_rpm` rules are
    applied at persist, not here.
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

### 5.14 Factory test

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
   console; each prompt is answered on the console defined in Section 5.3.6,
   and any other console's answer is rejected with `FAILED,E_BUSY`. [P]
3. Format: set `factory_step = format` and `factory_prompt = none`; format the
   recorder as in Section 5.12.9. A format failure is recorded and the hardware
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
   `factory_prompt = none`; exactly three devices, CRC-valid scratchpads and
   temperatures in the DS18B20 range. Missing devices or a CRC failure fails
   the bus; extra devices are a warning. [P]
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
- The watchdog stays enabled. The factory task checks in while it waits for the
  host's answer, so a long operator pause does not reset the board; a hung task
  does. [P]
- The factory test is a bench procedure. Temperature protection and normal fan
  fault handling are suspended; do not run it in a hot cabinet without
  external cooling. [P]

### 5.15 Watchdog

- Use the independent watchdog (`FWDGT`), not the SysTick or a general timer.
- The timeout is estimated during implementation from the task periods and the
  322 ms FMC operation; 2 s is a starting estimate. [O]
- Disabled during startup until the gate and initialization are complete. [C]
- After startup, a monitor task feeds the watchdog only when every critical task
  has checked in within its window. A hung task causes a reset. The exact
  check-in protocol is open. [O]
- On a watchdog reset, the EN pins return to high-Z and the fans turn off. The
  startup gate and self-test run again.
- The 322 ms page erase/program fits inside a 2 s timeout, but the feed policy
  must account for a busy recorder task. Since the recorder runs at low
  priority, the other tasks still run. [P]
- During a factory test, the factory task checks in while it waits for the
  host's prompt answer, so a long operator pause does not trip the watchdog; a
  hung task does. [P]
- Reading and reporting the reset cause is proposed. A software `reboot` is
  reported as a software reset cause. [P]

---

## 6. State machines

### 6.1 System state

| State | Entry | Exit | Actions |
| --- | --- | --- | --- |
| `Reset` | Power-on or watchdog reset | Startup assembly completes | EN high-Z, PWM high-Z; fans off |
| `SafeInit` | `main` starts | Clock, GPIO, LEDs, EXTI and system timer initialized | Set EN high and PWM low latches; configure outputs; READY blink |
| `PowerGate` | `SafeInit` done | Gate period passes | Keep fans off; READY blink; wait; no remaining peripheral init; 600 ms proposed for cold start |
| `Init` | Gate passes | Remaining peripherals and parameters loaded | Timers, UART, 1-wire, recorder init; load parameters; console service still disabled |
| `SelfTest` | `Init` done | Test passes/warns/fails or aborts | Sequential fan test; READY solid or blink as appropriate |
| `Run` | Self-test done | Undervoltage or reset | Normal control; console available; watchdog enabled |
| `Undervoltage` | PA15 low | Release gate passes | Fans off; no new writes; READY blink; FAULT other faults |
| `FaultFull` | Severe fault | Fault recovery | Fans `Full`; FAULT solid; console available |
| `FactoryTest` | `test factory` confirmed from `Run` or `FaultFull` | `reboot`, watchdog reset or undervoltage | Fans off; control disabled; interactive factory sequence driven by `status` polls and the `yes`/`no`/`abort` prompt answers; watchdog fed |

`FaultFull` is a convenience view of `Run` with a severe fault. The system can
still serve consoles and run self-test in this state.

State notes:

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
  attempt. The latched fault remains until a successful test of that channel.

### 6.3 Self-test state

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

### 6.4 Command arbitration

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

### 6.5 Factory test state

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
    FanCommand command;
    uint16_t   rpm;
    uint8_t    pwm_percent;
    bool       enabled;
    bool       fg_valid;
    bool       damaged;
};

enum class ConsolePort : uint8_t
{
    Usart0,
    Usart1,
};

enum class TestKind : uint8_t
{
    None,
    PowerOn,
    Fan,
};

enum class TestState : uint8_t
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

enum class FactoryStep : uint8_t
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

enum class FactoryPrompt : uint8_t
{
    None,
    Confirm,
    ReadyLed,
    FaultLed,
    Uart0,
    Uart1,
};

enum class FactoryResult : uint8_t
{
    None,
    Pass,
    Fail,
    Canceled,
};

enum class LedTestMode : uint8_t
{
    Auto,
    On,
    Off,
    Blink,
};

struct Parameters
{
    uint16_t nominal_rpm;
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
    FaultLevel fan[5];      // per-channel; the aggregate is the maximum
    FaultLevel factory_test;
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
    TestKind           test_kind;
    TestState          test_state;
    uint8_t            test_current_fan; // 0 = none, otherwise 1-5
    FactoryStep        factory_step;
    FactoryPrompt      factory_prompt;
    FactoryResult      factory_result;
    LedTestMode        led_ready_test;
    LedTestMode        led_fault_test;
    bool               test_active;
    bool               factory_mode;
    bool               staged;
    uint64_t           uptime_ms;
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
| 1-wire time base | DWT at 80 MHz, 12.5 ns per cycle; HXTAL accuracy | C |
| 1-wire bit critical section | at most 100 us; reset low may stretch | P |
| SysTick | 1 ms | C |
| Fan speed loop | 100 ms | P |
| Temperature control | 30 s | P |
| Sensor conversion | 750 ms | C |
| Sensor sample period | 1 s | P |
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
| Watchdog | estimated during implementation | O |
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
| UART consoles | Both consoles work simultaneously at 115200 8N1; every response ends with CRLF and a blank line |
| Console locking | Two writers serialize; writes are rejected while `test fan` or factory mode holds the lock; reads do not block; `echo on/off` is local and lock-free |
| Command set | Exactly the fourteen listed commands are accepted; unknown commands and invalid argument forms are rejected; keywords are case-insensitive |
| Response framing | Header is `OK` or `FAILED`, port, echoed original command and 8-digit uppercase CRC-32; every line except the terminating blank line ends with its own CRC; the header CRC covers the header through the echo, excluding the final `#` and CRC; the blank line terminates the response |
| Echo field | The echo is the input minus the optional checksum, encoded as an RFC4180 field; unescaping it reproduces the input byte for byte, including case, internal spacing and leading/trailing whitespace; a line with a comma, a double quote or edge whitespace is quoted |
| Command checksum | A matching trailing `#CRC` is accepted and the echo omits the suffix, so the response equals the plain command's; a wrong checksum returns `E_CHECKSUM` and the command does not run; a command without a suffix still works; `#` with a different digit count fails normal parsing |
| CRC-32 | ISO-HDLC check value for `123456789` is `0xCBF43926`; header and body rows match a host-side implementation |
| CSV body | The column-name row names the data fields and carries no `checksum` column, but ends with `#` + CRC like every data row; each row CRC covers its preceding bytes; RFC4180 quoting round-trips; `FAILED` is one `code,message#CRC` row; `help` is plain text with a per-line `#CRC` |
| No unsolicited output | No banner, prompt, broadcast or asynchronous line outside factory mode; progress is obtained only by polling `status`; factory questions are printed on the control console and the UART test string on the other console |
| Parameter staging | `set` changes no running control; `get all` and `get NAME...` print active and staged values; `discard all` drops the whole staged set and `discard NAME` drops one staged value |
| Device name | `set name cabinet-01` stages the value; `update` persists it and a reboot returns the same string from `get name`; 17 characters, whitespace, `#` and non-printable bytes are rejected at `set`; `reset name` stages the empty default; the factory format leaves the name empty |
| Get grammar | `get` without an argument, `get all NAME`, duplicate names and unknown names are rejected; multiple names print in the order given |
| Get live values | `get ctrl_temp env_temp fan1_rpm` prints the current values in the order given with an empty `staged` field; an invalid sensor average is empty; `set`, `reset` and `discard` reject the read-only names; `get all` ends with `min_pwm` followed by the live values |
| Discard grammar | `discard` without an argument or with multiple names is rejected; `discard min_pwm` is rejected; a named discard with no staged value returns the `message` body |
| Reset staging | `reset all` and `reset NAME` only stage build defaults until `update`; `update` validates, writes, verifies and publishes |
| Reboot | Header is sent and flushed; all fans stop, pins return to the power-on state, staged values are discarded and the MCU restarts |
| `test fan` selection | `test fan 1` to `test fan 5` update only that channel's fan fault and never `min_pwm`; `test fan all` updates all five channels and `min_pwm`; Ctrl-C cancels |
| `test fan` response | Header and column-name row arrive immediately; one row per fan arrives as that fan completes; the body ends with a blank line; a canceled in-progress fan gets a `canceled` row; the other console can still read |
| Single-fan fault clearing | A channel with a latched fault passes `test fan N`; only that channel's fault clears, other channels keep theirs; a warning or severe single-channel result sets that channel's fault |
| `test factory` | Start returns immediately; `status` exposes `factory_step` and `factory_prompt`; each question is printed on the control console; the bare `yes`/`no` answers apply to the current prompt; `abort` aborts; the recorder is formatted and verified empty; both LEDs on/off/blink; the other UART prints a fixed string confirmed on the control console without a loopback; EN/PWM/FG on all five fans; both sensor buses; `factory_result` PASS/FAIL; control disabled until `reboot` |
| `test factory` failure | Failed or canceled test leaves the recorder empty or partially formatted, lights FAULT solid, raises the `factory_test` fault and rejects writes and `test fan` until `reboot` |
| `test led` | `test led ready on/off/blink` and `test led fault on/off/blink` force only the named LED; `untest` returns it to automatic control; `status` reports `led_ready_test` and `led_fault_test`; entry into self-test, factory mode or undervoltage clears the override; unknown names and actions, self-test or factory use and undervoltage are rejected |
| Read commands | `status`, `get`, `errors`, `version` and `help` answer without taking the console write lock; `errors` lists only current active conditions, one `type,level,device,message` row each |
| `help` and `echo` | `help` lists all commands; `help COMMAND` prints one syntax; unknown topics fail; `echo on/off` affects only the issuing console and returns to on after reset |
| 1-wire enumeration | Exactly three sensors used per bus, correct ROM IDs and CRC; extras warned and ignored |
| 1-wire timing | With all tasks and interrupts running, reset/presence, write and read slots meet the DS18B20 timing limits; the PA15 undervoltage latency stays below 1 ms |
| Sensor replacement | Runtime replacement is picked up by the next scan and the fault clears |
| Sensor consensus | All-agree, one-outlier, two-outlier and missing-device cases |
| Self-test pass | All fans >=95% `nominal_rpm`, pass reported |
| Self-test warning | 90% to <95% reports early aging; 70% to <90% reports replace; FAULT blinks |
| Self-test severe | <70% `nominal_rpm` or no FG produces severe and `Full` |
| RPM parameter split | Normal 100% target is `max_rpm`; `Full` and self-test can exceed it; health uses `nominal_rpm` |
| Parameter validation | `max_rpm <= nominal_rpm`; out-of-range values rejected |
| `min_pwm` learning | Stored value changes only when the learned value changes by >=5 points |
| Self-test cancel | Console-triggered test cancels, emits a canceled row for the in-progress fan, restores commands and ends the response |
| Overtemperature | `Full` at threshold, clears at threshold -2 degC, FAULT stays off |
| Stop temperature | `Off` at threshold, restarts at threshold +2 degC |
| Undervoltage cutoff | All EN high and PWM 0; target <1 ms after PA15 low |
| Undervoltage gate | Release only after `T_charge` + 500 ms, about 600 ms, continuous high; any low resets |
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
- 1-wire bus with exactly three sensors, with a sensor replaced at runtime and
  with more than three devices.
- Thermal response of the adaptive loop in the actual cabinet.
- SWD flash and GDB connection with GDLink V3.

No test suite or CI exists. Firmware changes must be built and flashed locally
before being reported as done.

---

## 10. Open issues

| ID | Issue | Proposed resolution | Needed |
| --- | --- | --- | --- |
| OI-01 | Recorder geometry: cluster/block/record sizes and region | Derive from the frozen record layout; the 1 KB / 64 B / 48 B values are examples only | Freeze with the record layout |
| OI-04 | All clusters invalid after corruption | Use build defaults and report a storage warning | Decide warning vs severe |
| OI-07 | First-build RPM values | 10/27/35 degC accepted; `nominal_rpm` comes from the fan nameplate; `max_rpm` defaults to `nominal_rpm`; both ranges are 500-20000 RPM | Confirm the nameplate RPM for the build |
| OI-13 | Self-test tolerances and ramp tune | Pass >=95% of `nominal_rpm`; 90% to <95% early aging, 70% to <90% replace, <70% severe; 30 s no-stability limit; search back-off and ramp intervals need bench data | Bench tuning |
| OI-14 | Adaptive loop gains and acceptance | 30 s control period; gain scheduling + oscillation detector | Tune and define acceptance metrics |
| OI-15 | ENV aggressiveness formula | `clamp(1 + max(0, T_env - target)/10, 1, 2)` | Bench tuning |
| OI-16 | Runtime under-speed window | 2% of `max_rpm` peak-to-peak over 10 s, no fixed timeout; warning <95% of target, severe <70% of target (`Full` uses `nominal_rpm`); with `max_rpm` up to 20000 the absolute window reaches 400 RPM, so a low target may need a tighter or target-relative window; consider a long safety cap if a fan never stabilizes | Bench tuning |
| OI-17 | Watchdog timeout and feed policy | Estimate during implementation; monitor task with check-ins | Implementation estimate |
| OI-19 | Stack sizes and heap budget | Measure from map and stack usage | After first build |
| OI-20 | Flash fetch stall during erase/program | Measure; move vector table and PA15 ISR to SRAM if needed | Board test |
| OI-21 | Low-voltage response target | 1 ms from PA15 edge to EN high | Verify on board |
| OI-22 | AFC1524DG current rating | Verify the current rating on the actual fan label/datasheet | Hardware check |
| OI-28 | Pairwise sensor chain case (two consistent pairs) | Use the common device and report a warning | Confirm |
| OI-30 | Cold power-on gate | 600 ms is proposed at power-on; confirm whether a cold start should use the same gate or a shorter confirmation | Confirm |
| OI-32 | Factory fan test thresholds and timing | 100% PWM for up to 10 s until FG and stable RPM; 50% step; EN-off FG stop within 1 s; pass needs >=70% of `nominal_rpm` and a measurable RPM drop at 50% | Bench tuning |
| OI-33 | Factory recorder end state | The test formats the recorder and writes no parameter record; a completed format leaves it empty, while an abort during format may leave it partially formatted. The next boot uses build defaults | Confirm |
| OI-34 | Factory prompt and abort behavior | `test factory` starts and returns; `status` exposes `factory_step` and `factory_prompt`; each question is printed on the control console; the UART test string goes to the other console; the bare `yes`/`no` tokens answer the current prompt; `abort` or Ctrl-C aborts; the factory task checks in with the watchdog while waiting for the host | Confirm |
| OI-35 | Single-channel `test fan` side effects | Updates only the tested channel's fan fault (clears on pass, sets on warning/severe) and never `min_pwm`; other channels keep their faults | Confirm |
| OI-36 | Blocking `test fan` lock scope | The issuing console blocks and holds the write lock for the whole test; the other console may only read and may cancel with Ctrl-C; one row is emitted per completed fan | Confirm |
| OI-37 | Console protocol schema stability | Protocol version starts at 1; adding `status` keys or CSV columns is backward compatible; removing or renaming a key or changing a CRC rule requires a version bump | Confirm |
| OI-38 | 1-wire bit timing under preemption | DWT bit-banging with critical sections of at most 100 us; the PA15 EXTI is either left unmasked with BASEPRI or delayed by at most 100 us; verify all slots and the PA15 latency with a logic analyzer | Bench test |

---

## 11. Change log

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

---

## Appendix A. Console command reference

Section 5.3 is the normative definition. The table lists the fourteen
commands, their usage and the success body shape; the fenced blocks after it
are complete framed exchanges. Every response uses CRLF and a terminating
blank line; every other line, the column-name row included, ends with
`#<CRC32>`. Examples use USART0, omit the terminating blank line, and
abbreviate bodies that hold one row per item. A `#` always separates the
payload text from its CRC-32; a command may append the same `#<CRC32>` suffix
as an optional checksum, defined in Section 5.3.2. The plain command is the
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
| `status` | `status` | `key,value` column-name row and every key in Section 5.3.7 |
| `errors` | `errors` | `type,level,device,message` column-name row and one row per active condition; only the column-name row when none is active |
| `help` | `help [COMMAND]` | Plain text, one `<text>#<CRC32>` line per entry, no column-name row |
| `echo` | `echo {on\|off}` | Header only; per console and not persisted |

`set` accepts the six user parameters `name`, `nominal_rpm`, `max_rpm`,
`target_temp`, `stop_temp` and `overheat_temp`; `get` also accepts `min_pwm`,
`ctrl_temp`, `env_temp`, `fan1_rpm` to `fan5_rpm` and `all`; `reset` and
`discard` accept `all` or one user parameter and reject every read-only name.
Section 5.3.4 has the full matrix.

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
`test led` use `E_BUSY` and `E_STATE` as described in Sections 5.3.5, 5.3.6
and 5.10. `help <unknown>` returns `E_UNKNOWN_COMMAND`.
