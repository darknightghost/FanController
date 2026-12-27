#pragma once

#include <base/collection/string_view.h>
#include <base/memory/unique_ptr.h>
#include <base/types/types.h>

namespace error_status {

/**
 * @brief   Severity of a fault or protection condition.
 */
enum class FaultLevel : base::types::U8 {
    None,       ///< No fault.
    Warning,    ///< Degraded condition that still runs.
    Severe,     ///< Protective action or unusable condition.
};

/**
 * @brief       Returns the fault level's qualified name.
 *
 * @param[in]   value   Fault level value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(FaultLevel value) noexcept;

/**
 * @brief   Kind and fixed severity of one active condition.
 *
 * @note    Variants sharing a wire type token name the same logical condition;
 *          the variant fixes the severity and the fixed message mapping
 *          (Section 2.18).
 */
enum class ErrorType : base::types::U8 {
    FanMissing,         ///< Fan missing or no tach feedback; severe.
    UnderSpeedWarning,  ///< Fan speed below target; warning.
    UnderSpeedSevere,   ///< Fan speed below target; severe.
    EarlyAging,         ///< Self-test early-aging warning.
    ReplaceWarning,     ///< Self-test degradation; warning.
    ReplaceSevere,      ///< Self-test degradation; severe.
    Unstable,           ///< Self-test speed did not stabilize; severe.
    OutOfRange,         ///< Full-speed RPM outside 100-20000 RPM; severe.
    SensorWarning,      ///< Sensor group degraded; warning.
    SensorSevere,       ///< Sensor group failed; severe.
    Undervoltage,       ///< 24 V input below threshold; protection.
    Overtemperature,    ///< Temperature at or above overheat; protection.
    StorageWarning,     ///< Recorder storage condition; warning.
    StorageSevere,      ///< Recorder storage condition; severe.
    FactoryTest,        ///< Failed or canceled factory test or step; severe.
};

/**
 * @brief       Returns the error type's qualified name.
 *
 * @param[in]   value   Error type value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(ErrorType value) noexcept;

/**
 * @brief   Device or subsystem named by one active condition.
 */
enum class ErrorDevice : base::types::U8 {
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
 * @brief       Returns the error device's qualified name.
 *
 * @param[in]   value   Error device value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(ErrorDevice value) noexcept;

/**
 * @brief   Wire fields of one rendered `errors` row.
 *
 * @note    All views refer to static literals owned by `error_status`.
 */
struct ErrorRow {
    // Condition identity.
    base::collection::StringView type;      ///< Condition type token.
    base::collection::StringView level;     ///< `warning`, `severe` or
                                            ///< `protection`.
    base::collection::StringView device;    ///< Device or subsystem token.

