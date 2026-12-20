# Fan Controller Hardware - Design

**Status:** Draft v0.2 for review. This document does not approve implementation.
**Date:** 2026-12-09
**Target boards:** `BoardController`, `BoardSensor`, `BoardPanel`
**Scope:** the three-board hardware set. Firmware behavior is out of scope.
**Companion documents:** [requirements.md](requirements.md) states the hardware
and firmware requirements; [firmware-design.md](firmware-design.md) describes
the firmware.

## Decision tags

This document separates confirmed facts from proposals and open items:

- **[C]** Confirmed in design review.
- **[P]** Proposed baseline. It is written down so it can be reviewed, but it is
  not approved yet.
- **[O]** Open. A decision or a hardware measurement is still required.

Descriptive text without a tag is a fact taken from the design files or the
component datasheets.

References of the form "requirements Section N" point into the requirements
document; "design Section N" points into the firmware design document.

## Contents

- [1. Overview](#1-overview)
- [2. Architecture](#2-architecture)
- [3. BoardController](#3-boardcontroller)
- [4. BoardSensor](#4-boardsensor)
- [5. BoardPanel](#5-boardpanel)
- [6. Panel harness and fan cabling](#6-panel-harness-and-fan-cabling)
- [7. Fuse and holder selection](#7-fuse-and-holder-selection)
- [8. Grounding and shielding](#8-grounding-and-shielding)
- [9. Mechanical](#9-mechanical)
- [10. Change log](#10-change-log)

---

## 1. Overview

The system consists of three boards. They are one EasyEDA Pro folder project,
`hardware/FanController.eprj3`; the board names, sheet names and footprints
come from the design files. This document describes the committed design and
is derived from the netlist, not the other way round: the design files in the
repository are authoritative.

| Board | Size | Layers | Parts | Role |
| --- | --- | --- | --- | --- |
| `BoardController` | 150 x 90 mm | 4 | 235 | 24 V input, power rails, MCU, five fan channels, consoles, sensor buses |
| `BoardSensor` | 35 x 21 mm | 2 | 5 | Three DS18B20Z on one 3-pin cable |
| `BoardPanel` | 117 x 35 mm | 2 | 17 | Front panel: LEDs, reset key, fan and sensor jacks |

All three boards are DRC-clean, including the netlist comparison against the
schematic (checked 2026-12-05). Design changes are made in EasyEDA Pro and
re-verified there; see `AGENTS.md` for the document-format rules.

## 2. Architecture

The controller accepts 24 V DC on a 3-pin terminal, fuses it once, and feeds
three groups of loads: the two logic supplies, the five fan channels and the
undervoltage monitor.

```
DC1 24V_IN -> FH1 -> +24V --+-> U1 LM2596S-5.0  -> +5 V
                            +-> U2 LM2596S-3.3  -> +3V3
                            +-> 5x STP4441 -> FH2..FH6 -> FAN1..FAN5 VCC
                            +-> TL431 monitor   -> MCU_POWER_LOW
```

Each fan channel is an isolated three-signal interface to the fan:

| Path | Isolation | Direction | Default at reset |
| --- | --- | --- | --- |
| Enable `MCU_EN_Fn` | PC817B, drives an STP4441 P-FET gate | MCU to 24 V side | Off (fans unpowered) |
| PWM `MCU_PWM_Fn` | TLP2362, base-drives a BC847B | MCU to fan wire | Fan PWM high (100 %) |
| FG `MCU_FG_Fn` | TLP2362, fed from the fan wire | fan wire to MCU | Idle high |

Channel 1 carries the reference designators; the other four channels repeat
the whole circuit at +400 mil (10.16 mm) offsets to the right, each with its
own designators (the five channel P-FETs are `Q4`, `Q9`, `Q14`, `Q19`,
`Q24`). The netlist is the authority for every channel.

The optocouplers isolate the MCU pins from the 24 V domain and break ground
loops between the controller and the fans and consoles. They are
ground-referenced level shifters on a common 0 V, not a safety barrier
(requirements Section 1.1).

The MCU pin allocation is fixed in requirements Section 2.4 and the MCU-side
polarities in requirements Section 2.3; they are not repeated here.

## 3. BoardController

### 3.1 MCU and support

- U5 GD32F330CBT6, LQFP48, Cortex-M4F, 128 KB flash, 16 KB SRAM. VBAT (pin 1)
  is tied to +3V3.
- Clock: X1 8 MHz crystal with R12 1 Mohm feedback and C15/C16 18 pF load
  capacitors. Firmware runs the core at 84 MHz from the PLL.
- Reset: R11 10 k pull-up, C14 100 nF, the board key SW1 to GND, the SWD
  header and the D6 ESD array all sit on `MCU_NRST`.
- BOOT0: R13 10 k pull-down and the selector switch SW2 to +3V3. SW2 is a
  recessed slide switch, set to 0 for normal operation.
- Debug: H1, LAIL 2.54 mm 5-pin header — +3V3, SWDIO, SWCLK, NRST, GND.
- ESD: D6 ESDS314 four-channel array protects SWDIO, SWCLK and NRST (and one
  spare channel on +3V3).
- Decoupling: one 100 nF capacitor per supply pin (C7, C9, C10, C11), plus
  1 uF (C12), 10 nF (C13) and a 4.7 uF tantalum (C8) on +3V3.

### 3.2 Fan channel

Five identical channels, `FAN1` to `FAN5`. The description below uses the
`FAN1` designators.

**Enable (24 V switch).** The channel P-FET Q4 (STP4441, SO-8) switches the
24 V side; pins 1-3 are the source on +24V, pins 5-8 the drain on the switched
node `$3N76`, pin 4 the gate. It is a power switch only, never a PWM stage.

- `MCU_EN_F1` drives the gate of Q5 (AO3401A) through R23 10 k, which also
  pulls the gate to +3V3. Q5 is off while the MCU pin is high or
  high-impedance, so the channel is off after reset.
- Q5 feeds the LED of U11 (PC817B) with R25 330 to GND, about 6 mA.
- The phototransistor pulls the gate divider low: R22 100 k sits between gate
  and source (+24V), R24 2.2 k between gate and the phototransistor collector.
  D12 (BZT52C12, 12 V zener, cathode to source) clamps Vgs to about -12 V,
  which sets the on-state gate voltage.
- The switched node carries D13 (SMBJ24A), then the channel fuse FH2, then
  `FAN1_VCC` at the 20P connector. The fuse protects the harness wire and the
  connector; the TVS protects the FET when the fuse opens. The fan output has
  no on-board capacitance.

**PWM (non-inverting).** `MCU_PWM_F1` drives the gate of Q8 (2N7002); R31
10 k pulls the gate to +3V3, so Q8 is on by default and the fan PWM idles
high (100 %) after reset. Q8 sinks the LED of U13 (TLP2362): anode pin 1
from +3V3, cathode pin 3 through R32 220 to the Q8 drain. U13 runs its output
side from +5 V; its output (pin 5) drives the base of Q7 (BC847B) through
D17 (SS14L), and Q7 pulls `FAN1_PWM` low. `FAN1_PWM` is pulled to about
4.7 V through R29 470 and D16 (SS14L) from +5 V; D16 blocks back-feed from
the fan side into the 5 V rail. Chain behavior: MCU high or floating turns
Q8 on, the optocoupler output goes low, Q7 is off and the fan PWM stays
high; MCU low turns Q7 on and pulls the fan PWM low.

**FG (inverted tach receiver).** `FAN1_FG` from the connector is clamped to
GND by D15 (SMBJ24A) and drives the gate of Q6 (2N7002) through D14 (SS14L);
R26 10 k pulls the gate node to +5 V. Q6 sinks the LED of U12 (TLP2362) —
anode via R27 431 from +5 V. U12 runs its output side from +3V3; the output
drives `MCU_FG_F1` with R28 10 k to +3V3. The chain is inverting: a low fan
FG level turns Q6 off, the optocoupler output goes high, so a rising MCU edge
is a falling fan FG edge (one tach pulse).

**Protection summary.** Three SMBJ24A diodes per channel: D13 on the switched
24 V node, D15 on FG, D18 on PWM. The FG and PWM wires carry the TVS clamps
because they leave the board on the 20P harness.

### 3.3 Power input and rails

- DC1: 3-pin 7.62 mm terminal, rated 32 A — pin 1 PGND (PE), pin 2 0 V,
  pin 3 `24V_IN`. No reverse-polarity protection (requirements HR-002).
- FH1: main fuse holder (XF-154, 15 A rated) between `24V_IN` and +24V. D1
  (SMBJ24A) clamps the 24 V rail.
- +24 V bulk: six 100 uF / 50 V electrolytics distributed along the rail
  (C2, C22, C26, C30, C34, C38), one near each channel switch.
- 5 V rail: U1 LM2596S-5.0 with D2 SS34 freewheel and L1 68 uH to +5V; C3
  330 uF / 16 V output. Input is the +24 V rail directly.
- 3.3 V rail: U2 LM2596S-3.3, fed through D3 (SS34, reverse blocking) into
  C5 100 uF / 50 V, then R4 10 ohm into C4 1000 uF / 50 V; D4 (SS34) bridges
  R4. C4 charges through R4 (inrush limited, tau about 10 ms) and discharges
  into the regulator input through D4 when the 24 V input collapses; this is
  the flash hold-up path (requirements HR-012). D5 SS34 freewheel, L2 68 uH,
  C6 330 uF / 16 V output.
- Hold-up: one 1 KB page erase plus program (about 322 ms) must complete
  after power loss. The budget is adequate on paper but must be measured on
  the board; see design Section 6.

### 3.4 Input undervoltage monitor

R6 33 k / R7 4.7 k divide +24 V into the reference of U3 (TL431); the
threshold is 2.495 V x (37.7 k / 4.7 k) = 20.0 V, with no hysteresis. When
the rail is above the threshold, U3 conducts and sinks the LED of U4
(TLP2362) — LED anode via R8 3.32 k from +24 V. The U4 output (VCC +3V3)
drives the gate of Q1 (2N7002) with R9 10 k to +3V3; Q1 pulls
`MCU_POWER_LOW` low, with R10 10 k to +3V3. Polarity: rail normal = PA15
high, rail low = PA15 low. The firmware debounces the signal.

### 3.5 Temperature buses

CN3 is the 5-pin temperature harness connector: 1 +3V3, 2
`MCU_TEMP_SENSOR_CTRL`, 3 0 V, 4 `MCU_TEMP_SENSOR_ENV`, 5 PGND. R20 and R21
(4.7 k each) pull the two 1-wire lines to +3V3. D7 (ESDS314) protects both
lines (second channel pair of the same array as D6). Both buses are
externally powered, exactly three DS18B20Z per bus (requirements HR-009); the
sensors live on `BoardSensor`.

### 3.6 RS-232 consoles

U6 SP3232EEN runs from +3V3 with its external charge-pump capacitors. UART0
(`MCU_UART0_TX`/`RX`, PA9/PA10) is on U6 pins 11/12, UART1 (PA2/PA3) on pins
10/9. The RS-232 side:

- UART0: T1OUT pin 14 (`DB9_UART0_TX`), R1IN pin 13 (`DB9_UART0_RX`).
- UART1: T2OUT pin 7 (`DB9_UART1_TX`), R2IN pin 8 (`DB9_UART1_RX`).

Every line then passes a TBU (U7-U10, TBU-CA065-050-WH) before reaching the
connector. The connector side carries an SMBJ12CA clamp per line (D8-D11).
The protected side leaves at CN4 (UART0) and CN5 (UART1), both 4-pin
right-angle XH headers beside the front panel: 1 PGND, 2 TX, 3 0 V, 4 RX.
The boards are wired as DTE; the mating DB9 solder-cup plugs are outside the
PCB set. The TBU limits let-through energy so that a 3.3 V rail failure may
destroy the controller but never damages the host PC (requirements HR-010).

### 3.7 Status LED drives

The LEDs themselves are on `BoardPanel`; the drive circuits are on the
controller and leave at CN1 (6P): 1 GND, 2 LED_POWER, 3 LED_5V, 4 LED_3V3,
5 LED_READY, 6 LED_FAULT.

- LED_POWER: +24 V through R1 5.1 k (1206), about 4.3 mA.
- LED_5V: +5 V through R3 750, about 3.9 mA.
- LED_3V3: +3V3 through R5 330, about 3.6 mA.
- LED_READY: high-side switch Q2 (AO3401A) from +3V3, R15 100 ohm series;
  gate pulled to +3V3 by R14 10 k, driven by `MCU_LED_READY` (PF7,
  active-low).
- LED_FAULT: high-side switch Q3 (AO3401A) from +3V3, R17 330 ohm series;
  gate pulled to +3V3 by R16 10 k, driven by `MCU_LED_FAULT` (PF6,
  active-low).

Both switched LEDs are off after reset, while the three rail monitors light
as soon as their rail is up.

### 3.8 Layout

Four layers: 1 oz copper on the outer layers, 0.5 oz on the inner layers. The
24 V, 5 V and 3.3 V rails are drawn as pours on the inner power layer; via
size is 0.3 mm drill / 0.6 mm pad. The PGND zone is kept apart from the 0 V
pours and bridges to 0 V only at the input bond (Section 8). The five channel
clusters repeat at +400 mil so the channel pours repeat with them.

## 4. BoardSensor

Three DS18B20Z (U1-U3) in parallel on one 3-pin cable connector CN1
(2.54 mm): 1 GND, 2 DATA, 3 +3V3. C1 100 nF decouples the local supply. The
board has four 2 mm mounting holes and plugs into either temperature harness
via a 3-wire cable; each bus supports exactly one sensor board.

## 5. BoardPanel

Front panel, 117 x 35 mm, 2 layers, 17 parts — no active electronics:

| Part | Function |
| --- | --- |
| CN1 (6P XH) | LED harness to the controller (pin map in Section 3.7) |
| CN2 (2P XH) | Reset harness; SW1 shorts `MCU_NRST` to GND |
| CN3 (5P XH) | Temperature harness (pin map in Section 3.5) |
| CN4 (20P XH) | Fan bus harness to the controller (`CN6` on the controller) |
| CN5, CN6 (3P XH) | Sensor jacks, 1 GND, 2 signal, 3 +3V3 |
| CN7-CN11 (4P) | Fan jacks, standard four-wire order GND, VCC, FG, PWM |
| LED1-LED5 | 3 mm THT: green 24 V / 5 V / 3V3, blue READY, red FAULT |
| SW1 | Reset key, 6 x 6 mm SMD tact switch |

The right-angle serial pigtails on the controller (CN4/CN5) pass through
cut-outs beside the panel; they are not part of the panel harness.

The M4 protective-ground pad is a 4.3 mm hole with a 10 mm bare-copper
annulus tied solidly to the PGND pour, no solder mask (Section 8). Four M2
mounting positions take the standoffs; the panel-to-board gap is set by the
harness (Section 9).

## 6. Panel harness and fan cabling

Four XH2.54-class crimp harnesses connect `BoardPanel` to `BoardController`.
The serial ports are not part of this harness: the RS-232 pigtails leave the
controller board directly at CN4/CN5 (horizontal) beside the panel. The fan
cables from the panel jacks to the fans are covered in Section 6.8.

The boards sit 15 mm apart (12-18 mm design range, driven by the wire bend),
with a 9-10 mm corridor above the controller board.

### 6.1 Harness list

| Harness | Controller | Panel | Positions | Footprint (both boards) | Signals |
| --- | --- | --- | --- | --- | --- |
| Fan bus | CN6 | CN4 | 20 | `W-2501S20P-K000` | FAN1-FAN5: GND, VCC, FG, PWM |
| LED | CN1 | CN1 | 6 | `WAFER-XH254Z-6AM` | five LED drives + GND |
| Reset | CN2 | CN2 | 2 | `HX-XH2.54-2PZZ` | GND, MCU_NRST |
| Temperature | CN3 | CN3 | 5 | `AXH-5A-11` | +3V3, TEMP_CTRL, GND, TEMP_ENV, PGND |

### 6.2 Wire gauge: AWG and GB (metric)

All conductors are stranded flexible copper (class 5). The XH crimp terminal
accepts AWG 30-22 (0.05-0.33 mm2), so every gauge below crimps into the same
terminal family (JST SXH-001T-P0.6 or 2501-compatible).

| Duty | AWG | Cross-section | GB designation | Insulation examples |
| --- | --- | --- | --- | --- |
| 20P VCC / GND | AWG 22 | 0.32 mm2 | 0.3 mm2 | UL1007 (300 V, 80 degC); GB thin-wall RV 0.3 mm2 equivalent |
| All signal wires | AWG 26 | 0.13 mm2 | 0.12 mm2 | UL1007 or UL1061 (300 V); GB thin-wall 0.12 mm2 equivalent |

- AWG 24 (0.20 mm2) is an acceptable alternative for VCC/GND if AWG 22
  insulation does not fit the crimp barrel, but only while the conductor
  current stays below 1 A (AFB build; not the AFC build).
- Use thin-wall wire: insulation OD at most 1.5 mm. Standard 450/750 V RV
  wire (GB/T 5023.3) is too thick for the XH insulation barrel.
- Temperature rating: 80 degC minimum; 105 degC (UL1015 or GB RV-105
  equivalent) recommended, because the cabinet runs at 50-60 degC and
  bundled wires run hotter. Do not use 70 degC RV wire in this cabinet.

### 6.3 20P fan bus

| Channel | GND | VCC | FG | PWM |
| --- | --- | --- | --- | --- |
| FAN1 | 1 | 2 | 3 | 4 |
| FAN2 | 5 | 6 | 7 | 8 |
| FAN3 | 9 | 10 | 11 | 12 |
| FAN4 | 13 | 14 | 15 | 16 |
| FAN5 | 17 | 18 | 19 | 20 |

Per-conductor current and ratings:

| Conductor | AFB1224VHE | AFC1524DG | Rating |
| --- | --- | --- | --- |
| VCC / GND, per channel (AWG 22) | 0.57 A | up to 2.2 A | XH: 3 A per contact at AWG 22 |
| FG | below 1 mA | below 1 mA | 10 k pull-up on the controller |
| PWM | below 10 mA | below 10 mA | sinks the fan-internal pull-up only |

Conductor color and gauge (the same in every channel):

| Conductor | Color | Gauge |
| --- | --- | --- |
| VCC | red | AWG 22 |
| GND | black | AWG 22 |
| FG | yellow | AWG 26 |
| PWM | blue | AWG 26 |

- One pin per conductor; do not double pins. The AFC current sits at 73 % of
  the contact rating, about 0.1 W per contact.
- Length: 20 cm (200 mm) finished conductor length, controller CN6 to panel
  CN4; dress the slack on the panel side (Section 6.7).
- Each VCC wire is protected by the channel fuse on the controller (1.5 A T
  for AFB, 3.15 A T for AFC; see README.md). No inline fuse is needed in the
  harness.
- The GND wire of each channel is adjacent to its VCC wire, so the loop area
  stays small. Do not share one GND pin across channels.
- Colors follow the 4-wire fan convention (table above); label FAN1-FAN5 on
  both ends.
- Panel jacks CN7-CN11 use the standard 4-wire fan pin order
  (GND, VCC, FG, PWM), so fans plug into the panel directly.

### 6.4 6P LED harness

| Pin | Net | Notes |
| --- | --- | --- |
| 1 | GND | LED return |
| 2 | LED_POWER | +24 V through 5.1 k on the controller; floats at 24 V when unplugged |
| 3 | LED_5V | +5 V through 750 ohm |
| 4 | LED_3V3 | +3V3 through 330 ohm |
| 5 | LED_READY | P-FET switch, 100 ohm series, active low |
| 6 | LED_FAULT | P-FET switch, 330 ohm series, active low |

Each LED draws 5 mA or less; the GND return stays below 20 mA. AWG 26.

### 6.5 2P reset harness

1 GND, 2 MCU_NRST; SW1 on the panel shorts them. Use a twisted pair and
route it separately from the 24 V fan bundle. AWG 26.

### 6.6 5P temperature harness

| Pin | Net |
| --- | --- |
| 1 | +3V3 |
| 2 | TEMP_CTRL |
| 3 | GND |
| 4 | TEMP_ENV |
| 5 | PGND |

- Up to 3 DS18B20Z per bus; the +3V3 conductor carries about 10 mA. AWG 26.
- GND sits between the two 1-wire lines and serves as the return for both
  buses.
- PGND bonds the shield of the external sensor cables to protective ground
  at the controller side.
- 1-wire timing is unaffected at this harness length.

### 6.7 Construction

- Terminals: JST SXH-001T-P0.6 or 2501-compatible crimp contacts; housings
  XHP-2/5/6/20 or domestic A2541H equivalents. The 20P harness is
  single-row 2.54 mm discrete-wire crimp, not a 1.27 mm IDC ribbon.
- Length: the 20P fan bus (controller CN6 to panel CN4) is 20 cm (200 mm)
  finished conductor length; the LED, reset and temperature harnesses are
  70-100 mm (never below 50 mm). The slack lets the panel be lifted for
  service; dress it on the panel side.
- Bundle: the 20P harness is the trunk; the LED, reset and temperature
  harnesses follow it. Keep the reset and temperature harnesses off the
  24 V bundle.
- Crimp per the terminal datasheet, pull-test every contact, and verify
  pin 1 orientation and channel numbering before plugging in.

### 6.8 Fan cabling

Each fan plugs into the panel jacks CN7-CN11 (Molex 47053-3000, the standard
2.54 mm four-wire fan header, pin order GND, VCC, FG, PWM). The fans' captive
leads end in the matching standard four-pin housing and need no adapter.

- Keep the captive fan leads. If a lead must be shortened or replaced, crimp
  a standard four-pin housing; do not solder-splice inside the cabinet.
- Where an extension is required, select the gauge per build below. Length
  limit is 1 m of extension; keep the total fan lead + extension as short as
  the layout allows.
- Insulation: 80 degC minimum, 105 degC recommended near the fans; UL1007 /
  UL1015 or GB RV / RV-105 thin-wall equivalents.
- Colors follow the four-wire convention (red VCC, black GND, yellow FG,
  blue PWM); the housing latch is seated and a cable tie takes the strain.

Gauge per build (the fan current figures are nameplate values; verify before
releasing a build, see Section 7):

| Duty | AFB1224VHE build (0.57 A) | AFC1524DG build (up to 2.2 A) | GB designation |
| --- | --- | --- | --- |
| VCC / GND per fan | AWG 24 (0.20 mm2) minimum | AWG 22 (0.32 mm2) minimum; AWG 20 (0.5 mm2) beyond 1 m | 0.2 / 0.3 / 0.5 mm2 |
| FG / PWM | AWG 26 (0.13 mm2) | AWG 26 (0.13 mm2) | 0.12 mm2 |

At 2.2 A, AWG 22 drops about 0.12 V per metre of run (0.05 ohm/m), which is
acceptable; the signal wires carry below 10 mA and are gauge-free.

**[O] Jack rating.** The panel jack contact rating must cover the fan
current of the build: confirm the Molex 47053-3000 datasheet figure against
the AFC1524DG nameplate current (listed as 2.2 A by a distributor, still to
be verified). If the jack is rated below the fan current, change the jacks
or add a fan-side adapter; never exceed the contact rating.

### 6.9 Wire selection summary

| Wire | Conductors | Color | AWG | Cross-section | GB designation |
| --- | --- | --- | --- | --- | --- |
| 20P fan bus, VCC / GND | per channel | red (VCC), black (GND) | AWG 22 | 0.32 mm2 | 0.3 mm2 |
| 20P fan bus, FG / PWM | per channel | yellow (FG), blue (PWM) | AWG 26 | 0.13 mm2 | 0.12 mm2 |
| 6P LED harness | all | — | AWG 26 | 0.13 mm2 | 0.12 mm2 |
| 2P reset harness | both | — | AWG 26 | 0.13 mm2 | 0.12 mm2 |
| 5P temperature harness | all | — | AWG 26 | 0.13 mm2 | 0.12 mm2 |
| Fan VCC / GND (fan cable) | per fan | — | AWG 24 / 22 | 0.20 / 0.32 mm2 | 0.2 / 0.3 mm2 |
| Fan FG / PWM (fan cable) | per fan | — | AWG 26 | 0.13 mm2 | 0.12 mm2 |

AWG 24 (0.20 mm2) may substitute for AWG 22 wherever the crimp barrel or the
bend radius demands it, provided the conductor current stays below 1 A.
Insulation and temperature rules are those of Section 6.2.

## 7. Fuse and holder selection

All six fuse positions use the same 1808/2410 (Nano2) 154-series surface-
mount holder footprint; no fuse is soldered on the board. Ratings are chosen
per build.

| Position | Holder | Holder rating | AFB1224VHE build | AFC1524DG build |
| --- | --- | --- | --- | --- |
| FH1 main | XFCN XF-154 | 15 A | 5 A fast-acting | 15 A fast-acting |
| FH2-FH6 channel | JDT 01550900.J | 10 A / 125 V | 1.5 A time-lag (2 A only if the 1.5 A value nuisance-blows) | 3.15 A time-lag (4 A only if needed) |

Sizing rationale:

- Channel fuse: time-lag (T), above the fan's steady current with margin for
  the start surge. The firmware ramps each channel from the minimum reliable
  start duty, which keeps the surge close to the running current; the fuse
  still rides the residual surge and the inrush of a hot-plugged fan.
  AFB: 1.5 A T is 2.6x the 0.57 A nameplate. AFC: 3.15 A T is 1.4x the
  2.2 A figure.
- Main fuse: fast-acting (F), above the total steady current of five fans
  and at or below the supply's current-limit class, so a downstream short
  still reaches the fuse. AFB: 5 x 0.57 A = 2.85 A, fuse 5 A (1.75x); AFC:
  5 x 2.2 A = 11 A, fuse 15 A (1.36x).
- Supply pairing: AFB build 5 A / 120 W; AFC build 20 A / 480 W (the supply
  current limit must sit above the main fuse). Fuse and supply values per
  build also live in README.md.
- Cabinet temperature: fuses derate at the 50-60 degC cabinet ambient; the
  values above already include that margin. Do not upsize without repeating
  the fuse coordination and the P-FET SOA check.
- Fan currents are nameplate values. The AFC1524DG 2.2 A comes from a
  distributor listing and must be verified against the fan label or
  datasheet before the AFC fuse set is frozen. [O]

The 10 A holder suits the AFB build only; the AFC main fuse requires the
XF-154 in the same footprint. The 24 V input terminal DC1 is rated 32 A.
The 15 A main fuse and the AFC channel fuse values are provisional until
the P-FET safe operating area at the supply current limit is verified on
the bench (requirements HR-007).

## 8. Grounding and shielding

- 0 V (GND) and protective ground (PGND) are separate nets. PGND is the PE
  network: DC1 pin 1, the harness shields and the panel M4 pad return here.
- The two nets are bonded at exactly one point at the input: R2 1 Mohm in
  parallel with C1 1 nF between GND and PGND.
- CN4/CN5 pin 1 and CN3 pin 5 carry PGND to the console and sensor cable
  shields. The 20P fan bus pins are 0 V, not PGND.
- The panel M4 pad (Section 5) ties the front panel metalwork to PGND through
  the standoff bolt.

## 9. Mechanical

- `BoardController`: 150 x 90 mm, four 3.5 mm mounting holes. The tallest
  part below the board is DC1 at 21.5 mm.
- `BoardPanel`: 117 x 35 mm, four M2 standoffs and one M4 protective-ground
  pad.
- `BoardSensor`: 35 x 21 mm, four 2 mm mounting holes.
- Panel-to-controller gap: 15 mm nominal (12-18 mm range), set by the harness
  bend radius. The right-angle serial pigtails protrude through the panel
  cut-outs; the power inlet is on the rear panel, not on a PCB.

## 10. Change log

| Version | Date | Change |
| --- | --- | --- |
| 0.1 | 2026-12-09 | Initial version. Split out of the requirements document; the panel harness specification is folded in here. |
| 0.2 | 2026-12-09 | Add the fan cabling section (gauge per fan build, jack rating item) and a wire selection summary covering every harness conductor in AWG and GB terms; expand the fuse section with the sizing rationale, the per-build fuse sets and the supply pairing. |
| 0.3 | 2026-12-20 | Set the 20P fan bus finished length to 20 cm (controller CN6 to panel CN4) and fix its conductor colors (red VCC, black GND at AWG 22; yellow FG, blue PWM at AWG 26); the LED, reset and temperature harnesses stay 70-100 mm. |
