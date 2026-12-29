#pragma once

#include <base/collection/string_view.h>
#include <base/memory/shared_ptr.h>
#include <base/types/types.h>

namespace recorder {

/// Log module token.
inline constexpr base::collection::StringView LOG_MODULE_NAME = "recorder";

/**
 * @brief   Device name stored in a recorder record.
 *
 * @note    `length` is authoritative; 0 to 16 visible ASCII characters. The
 *          bytes at and beyond `length` are zero in a serialized record. An
 *          empty name exists only as the build default and after a `reset name`
 *          command.
 */
struct DeviceName {
    // Text storage.
    base::types::U8 length;     ///< Number of valid characters, 0 to 16.
    char            text[16];   ///< Visible ASCII name bytes, zero beyond
                                ///< `length`.
};

/**
 * @brief   Persisted user settings and runtime learned fan floors.
 *
 * @note    The first seven fields are the persisted user fields: the recorder
 *          persists and validates only those and supplies none of them itself.
 *          The runtime tail (`min_pwm` and `min_pwm_learned`) lives in
 *          `fan_control` RAM, starts zeroed and unlearned at boot, is updated
 *          only by qualifying completed console-triggered self-test rows, and
 *          is cleared at reboot or factory exit; it is never serialized or
 *          validated. Each module owns its fields and installs build defaults
 *          at `init()` with the tail zeroed and unlearned, without flash
 *          access; `load_parameters()` loads only the seven persisted fields
 *          later.
 */
struct Parameters {
    // Persisted user settings.
    DeviceName       name;              ///< Device name, 1 to 16 visible ASCII
                                        ///< chars.
    base::types::U16 nominal_rpm;       ///< Nameplate speed, RPM, 500 to 20000.
    base::types::U16 max_rpm;           ///< Maximum closed-loop speed, RPM, 500
                                        ///< to 20000.
    base::types::U8  min_speed_percent; ///< Minimum running target speed,
                                        ///< percent of `max_rpm`, 0 to 100.
    base::types::S16 target_temp;       ///< Temperature control target, 1/16
                                        ///< degC.
    base::types::S16 stop_temp;         ///< Temperature control stop threshold,
                                        ///< 1/16 degC.
    base::types::S16 overheat_temp;     ///< Over-temperature threshold, 1/16
                                        ///< degC.

