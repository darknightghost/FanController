# AGENTS.md

Project-wide guidance for coding agents. Facts and conventions here apply to every checkout.
Machine-specific notes (OS, paths, installed tool versions) belong in `AGENTS.local.md`, which is
git-ignored: read it when present, never commit it.

## What this project is

A 24 V, five-channel fan controller for an equipment cabinet. Intended behavior: read two
temperature sensors (ambient and control) and automatically regulate the five fan speeds. The
repository contains custom hardware and (planned) firmware.

| Path | Contents |
| --- | --- |
| `hardware/` | EasyEDA Pro (嘉立创EDA专业版) folder-format project `hardware/FanController.eprj3` with three boards |
| `firmware/` | Placeholder for the controller firmware (currently only an empty `CMakeLists.txt`) |
| `README.md` | Very short description; its "IRC Frequency" table is stale, trust the design files instead |

Boards:

- **BoardController** — main board. GD32F330CBT6 MCU (SWD nets `MCU_SWDIO`/`MCU_SWCLK`, `BOOT0`
  broken out), 8 MHz crystal, five 24 V fan channels `FAN1`–`FAN5` with PWM drive and FG tach
  feedback, implemented across three driver sheets (`PDriver1`–`PDriver3`; PC817 optocouplers,
  MOSFETs, fuse holders, SMBJ24A TVS), 24 V input terminal with LM2596S-5.0 / LM2596S-3.3 rails
  and a TLP2362 optocoupler.
- **BoardSensor** — external temperature-sensor board: DS18B20 on a 3-pin connector.
- **BoardPanel** — front-panel PCB with tactile keys, LEDs, 20-pin / XH connectors, and the cut-outs
  through which the main board's right-angle UART headers exit.

### Fan channels and target fans

`FAN1`–`FAN5` are populated per build with one of these 24 V fan models:

- **Delta AFB1224VHE** — 120 × 120 × 38 mm, 24 V, 0.57 A, four-wire with PWM and FG. The `-C`
  variant is rated 0.36 A; verify the nameplate before sizing.
- **Delta AFC1524DG** — 150 × 150 × 50 mm, 24 V, 2.2 A, four-wire with PWM and FG. The 2.2 A
  figure comes from a distributor listing; the 12 V sibling (AFC1512DG) is rated 1.80 A, so a
  24 V fan of the same size and speed is more likely around 0.9 A. Verify the fan label or
  datasheet before sizing.

Both fan models are controlled through their PWM input; the channel P-FET is an enable switch,
not a PWM stage. The MCU staggers the enables and ramps each channel's PWM from the fan's
minimum reliable start duty over a few seconds, which holds the startup current close to the
running value instead of the free-start surge. The main fuse must still carry all five fans at
100% duty in a hot cabinet; size it on steady state, not on the ramp peak. Starting points, to
be confirmed against the actual fan and wiring: AFB1224VHE 1.5 A time-lag fan fuse (2 A if
needed), 5 A fast-acting main fuse, 5 A/120 W supply; AFC1524DG 3.15 A time-lag fan fuse (4 A if
needed), 15 A fast-acting main fuse, 20 A/480 W supply. The AFC main fuse needs the 15 A-rated
Nano2 holder (XFCN XF-154); the common 10 A holder suits the AFB build only. See `README.md`
for the fuse and supply table. Before finalizing fuse values, verify the P-FET safe operating
area at the supply current limit.

### Mechanical layout

- `BoardController` is the main board, `BoardSensor` is an external sensor board, and `BoardPanel`
  is the front-panel PCB.
- All external interfaces are brought out at the front panel, except power. The two serial ports
  are right-angle headers soldered on the main board and protrude through openings in the
  front-panel PCB.
- The power inlet is mounted on the rear panel (not on a PCB) and connects by cable to the 24 V
  terminal block on the main board.
- Moving or changing a connector requires matching changes to the front-panel cut-outs, rear-panel
  wiring and enclosure.

