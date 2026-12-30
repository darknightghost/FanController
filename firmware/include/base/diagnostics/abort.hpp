#pragma once

#include <base/diagnostics/abort.h> // NOLINT(misc-header-include-cycle)

namespace base::diagnostics {

/** @brief Aborts by executing an undefined instruction. */
[[noreturn]] [[gnu::always_inline]] constexpr void abort() noexcept
{
    __builtin_trap();
}

} // namespace base::diagnostics
