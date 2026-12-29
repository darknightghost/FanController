#pragma once

#include <platform/platform.h> // NOLINT(misc-header-include-cycle)

#include <base/collection/string_view.h>

/** @brief Returns the reset cause's qualified name. */
constexpr base::collection::StringView to_text(ResetCause value) noexcept
{
    switch (value) {
        case ResetCause::PowerOn:
            return "ResetCause::PowerOn";
        case ResetCause::Software:
            return "ResetCause::Software";
        case ResetCause::Watchdog:
            return "ResetCause::Watchdog";
        case ResetCause::Fault:
            return "ResetCause::Fault";
        case ResetCause::Other:
            return "ResetCause::Other";
    }
    return {};
}

namespace platform {

/** @brief Returns the interrupt's qualified name. */
constexpr base::collection::StringView to_text(Irq value) noexcept
{
    switch (value) {
        case Irq::Timer14:
            return "platform::Irq::Timer14";
        case Irq::DmaUsart0:
            return "platform::Irq::DmaUsart0";
        case Irq::DmaUsart1:
            return "platform::Irq::DmaUsart1";
        case Irq::Usart0:
            return "platform::Irq::Usart0";
        case Irq::Usart1:
            return "platform::Irq::Usart1";
        case Irq::SysTick:
            return "platform::Irq::SysTick";
        case Irq::Exti0:
            return "platform::Irq::Exti0";
        case Irq::Exti1:
            return "platform::Irq::Exti1";
        case Irq::Exti4:
            return "platform::Irq::Exti4";
        case Irq::Exti7:
            return "platform::Irq::Exti7";
        case Irq::Exti15:
            return "platform::Irq::Exti15";
    }
    return {};
}

} // namespace platform
