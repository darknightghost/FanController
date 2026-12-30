#pragma once

#include <base/types/types.h>

namespace base::sync {

/**
 * @brief   Single-core interrupt-mask spinlock for short critical sections.
 *
 * @note    Locking masks every configurable interrupt through `PRIMASK` until
 *          the matching `unlock()`, so no task or interrupt handler runs in
 *          between; every instance shares the core interrupt mask. Nested
 *          locks are allowed because `unlock()` restores the saved state.
 *          Does not allocate, block or wait.
 */
class SpinLock {
  public:
    using State = base::types::U32; ///< Saved `PRIMASK` state.

    // Lifetime.
    /**
     * @brief   Creates a spinlock sharing the core interrupt mask.
     */
    SpinLock() noexcept = default;
    /**
     * @brief   Spinlock cannot be copied.
     */
    SpinLock(const SpinLock &) = delete;
    /**
     * @brief   Spinlock cannot be copy-assigned.
     */
    SpinLock &operator=(const SpinLock &) = delete;

    // Locking.
    /**
     * @brief   Masks configurable interrupts and saves the previous state.
     *
     * @note    Pair with `unlock()` in the same context. Returns with
     *          interrupts still masked.
     *
     * @return  Saved `PRIMASK` state for `unlock()`.
     */
    [[nodiscard]] State lock() noexcept;
    /**
     * @brief       Restores the saved interrupt mask state.
     *
     * @note        Releasing with a state saved by an outer `lock()` restores
     *              that outer mask level.
     *
     * @param[in]   state   Saved state returned by the matching `lock()`.
     */
    void unlock(State state) noexcept;
};

/**
 * @brief   Scoped owner of a locked `SpinLock`.
 *
 * @note    Locks the spinlock on construction and unlocks it on destruction;
 *          cannot be copied or moved. Must not outlive the spinlock, and the
 *          lock must be released in the context that acquired it.
 */
class SpinLockGuard {
  public:
    // Lifetime.
    /**
     * @brief           Locks a spinlock until destruction.
     *
     * @param[in, out]  lock    Spinlock to lock.
     */
    explicit SpinLockGuard(SpinLock &lock) noexcept;
    /**
     * @brief   Restores the interrupt state saved by the constructor.
     */
    ~SpinLockGuard() noexcept;
    /**
     * @brief   SpinLockGuard cannot be copied.
     */
    SpinLockGuard(const SpinLockGuard &) = delete;
    /**
     * @brief   SpinLockGuard cannot be copy-assigned.
     */
    SpinLockGuard &operator=(const SpinLockGuard &) = delete;

  private:
    // Held lock state.
    SpinLock       &m_lock;     ///< Locked spinlock.
    SpinLock::State m_state;    ///< Saved interrupt state.
};

} // namespace base::sync