## Hardware: EasyEDA Pro folder project

- `hardware/FanController.eprj3` is the project index; sources live in
  `hardware/sch/Schematic<Board>/P*.esch2` and `hardware/pcb/PCB<Board>.epcb2`. Sheet, PCB and
  board names are taken from file/folder names.
- Every `.esch2` / `.epcb2` / `.epan2` file is a stream of JSON records, one object per line,
  typed by the `"type"` field (`DOCHEAD`, `META`, `COMPONENT`, `WIRE`, ...). `hardware/eprj3-intro.md`
  summarizes the format and links to the official specification.
- Make design changes through EasyEDA Pro, not by free-hand text editing. Records reference
  `ticket` / UUID values across documents, so careless edits silently corrupt the design. If you
  edit records programmatically, preserve record order, `ticket` values and IDs, keep exactly one
  record per line, and open the project in the editor afterwards to verify it.
- When available, the `easyeda-pro-cli` agent skill can drive the desktop editor through EasyEDA
  Pro's built-in CLI (open/query projects, run DRC, export netlist/BOM/Gerber/STEP).
- DRC does not check silkscreen. A designator whose text overlaps a neighboring footprint (pads,
  outline or another designator) still passes, so review designator placement against the parts
  next to it, not only against its own part, and zoom in to confirm after moving or replicating
  parts. Replicated channels inherit the source channel's designator offsets verbatim: a
  designator placed in one channel must be given the same offset and rotation in every copy, and
  each copy checked separately.
- Documents have been saved by EasyEDA Pro 3.2.175 and 4.1.60 (see each `DOCHEAD`). Open and save
  only with a client at least as new as the newest version used; an older client may downgrade or
  reject the format. Prefer one current client for all documents.
- `hardware/FanController_backup/` holds editor backups and is git-ignored. Keep it local and never
  commit backups or `.epro2` archives.
- All fuse positions — the five fan channels and the 24 V main input — are 1808/2410 (Nano2)
  154-series surface-mount fuse holders with the same pad/footprint; no fuse is soldered on the
  board. Ratings are chosen per build: fan fuses by the target fan model, the main fuse by the
  total load, not by the supply output rating. Never assume one rating for all builds, and state
  the intended fuse values when preparing BOM or assembly data. The common holder is rated
  10 A/125 V (JDT 01550900.J); the AFC build's 15 A main fuse requires the 15 A-rated holder
  (XFCN XF-154, same footprint). The 24 V input terminal is rated 32 A.
- Hardware diffs are huge (thousands of changed records). Include every pending change of a batch
  in one combined commit instead of splitting it by board or sheet; use a short subject that names
  the main area, e.g. `hardware: rework BoardController 3V3 rail`.

## Firmware

- The only MCU in the current design is the GD32F330CBT6; it is programmed/debugged over SWD.
- The firmware must implement the controller behavior: sample the two temperature sensors, derive
  target speeds, and drive `FAN1`–`FAN5` over the fans' 4-wire PWM input (about 25 kHz), reading
  FG tach on every channel. The channel P-FET enable is on/off only: use it for power-up stagger
  and fail-off, then ramp each channel's PWM from the fan's minimum reliable start duty instead
  of stepping straight to the target. Soften or ignore tach supervision while a channel is below
  stable rotation.
- `firmware/` has no sources or build system yet — just an empty `CMakeLists.txt`. `*.bin` is
  ignored globally; when a real build system is added, also ignore its build/output directory.
- The retired firmware targeted STC8G/STC8H 8051 MCUs and was built with SDCC + CMake (two targets,
  `controller` and `power`). It was deleted in commit `2753620` (2026-09-11) and is unrelated to
  the current GD32 hardware; consult it in git history only as legacy reference.
- Do not vendor an MCU SDK, generated peripheral code or a new build system without confirming
  with the project owner; the firmware architecture is still an open decision.

