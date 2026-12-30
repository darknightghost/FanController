#pragma once

#include <base/types/types.h>

// Host test builds that already included <new> keep the runtime declarations;
// firmware builds never include <new> and use this definition.
#if ! defined(_NEW)
/**
 * @brief       Returns `address` as storage for a placement-new object.
 *
 * @note        Stands in for the C++ runtime `<new>` header, which the
 *              freestanding firmware image does not include.
 *
 * @param[in]   unused_size Requested storage bytes; ignored.
 * @param[in]   address     Storage address.
 *
 * @return      `address`.
 */
[[nodiscard]] constexpr void *operator new(base::types::Size unused_size,
                                           void             *address) noexcept
{
    (void)unused_size;
    return address;
}

/**
 * @brief Does nothing; placement construction owns no storage.
 *
 * @param[in] address Unused storage address.
 * @param[in] match   Unused placement argument.
 */
constexpr void operator delete(void *address, void *match) noexcept
{
    (void)address;
    (void)match;
}
#endif
