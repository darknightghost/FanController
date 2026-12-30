#include <base/diagnostics/abort.h>
#include <base/types/types.h>

#include <platform/platform.h>

namespace {
constexpr base::types::U32 VECTOR_TABLE_SIZE = 84; ///< Vector table entries.
} // namespace

extern "C" platform::Isr
    platform_vector_table[VECTOR_TABLE_SIZE]; ///< SRAM-native vector table.

extern "C" {
/**
 * @brief       Reboots after a CPU fault from the assembly fault stub.
 *
 * @note        Active fault registers must still hold the captured values.
 *
 * @param[in]   cfsr        Captured `CFSR` value.
 * @param[in]   hfsr        Captured `HFSR` value.
 * @param[in]   stacked_pc  Captured stacked PC value.
 */
[[noreturn]] void platform_fault_reboot(base::types::U32 cfsr,
                                        base::types::U32 hfsr,
                                        base::types::U32 stacked_pc) noexcept;
}

namespace platform {
namespace {

// System control and debug registers.
constexpr base::types::UintPtr DBG_CTL0              = 0xE0042004;
constexpr base::types::UintPtr DHCSR                 = 0xE000EDF0;
constexpr base::types::UintPtr SCB_AIRCR             = 0xE000ED0C;
constexpr base::types::UintPtr SCB_SHCSR             = 0xE000ED24;
constexpr base::types::UintPtr SCB_SHPR3             = 0xE000ED20;
constexpr base::types::U32     DBG_CTL0_FWDGT_HOLD   = 1U << 8U;
constexpr base::types::U32     DHCSR_C_DEBUGEN       = 1U;
constexpr base::types::U32     SCB_AIRCR_VECTKEY     = 0x05FAU << 16U;
constexpr base::types::U32     SCB_AIRCR_SYSRESETREQ = 1U << 2U;
constexpr base::types::U32     SCB_SHCSR_FAULT_ENABLES
    = (1U << 16U) | (1U << 17U) | (1U << 18U);
constexpr base::types::U32 SCB_SHPR3_PENDSV_MASK     = 0xFFU << 16U;
constexpr base::types::U32 SCB_SHPR3_PENDSV_PRIORITY = 15U << 20U;
constexpr base::types::U32 SCB_SHPR3_SYSTICK_MASK    = 0xFFU << 24U;
constexpr base::types::U32 SCB_SHPR3_SYSTICK_SHIFT   = 28;

// NVIC registers and limits.
constexpr base::types::UintPtr NVIC_IPR0       = 0xE000E400;
constexpr base::types::UintPtr NVIC_ISER0      = 0xE000E100;
constexpr base::types::U32     NVIC_IRQ_COUNT  = 32;
constexpr base::types::U32     PRIORITY_LEVELS = 16;
constexpr base::types::U32     NO_NVIC_IRQ     = 0xFF;
constexpr base::types::U32     NO_EXTI_LINE    = 0xFF;

// SysTick registers and bits.
constexpr base::types::UintPtr SYST_CSR           = 0xE000E010;
constexpr base::types::UintPtr SYST_CVR           = 0xE000E018;
constexpr base::types::UintPtr SYST_RVR           = 0xE000E014;
constexpr base::types::U32     SYST_CSR_ENABLE    = 1U;
constexpr base::types::U32     SYST_CSR_CLKSOURCE = 1U << 2U;
constexpr base::types::U32     SYST_CSR_COUNTFLAG = 1U << 16U;

// RCU registers and fields.
constexpr base::types::UintPtr RCU_AHBEN               = 0x40021014;
constexpr base::types::UintPtr RCU_CFG0                = 0x40021004;
constexpr base::types::UintPtr RCU_CFG1                = 0x4002102C;
constexpr base::types::UintPtr RCU_CTL0                = 0x40021000;
constexpr base::types::UintPtr RCU_RSTSCK              = 0x40021024;
constexpr base::types::U32     RCU_CTL0_HXTALEN        = 1U << 16U;
constexpr base::types::U32     RCU_CTL0_HXTALSTB       = 1U << 17U;
constexpr base::types::U32     RCU_CTL0_PLLEN          = 1U << 24U;
constexpr base::types::U32     RCU_CTL0_PLLSTB         = 1U << 25U;
constexpr base::types::U32     RCU_CFG0_SCS_PLL        = 0x2U;
constexpr base::types::U32     RCU_CFG0_SCSS_MASK      = 0x3U << 2U;
constexpr base::types::U32     RCU_CFG0_SCSS_PLL       = 0x2U << 2U;
constexpr base::types::U32     RCU_CFG0_AHBPSC_SHIFT   = 4;
constexpr base::types::U32     RCU_CFG0_APB1PSC_SHIFT  = 8;
constexpr base::types::U32     RCU_CFG0_APB2PSC_SHIFT  = 11;
constexpr base::types::U32     RCU_CFG0_PLLSEL         = 1U << 16U;
constexpr base::types::U32     RCU_CFG0_PLLPREDV_SHIFT = 17;
constexpr base::types::U32     RCU_CFG0_PLLMF_SHIFT    = 18;
constexpr base::types::U32     RCU_CFG0_PLLMF4_SHIFT   = 27;
constexpr base::types::U32     RCU_CFG1_PLLMF5_SHIFT   = 31;
constexpr base::types::U32     RCU_RSTSCK_V12RSTF      = 1U << 23U;
constexpr base::types::U32     RCU_RSTSCK_RSTFC        = 1U << 24U;
constexpr base::types::U32     RCU_RSTSCK_PORRSTF      = 1U << 27U;
constexpr base::types::U32     RCU_RSTSCK_SWRSTF       = 1U << 28U;
constexpr base::types::U32     RCU_RSTSCK_FWDGTRSTF    = 1U << 29U;

// FMC registers and fields.
constexpr base::types::UintPtr FMC_CTL           = 0x40022010;
constexpr base::types::UintPtr FMC_KEY           = 0x40022004;
constexpr base::types::UintPtr FMC_WS            = 0x40022000;
constexpr base::types::UintPtr FMC_WSEN          = 0x400220FC;
constexpr base::types::U32     FMC_KEY_UNLOCK_1  = 0x45670123;
constexpr base::types::U32     FMC_KEY_UNLOCK_2  = 0xCDEF89AB;
constexpr base::types::U32     FMC_WS_WSCNT_MASK = 0x7U;
constexpr base::types::U32     FMC_CTL_LK        = 1U << 7U;
constexpr base::types::U32     FMC_WSEN_WSEN     = 1U;

// EXTI registers and line numbers.
constexpr base::types::UintPtr EXTI_PD         = 0x40010414;
constexpr base::types::U32     EXTI_LINE_0     = 0;
constexpr base::types::U32     EXTI_LINE_1     = 1;
constexpr base::types::U32     EXTI_LINE_4     = 4;
constexpr base::types::U32     EXTI_LINE_7     = 7;
constexpr base::types::U32     EXTI_LINE_15    = 15;
constexpr base::types::U32     EXTI_LINE_COUNT = 16;
constexpr base::types::U32     EXTI_IRQ0_1_LINES
    = (1U << EXTI_LINE_0) | (1U << EXTI_LINE_1);
constexpr base::types::U32 EXTI_IRQ4_15_LINES
    = (1U << EXTI_LINE_4) | (1U << EXTI_LINE_7) | (1U << EXTI_LINE_15);

// GPIO register layout and reset values.
constexpr base::types::U32     GPIO_PORT_COUNT             = 5;
constexpr base::types::U32     GPIO_AFSEL_PORT_COUNT       = 3;
constexpr base::types::U32     GPIO_PORT_A_INDEX           = 0;
constexpr base::types::UintPtr GPIO_BASES[GPIO_PORT_COUNT] = {
    0x48000000, 0x48000400, 0x48000800, 0x48000C00, 0x48001400,
};
constexpr base::types::U32 GPIO_GATE_MASKS[GPIO_PORT_COUNT] = {
    1U << 17U, 1U << 18U, 1U << 19U, 1U << 20U, 1U << 22U,
};
constexpr base::types::U32 GPIO_CTL0_OFFSET   = 0x00;
constexpr base::types::U32 GPIO_OMODE_OFFSET  = 0x04;
constexpr base::types::U32 GPIO_OSPD0_OFFSET  = 0x08;
constexpr base::types::U32 GPIO_PUD_OFFSET    = 0x0C;
constexpr base::types::U32 GPIO_BOP_OFFSET    = 0x18;
constexpr base::types::U32 GPIO_AFSEL0_OFFSET = 0x20;
constexpr base::types::U32 GPIO_AFSEL1_OFFSET = 0x24;
constexpr base::types::U32 GPIO_OSPD1_OFFSET  = 0x3C;
constexpr base::types::U32 GPIO_A_CTL0_RESET  = 0x28000000;
constexpr base::types::U32 GPIO_A_OSPD0_RESET = 0x0C000000;
constexpr base::types::U32 GPIO_A_PUD_RESET   = 0x24000000;
constexpr base::types::U32 GPIO_BOP_SET_ALL   = 0x0000FFFF;

// Clock and timeout constants.
constexpr base::types::U32 IRC8M_HZ         = 8'000'000;
constexpr base::types::U32 HXTAL_TIMEOUT_MS = 20;
constexpr base::types::U32 HXTAL_TIMEOUT_RELOAD
    = (IRC8M_HZ / 1000U * HXTAL_TIMEOUT_MS) - 1U;

// Fault marker constants.
constexpr base::types::U32 FAULT_MARKER_MAGIC = 0xFA17C0DE;

// Interrupt routing.
constexpr base::types::U32 NVIC_TIMER14_IRQ    = 20;
constexpr base::types::U32 NVIC_DMA_USART0_IRQ = 10;
constexpr base::types::U32 NVIC_DMA_USART1_IRQ = 11;
constexpr base::types::U32 NVIC_USART0_IRQ     = 27;
constexpr base::types::U32 NVIC_USART1_IRQ     = 28;
constexpr base::types::U32 NVIC_EXTI0_1_IRQ    = 5;
constexpr base::types::U32 NVIC_EXTI4_15_IRQ   = 7;
constexpr base::types::U32 PRIORITY_TIMER14    = 3;
constexpr base::types::U32 PRIORITY_DMA_USART0 = 4;
constexpr base::types::U32 PRIORITY_DMA_USART1 = 4;
constexpr base::types::U32 PRIORITY_USART0     = 4;
constexpr base::types::U32 PRIORITY_USART1     = 4;
constexpr base::types::U32 PRIORITY_SYSTICK    = 1;
constexpr base::types::U32 PRIORITY_EXTI0_1    = 3;
constexpr base::types::U32 PRIORITY_EXTI4_15   = 0;

/**
 * @brief   Retained fault status written before an abnormal reboot.
 *
 * @note    Placed in `.noinit`; the linker script must keep it outside the
 *          zeroed `.bss` and preserve it across a system reset.
 */
struct FaultMarker {
    // Validity.
    base::types::U32 magic;      ///< Marker magic written last.
    base::types::U32 complement; ///< Bitwise complement of `magic`.