    // Condition description.
    base::collection::StringView message;   ///< Short fixed English
                                            ///< description.
};

class ErrorList;

/**
 * @brief       Sets or replaces one active condition.
 *
 * @note        Task context only; never called from an ISR, the CPU fault
 *              routine or the 1 ms paths. The wire type token and device
 *              identify the logical condition regardless of variant; a present
 *              condition is updated in its existing node, including a severity
 *              change, and a new condition creates one detached
 *              `base::collection::LinkedList` node outside the critical
 *              section, attaches it at the tail, and releases an unused handle
 *              outside the section if another task inserted the condition
 *              meanwhile. Updates the automatic FAULT state through the `led`
 *              module interface; `error_status` never touches GPIO. Allocation
 *              exhaustion is the `base` allocator defect (Section 2.18).
 *
 * @param[in]   type    Kind and fixed severity of the condition.
 * @param[in]   device  Affected device or subsystem.
 */
void set(ErrorType type, ErrorDevice device) noexcept;

/**
 * @brief       Clears one active condition.
 *
 * @note        Task context only; never called from an ISR, the CPU fault
 *              routine or the 1 ms paths. Matches the wire type token and
 *              device regardless of variant; an absent condition is a no-op.
 *              Detaches the matching `base::collection::LinkedList` node into a
 *              `NodeHandle` under the critical section and releases it outside
 *              the section; when a condition was cleared, updates the automatic
 *              FAULT state through the `led` module interface.
 *
 * @param[in]   type    Kind of the condition; severity variant is ignored.
 * @param[in]   device  Affected device or subsystem.
 */
void clear(ErrorType type, ErrorDevice device) noexcept;

/**
 * @brief   Clears every active condition.
 *
 * @note    Task context only; never called from an ISR, the CPU fault routine
 *          or the 1 ms paths. Moves the whole `base::collection::LinkedList`
 *          into a local list under the critical section and releases its nodes
 *          outside it. Updates the automatic FAULT state to off through the
 *          `led` module interface.
 */
void clear_all() noexcept;

/**
 * @brief       Reports the fixed full-speed property of a condition type.
 *
 * @note        Task and fault-free call context. The bit is a fixed table
 *              property (Section 2.18): true for `FanMissing`,
 *              `UnderSpeedSevere`, `ReplaceSevere`, `Unstable`, `OutOfRange`,
 *              `SensorSevere` and `Overtemperature`; false for warnings,
 *              `Undervoltage`, both storage variants and `FactoryTest`. A
 *              severe storage fault or factory-test fault therefore never
 *              forces `Full`. A severe `FanMissing` channel is driven `Off` and
 *              kept stopped while every other channel is forced `Full` (Section
 *              2.7.5).
 *
 * @param[in]   type    Condition variant to query.
 *
 * @return      True when a severe condition of this type forces full speed.
 */
bool full_speed_enabled(ErrorType type) noexcept;

/**
 * @brief   Snapshots the active conditions as rendered rows.
 *
 * @note    Task context only; never called from an ISR or fault routine. Reads
 *          the active list size under one short priority-2 `BASEPRI` critical
 *          section, releases the section, and allocates one `ErrorRow` array
 *          outside it when non-empty; it then fills the rows under a second
 *          short critical section and retries if the list grew past the
 *          allocation (Section 2.18). Returns a default empty list without
 *          allocating when no condition is active. Allocation exhaustion is the
 *          `base` allocator defect; the returned list owns its rows and stays
 *          valid across later list changes.
 *
 * @return  Move-only list of rows in list order.
 */
ErrorList snapshot() noexcept;

/**
 * @brief   Move-only owning list of rendered active-condition rows.
 *
 * @note    A default-constructed list is empty. Only `error_status::snapshot()`
 *          creates a non-empty list; the list owns its row array, and every
 *          `base::collection::StringView` in each row refers to static literals
 *          owned by `error_status` (Section 2.18).
 */
class ErrorList {
  public:
    // Lifetime.
    /**
     * @brief   Creates an empty list that owns no rows.
     */
    ErrorList() noexcept;

    /**
     * @brief   Copying is deleted because one row array has one owner.
     */
    ErrorList(const ErrorList &) = delete;

    /**
     * @brief   Copy assignment is deleted because one row array has one owner.
     */
    ErrorList &operator=(const ErrorList &) = delete;

    /**
     * @brief           Transfers the row array and leaves the source empty.
     *
     * @param[in, out]  other   List to move from.
     */
    ErrorList(ErrorList &&other) noexcept;

    /**
     * @brief           Releases this array, then takes the source's row array.
     *
     * @param[in, out]  other   List to move from; left empty.
     *
     * @return          A reference to this list.
     */
    ErrorList &operator=(ErrorList &&other) noexcept;

    /**
     * @brief   Frees the owned row array when non-empty.
     */
    ~ErrorList() noexcept;

    // Row access.
    /**
     * @brief   Returns the row array, or null when empty.
     */
    [[nodiscard]] const ErrorRow *data() const noexcept;

    /**
     * @brief   Returns the start iterator; equals `end()` when empty.
     */
    [[nodiscard]] const ErrorRow *begin() const noexcept;

    /**
     * @brief   Returns the past-the-end iterator.
     */
    [[nodiscard]] const ErrorRow *end() const noexcept;

    /**
     * @brief   Returns the number of rows at snapshot time.
     */
    [[nodiscard]] base::types::U32 size() const noexcept;

    /**
     * @brief       Returns the row at `index`.
     *
     * @note        `index` must be below `size()`.
     *
     * @param[in]   index   Zero-based row index.
     *
     * @return      The selected row.
     */
    const ErrorRow &operator[](base::types::U32 index) const noexcept;

  private:
    friend ErrorList snapshot() noexcept;

    // Snapshot construction.
    /**
     * @brief       Takes ownership of `rows` for `count` rendered rows.
     *
     * @note        Called by `snapshot()` only.
     *
     * @param[in]   rows    Owned row array.
     * @param[in]   count   Number of initialized rows.
     */
    ErrorList(base::memory::UniquePtr<ErrorRow[]> rows,
              base::types::U32                    count) noexcept;

    // Row storage.
    base::memory::UniquePtr<ErrorRow[]>
                     m_rows;    ///< Owned row array; null when empty.
    base::types::U32 m_count;   ///< Number of rows.
};

} // namespace error_status