## Code style

Formatting and static-analysis settings are checked in at the repository root and mirror the
[`tartos`](https://github.com/darknightghost/tartos) project style:

- C/C++: `.clang-format` — 4-space indent, no tabs, 80-column limit, braces on their own line for
  functions, aligned consecutive declarations/assignments/macros and trailing comments.
- C/C++ analysis: `.clang-tidy` — analyzer, bugprone, cert, concurrency, misc, modernize,
  performance, portability and readability checks plus identifier-naming enforcement.
- Python 3: `.style.yapf` — PEP 8, 80-column limit, 4-space indent.
- Assembly: 4-space indentation, consistent with C.

Naming for C/C++ firmware code follows the same Rust-inspired conventions:

| Kind | Style | Example |
| --- | --- | --- |
| Functions, variables, parameters | `snake_case` | `fan_set_speed` |
| Types (struct/union/enum/typedef) | `UpperCamelCase` | `FanChannel` |
| Concepts | `UpperCamelCase` | `IsSame` |
| Enum constants | `UpperCamelCase` | `FanStateReady` |
| Non-public class data members | `m_` prefix + `snake_case` | `m_count` |
| Static data members | `_` prefix + `snake_case` | `_state` |
| Constants, macros | `SCREAMING_SNAKE_CASE` | `FAN_CHANNEL_COUNT` |
| Files | `snake_case` | `fan_control.c` |

`static constexpr` class constants keep the constant casing rather than taking the `_` prefix; an
identifier beginning with `_` followed by an uppercase letter is reserved in C++.

- Run `clang-format -i <files>` after creating or editing C/C++ sources, and `yapf -i <files>` for
  Python. When a compilation database exists, run `clang-tidy <file> -- <compile flags>`.
- Includes: use angle-bracket form resolved from configured include roots, never paths relative to
  the current file. Separate groups with one blank line and sort lines within each group. Group
  other modules at module level and the current file's module at directory level (for `base`,
  `base/<dir>`). Order groups from the most foundational and farthest from the current module
  downward, keeping every depended-upon group above the groups that depend on it whenever
  possible, and order unrelated groups alphabetically. Put the generated `<board_config.h>` in
  its own group after `base`, and leave the trailing `<module>/<file>.hpp` include at the end of
  its `.h`.
- Do not restyle third-party or generated code; keep formatting-only changes separate from
  functional changes.
- Template type parameters are constrained with concepts in the template head; `enable_if` SFINAE
  and an unconstrained parameter whose template body relies on the property are defects.
- A concept that combines several requirements, or that more than one template uses, is declared
  separately at namespace scope beside the types it constrains and documented at its declaration;
  a short one-off constraint may stay inline in a `requires` clause.

### Comments

Comments fill exactly two roles: the authoritative interface text at the declaration, and a
non-obvious why at the point of use. Everything else points to its single source instead of
being repeated.

- Every function and every user-defined type carries a Doxygen block. The full block lives at
  the **declaration** in the module header as a `/** ... */` block comment above the
  declaration, one command group per paragraph separated by a blank line, in this order:
  `@brief`; body prose when the brief needs context; `@note` for caller requirements -
  locking, call order, pointer lifetime, preconditions, failure or discard semantics, and
  units the type does not encode (degC, RPM, ms, percent duty); `@tparam`; `@param` for every
  parameter with its direction - `[in]`, `[out]` or `[in, out]`; `@return`
  last. A blank line separates every change of command tag (for example between the
  `@tparam` group and the `@param` group, and between `@param` and `@return`), while
  consecutive lines of the same tag stay in one paragraph. Align fields within each
  block to 4-column tab stops: all tag tokens are padded to one column with at least one
  space after the longest tag, `@param` names start in that column and are padded to the
  description column with at least one space after the longest name, and wrapped
  continuation lines align under the description column. A type block uses `@brief`,
  body prose and `@note` only.
