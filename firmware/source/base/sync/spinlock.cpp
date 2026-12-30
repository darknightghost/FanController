#include <base/sync/spinlock.h>

namespace base::sync {

/** @brief Masks configurable interrupts and saves the previous state. */
SpinLock::State SpinLock::lock() noexcept
{
    State state = 0U;
    __asm__ volatile("mrs %0, primask\n\t"
                     "cpsid i"
                     : "=r"(state)
                     :
                     : "memory");
    return state;
}

/** @brief Restores the saved interrupt mask state. */
void SpinLock::unlock(State state) noexcept
{
    __asm__ volatile("msr primask, %0" : : "r"(state) : "memory");
}

/** @brief Locks a spinlock until destruction. */
SpinLockGuard::SpinLockGuard(SpinLock &lock) noexcept :
    m_lock(lock), m_state(lock.lock())
{}

/** @brief Restores the interrupt state saved by the constructor. */
SpinLockGuard::~SpinLockGuard() noexcept
{
    m_lock.unlock(m_state);
}

} // namespace base::sync
