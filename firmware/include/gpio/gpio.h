#pragma once

#include <base/collection/string_view.h>
#include <base/types/types.h>

namespace gpio {

/**
 * @brief   Board GPIO pin encoded as port code and pin index.
 *
 * @note    Value layout: upper nibble is the port code (0 to 5 for A to F) and
 *          lower nibble is the pin index. The same encoding addresses the
 *          `RCU_AHBEN` port bit, `SYSCFG_EXTISS` source, pin mask and EXTI line
 *          (Section 2.2).
 */
enum class GPIOPin : base::types::U8 {
    PA0  = 0x00,    ///< PA0.
    PA1  = 0x01,    ///< PA1.
    PA2  = 0x02,    ///< PA2.
    PA3  = 0x03,    ///< PA3.
    PA4  = 0x04,    ///< PA4.
    PA5  = 0x05,    ///< PA5.
    PA6  = 0x06,    ///< PA6.
    PA7  = 0x07,    ///< PA7.
    PA8  = 0x08,    ///< PA8.
    PA9  = 0x09,    ///< PA9.
    PA10 = 0x0A,    ///< PA10.
    PA11 = 0x0B,    ///< PA11.
    PA12 = 0x0C,    ///< PA12.
    PA13 = 0x0D,    ///< PA13.
    PA14 = 0x0E,    ///< PA14.
    PA15 = 0x0F,    ///< PA15.
    PB0  = 0x10,    ///< PB0.
    PB1  = 0x11,    ///< PB1.
    PB2  = 0x12,    ///< PB2.
    PB3  = 0x13,    ///< PB3.
    PB4  = 0x14,    ///< PB4.
    PB5  = 0x15,    ///< PB5.
    PB6  = 0x16,    ///< PB6.
    PB7  = 0x17,    ///< PB7.
    PB8  = 0x18,    ///< PB8.
    PB9  = 0x19,    ///< PB9.
    PB10 = 0x1A,    ///< PB10.
    PB11 = 0x1B,    ///< PB11.
    PB12 = 0x1C,    ///< PB12.
    PB13 = 0x1D,    ///< PB13.
    PB14 = 0x1E,    ///< PB14.
    PB15 = 0x1F,    ///< PB15.
    PC13 = 0x2D,    ///< PC13.
    PC14 = 0x2E,    ///< PC14.
    PC15 = 0x2F,    ///< PC15.
    PF0  = 0x50,    ///< PF0.
    PF1  = 0x51,    ///< PF1.
    PF6  = 0x56,    ///< PF6.
    PF7  = 0x57,    ///< PF7.
};

/**
 * @brief       Returns the pin's qualified name.
 *
 * @param[in]   value   GPIO pin value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(GPIOPin value) noexcept;

/**
 * @brief   Pin direction and peripheral multiplexing mode.
 */
enum class Mode : base::types::U8 {
    Input,      ///< Digital input.
    Output,     ///< Digital output.
    Alternate,  ///< Peripheral alternate function.
    Analog,     ///< Analog mode.
};

/**
 * @brief       Returns the pin mode's qualified name.
 *
 * @param[in]   value   Pin mode value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Mode value) noexcept;

/**
 * @brief   Output driver type.
 */
enum class Output : base::types::U8 {
    PushPull,   ///< Push-pull driver.
    OpenDrain,  ///< Open-drain driver.
};

/**
 * @brief       Returns the output type's qualified name.
 *
 * @param[in]   value   Output type value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Output value) noexcept;

/**
 * @brief   Input pull configuration.
 */
enum class Pull : base::types::U8 {
    Floating,   ///< No pull resistor.
    Up,         ///< Internal pull-up.
    Down,       ///< Internal pull-down.
};

/**
 * @brief       Returns the pull configuration's qualified name.
 *
 * @param[in]   value   Pull configuration value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Pull value) noexcept;

/**
 * @brief   EXTI edge trigger selection.
 */
enum class Trigger : base::types::U8 {
    Rising,     ///< Rising edge.
    Falling,    ///< Falling edge.
    Both,       ///< Both edges.
};

/**
 * @brief       Returns the trigger selection's qualified name.
 *
 * @param[in]   value   Trigger selection value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Trigger value) noexcept;

/**
 * @brief   Complete configuration of one pin.
 */
struct PinConfig {
    // Direction and driver.
    Mode   mode;                        ///< Pin direction and mux mode.
    Output output = Output::PushPull;   ///< Output driver type.

    // Input and alternate function.
    Pull            pull = Pull::Floating;  ///< Input pull configuration.
    base::types::U8 af   = 0;               ///< Alternate function number,
                                            ///< `Mode::Alternate` only.
};

/**
 * @brief       Enables the clock gate of one pin's GPIO port.
 *
 * @note        Init phase only, before accessing any pin of that port. Sets
 *              the port's `RCU_AHBEN` bit from the port code in `pin`; the
 *              gate covers the whole port and the write is idempotent.
 *
 * @param[in]   pin Pin whose port clock gate is enabled.
 */
void enable_port_clock(GPIOPin pin) noexcept;

/**
 * @brief       Configures one pin's mode, driver, pull and alternate function.
 *
 * @note        Init phase, once per pin. Uses the lowest output speed (2 MHz)
 *              and never touches the output latch or the port clock gate; the
 *              caller enables the port with `enable_port_clock()`, writes the
 *              safe output latch value and then selects output or alternate
 *              mode (Section 2.2).
 *
 * @param[in]   pin     Pin to configure.
 * @param[in]   config  Complete pin configuration.
 */
void configure_pin(GPIOPin pin, PinConfig config) noexcept;

/**
 * @brief       Configures one input pin as an EXTI interrupt source.
 *
 * @note        Init phase, once per pin after `platform::register_isr()`. The
 *              pin must already be an input with its port clock enabled by
 *              `enable_port_clock()`. Enables `RCU_APB2EN.CFGCMPEN`
 *              idempotently, selects the port as EXTI source, sets the edge
 *              trigger, clears any pending edge and unmasks the line (Section
 *              2.2).
 *
 * @param[in]   pin     Input pin to route to its EXTI line.
 * @param[in]   trigger Edge selection for the line.
 */
void configure_pin_exti(GPIOPin pin, Trigger trigger) noexcept;

/**
 * @brief       Writes one output latch level.
 *
 * @note        Safe in every context; uses the single atomic BOP/BC register
 *              write. Writing a pin currently in input mode updates its latch
 *              without driving the pad.
 *
 * @param[in]   pin     Pin whose latch is written.
 * @param[in]   level   True for high, false for low.
 */
void write_pin(GPIOPin pin, bool level) noexcept;

/**
 * @brief       Toggles one output latch level.
 *
 * @note        Safe in every context; uses the single atomic TG register write.
 *
 * @param[in]   pin Pin whose latch is toggled.
 */
void toggle_pin(GPIOPin pin) noexcept;

/**
 * @brief       Reads one pin's input level.
 *
 * @note        Returns the `ISTAT` bit for the pin's port, usable in every
 *              context.
 *
 * @param[in]   pin Pin to read.
 *
 * @return      True when the pin input is high, false when low.
 */
bool read_pin(GPIOPin pin) noexcept;

} // namespace gpio
