#pragma once

namespace base::diagnostics {

/**
 * @brief   Stops execution because a caller invariant was violated.
 *
 * @note    Never returns and runs no cleanup, destructor, logging or recovery.
 *          On the target this executes `udf #255`; the undefined-instruction
 *          fault enters the platform fault handler, which halts for a debugger
 *          when one is attached and otherwise records `ResetCause::Fault` and
 *          requests the abnormal reboot. Host builds raise `SIGILL`. Reserved
 *          for caller defects, never for recoverable runtime errors.
 */
[[noreturn]] [[gnu::always_inline]] constexpr void abort() noexcept;

} // namespace base::diagnostics

#include <base/diagnostics/abort.hpp>