    // Captured fault status.
    base::types::U32 cfsr; ///< Captured `CFSR`.
    base::types::U32 hfsr; ///< Captured `HFSR`.
    base::types::U32 pc;   ///< Captured stacked PC.
};

__attribute__((section(".noinit"), used)) volatile FaultMarker
    fault_marker; ///< Retained fault marker across reset.

/**
 * @brief   Vector, NVIC and EXTI routing of one virtual interrupt.
 */
struct IrqParams {
    base::types::U32 vector;    ///< Native vector table index.
    base::types::U32 nvic_irq;  ///< NVIC IRQ number or `NO_NVIC_IRQ`.
    base::types::U32 priority;  ///< Priority level, 0 to 15.
    base::types::U32 exti_line; ///< EXTI line or `NO_EXTI_LINE`.
};

/**
 * @brief       Reads one 32-bit memory-mapped register.
 *
 * @param[in]   address Register address.
 *
 * @return      Register value.
 */
base::types::U32 read_register(base::types::UintPtr address) noexcept
{
    return *reinterpret_cast<volatile base::types::U32 *>(address);
}

/**
 * @brief       Writes one 32-bit memory-mapped register.
 *
 * @param[in]   address Register address.
 * @param[in]   value   Value to write.
 */
void write_register(base::types::UintPtr address,
                    base::types::U32     value) noexcept
{
    *reinterpret_cast<volatile base::types::U32 *>(address) = value;
}

/**
 * @brief       Writes one 8-bit memory-mapped register.
 *
 * @param[in]   address Register address.
 * @param[in]   value   Value to write.
 */
void write_byte(base::types::UintPtr address, base::types::U8 value) noexcept
{
    *reinterpret_cast<volatile base::types::U8 *>(address) = value;
}

/**
 * @brief   Orders explicit memory accesses before subsequent accesses.
 */
void data_sync_barrier() noexcept
{
    __asm__ volatile("dsb" ::: "memory");
}

/**
 * @brief   Flushes the instruction pipeline after a system control change.
 */
void instruction_sync_barrier() noexcept
{
    __asm__ volatile("isb" ::: "memory");
}

/**
 * @brief       Returns the AHB prescaler register field for one divisor.
 *
 * @param[in]   divider AHB divider factor.
 *
 * @return      Encoded `RCU_CFG0.AHBPSC` field.
 */
constexpr base::types::U32
    ahb_prescaler_field(base::types::U32 divider) noexcept
{
    switch (divider) {
        case 1:
            return 0;
        case 2:
            return 8;
        case 4:
            return 9;
        case 8:
            return 10;
        case 16:
            return 11;
        case 64:
            return 12;
        case 128:
            return 13;
        case 256:
            return 14;
        case 512:
            return 15;
        default:
            base::diagnostics::abort();
    }
}

/**
 * @brief       Returns the APB prescaler register field for one divisor.
 *
 * @param[in]   divider APB divider factor.
 *
 * @return      Encoded `RCU_CFG0.APBxPSC` field.
 */
constexpr base::types::U32
    apb_prescaler_field(base::types::U32 divider) noexcept
{
    switch (divider) {
        case 1:
            return 0;
        case 2:
            return 4;
        case 4:
            return 5;
        case 8:
            return 6;
        case 16:
            return 7;
        default:
            base::diagnostics::abort();
    }
}

/**
 * @brief       Returns the vector and routing parameters of one interrupt.
 *
 * @param[in]   irq Virtual interrupt number.
 *
 * @return      Vector index, NVIC line, priority and EXTI line mapping.
 */
constexpr IrqParams irq_params(Irq irq) noexcept
{
    switch (irq) {
        case Irq::Timer14:
            return {
                .vector    = 16U + NVIC_TIMER14_IRQ,
                .nvic_irq  = NVIC_TIMER14_IRQ,
                .priority  = PRIORITY_TIMER14,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::DmaUsart0:
            return {
                .vector    = 16U + NVIC_DMA_USART0_IRQ,
                .nvic_irq  = NVIC_DMA_USART0_IRQ,
                .priority  = PRIORITY_DMA_USART0,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::DmaUsart1:
            return {
                .vector    = 16U + NVIC_DMA_USART1_IRQ,
                .nvic_irq  = NVIC_DMA_USART1_IRQ,
                .priority  = PRIORITY_DMA_USART1,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::Usart0:
            return {
                .vector    = 16U + NVIC_USART0_IRQ,
                .nvic_irq  = NVIC_USART0_IRQ,
                .priority  = PRIORITY_USART0,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::Usart1:
            return {
                .vector    = 16U + NVIC_USART1_IRQ,
                .nvic_irq  = NVIC_USART1_IRQ,
                .priority  = PRIORITY_USART1,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::SysTick:
            return {
                .vector    = 15U,
                .nvic_irq  = NO_NVIC_IRQ,
                .priority  = PRIORITY_SYSTICK,
                .exti_line = NO_EXTI_LINE,
            };
        case Irq::Exti0:
            return {
                .vector    = 16U + NVIC_EXTI0_1_IRQ,
                .nvic_irq  = NVIC_EXTI0_1_IRQ,
                .priority  = PRIORITY_EXTI0_1,
                .exti_line = EXTI_LINE_0,
            };
        case Irq::Exti1:
            return {
                .vector    = 16U + NVIC_EXTI0_1_IRQ,
                .nvic_irq  = NVIC_EXTI0_1_IRQ,
                .priority  = PRIORITY_EXTI0_1,
                .exti_line = EXTI_LINE_1,
            };
        case Irq::Exti4:
            return {
                .vector    = 16U + NVIC_EXTI4_15_IRQ,
                .nvic_irq  = NVIC_EXTI4_15_IRQ,
                .priority  = PRIORITY_EXTI4_15,
                .exti_line = EXTI_LINE_4,
            };
        case Irq::Exti7:
            return {
                .vector    = 16U + NVIC_EXTI4_15_IRQ,
                .nvic_irq  = NVIC_EXTI4_15_IRQ,
                .priority  = PRIORITY_EXTI4_15,
                .exti_line = EXTI_LINE_7,
            };
        case Irq::Exti15:
            return {
                .vector    = 16U + NVIC_EXTI4_15_IRQ,
                .nvic_irq  = NVIC_EXTI4_15_IRQ,
                .priority  = PRIORITY_EXTI4_15,
                .exti_line = EXTI_LINE_15,
            };
    }
    base::diagnostics::abort();
}

/**
 * @brief   Checks every virtual interrupt's routing parameters at compile time.
 *
 * @return  True when every parameter is within the hardware limits.
 */
consteval bool irq_params_valid() noexcept
{
    // Check every virtual IRQ mapping against the hardware ranges.
    for (base::types::U32 raw = 0;
         raw <= static_cast<base::types::U32>(Irq::Exti15); ++raw) {
        IrqParams const params = irq_params(static_cast<Irq>(raw));
        if ((params.vector >= VECTOR_TABLE_SIZE)
            || (params.priority >= PRIORITY_LEVELS)) {
            return false;
        }
        if ((params.nvic_irq != NO_NVIC_IRQ)
            && (params.nvic_irq >= NVIC_IRQ_COUNT)) {
            return false;
        }
    }
    return true;
}

static_assert(irq_params_valid());
static_assert(irq_params(Irq::Exti0).vector == irq_params(Irq::Exti1).vector);
static_assert(irq_params(Irq::Exti0).priority
              == irq_params(Irq::Exti1).priority);
static_assert(irq_params(Irq::Exti4).vector == irq_params(Irq::Exti7).vector);
static_assert(irq_params(Irq::Exti4).vector == irq_params(Irq::Exti15).vector);
static_assert(irq_params(Irq::Exti4).priority
              == irq_params(Irq::Exti7).priority);
static_assert(irq_params(Irq::Exti4).priority
              == irq_params(Irq::Exti15).priority);

// Registered interrupt state.
base::types::U32 registered_mask                = 0;  ///< Registered IRQ bits.
Isr              exti_handlers[EXTI_LINE_COUNT] = {}; ///< EXTI line handlers.

/**
 * @brief   Dispatches the shared EXTI0 and EXTI1 vector.
 *
 * @note    Clears the pending flags first, then runs the handlers in line
 *          order. Runs in interrupt context.
 */
void dispatch_exti_0_1() noexcept
{
    // Clear the latched pending flags before invoking handlers.
    base::types::U32 const pending = read_register(EXTI_PD) & EXTI_IRQ0_1_LINES;
    write_register(EXTI_PD, pending);

    // Run pending line handlers in line order.
    if (((pending & (1U << EXTI_LINE_0)) != 0)
        && (exti_handlers[EXTI_LINE_0] != nullptr)) {
        exti_handlers[EXTI_LINE_0]();
    }
    if (((pending & (1U << EXTI_LINE_1)) != 0)
        && (exti_handlers[EXTI_LINE_1] != nullptr)) {
        exti_handlers[EXTI_LINE_1]();
    }
}

/**
 * @brief   Dispatches the shared EXTI4 to EXTI15 vector.
 *
 * @note    Clears the pending flags first, then runs the handlers in line
 *          order. Runs in interrupt context.
 */
void dispatch_exti_4_15() noexcept
{
    // Clear the latched pending flags before invoking handlers.
    base::types::U32 const pending
        = read_register(EXTI_PD) & EXTI_IRQ4_15_LINES;
    write_register(EXTI_PD, pending);

    // Run pending line handlers in line order.
    if (((pending & (1U << EXTI_LINE_15)) != 0)
        && (exti_handlers[EXTI_LINE_15] != nullptr)) {
        exti_handlers[EXTI_LINE_15]();
    }
    if (((pending & (1U << EXTI_LINE_7)) != 0)
        && (exti_handlers[EXTI_LINE_7] != nullptr)) {
        exti_handlers[EXTI_LINE_7]();
    }
    if (((pending & (1U << EXTI_LINE_4)) != 0)
        && (exti_handlers[EXTI_LINE_4] != nullptr)) {
        exti_handlers[EXTI_LINE_4]();
    }
}

/**
 * @brief   Restores every clocked GPIO port to its safe reset configuration.
 *
 * @note    Register-only and callable from any context. Skips ports whose
 *          `RCU_AHBEN` gate is closed. Drives every output latch high before
 *          restoring the control registers; ports without `AFSEL` registers
 *          skip those writes.
 */
void restore_safe_pin_state() noexcept
{
    base::types::U32 const enabled_ports = read_register(RCU_AHBEN);

    // Reset each clocked GPIO port to its safe reset configuration.
    for (base::types::U32 index = 0; index < GPIO_PORT_COUNT; ++index) {
        if ((enabled_ports & GPIO_GATE_MASKS[index]) == 0) {
            continue;
        }

        // Latch all outputs high before restoring the control registers.
        base::types::UintPtr const base = GPIO_BASES[index];
        write_register(base + GPIO_BOP_OFFSET, GPIO_BOP_SET_ALL);
        write_register(base + GPIO_OMODE_OFFSET, 0);
        write_register(base + GPIO_CTL0_OFFSET,
                       (index == GPIO_PORT_A_INDEX) ? GPIO_A_CTL0_RESET : 0);
        write_register(base + GPIO_OSPD0_OFFSET,
                       (index == GPIO_PORT_A_INDEX) ? GPIO_A_OSPD0_RESET : 0);
        write_register(base + GPIO_PUD_OFFSET,
                       (index == GPIO_PORT_A_INDEX) ? GPIO_A_PUD_RESET : 0);
        write_register(base + GPIO_OSPD1_OFFSET, 0);

        // Clear alternate functions only on ports that provide AFSEL registers.
        if (index < GPIO_AFSEL_PORT_COUNT) {
            write_register(base + GPIO_AFSEL0_OFFSET, 0);
            write_register(base + GPIO_AFSEL1_OFFSET, 0);
        }
    }
}

} // namespace

/** @brief Registers one virtual interrupt handler. */
void register_isr(Irq irq, Isr isr) noexcept
{
    // Reject null handlers and duplicate registrations.
    IrqParams const        params = irq_params(irq);
    base::types::U32 const bit    = 1U << static_cast<base::types::U32>(irq);
    if ((isr == nullptr) || ((registered_mask & bit) != 0)) {
        base::diagnostics::abort();
    }
    registered_mask |= bit;

    // Install the handler in the vector table or EXTI second-level table.
    Isr vector_handler = isr;
    if (params.exti_line != NO_EXTI_LINE) {
        exti_handlers[params.exti_line] = isr;
        vector_handler                  = (params.nvic_irq == NVIC_EXTI0_1_IRQ)
                                              ? dispatch_exti_0_1
                                              : dispatch_exti_4_15;
    }
    platform_vector_table[params.vector] = vector_handler;
    data_sync_barrier();

    // Program the priority and enable the interrupt.
    if (params.nvic_irq == NO_NVIC_IRQ) {
        base::types::U32 const shpr3 = read_register(SCB_SHPR3);
        write_register(SCB_SHPR3,
                       (shpr3 & ~SCB_SHPR3_SYSTICK_MASK)
                           | (params.priority << SCB_SHPR3_SYSTICK_SHIFT));
    } else {
        write_byte(NVIC_IPR0 + params.nvic_irq,
                   static_cast<base::types::U8>(params.priority << 4U));
        write_register(NVIC_ISER0, 1U << params.nvic_irq);
    }
    data_sync_barrier();
}

/** @brief Initializes clocks, fault handlers and debug watchdog hold. */
void init() noexcept
{
    // Enable configurable faults and hold the watchdog while debugging.
    write_register(SCB_SHCSR,
                   read_register(SCB_SHCSR) | SCB_SHCSR_FAULT_ENABLES);
    write_register(DBG_CTL0, read_register(DBG_CTL0) | DBG_CTL0_FWDGT_HOLD);

    // Start HXTAL and wait up to 20 ms for stabilization.
    write_register(RCU_CTL0, read_register(RCU_CTL0) | RCU_CTL0_HXTALEN);
    write_register(SYST_CSR, 0);
    write_register(SYST_RVR, HXTAL_TIMEOUT_RELOAD);
    write_register(SYST_CVR, 0);
    write_register(SYST_CSR, SYST_CSR_ENABLE | SYST_CSR_CLKSOURCE);

    bool hxtal_ready = false;
    while (true) {
        if ((read_register(RCU_CTL0) & RCU_CTL0_HXTALSTB) != 0) {
            hxtal_ready = true;
            break;
        }
        if ((read_register(SYST_CSR) & SYST_CSR_COUNTFLAG) != 0) {
            break;
        }
    }
    write_register(SYST_CSR, 0);
    write_register(SYST_RVR, 0);
    write_register(SYST_CVR, 0);
    if (! hxtal_ready) {
        reboot_abnormal(0, 0, 0);
    }

    // Apply flash wait states before increasing the core clock.
    if constexpr (FMC_WAIT_STATES != 0) {
        write_register(FMC_KEY, FMC_KEY_UNLOCK_1);
        write_register(FMC_KEY, FMC_KEY_UNLOCK_2);
        base::types::U32 const ws = read_register(FMC_WS);
        write_register(FMC_WS, (ws & ~FMC_WS_WSCNT_MASK)
                                   | (FMC_WAIT_STATES & FMC_WS_WSCNT_MASK));
        write_register(FMC_WSEN, read_register(FMC_WSEN) | FMC_WSEN_WSEN);
        data_sync_barrier();
        instruction_sync_barrier();
        write_register(FMC_CTL, read_register(FMC_CTL) | FMC_CTL_LK);
    }

    // Program the PLL and bus prescalers, then switch the core clock.
    base::types::U32 const ahb_code     = ahb_prescaler_field(CLK.ahb_div);
    base::types::U32 const apb1_code    = apb_prescaler_field(CLK.apb1_div);
    base::types::U32 const apb2_code    = apb_prescaler_field(CLK.apb2_div);
    base::types::U32 const prediv_field = CLK.pll_prediv - 1U;
    base::types::U32 const pll_mf_low   = CLK.pll_mf & 0xFU;
    base::types::U32 const pll_mf4      = (CLK.pll_mf >> 4U) & 0x1U;
    base::types::U32 const pll_mf5      = (CLK.pll_mf >> 5U) & 0x1U;
    base::types::U32 const cfg0
        = (ahb_code << RCU_CFG0_AHBPSC_SHIFT)
          | (apb1_code << RCU_CFG0_APB1PSC_SHIFT)
          | (apb2_code << RCU_CFG0_APB2PSC_SHIFT) | RCU_CFG0_PLLSEL
          | ((prediv_field & 0x1U) << RCU_CFG0_PLLPREDV_SHIFT)
          | (pll_mf_low << RCU_CFG0_PLLMF_SHIFT)
          | (pll_mf4 << RCU_CFG0_PLLMF4_SHIFT);
    base::types::U32 const cfg1
        = prediv_field | (pll_mf5 << RCU_CFG1_PLLMF5_SHIFT);

    // Enable the PLL and wait for it to lock.
    write_register(RCU_CFG0, cfg0);
    write_register(RCU_CFG1, cfg1);
    write_register(RCU_CTL0, read_register(RCU_CTL0) | RCU_CTL0_PLLEN);
    while ((read_register(RCU_CTL0) & RCU_CTL0_PLLSTB) == 0) {
    }

    // Switch the system clock to the PLL and wait for it to take effect.
    write_register(RCU_CFG0, cfg0 | RCU_CFG0_SCS_PLL);
    while ((read_register(RCU_CFG0) & RCU_CFG0_SCSS_MASK)
           != RCU_CFG0_SCSS_PLL) {
    }
    data_sync_barrier();

    // Give PendSV the lowest priority.
    write_register(SCB_SHPR3,
                   (read_register(SCB_SHPR3) & ~SCB_SHPR3_PENDSV_MASK)
                       | SCB_SHPR3_PENDSV_PRIORITY);
}

/** @brief Performs the terminal normal reboot. */
[[noreturn]] void reboot() noexcept
{
    // Mask interrupts and restore every pin before resetting.
    __asm__ volatile("cpsid i" ::: "memory");
    restore_safe_pin_state();
    data_sync_barrier();

    // Request a system reset and wait for it.
    write_register(SCB_AIRCR, SCB_AIRCR_VECTKEY | SCB_AIRCR_SYSRESETREQ);
    for (;;) {
        __asm__ volatile("nop");
    }
}

/** @brief Performs the register-only abnormal reboot. */
[[noreturn]] void reboot_abnormal(base::types::U32 cfsr,
                                  base::types::U32 hfsr,
                                  base::types::U32 stacked_pc) noexcept
{
    __asm__ volatile("cpsid i" ::: "memory");

    // Leave the live fault state untouched while a debugger is attached.
    if ((read_register(DHCSR) & DHCSR_C_DEBUGEN) != 0) {
        for (;;) {
            __asm__ volatile("bkpt #0" ::: "memory");
        }
    }

    // Restore pins and publish the fault marker before resetting.
    restore_safe_pin_state();
    fault_marker.complement = ~FAULT_MARKER_MAGIC;
    fault_marker.cfsr       = cfsr;
    fault_marker.hfsr       = hfsr;
    fault_marker.pc         = stacked_pc;
    fault_marker.magic      = FAULT_MARKER_MAGIC;
    data_sync_barrier();

    // Request a system reset and wait for it.
    write_register(SCB_AIRCR, SCB_AIRCR_VECTKEY | SCB_AIRCR_SYSRESETREQ);
    for (;;) {
        __asm__ volatile("nop");
    }
}

/** @brief Returns the reset cause and captured fault status at startup. */
ResetInfo reset_info() noexcept
{
    ResetInfo              info {};
    base::types::U32 const magic      = fault_marker.magic;
    base::types::U32 const complement = fault_marker.complement;

    // Prefer the retained fault marker when both copies agree.
    if ((magic == FAULT_MARKER_MAGIC) && (complement == ~FAULT_MARKER_MAGIC)) {
        info.cause              = ResetCause::Fault;
        info.cfsr               = fault_marker.cfsr;
        info.hfsr               = fault_marker.hfsr;
        info.pc                 = fault_marker.pc;
        fault_marker.magic      = 0;
        fault_marker.complement = 0;
        data_sync_barrier();
    } else {
        // Otherwise decode the hardware reset flags.
        base::types::U32 const status = read_register(RCU_RSTSCK);
        if ((status & RCU_RSTSCK_FWDGTRSTF) != 0) {
            info.cause = ResetCause::Watchdog;
        } else if ((status & RCU_RSTSCK_SWRSTF) != 0) {
            info.cause = ResetCause::Software;
        } else if ((status & (RCU_RSTSCK_PORRSTF | RCU_RSTSCK_V12RSTF)) != 0) {
            info.cause = ResetCause::PowerOn;
        } else {
            info.cause = ResetCause::Other;
        }
    }

    // Clear the latched reset flags for the next reset.
    write_register(RCU_RSTSCK, RCU_RSTSCK_RSTFC);
    return info;
}

} // namespace platform

/** @brief Forwards a CPU fault to the abnormal reboot path. */
extern "C" [[noreturn]] void
    platform_fault_reboot(base::types::U32 cfsr,
                          base::types::U32 hfsr,
                          base::types::U32 stacked_pc) noexcept
{
    platform::reboot_abnormal(cfsr, hfsr, stacked_pc);
}
