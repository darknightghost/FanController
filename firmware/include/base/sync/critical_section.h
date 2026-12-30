#pragma once

#include <base/types/types.h>

namespace base::sync {

/**
 * @brief   Short priority-2 BASEPRI save/restore critical section.
 *
 * @note    Leaves priority-0 EXTI and priority-1 SysTick unmasked. Allocates
 *          and blocks nowhere; scoped to one block by construction. The saved
 *          interrupt state is restored on destruction; nested sections
 *          restore the previous threshold in order.
 */
class CriticalSection {
  public:
    // Lifetime.
    /**
     * @brief   Raises BASEPRI to priority 2 and saves the previous state.
     */
    CriticalSection() noexcept;
    /**
     * @brief   Restores the saved interrupt state.
     */
    ~CriticalSection() noexcept;
    /**
     * @brief   Critical section cannot be copied.
     */
    CriticalSection(const CriticalSection &) = delete;
    /**
     * @brief   Critical section cannot be copy-assigned.
     */
    CriticalSection &operator=(const CriticalSection &) = delete;

  private:
    base::types::U32 m_state;   ///< Saved `BASEPRI` value.
};

} // namespace base::sync
