# Fan Controller - Requirements

**Status:** Draft v0.59 for review. This document does not approve implementation.
**Date:** 2026-12-15
**Target boards:** `BoardController` (GD32F330CBT6), `BoardSensor`, `BoardPanel`
**Scope:** hardware and firmware requirements of the fan controller.
**Companion documents:** [hardware-design.md](hardware-design.md) describes the hardware; [firmware-design.md](firmware-design.md) describes the firmware.

## Decision tags

This document separates confirmed decisions from proposals and open items:

- **[C]** Confirmed in design review.
- **[P]** Proposed baseline. It is written down so it can be reviewed, but it is
  not approved yet.
- **[O]** Open. A decision or a hardware measurement is still required.

Descriptive text without a tag is context taken from the schematic, the MCU
documentation or the project instructions.

Section numbers refer to this document. A reference of the form
"design Section N" points into the firmware design document.

## Contents

- [1. Purpose and scope](#1-purpose-and-scope)
- [2. System context](#2-system-context)
- [3. Hardware requirements](#3-hardware-requirements)
- [4. Firmware requirements](#4-firmware-requirements)
- [5. Verification and acceptance](#5-verification-and-acceptance)
- [6. Change log](#6-change-log)

---

## 1. Purpose and scope

The fan controller is a three-board system. `BoardController` runs the
firmware: it reads two independent temperature-sensor groups, controls five
24 V four-wire fan channels, provides two identical serial consoles with the
owner-specified command set, runs an interactive factory hardware test, reports
state through the front-panel LEDs, persists its parameters in the internal
flash, and protects the fans and the flash write path against input
undervoltage. `BoardSensor` carries the DS18B20 sensors, and `BoardPanel` is
the front-panel board with the LEDs, the reset key and the fan and sensor
jacks.

This document states the hardware requirements (Section 3) and the firmware
requirements (Section 4) of that system.

The fans under control are standard four-wire PC/server fans. The firmware
targets the de facto four-wire fan interface rather than specific fan models;
the interface properties it relies on are listed in Section 2.2.

The firmware is a bare-metal C++26 application with GNU as ARM assembly for
startup and low-level code. It does not use an MCU SDK, CMSIS, newlib, libstdc++
or the host STL. The `base` module supplies the freestanding types, containers,
memory management and smart pointers that the rest of the firmware uses.

This document is the consolidated requirements baseline. The companion design
documents describe how the hardware and the firmware meet these requirements.
Several explicit proposals still need owner confirmation before any source
file is written.

### 1.1 Out of scope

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
- Hardware changes beyond the committed baseline: a different MCU, new
  connectors, new sensors or a PCB rework require a requirements update first.
- Safety certification and mains-related isolation arguments. The optocouplers
  are ground-referenced level shifters, not a safety barrier.

---

## 2. System context

### 2.1 Hardware baseline

| Item | Baseline |
| --- | --- |
| MCU | GD32F330CBT6, LQFP48, Cortex-M4F, 128 KB flash, 16 KB SRAM |
| Clock | 8 MHz HXTAL; firmware target 84 MHz |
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

The PA0-PA7 and PB0/PB1 pins are not 5 V tolerant. The MCU side of every
optocoupler and both 1-wire buses run at 3.3 V, so no 5 V signal reaches a
non-tolerant pin.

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

- C4 1000 uF / 50 V on the 3.3 V regulator input path, charged through
  R4 10 ohm.
- C5 100 uF / 50 V on the same regulator input path.
- C2 100 uF / 50 V on the 24 V input.
- Five more 100 uF / 50 V capacitors (C22, C26, C30, C34, C38) distributed
  along the 24 V rail near the channel switches. The switched fan outputs
  themselves have no on-board capacitance.

The R4/C4/C5 charge time constant is about 11 ms. The charge gate
`T_charge` is 100 ms, longer than the 5 tau point (about 55 ms). After any
undervoltage release, the firmware requires `POWER_LOW` continuously high for
`T_recover = T_charge + 500 ms = 600 ms` before it resumes. A low level
restarts the timer. The 500 ms is a deliberate recovery delay, not part of the
capacitor charge time. The same 600 ms gate is proposed at power-on; a shorter
cold-start confirmation may be preferred. [C for recovery, P for power-on]

A rough hold-up budget is 0.33 J for C4 + C5 + C2, and about 0.47 J when
C22/C26/C30/C34/C38 are included. At a 3.3 V load of 100 / 150 / 200 mA and
80% regulator efficiency this is roughly 0.8 / 0.53 / 0.40 s without the
distributed 24 V capacitors, and 1.14 / 0.76 / 0.57 s with them. The 5 V
rail also draws from the same input, so the real margin is lower. One 1 KB
page erase plus program is
budgeted at about 322 ms. The margin is adequate on paper but must be measured
on the board. See design Section 6.

---

## 3. Hardware requirements

| ID | Requirement | Status |
| --- | --- | --- |
| HR-001 | The system comprises three boards: `BoardController` (main board, 150 x 90 mm, 4-layer), `BoardSensor` (three DS18B20Z on one 3-pin cable, 35 x 21 mm, 2-layer) and `BoardPanel` (front panel, 117 x 35 mm, 2-layer). The panel connects to the controller through four XH2.54-class crimp harnesses. | C |
| HR-002 | 24 V DC single input at a 3-pin terminal rated 32 A (24 V, 0 V, PE). The inlet is mounted on the rear panel and wired to the terminal. No reverse-polarity protection is fitted. | C |
| HR-003 | Input protection: Nano2 154-series holder FH1, SMBJ24A TVS and bulk capacitance on the 24 V rail. The main fuse is fast-acting and sized per build: 5 A for the AFB1224VHE build, 15 A for the AFC1524DG build in the 15 A-rated XF-154 holder. Fuse and supply values live in README.md. | C |
| HR-004 | Five identical fan channels `FAN1`-`FAN5`, each with an isolated enable switch, a channel fuse and a 4-wire output with 25 kHz PWM and FG tach. The switched output has no on-board capacitance; bulk capacitance sits on the 24 V rail. The channel fuse is time-lag in a Nano2 154-series holder, sized per build: 1.5 A AFB, 3.15 A AFC. | C |
| HR-005 | The enable P-FET (STP4441) is a power switch only and is never used as a PWM stage. It switches the 24 V side, is driven through a PC817B optocoupler, and is off while the MCU pin is high or high-impedance. SMBJ24A clamps protect the switched node, the FG pin and the PWM pin. | C |
| HR-006 | Supported fans are standard four-wire 24 V PC/server fans; all five fans are one model per build. The Delta AFB1224VHE and AFC1524DG are the reference builds. Fan current, fan voltage and fuse state are not measured; fan damage is inferred from missing FG edges. | C |
| HR-007 | The P-FET safe operating area at the supply current limit must be verified on the bench before the production fuse values are frozen. | O |
| HR-008 | MCU GD32F330CBT6 (LQFP48, Cortex-M4F, 128 KB flash, 16 KB SRAM) with an 8 MHz HXTAL, a 5-pin SWD header and a BOOT0 pull-down with selector switch. The NRST network carries the board key, an RC, the SWD header and an ESD array. | C |
| HR-009 | Two independent 1-wire temperature buses with 4.7 k pull-ups, each supporting one `BoardSensor` with exactly three DS18B20Z, externally powered, no parasite power. ESD arrays protect both bus pins. | C |
| HR-010 | Two RS-232 consoles through one SP3232EEN powered from +3V3, brought out as 4-pin XH pigtails beside the front panel. Every external line passes a TBU and an SMBJ12CA clamp. A 3.3 V rail failure may destroy the controller but must never damage the host PC. | C |
| HR-011 | Input undervoltage monitor: TL431 comparator with a 33 k / 4.7 k divider, nominal threshold 20.0 V, no hysteresis, opto-isolated active-low output `MCU_POWER_LOW` on PA15. | C |
| HR-012 | +5 V and +3V3 rails from two LM2596S converters. The 3.3 V branch input is buffered by 1000 uF + 100 uF behind 10 ohm so that one flash page erase plus program (about 322 ms) completes after power loss. The MCU has no protection against a 3.3 V rail failure; this is an accepted failure mode. | C |
| HR-013 | Front panel: five status LEDs (24 V, 5 V, 3V3, READY, FAULT) with series resistors on the controller, a reset key, five fan jacks in the standard four-wire pin order and two 3-pin sensor jacks. All external interfaces except power are at the front panel; the serial pigtails exit beside the panel through cut-outs. | C |
| HR-014 | Panel harness: four crimp harnesses on 2.54 mm XH-class wafers (20P fan bus, 6P LED, 2P reset, 5P temperature) with discrete wires; AWG 22 (0.32 mm2) for the 24 V and GND conductors, AWG 26 (0.13 mm2) for signals, one pin per conductor. Each 24 V conductor is protected by its channel fuse. Specification in the hardware design document. | C |
| HR-015 | Grounding: the PGND (PE) network is separate from 0 V and bonded to it at one point at the input (1 MOhm in parallel with 1 nF). PE arrives on the input terminal; sensor cable shields, console cable shields and the panel M4 pad (bare copper on the ground pour) return to PGND. | C |
| HR-016 | Mechanical: the panel sits 15 mm above the controller; the controller and the sensor board have four mounting holes each; the panel has four M2 standoffs and one M4 protective-ground pad; connector cut-outs follow the connector positions. | C |

Hardware verification is listed in Section 5.2.

---

## 4. Firmware requirements

### 4.1 Functional requirements

| ID | Requirement | Status |
| --- | --- | --- |
| FR-001 | Provide two functionally identical command consoles on USART0 and USART1. | C |
| FR-002 | Serialize console write commands with a write lock; a second writer waits in FIFO order, except that writes are rejected with `E_BUSY` while the blocking `test fan` holds the lock or factory mode is active, and `reboot` bypasses the lock. Read commands take no lock and use immutable snapshots. | C |
| FR-003 | READY LED: off before LED initialization; blinking when the power state is uncertain or the input is low; solid when the firmware is ready. Active-low. | C |
| FR-004 | FAULT LED: off when normal; 1 Hz 50% blink for a warning; solid for a severe fault. Active-low. A severe fault forces all fans to `Full`. | C |
| FR-005 | Read two independent temperature groups, ENV and CTRL. Each group contains exactly three DS18B20Z devices on one 1-wire bus. Enumerate ROM IDs every cycle, use CRC8 and 12-bit conversions. | C |
| FR-006 | Apply the pairwise sensor consensus rules in design Section 2.5 with exactly three devices per group and a 1 degC tolerance. All three pairs consistent: average. One consistent pair: warning, average that pair. Two consistent pairs: warning, use the common device. No consistent pair: severe. A missing device is immediately severe for the whole group; CRC/read failures are retried before the group is declared damaged. | C |
| FR-007 | Drive five fan channels with 25 kHz PWM and FG tach feedback. The P-FET enable is on/off only and is never used as a PWM stage. | C |
| FR-008 | Expose exactly three fan commands to the temperature layer: `Off`, `Percent(p)` and `Full`. `Percent(0)` is not `Off`; `Percent(100)` is not `Full`. | C |
| FR-009 | Close the speed loop per fan from FG-derived RPM and adjust that fan's PWM. All fans share one target speed percentage, one `nominal_rpm` and one `max_rpm`; each fan's learned characteristic parameters (minimum start PWM and learned flag) are stored separately per channel because environment, tolerance and wear differ even within one fan model. | C |
| FR-010 | Limit inrush on upward changes by raising the five fans sequentially through the bottom-layer scheduler. When FG is unavailable, invalid or unresponsive, each fan rises by the fixed default of 1 percentage point per second (10 points per 10 s), independent of active channel count. When FG is valid, the step size and interval adapt at runtime from FG feedback, with no fixed acceleration table or per-mode profile. Downward changes are applied immediately; no sequential down-ramp and no PWM slope limit on the way down. | C |
| FR-011 | Provide a fan self-test triggered automatically at power-on and by the console command `test fan {1\|2\|3\|4\|5\|all}`. The power-on test always covers all five fans; a console test may select one channel or all. Tests run sequentially with the anti-inrush rules. A console-triggered test is blocking and cancelable with Ctrl-C; it emits one result row for each fan as that fan completes. | C |
| FR-012 | Learn each fan's minimum reliable start PWM during any completed self-test result (single-channel or all-channel) and persist it when it changes materially. Each channel stores its learned value and learned flag separately, and a completed result updates only the tested channel's characteristic. A single-channel test and each channel of an all-channel test have the same per-channel effect: detach the channel from speed control, clear its fault, run the test, then adjust that channel's control parameters from the completed result and determine the channel's new fault. Completed rows in a canceled test stay committed; an incomplete channel leaves its learned parameters unchanged. | P |
| FR-013 | Regulate temperature with an adaptive outer loop. There is no fixed temperature-to-RPM curve; the controller learns from feedback. ENV temperature also influences how aggressive the loop is. While modulating, the shared command's lower limit is the higher of the highest per-fan effective start floor and `min_speed_percent`, a shared user setting for the minimum running target speed as a percentage of `max_rpm` (0-100, default 0). The setting can only raise the floor; `stop_temp`, overheat `Full`, fault `Full`, self-test and factory tests bypass it. | C |
| FR-014 | `stop_temp` turns all fans off by opening the EN switches, not only by setting PWM to 0; `overheat_temp` bypasses the temperature loop and drives all fans to `Full`. Both use 2 degC hysteresis. Overtemperature does not light FAULT by itself. | C |
| FR-015 | Arbitrate commands by priority: undervoltage, overtemperature or severe non-fan fault, self-test, fan-related fault, normal temperature command. A channel under self-test is detached from speed-control logic with its fan fault cleared; the other four channels keep fan-fault and normal-command arbitration. The completed result determines the tested channel's new fault, and cancel or abort restores its pre-test fault. Undervoltage overrides all, and overtemperature or a severe non-fan fault aborts the test. The factory test is a separate mode that suspends normal arbitration except undervoltage. | C |
| FR-016 | Treat a fan with no valid FG edges while commanded to run as damaged. Any damaged fan forces all five fans to `Full`. A channel's fan fault is cleared when its self-test starts, and the completed result replaces it: a pass clears it permanently, a warning or severe result sets its new level and reason, and a canceled or aborted test restores the pre-test fault. `test fan N` affects one channel, while `test fan all` and the power-on test apply the same per-channel rule sequentially; other channels keep their faults. | C |
| FR-017 | On undervoltage, cut all five fan VCCs immediately by driving all EN pins high and all PWM duties to 0, without waiting for the scheduler. Do not report FG faults while stopped. | C |
| FR-018 | After undervoltage release, require `POWER_LOW` continuously high for `T_recover` = `T_charge` + 500 ms, about 600 ms; this wait satisfies the startup gate. Then rerun the automatic self-test and control. Do not restore the pre-undervoltage speed. | C |
| FR-019 | At normal voltage, flash writes do not stop the fans. At undervoltage, cut fan power first, allow the current write to finish, then block new writes until release. | C |
| FR-020 | Store parameters in a fixed-size record inside a block/cluster/superblock structure with a sequence number, a free/used bitmap and a block CRC. | C |
| FR-021 | Recover the newest valid record after a power loss; fall back between blocks within the active cluster; recycle other clusters after the active cluster has valid data. | C |
| FR-022 | Persist `name`, `nominal_rpm`, `max_rpm`, `min_speed_percent`, `target_temp`, `stop_temp` and `overheat_temp`, plus each fan's learned minimum start PWM (`fan1_min_pwm` to `fan5_min_pwm`) and learned flag (`fan1_min_pwm_learned` to `fan5_min_pwm_learned`). Learned values are not user parameters. The tach pulse rate is fixed at two pulses per revolution by the four-wire fan standard and is not a parameter. The recorder's RAM image is the current parameter set: modules read it with `load`, the controller and fan control update it with `set` (fan control only its learned fields), and all changes in one committed update or one self-test end decision are written as a single record; no flash write occurs per field or per completed fan row. Only the console triggers that save; no other module initiates a record write. The controller supplies the active parameter set to the fan layer through `fan_control::set_parameters` after boot, a successful update or factory defaults; a learned self-test update changes the fan layer's copy in place. | C |
| FR-023 | Run an independent watchdog after startup completes. A watchdog reset must leave the fans off until the startup gate and self-test finish. | C |
| FR-024 | Keep the fans off until the firmware has set a safe PWM duty and the startup gate has passed. Enable the watchdog only after initialization is complete. | C |
| FR-025 | Keep the consoles unavailable until startup is complete. The power-on self-test is part of startup and is not cancelable from a console; a later console-triggered self-test is cancelable. Input received before the console service starts is discarded and produces no response; no banner or asynchronous output is sent. | C |
| FR-026 | Report temperatures, fan RPM, PWM, fault state, undervoltage state, parameter values, test results, CPU usage and RAM usage through the consoles. `status`, `get`, `errors` and `version` are the telemetry read paths; `help` is the documentation read path. | C |
| FR-027 | The recorder stores parameter records only. The separate `error_status` module owns the current active warnings, protections and faults and the `errors` command body, including its `type,level,device,message` fields and fixed messages; it keeps only the current entries and removes a row as soon as its condition clears, so `errors` never reports log history. `log` forwards live rows independently and keeps no history: logging never adds or clears an `error_status` entry, and updating or clearing an active condition never writes a log entry by itself. Both are volatile. | C |
| FR-028 | Build with the local CMake and `arm-none-eabi-g++` toolchain; flash and debug with OpenOCD-GD and `arm-none-eabi-gdb -nx`. | C |
| FR-029 | Do not report a firmware change as done until it has been built, flashed and checked on the board. | C |
| FR-030 | Provide exactly the owner-specified console commands: `set`, `get`, `discard`, `reset`, `update`, `test fan`, `test factory`, `test led`, `reboot`, `version`, `status`, `errors`, `log`, `help` and `echo`. There is no other command. The factory prompt answers `yes`, `no` and `abort` are console input, not commands. | C |
| FR-031 | `reset {all\|NAME}` replaces staged values with build defaults and has no effect until `update`. `reboot` turns all fans off, returns the pins to their power-on state and resets the MCU, discarding staged values. Its response header is sent and flushed before the reset. | C |
| FR-032 | `test factory` starts the interactive factory hardware test in design Section 2.14 and returns immediately. The host polls `status` for `factory_step` and `factory_prompt`, then answers the printed question with the bare tokens `yes`, `no` or `abort`, which are prompt answers and not commands. Only the factory test uses interactive question and answer; it leaves normal control disabled until reboot. It formats the recorder, but it does not write a parameter record and does not require a loopback fixture. | C |
| FR-033 | Frame every console response with CRLF line endings. The first line is `OK,<port>,<echo>#<CRC32>` or `FAILED,<port>,<echo>#<CRC32>`, where `<port>` is `USART0` or `USART1`, `<echo>` is the original input line with the optional command checksum suffix removed and encoded as an RFC4180 field, and `<CRC32>` is eight uppercase hexadecimal digits with no prefix. Unescaping `<echo>` must reproduce that input byte for byte, including case and any leading or trailing whitespace. The CRC is CRC-32/ISO-HDLC over the exact header bytes through the end of the echo field, excluding the final `#` and the CRC field. Every line except the terminating blank line carries exactly one response checksum; a blank line terminates the response. | C |
| FR-034 | CSV response bodies start with one column-name row that names the data fields; the checksum is not a CSV column. The column-name row and every data row end with `#<CRC32>`, and each CRC covers the exact bytes preceding the final `#`. Fields use RFC4180 quoting. A `FAILED` body is one `code,message#<CRC32>` row without a column-name row. A `help` body is plain text with one `#<CRC32>` suffix per line. | C |
| FR-035 | Outside the factory-test questions and an active `log` stream, send no prompt, boot banner, unsolicited line or broadcast. The host polls `status` for progress. `test fan` blocks only the issuing console and streams one result row per fan; `test factory` returns after starting and is polled, its questions are printed on the control console, and its UART step prints a fixed string on the other console; a `log` stream sends only rows requested by its `log` command. | C |
| FR-036 | `help [COMMAND]` prints the command overview, or the syntax for one command. `echo {on\|off}` controls local echo separately on each console and is never persisted; the default is on [P]. | C |
| FR-037 | Provide `test led {ready\|fault} {on\|off\|blink\|untest}` to force one front-panel LED for bench testing and return it to automatic control. The override lasts until `untest`, reboot, or entry into self-test, factory mode or undervoltage. | C |
| FR-038 | Accept an optional trailing `#<CRC32>` on every command and factory prompt answer with the same CRC-32/ISO-HDLC rule as responses: after the line terminator is removed as framing, the CRC input is the exact content before the final `#`, byte for byte, with no trimming, case folding or other modification; the eight hex digits are accepted in either case. A mismatch rejects the input with `E_CHECKSUM`; the command is not executed and the prompt answer is not applied. A `#` followed by a different number of hex digits is not a checksum and the line fails normal parsing. A line without a suffix remains valid; the plain form is the human form for terminal use, the checksummed form is the machine form for host software. | C |
| FR-039 | Converge in steady state at the temperature level. When `target_temp`, the ENV temperature and the heat load are constant, the temperature loop must settle to a constant fan command and hold it; there must be no limit cycle and no sustained oscillation. Apart from the `stop_temp`, `overheat_temp` and fault transitions, the command changes again only when the CTRL temperature leaves its deadband. | C |
| FR-040 | Converge in steady state at the PWM level. With a constant target RPM, each fan's PWM duty must settle to a constant value and hold it. Measurement noise must not move the duty or produce a periodic reversal around the setpoint. | C |
| FR-041 | Measure scheduler CPU usage and RAM usage. CPU usage is the busy fraction of the 1 ms ticks over the last second, reported as a percentage with one decimal place; a tick interrupted in thread mode while the idle task is current counts as idle, and time in interrupt handlers counts as busy. RAM usage reports used and total SRAM, and `status` also exposes the static (`.data` + `.bss`), heap used, heap total and stack high-water peak values. `get` and `status` expose `cpu_usage`, `ram_used` and `ram_total`, read live on request. | C |
| FR-042 | Provide a leveled live log and the `log {error\|warning\|info\|debug}` command. The log keeps no history, ring or cache: a call formats one complete `time_ms,level,module,message` CSV row from a transient entry (uptime, 32-bit sequence, level, module name, single-line message capped at 512 bytes with overlong text truncated and CR, LF and NUL replaced by spaces) held in a fixed module-private workspace whose message and row `base::LinearBuffer`s are reserved once at startup by `log::init()`; the entry's message buffer has capacity 512 bytes and a used length with no terminator. The module name is a `base::StringView` owned by each logging namespace as its `constexpr` `LOG_MODULE_NAME`, with the namespace identifier as the wire token (`controller`, `fan_control`, `sensors`, `console` or `recorder`); there is no central module enum. The call offers the row once to every registered device whose minimum level accepts the entry; with no matching device the call is dropped without formatting, and a device refusal drops the row for that device only, with no retry, queue, block or partial line. The public API takes `base::StringView` for the module and message and uses the `base` formatting facility instead of `char*` arguments or a custom formatter; a log call never allocates dynamically or changes the fixed workspace capacities. `register_device(device, minimum_level)` returns a move-only RAII handle that unregisters on destruction; multiple devices may be registered, the console supplies its device and decides notification, and a device receives only complete rows. Every call runs in task context, never in an ISR or the CPU fault routine, and consumes one sequence value even when filtered or dropped; the sequence wraps modulo 2^32 and restarts at 0 on reset with the emptied registration table, and nothing is persisted. Severity order is `error` > `warning` > `info` > `debug`. `log L` subscribes the issuing console at threshold L, shows live rows only with no replay, and does not take the write lock. The log has no relation to `led` and is separate from `error_status`: clearing an active condition never changes log output, and a log call never adds or clears an `errors` row. | P |

### 4.2 Non-functional requirements

| ID | Requirement | Status |
| --- | --- | --- |
| NFR-001 | The control path must not block on console output or 1-wire transactions. Long operations there complete asynchronously and resume the caller through an event, whatever the priority of the task that performs them. Flash program and erase are synchronous calls: an FMC operation stalls every flash access and the core cannot run until it completes, so the driver returns the outcome directly and never uses the wait framework (NFR-002, NFR-012). | C |
| NFR-002 | The undervoltage reaction must be immediate and independent of the scheduler and is owned by the PA15 interrupt handler. With the flash idle, all EN pins are high within 1 ms of the PA15 falling edge. While a flash erase or program runs the core cannot execute any code: the edge stays pending and the cutoff happens at the end of the running operation, 322 ms worst case, covered by the 3.3 V hold-up (NFR-003). | C |
| NFR-003 | The hold-up path must cover one page erase plus program (about 322 ms) with margin at the worst-case 3.3 V load. | P |
| NFR-004 | The watchdog must reset a hung firmware and leave the fans off. | C |
| NFR-005 | The firmware must fit in 128 KB flash and 16 KB SRAM. Stack sizes and the heap budget must be measured, not guessed. | C |
| NFR-006 | Follow the repository `.clang-format`, `.clang-tidy`, naming and Doxygen rules. | C |
| NFR-007 | All tracked text is English: comments, identifiers, documentation and commit messages. | C |
| NFR-008 | Keep hardware access behind the `platform`, `gpio`, `timer`, `uart`, `one_wire` and `flashrom` modules so the control code is testable and reviewable. | C |
| NFR-009 | Provide deterministic, reviewable state machines for startup, fans, self-test, sensors and fault handling. | C |
| NFR-010 | No dynamic allocation in ISRs, timer callbacks or the fan control fast path. Prefer static objects; tinyalloc is used only inside `base`, and no other module includes or calls it. | C |
| NFR-011 | Scheduling must be strictly preemptive priority-based: at every moment the highest-priority ready task runs, and a running task is preempted as soon as a higher-priority task becomes ready. There is no time slicing; the equal-priority order is a design detail. When no task is ready, the core waits for an interrupt instead of spinning. The idle WFI must be woken by the SysTick interrupt; SysTick stays enabled in the idle path so the 1 ms tick continues through sleep. | C |
| NFR-012 | I/O with latency must be asynchronous: 1-wire transactions, UART DMA completion and similar operations start in the driver and complete through an event posted via `IWatched`; a task waits in its `Watcher` and runs at most one callback per `dispatch()` call in its own context. Immediate register-level accesses, such as GPIO writes, timer compare updates and status reads, are synchronous calls and must not use the wait framework. Flash program and erase are synchronous by nature: an FMC operation stalls every flash access and the core cannot run until it completes, so `flashrom` performs them synchronously, returns the outcome from the call and posts no event; a caller that needs to pace them uses a scheduler sleep. No task polls a peripheral. The 1-wire bit timing is the only busy-wait, and it uses bounded per-edge critical sections (design Section 2.4). | C |
| NFR-013 | Runtime arithmetic must be integer or fixed point outside the control- and console-task code. The `control` task (sensor reading and filter, temperature filter and adaptive outer loop) and the `console` task (output formatting only) may use single-precision hardware floating point, and their whitelisted sources are the only code that may contain floating-point instructions; float must never appear in interrupt handlers, the 1 ms paths, the safety path, any other task or an interface that crosses tasks, except that the sensor module hands the group value to the temperature code inside the same task as `F32` degC, because a missing value is NaN and has no integer form, and the console task converts the integer snapshots to `F32` locally for printing. Runtime double precision is not permitted anywhere. The build must fail when an object outside the explicit source whitelist contains a floating-point instruction, when a whitelisted object contains a double-precision instruction, when any object references a soft single-precision helper, or when any object or the linked image references a double-precision helper. | C |
| NFR-014 | A CPU execution fault must never continue silently: undefined instructions, memory access errors and any other HardFault, MemManage, BusFault or UsageFault must stop normal execution. With a debugger attached, the fault must stop the core at the fault point with the stacked exception frame and the fault status registers available to the debugger. Without a debugger, a fatal handler that uses no scheduler, task, driver or allocator service must request an immediate MCU reset; the reset restores the power-on pin state, so all fans turn off. | C |
| NFR-015 | A log call must not disturb the control path: it runs in the caller's task context and is never called from an ISR, the CPU fault handler or the 1 ms paths; its fixed module-private entry/row workspace holds two `base::LinearBuffer`s reserved once by `log::init()` before any call, so a log call neither allocates nor uses per-call stack entry or row buffers; the call runs under one bounded interrupt-mask critical section that leaves the PA15 undervoltage EXTI and SysTick unmasked, formats the entry and complete row in that workspace, and calls each matching device with a bounded, non-blocking, whole-line write; a call with no matching device returns without formatting, and the section is bounded by the 512-byte message, the 1088-byte row and at most four prompt device calls. | P |
| NFR-016 | The boot-referenced uptime is scheduler time counted from SysTick interrupts: a 64-bit tick counter incremented in the SysTick ISR and exposed as `uptime_ms`. Sleep loses nothing because SysTick keeps running. While the core is frozen by a flash erase or program the count pauses by design: one pending tick is serviced at completion and the frozen interval is not counted, so every deadline expires late by the frozen interval and never early, and the physical minimum waits stay conservative. Outside the frozen intervals the long-term error is the crystal's +/-20 ppm. The microsecond-level physical timing of the 1-wire buses does not depend on the uptime; it uses its own free-running timer. | C |
| NFR-017 | An `error_status` update, snapshot or row rendering runs in task context only, never allocates, and is never called from an ISR, the CPU fault handler or the 1 ms paths; an update or snapshot copies only the fixed active-condition table under a short interrupt-disabled critical section. | P |

### 4.3 Parameter requirements

User-facing parameters:

| Parameter | Type / unit | Range | Default | Notes |
| --- | --- | --- | --- | --- |
| `name` | string | 0-16 chars, `0x21`-`0x7E`, no `#` [P] | empty, unnamed | Host-assigned device name; case-sensitive; never affects control |
| `nominal_rpm` | u16, RPM | 500-20000 [P] | Fan nameplate, per build [O] | Nameplate rated speed; health and aging reference |
| `max_rpm` | u16, RPM | 500 to `nominal_rpm` [P] | `nominal_rpm` [P] | User-set maximum speed in normal, non-overheat operation; the 100% target of normal control; `Full` bypasses it |
| `min_speed_percent` | u8, percent of `max_rpm` | 0-100 [C] | 0 [C] | Shared minimum running target speed while modulating; raises the outer-loop lower limit only when above the highest per-fan effective start floor; does not affect `stop_temp`, overheat/fault `Full`, self-test or factory tests |
| `target_temp` | i16, 1/16 degC | -20 to 100 degC [P] | 27 degC [C] | Control target; first-build server-intake profile |
| `stop_temp` | i16, 1/16 degC | -20 to `target_temp` [P] | 10 degC [C] | Fans turn off at or below this value |
| `overheat_temp` | i16, 1/16 degC | `target_temp` to 125 degC [P] | 35 degC [C] | Fans go to `Full` at or above this value; FAULT stays off |

Learned values:

| Parameter | Type / unit | Range | Source | Notes |
| --- | --- | --- | --- | --- |
| `fan1_min_pwm` to `fan5_min_pwm` | u8 each, percent | 0-100 | Self-test | Per-fan minimum reliable start PWM with margin |
| `fan1_min_pwm_learned` to `fan5_min_pwm_learned` | bool each | 0 or 1 | Self-test | Whether that channel's learned minimum start PWM is valid |

The learned values are stored per fan; the user parameter set and the nominal
`nominal_rpm` are shared across channels. The tach pulse rate is not stored.
The four-wire fan standard defines two tachometer pulses per revolution, so
the firmware uses a compile-time constant `FAN_FG_PULSES_PER_REV = 2`.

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
- `min_speed_percent` is a shared acoustic minimum running target speed,
  expressed as a percentage of `max_rpm`; 0 disables the extra floor. While
  modulating, the command lower limit is the higher of it and the highest
  per-fan effective start floor, so it can only raise the limit. It does not
  change `stop_temp` shutdown, overheat or fault `Full`, self-test or factory
  tests. [C]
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

---

## 5. Verification and acceptance

### 5.1 Build and static checks

- CMake configure and build with the local `arm-none-eabi-g++` 16.2.0.
- Link with `-nostdlib` and `-lgcc`; no undefined symbols.
- `arm-none-eabi-size` reports flash and SRAM usage.
- Map file reviewed; recorder region does not overlap code or data.
- `-fstack-usage` reviewed for every task and ISR.
- `clang-format` and `clang-tidy` clean for new sources.
- No host STL, no libstdc++, no newlib, no CMSIS/GD32 SDK.
- No dynamic allocation in ISRs or the fan fast path (review and grep).

### 5.2 Hardware checks

- EasyEDA Pro DRC reports no violations, including the netlist comparison,
  on all three boards.
- The fuse holder rating matches the selected fuse per build: the 10 A JDT
  holder for the AFB build, the 15 A XF-154 holder for the AFC main fuse.
- The built harness matches the hardware design: wire gauge, pin map, pin-1
  orientation and continuity on all four harnesses.
- The undervoltage threshold measures 19.5-20.5 V with no output chatter on a
  slow input ramp.
- The 3.3 V rail hold-up covers one page erase plus program at the worst-case
  load (NFR-003).

### 5.3 Bench tests

| Test | Acceptance |
| --- | --- |
| Reset safe state | All EN high, all PWM 0 after firmware configures outputs; no fan starts before PWM is set |
| PWM frequency | 25 kHz +/-1% on all five channels |
| PWM duty | 0% and 100% verified at the fan connector |
| EN polarity | Low enables, high disables; no glitch at reset |
| FG capture | Known fan RPM matches within +/-2% using two tach pulses per revolution |
| UART consoles | Both consoles work simultaneously at 115200 8N1; every response ends with CRLF and a blank line |
| Console locking | Two writers serialize; writes are rejected while `test fan` or factory mode holds the lock; reads do not block; `echo on/off` is local and lock-free |
| Command set | Exactly the fifteen listed commands are accepted; unknown commands and invalid argument forms are rejected; keywords are case-insensitive |
| Response framing | Header is `OK` or `FAILED`, port, echoed original command and 8-digit uppercase CRC-32; every line except the terminating blank line ends with its own CRC; the header CRC covers the header through the echo, excluding the final `#` and CRC; the blank line terminates the response |
| Echo field | The echo is the input minus the optional checksum, encoded as an RFC4180 field; unescaping it reproduces the input byte for byte, including case, internal spacing and leading/trailing whitespace; a line with a comma, a double quote or edge whitespace is quoted |
| Command checksum | A matching trailing `#CRC` is accepted and the echo omits the suffix, so the response equals the plain command's; a wrong checksum returns `E_CHECKSUM` and the command does not run; a command without a suffix still works; `#` with a different digit count fails normal parsing |
| CRC-32 | ISO-HDLC check value for `123456789` is `0xCBF43926`; header and body rows match a host-side implementation |
| CSV body | The column-name row names the data fields and carries no `checksum` column, but ends with `#` + CRC like every data row; each row CRC covers its preceding bytes; RFC4180 quoting round-trips; `FAILED` is one `code,message#CRC` row; `help` is plain text with a per-line `#CRC` |
| No unsolicited output | No banner, prompt, broadcast or asynchronous line outside factory mode and an active `log` stream; progress is obtained only by polling `status`; factory questions are printed on the control console and the UART test string on the other console; a `log` stream sends only rows for its own subscription |
| Parameter staging | `set` changes no running control; `get all` and `get NAME...` print active and staged values; `discard all` drops the whole staged set and `discard NAME` drops one staged value |
| Device name | `set name cabinet-01` stages the value; `update` persists it and a reboot returns the same string from `get name`; 17 characters, whitespace, `#` and non-printable bytes are rejected at `set`; `reset name` stages the empty default; the factory format leaves the name empty |
| Get grammar | `get` without an argument, `get all NAME`, duplicate names and unknown names are rejected; multiple names print in the order given |
| Get live values | `get ctrl_temp env_temp fan1_rpm` prints the current values in the order given with an empty `staged` field; an invalid sensor average is empty; `set`, `reset` and `discard` reject the read-only names; `get all` prints the parameters and then the live values, ending with `cpu_usage`, `ram_used` and `ram_total` |
| Discard grammar | `discard` without an argument or with multiple names is rejected; `discard fan1_min_pwm` is rejected; a named discard with no staged value returns the `message` body |
| Reset staging | `reset all` and `reset NAME` only stage build defaults until `update`; `update` validates, writes, verifies and publishes |
| Reboot | Header is sent and flushed; all fans stop, pins return to the power-on state, staged values are discarded and the MCU restarts |
| `test fan` selection | `test fan 1` to `test fan 5` and `test fan all` share the same per-channel effect: detach the tested channel, clear its fault, test, adjust that channel's control parameters including its `min_pwm` and learned flag, and determine its new fault; `all` applies this sequentially to all five; Ctrl-C cancels and restores the in-progress channel's pre-test fault |
| `test fan` response | Header and column-name row arrive immediately; one row per fan arrives as that fan completes; the body ends with a blank line; a canceled in-progress fan gets a `canceled` row; the other console can still read |
| Single-fan fault clearing | A channel with a latched fault passes `test fan N`; only that channel's fault clears, other channels keep theirs; a warning or severe result sets that channel's new fault, and cancel restores its pre-test fault |
| `test factory` | Start returns immediately; `status` exposes `factory_step` and `factory_prompt`; each question is printed on the control console; the bare `yes`/`no` answers apply to the current prompt; `abort` aborts; the recorder is formatted and verified empty; both LEDs on/off/blink; the other UART prints a fixed string confirmed on the control console without a loopback; EN/PWM/FG on all five fans; both sensor buses; `factory_result` PASS/FAIL; control disabled until `reboot` |
| `test factory` failure | Failed or canceled test leaves the recorder empty or partially formatted, lights FAULT solid, raises the `factory_test` fault and rejects writes and `test fan` until `reboot` |
| `test led` | `test led ready on/off/blink` and `test led fault on/off/blink` force only the named LED; `untest` returns it to automatic control; `status` reports `led_ready_test` and `led_fault_test`; entry into self-test, factory mode or undervoltage clears the override; unknown names and actions, self-test or factory use and undervoltage are rejected |
| Read commands | `status`, `get`, `errors`, `version` and `help` answer without taking the console write lock, and `log` starts its live stream without the write lock; `errors` lists only current active conditions from `error_status`, one `type,level,device,message` row each |
| Log command | `log error`, `log warning`, `log info` and `log debug` start a live stream at the given threshold on the issuing console: the `time_ms,level,module,message` column-name row appears, one complete RFC4180-quoted CSV row is forwarded for each matching call made while subscribed, and nothing is replayed; a missing or unknown level is `E_ARGUMENT`; levels order `error` > `warning` > `info` > `debug`; message input over 512 bytes truncates, CR/LF/NUL become spaces, a fully quoted 512-byte message still fits one row, and each row's `module` is the source namespace's `LOG_MODULE_NAME` token; the fixed workspace buffers are reserved once at startup and not per call; a device that refuses a row drops it whole for that device with no partial line; multiple devices register and unregister through RAII handles; a call with no matching device or a refused row still consumes a sequence value; a reset clears registrations and restarts the sequence; no history is retained |
| Error status | `errors` lists only the current `error_status` entries; a cleared condition disappears from `errors` immediately while `log` forwards live rows independently with no history; updating an active condition does not append a log entry by itself and a log call does not add or clear an `errors` row; a reset clears both; entering factory mode clears the normal entries and a failed or canceled factory test reports `factory_test` rows |
| `help` and `echo` | `help` lists all commands; `help COMMAND` prints one syntax; unknown topics fail; `echo on/off` affects only the issuing console and returns to on after reset |
| 1-wire enumeration | Exactly three sensors used per bus, correct ROM IDs and CRC; extras warned and ignored |
| 1-wire timing | With all tasks and interrupts running, reset/presence, write and read slots meet the DS18B20 timing limits; the PA15 undervoltage latency stays below 1 ms with the flash idle and within one FMC operation during a flash erase or program |
| Sensor replacement | Runtime replacement is picked up by the next scan and the fault clears |
| Sensor consensus | All-agree, one-outlier, two-outlier and missing-device cases |
| Self-test pass | All fans >=95% `nominal_rpm`, pass reported |
| Self-test warning | 90% to <95% reports early aging; 70% to <90% reports replace; FAULT blinks |
| Self-test severe | <70% `nominal_rpm` or no FG produces severe and `Full` |
| RPM parameter split | Normal 100% target is `max_rpm`; `Full` and self-test can exceed it; health uses `nominal_rpm` |
| Parameter validation | `max_rpm <= nominal_rpm`; out-of-range values rejected |
| Minimum running speed | `min_speed_percent` is staged, persisted and reset to 0; a modulated command never drops below the higher of the value and the highest per-fan effective start floor; a value below that floor has no effect; `stop_temp`, overheat/fault `Full`, self-test and factory tests are unchanged |
| `min_pwm` learning | Per-fan learned values and flags are stored separately; a parameter record is written only when a channel's learned flag changes from false to true or its learned value differs by >=5 points from the stored value; completed rows in a canceled test stay committed and an in-progress channel stays unchanged |
| Self-test cancel | Console-triggered test cancels, emits a canceled row for the in-progress fan, restores commands and ends the response |
| Overtemperature | `Full` at threshold, clears at threshold -2 degC, FAULT stays off |
| Stop temperature | `Off` at threshold, restarts at threshold +2 degC |
| Thermal steady state | With `target_temp`, the ENV temperature and the heat load held constant and the equilibrium command between the running lower limit (the higher of the highest per-fan effective start floor and `min_speed_percent`) and 100%, the commanded percentage settles within 5 minutes and then stays unchanged for 30 minutes; the CTRL temperature stays inside the 0.5 degC deadband; no periodic reversal. A command clamped at that lower limit or 100% also stays constant |
| PWM steady state | With the commanded percentage held constant, each fan's duty settles within 30 s and then stays unchanged for 10 minutes; the filtered RPM peak-to-peak stays within 2% of the target; no periodic duty reversal |
| Undervoltage cutoff | All EN high and PWM 0; with the flash idle, <1 ms after PA15 low; during a recorder write, at the end of the running FMC operation (322 ms worst case) |
| Undervoltage gate | Release only after `T_charge` + 500 ms, about 600 ms, continuous high; any low resets |
| Undervoltage restart | Gate + self-test rerun; previous speed not restored |
| Writes at normal voltage | Fans keep running during recorder write |
| Recorder power loss | Latest valid record recovered at every interruption point |
| Watchdog | Hung task causes reset; fans off after reset |
| CPU fault | With a debugger attached, an undefined instruction or an invalid access halts the core in the fault handler with the stacked PC at the faulting instruction and `CFSR` naming the cause; resuming halts again and never continues past the fault. Without a debugger, the same fault resets the MCU, the fans stay off and the board restarts; a persistent fault repeats the reset loop with the fans off; after the reset, `status.reset_cause` reports `fault` |
| Sleep wakeup | With no task ready and the core in the idle WFI, SysTick wakes it every 1 ms; the time base loses no ticks, and PWM and FG capture keep running while the core sleeps |
| Uptime accuracy | Across a recorder write `uptime_ms` pauses for the measured page erase/program duration instead of counting it, while across any Sleep interval it advances by the full wall time; no deadline ever expires earlier than requested; repeated writes show the pause and never a gain |
| CPU usage | With only the idle task running, `get cpu_usage` reports 0.0% after the first window; a deliberately heavy load raises it to at least 95%; the value follows a load change within 1 s and has 0.1% resolution |
| RAM usage | `status` reports `ram_total` 16384 and `ram_static` matching the map's `.data` + `.bss`; `ram_heap_used` and `ram_heap_total` track the heap arena; `ram_stack_peak` stays below the sum of the reserved stack sizes; `ram_used` equals `ram_static` + `ram_heap_used` |
| Arithmetic gate | Adding a float operation to a non-whitelisted source fails the build with a clear message naming the object; a float operation in a whitelisted control source builds and runs in hardware with no soft-float helper; a double operation fails in every source; the disassembly check finds VFP instructions only in the whitelisted objects and only single-precision operands there, and no double helper appears in the image |

### 5.4 Hardware-in-loop tests

- The actual build fan, a standard-compliant four-wire model, at 24 V.
- Start behavior from stop at each channel's learned `min_pwm`; verify no stall.
- Acoustic minimum-speed floor with the actual build fan: sweep the running
  speed, choose `min_speed_percent` for the build, and verify modulated commands
  never drop below it while `stop_temp` still opens the EN switches.
- Tach frequency at a known RPM matches the two-pulses-per-revolution standard
  within +/-2%; a non-compliant fan is out of scope.
- Low-voltage threshold and hold-up measured with a variable supply.
- Flash erase/program current measured. The PA15-to-EN latency is verified
  below 1 ms with the flash idle, and a PA15 edge that arrives during a page
  erase is verified to take effect at the end of the operation. The uptime
  pause across the page erase is verified to match the measured operation
  duration (design Section 2.1).
- 1-wire bus with exactly three sensors, with a sensor replaced at runtime and
  with more than three devices.
- Thermal response and steady-state convergence of the adaptive loop and the
  per-fan PWM loop in the actual cabinet, with a constant target and ENV
  temperature and constant load; watch for a slow limit cycle over at least
  one hour.
- SWD flash and GDB connection with GDLink V3.

No test suite or CI exists. Firmware changes must be built and flashed locally
before being reported as done.

---

## 6. Change log

| Version | Date | Change |
| --- | --- | --- |
| 0.24 | 2026-12-09 | Split from the combined requirements-and-design draft v0.23; content unchanged apart from the split, with the acceptance tests moved here as Section 4 and cross-references pointed into the design document |
| 0.25 | 2026-12-09 | Add steady-state convergence requirements: constant `target_temp`, ENV temperature and heat load must produce a constant fan command, and a constant target RPM must produce a constant PWM duty, without limit cycles or noise-driven reversals; add the matching bench and hardware-in-loop acceptance tests |
| 0.26 | 2026-12-09 | Update the system-context clock target to 84 MHz, the datasheet maximum, following the owner decision; the PLL and timer changes are in the design document |
| 0.27 | 2026-12-09 | Add NFR-011 and NFR-012: strictly preemptive priority scheduling with no time slicing, and asynchronous I/O where drivers post events through `IWatched` and tasks run one callback per `Watcher::dispatch()` call |
| 0.28 | 2026-12-09 | State that the idle path waits for an interrupt instead of spinning |
| 0.29 | 2026-12-09 | Require SysTick to wake the idle WFI: SysTick stays enabled in the idle path so the 1 ms time base runs through sleep, and add a sleep-wakeup acceptance test |
| 0.30 | 2026-12-09 | Add FR-041: the scheduler measures CPU usage as the busy tick fraction over the last second with 0.1% resolution, and RAM usage covers static, heap and stack-peak values; `get` and `status` expose `cpu_usage`, `ram_used` and `ram_total`, with the RAM breakdown in `status`; extend FR-026 and add CPU/RAM acceptance tests |
| 0.31 | 2026-12-09 | Add NFR-013: integer/Q16 arithmetic by default, single-precision float only in explicitly whitelisted modules, no float in interrupt handlers, the 1 ms paths or the safety path, and no runtime double; the build enforces the policy; add the arithmetic-gate acceptance test |
| 0.32 | 2026-12-09 | Revise NFR-013 for the owner decision: the `control` task's code may use single-precision hardware floating point and is the only code that may contain floating-point instructions; the whitelist is per source, the build gate checks disassembly for VFP instructions, soft single-precision helpers and double helpers; `double` remains banned everywhere; update the arithmetic-gate acceptance test |
| 0.33 | 2026-12-09 | Follow the owner architecture directive: large console, flash and 1-wire operations complete asynchronously and do not require a lower-priority worker (NFR-001); tinyalloc is confined to `base` and no other module may include or call it (NFR-010); the module and task split is in the design document |
| 0.34 | 2026-12-09 | Add NFR-014 and its acceptance test for CPU execution faults: with a debugger attached the fatal handler halts at the fault point and leaves the stacked frame and fault status registers for the debugger; without a debugger it resets the MCU immediately, and the reset leaves the fans off |
| 0.35 | 2026-12-09 | Revise NFR-012 as directed: asynchronous I/O applies only to operations with latency (1-wire transactions, flash program/erase, UART DMA completion); immediate register-level accesses such as GPIO writes, timer compare updates and status reads are synchronous calls and must not use the wait framework; restate the 1-wire busy-wait as bounded per-edge critical sections |
| 0.36 | 2026-12-09 | Merge the hardware and firmware requirements into one document: add the hardware requirements (HR-001 to HR-016) as Section 3, move the out-of-scope list to Section 1.1, add hardware checks to the verification section, and add the hardware design document as a companion |
| 0.37 | 2026-12-09 | Correct three statements against the netlist: the 100 uF hold-up capacitors sit on the 24 V rail and the fan outputs have no on-board capacitance (Section 2.5 and HR-004), and the 5 V tolerance restriction covers PA0-PA7 and PB0/PB1 (Section 2.4) |
| 0.38 | 2026-12-10 | Add the leveled log module and the `log {error\|warning\|info\|debug}` console command as directed: bounded RAM ring, four severity levels, checksummed CSV read-out of every entry at or above the requested level; update FR-027 (recorder-only statement, logs covered by FR-042), FR-030 (fifteen commands) and add FR-042 and NFR-015; add the log-command acceptance test and update the command-set and read-command tests |
| 0.39 | 2026-12-10 | Resolve the platform review: the 1 ms undervoltage cutoff also holds during a flash erase or program, backed by the SRAM vector table and PA15 path (NFR-002); the CPU fault reset is reported as `fault` through the retained marker; extend the undervoltage, CPU fault and hardware-in-loop checks accordingly |
| 0.40 | 2026-12-10 | Follow the design decision to drop the SRAM path and accept the FMC freeze, superseding 0.39: NFR-002 keeps the 1 ms cutoff with the flash idle and moves the cutoff to the end of the running operation (322 ms worst case) during a flash erase or program, covered by the 3.3 V hold-up; loosen the 1-wire timing and undervoltage acceptance rows and the hardware-in-loop check to match |
| 0.41 | 2026-12-10 | Add NFR-016 and the uptime-accuracy acceptance test: the boot-referenced uptime must not be counted from SysTick interrupts, because one sticky `COUNTFLAG` cannot recover the periods missed during a stall; a free-running counter read by the SysTick ISR keeps `uptime_ms`, log timestamps and sleep deadlines exact through Sleep and flash stalls; the hardware-in-loop check now verifies the uptime delta across a page erase |
| 0.42 | 2026-12-10 | Revise NFR-016 as directed: the uptime is the SysTick tick count again and is accepted to pause while the core is frozen by a flash operation (one pending tick serviced at completion), so deadlines expire late by the frozen interval and never early; the microsecond-level 1-wire timing moves to its own free-running timer and no longer depends on the uptime; update the uptime-accuracy acceptance row and the hardware-in-loop check |
| 0.43 | 2026-12-14 | Remove flash program/erase from the asynchronous-I/O requirements as directed: an FMC operation stalls every flash access and the core cannot run until it completes, so `flashrom` performs erase and program as synchronous calls that return the outcome and post no event, and a caller that needs to pace them uses a scheduler sleep; update NFR-001 and NFR-012 |
| 0.44 | 2026-12-14 | Rename the `1wire` module to `one_wire` in NFR-008 as directed, following the design document: the name is a namespace, and Rust-style module names are snake_case; no requirement changes |
| 0.45 | 2026-12-14 | Extend the floating-point policy in NFR-013 as directed: the `control` task covers the sensor reading and filter as well as the temperature algorithm, and the group reading callback inside that task may carry `F32` degC, because a missing value is NaN and has no integer form; interfaces that cross tasks stay integer |
| 0.46 | 2026-12-14 | Allow single-precision floating point in the `console` task for output formatting as directed, because the console has to print the values: the console's whitelisted sources may contain floating-point instructions, the console converts the integer snapshots to `F32` locally, and no float crosses a task boundary; update NFR-013 |
| 0.47 | 2026-12-15 | Apply the `fan_control` review directives: make FG-valid upward acceleration runtime-adaptive on every path including self-test with the fixed 1%-per-second FG-less default as fallback; unify single-channel and all-channel self-tests so each tested channel is detached from speed control, has its fault cleared, and on completion adjusts control parameters and determines its new fault, with cancel restoring its pre-test fault; update FR-010, FR-012, FR-015, FR-016 and the self-test acceptance rows |
| 0.48 | 2026-12-15 | Apply the per-fan characteristic and lock-ownership directives: store each fan's learned minimum start PWM and learned flag separately, with console names `fan1_min_pwm` to `fan5_min_pwm` and `fan1_min_pwm_learned` to `fan5_min_pwm_learned`, and persist them; update FR-009, FR-012, FR-022 and the parameter, discard, self-test, thermal and hardware-in-loop acceptance rows; the console write lock remains a console-module concern and is not owned by `fan_control` |
| 0.49 | 2026-12-15 | Confirm the outer-loop shared command floor: raise the shared command's lower limit to the highest of the five per-fan effective start floors, so a higher-floor channel raises the shared floor for all fans; update FR-013 |
| 0.50 | 2026-12-15 | Add the shared `min_speed_percent` user parameter as directed: 0-100 percent of `max_rpm`, default 0, staged and persisted; while modulating, the outer-loop lower limit is the higher of the highest per-fan effective start floor and `min_speed_percent`, and `stop_temp`, overheat/fault `Full`, self-test and factory tests bypass it; update FR-013, FR-022, the parameter table, validation, acceptance and hardware-in-loop tests |
| 0.51 | 2026-12-15 | Require batched parameter persistence as directed: recorder `set` updates only its RAM parameter image, and one `save` writes the image as one record; all changes in one `update` or self-test end decision are written once rather than per field or completed fan row; update FR-022 |
| 0.52 | 2026-12-15 | Require the console to be the sole trigger of recorder `save` as directed: other modules never initiate a record write, and one console command completion performs at most one save; update FR-022 |
| 0.53 | 2026-12-15 | Make the recorder RAM image the shared current parameter set as directed: modules read parameters with `load`, the controller and fan control update the image with `set` (fan control only its learned fields), and only the console triggers `save`; update FR-022 |
| 0.54 | 2026-12-15 | Add the fan layer's own parameter setter as directed: the controller passes the active parameter set through `fan_control::set_parameters` after boot, a successful update or factory defaults, and a self-test learned update changes the fan layer's runtime copy in place; update FR-022 |
| 0.55 | 2026-12-15 | Split active error status from log history as directed: require a separate `error_status` module for the current active warnings, protections and faults reported by `errors`, with `log` keeping volatile history independently; add NFR-017 for task-context, fixed-table error-status access and add the error-status acceptance test; update FR-027, FR-042 and the read-command test |
| 0.56 | 2026-12-15 | Move the `errors` command into the `error_status` module as directed: `error_status` owns the response body, its field tokens and fixed messages and row rendering (design v1.03), while the console keeps parsing, framing and CRC; update FR-027 and NFR-017 |
| 0.57 | 2026-12-15 | Apply the `log` review answers (design v1.04): replace the RAM ring, history and snapshot with live line forwarding to registered devices through move-only RAII handles, a console-supplied device and `base::StringView`/`base` formatting; keep transient `LogEntry` and the sequence consumed by every call; raise the text cap to 512 bytes with truncation, remove the boot entry, add no `led` tag and keep log unrelated to `led`; allow only explicitly requested `log` streams as non-factory output; update FR-027, FR-035, FR-042, NFR-015, the read-command, log-command, error-status, unsolicited-output and CPU-fault acceptance rows |
| 0.58 | 2026-12-15 | Move log formatting from per-call stack buffers to a fixed module-private entry/row workspace under one bounded interrupt-mask critical section that leaves PA15 and SysTick live (design v1.05); update FR-042 and NFR-015 |
| 0.59 | 2026-12-15 | Replace the central log module enum with per-namespace `LOG_MODULE_NAME` `base::StringView` constants owned by each logging namespace and store the `LogEntry` message in a `base::LinearBuffer` whose fixed workspace capacities are reserved once by `log::init()` (design v1.06); update FR-042, NFR-015 and the log-command acceptance test |
