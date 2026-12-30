#include <base/sync/critical_section.h>

#include <base/types/types.h>

namespace {

using base::types::U32;

// Priority 2 in the high four bits of the 8-bit field, with four implemented
// priority bits (Section 1.4).
constexpr U32 PRIORITY_2_BASEPRI = 0x20U;

} // namespace

namespace base::sync {

/** @brief Raises BASEPRI to priority 2 and saves the previous state. */
CriticalSection::CriticalSection() noexcept
{
    __asm__ volatile("mrs %0, basepri\n\t"
                     "msr basepri, %1"
                     : "=&r"(m_state)
                     : "r"(PRIORITY_2_BASEPRI)
                     : "memory");
}

/** @brief Restores the saved interrupt state. */
CriticalSection::~CriticalSection() noexcept
{
    __asm__ volatile("msr basepri, %0" : : "r"(m_state) : "memory");
}

} // namespace base::sync