- Function and type comments are `/** ... */` blocks above the declaration, never line
  comments. A function-pointer type and a functor type count as functions: they carry the
  same block and document the call contract (`@param`, `@return`, call context) their
  signature implies. Member, constant, enumerator and plain `using`/`typedef` alias comments
  are line comments (`///<` after the declaration), never the reverse.
- The definition repeats only a one-line `/** @brief ... */` directly above the signature, with
  no blank line between them; parameter and return text is never duplicated, so the declaration
  stays the only authority. A function with no declaration (`static`, anonymous namespace,
  file-local callback) carries the full block at its definition instead; `@param` or `@return`
  text in a `.cpp` file is correct only for such functions.
- Header members, constants and enumerators get a `///<` trailing comment saying what the value
  is: bounds, unit, subject; the sentence ends with a period. Units and coordinate systems are
  mandatory for numeric members. The why is not derived there; point at this file or the design
  section (`see design 2.6`). Within each contiguous declaration block or purpose group, align
  trailing `///<` comments to the next 4-column tab stop after the longest declaration line
  (`((max_code_length / 4) + 1) * 4`). Wrap comment text at the 80-column limit and align each
  continuation line to the same comment column with `///< `; when a declaration no longer fits,
  fold it and keep the trailing comment on the second line.
- Group class and struct data members by purpose in declaration order: one `//` comment above
  the first member of each group saying what the group holds, and a blank line between groups;
  never reorder fields to make groups. Group methods the same way when a class has many
  methods: one `//` comment above the first method of each purpose group and a blank line
  between groups. Group comments are capitalized, end with a period, and sit directly above the
  first declaration's Doxygen block (for example `// Lifetime.`). A constant that exists only
  in a `.cpp` gets a grouped `//` comment above its group instead, because the why rarely fits
  on one line.
- A function with three or more logical steps (sample, validate, compute, apply, publish) opens
  each blank-line-separated section with a one-line intent comment: verb first, capitalized,
  period, same indentation (`// Get samples.`, `// Apply limits.`, `// Publish.`). Short
  functions get none. An intent comment names the section and is therefore not a restatement of
  the code.
- Inline comments outside the intent lines carry only a non-obvious why, and it must be one of
  four kinds: a timing constraint or invariant (why enqueueing precedes the wake, why a send
  runs outside the lock); a unit or representation conversion; the origin of an index or offset
  (the manual numbers fields from `dataID`); or a workaround for a specific defect, stating what
  it works around and how to reproduce it.
- Deliberate behavior is marked as deliberate (a NaN used as "sensor missing", a duplicated
  write that is intentional), otherwise the next reader fixes it as a bug.
- Never write: a line-by-line restatement of what the code does; a rationale already stated here
  or in `docs/firmware-design.md` (point to the section instead); caller names, task numbers,
  issue numbers, dates or "added for this change"; change history; dangling TODO promises.
- Cross-function semantics (cadence, framing, scheduling) live in `docs/firmware-design.md`;
  comments point at the section. A constraint the type system can enforce (`requires`, a bounds
  check) is enforced there rather than documented, and a magic number becomes a `constexpr`
  value or enum constant rather than a comment.

## Conventions

- All text that can be pushed to git must be English: documentation, source comments, identifiers,
  commit messages, BOM/assembly notes and configuration files.
- Chinese is only for local, untracked material (e.g. `AGENTS.local.md`, scratch notes) and for chat
  replies to the project owner.
- Commit the whole working tree as one combined commit per batch, never as several split commits;
  use short imperative subjects such as `hardware: ...` or `firmware: ...`.
- Never commit generated artifacts: build trees, `*.bin`, `*.log`, editor backups, or anything in
  an ignored directory (do not force-add).
- There is no CI and no test suite. Hardware changes must be verified in EasyEDA Pro; firmware
  changes must be built and flashed locally before being reported as done.