    // Runtime learned floors.
    base::types::U8 min_pwm[5];         ///< Runtime learned per-channel floor,
                                        ///< percent, 0 to 100.
    bool            min_pwm_learned[5]; ///< Whether each channel floor has been
                                        ///< learned.
};

/**
 * @brief   Recorder storage availability state.
 */
enum class State : base::types::U8 {
    Ready,      ///< Current read snapshot present and no storage fault active.
    Empty,      ///< No current read snapshot and no storage fault active.
    Formatting, ///< A `format()` call is in progress.
    Error,      ///< Storage fault active or layout unusable.
};

/**
 * @brief       Returns the recorder state's qualified name.
 *
 * @param[in]   value   Recorder state value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(State value) noexcept;

/**
 * @brief   Outcome of one `update()` call.
 */
enum class UpdateResult : base::types::U8 {
    Updated,                ///< Fresh record verified and snapshot installed.
    BlockedUndervoltage,    ///< Stopped before record consistency; no fault;
                            ///< unchanged.
    Failed,                 ///< Storage write failed; `StorageWarning` raised;
                            ///< unchanged.
};

/**
 * @brief       Returns the update result's qualified name.
 *
 * @param[in]   value   Update result value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(UpdateResult value) noexcept;

/**
 * @brief   Outcome of one `format()` call.
 */
enum class FormatResult : base::types::U8 {
    Formatted,              ///< Usable layout installed and empty.
    BlockedUndervoltage,    ///< Generic non-factory caller stopped before new
                            ///< writes; no new fault.
    Failed,                 ///< No usable layout or residual record;
                            ///< `StorageSevere`.
};

/**
 * @brief       Returns the format result's qualified name.
 *
 * @param[in]   value   Format result value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FormatResult value) noexcept;

/**
 * @brief   Opens the undervoltage input, clears the read snapshot,
 *          invalidates the superblock cache and registers its task.
 *
 * @note    Init phase only, after `flashrom::init`, before the startup gate
 *          and before the first access; touches no flash. Enables the GPIOA
 *          port clock, configures `POWER_LOW` (PA15) as a floating input,
 *          registers the PA15 handler on `platform::Irq::Exti15` and arms its
 *          both-edge EXTI line. The first `load`, `update` or `format` loads
 *          the superblock cache and runs scan/recovery lazily.
 */
void init() noexcept;

/**
 * @brief   Returns the current immutable parameter record snapshot.
 *
 * @note    The first access scans and recovers the region, may perform repair
 *          writes under the recorder write lock, and returns an empty pointer
 *          when no valid record exists; it never substitutes defaults, a clean
 *          empty layout raises no storage fault, and a damaged layout publishes
 *          `StorageWarning`. It validates only the superblock layout
 *          identifier, record magic, schema version 2 and block CRC; decoded
 *          seven user fields are trusted without range, ordering or padding
 *          checks. The returned record has a zero/false runtime
 *          `min_pwm`/`min_pwm_learned` tail. Later calls copy the read
 *          `base::memory::SharedPtr` under a short critical section without
 *          flash access or allocation. Every returned pointer keeps its
 *          snapshot alive for the caller even after a later `update()`; callers
 *          that need defaults supply their own module behavior.
 *
 * @return  Shared immutable record with zero/false runtime tail, or an empty
 *          pointer when none is valid.
 */
base::memory::SharedPtr<const Parameters> load() noexcept;

/**
 * @brief       Persists one fresh record and publishes the read snapshot.
 *
 * @note        Executor terminal task context only, as part of a console
 *              `update`; serializes with `format()` and first-access recovery
 *              through the recorder write lock. Validates the seven persisted
 *              user fields of `Parameters` against the requirements ranges,
 *              name rules and cross-field ordering; the runtime
 *              `min_pwm`/`min_pwm_learned` tail is ignored, neither validated
 *              nor used. An invalid argument is a caller defect ending in the
 *              abnormal reboot without changing flash or the read snapshot.
 *              Persists exactly the seven user fields and zero/false tail as
 *              one fresh record through the write sequence, verifying read-back
 *              and bitmap consistency; there is no equality check or no-change
 *              skip. On `Updated` allocates and installs an immutable snapshot
 *              of those seven user fields with zero/false tail under a short
 *              critical section, clears the storage fault and reports
 *              `State::Ready`, even if undervoltage became active during the
 *              commit. `Failed` publishes `StorageWarning`, reports
 *              `State::Error` and leaves the previous read snapshot and
 *              superblock cache unchanged. `BlockedUndervoltage` raises no
 *              storage fault, returns before the record became valid, and
 *              leaves the previous read snapshot and superblock cache
 *              unchanged. No rollback of executor module setters occurs here,
 *              and no allocation or deallocation runs in a critical section.
 *
 * @param[in]   parameters  Parameter set whose seven persisted fields are
 *                          written; the runtime tail is ignored.
 *
 * @return      Update outcome.
 */
UpdateResult update(const Parameters &parameters) noexcept;

/**
 * @brief   Formats the recorder region for the factory test.
 *
 * @note    Factory format runs in the control terminal task context: the
 *          system_task posts `FactoryFormat{}`, the control terminal calls
 *          `format()` once and returns `FactoryFormatResult`. Clears the read
 *          snapshot and invalidates the superblock cache immediately once
 *          started; there is no write cache. Invalidates old superblock
 *          sequences to `0x0000` first, then erases and verifies the layout,
 *          writes the current `layout` identifier, computes the cluster skip
 *          fields and writes them by bit-clearing word updates. Leaves the
 *          recorder empty with no parameter record and no defaults. `Formatted`
 *          clears the storage fault and reports `State::Empty`; `Failed` when
 *          no usable layout can be established or a residual valid record
 *          remains publishes `StorageSevere` during factory execution and
 *          reports `State::Error`. Factory execution masks the normal
 *          undervoltage supervisor completely, so the factory format call never
 *          returns `BlockedUndervoltage`; for a generic non-factory caller,
 *          `BlockedUndervoltage` returns unchanged before any format write, or
 *          after starting finishes the invalidation phase and current FMC
 *          operation, stops new writes, reports `State::Empty` and raises no
 *          new storage fault.
 *
 * @return  Format outcome.
 */
FormatResult format() noexcept;

/**
 * @brief   Reports the live recorder storage state.
 *
 * @note    Task context; reads the module state without flash access, lock or
 *          allocation. There is no record count.
 *
 * @return  Current recorder state.
 */
State get_state() noexcept;

} // namespace recorder
