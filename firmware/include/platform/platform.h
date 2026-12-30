#pragma once

#include <base/collection/string_view.h>
#include <base/diagnostics/abort.h>
#include <base/types/types.h>

#include <board_config.h>

/**
 * @brief   Why the MCU last reset.
 */
enum class ResetCause : base::types::U8 {
    PowerOn,    ///< Power-on or brown-out reset.
    Software,   ///< `SYSRESETREQ` from `platform::reboot()`.
    Watchdog,   ///< FWDGT timeout reset.
    Fault,      ///< Abnormal reboot marker with captured CPU fault status.
    Other,      ///< Any other reset source.
};

/**
 * @brief   Reset cause and fault registers captured at boot.
 */
struct ResetInfo {
    // Reset source.
    ResetCause cause;   ///< Reset cause decoded at startup.

    // Captured fault status.
    base::types::U32 cfsr;  ///< Captured `CFSR`; meaningful only for `Fault`.
    base::types::U32 hfsr;  ///< Captured `HFSR`; meaningful only for `Fault`.
    base::types::U32 pc;    ///< Captured stacked PC; valid only for `Fault`.
};

/**
 * @brief       Returns the reset cause's qualified name.
 *
 * @param[in]   value   Reset cause value.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(ResetCause value) noexcept;

namespace platform {

/// Target core clock frequency, Hz.
inline constexpr base::types::U32 CPU_TARGET_HZ = 84'000'000;

/**
 * @brief   Selected PLL fields, bus prescalers and derived clock rates.
 *
 * @note    Produced only by `make_clocks()`; all frequencies are exact integer
 *          Hz values.
 */
struct Clocks {
    // PLL selection.
    base::types::U32 hxtal_hz;      ///< Selected HXTAL frequency, Hz.
    base::types::U32 pll_prediv;    ///< PLL input divider factor, 1 or 2.
    base::types::U32 pll_mul;       ///< PLL multiplier factor, 2 to 32.
    base::types::U32 pll_mf;        ///< Encoded PLL multiplier field.

    // Bus prescalers.
    base::types::U32 ahb_div;   ///< AHB prescaler factor, 1.
    base::types::U32 apb1_div;  ///< APB1 prescaler factor, 1 to 16.
    base::types::U32 apb2_div;  ///< APB2 prescaler factor, 1 to 16.

    // Derived bus clocks.
    base::types::U32 cpu_hz;    ///< Core clock frequency, Hz.
    base::types::U32 ahb_hz;    ///< AHB clock frequency, Hz.
    base::types::U32 apb1_hz;   ///< APB1 clock frequency, Hz.
    base::types::U32 apb2_hz;   ///< APB2 clock frequency, Hz.

    // Derived timer clocks.
    base::types::U32 timer0_hz;     ///< TIMER0 kernel clock, Hz.
    base::types::U32 timer1_hz;     ///< TIMER1 kernel clock, Hz.
    base::types::U32 timer2_hz;     ///< TIMER2 kernel clock, Hz.
    base::types::U32 timer13_hz;    ///< TIMER13 kernel clock, Hz.
    base::types::U32 timer14_hz;    ///< TIMER14 kernel clock, Hz.
    base::types::U32 timer15_hz;    ///< TIMER15 kernel clock, Hz.
    base::types::U32 timer16_hz;    ///< TIMER16 kernel clock, Hz.
};

/**
 * @brief       Selects the PLL fields and bus prescalers for one clock target.
 *
 * @note        Compile-time only. Rejects an unsupported or inexact combination
 *              at compile time. The PLL input stays within 1 to 25 MHz and the
 *              PLL output within 16 to 84 MHz; the smallest power-of-two APB
 *              prescaler keeps both APB domains at or below 42 MHz, and the
 *              timer kernel clocks double the APB clocks when the APB prescaler
 *              is greater than one (Section 2.1).
 *
 * @param[in]   hxtal_hz    HXTAL frequency, Hz.
 * @param[in]   target_hz   Target core clock frequency, Hz.
 *
 * @return      Clock plan for the selected PLL and bus divisors.
 */
consteval Clocks make_clocks(base::types::U32 hxtal_hz,
                             base::types::U32 target_hz) noexcept
{
    if ((hxtal_hz == 0) || (target_hz < 16'000'000)
        || (target_hz > 84'000'000)) {
        base::diagnostics::abort();
    }

    base::types::U32 prediv = 0;
    base::types::U32 mul    = 0;
    for (base::types::U32 candidate = 1; candidate <= 2; ++candidate) {
        if ((hxtal_hz % candidate) != 0) {
            continue;
        }
        base::types::U32 const pll_in_hz = hxtal_hz / candidate;
        if ((pll_in_hz < 1'000'000) || (pll_in_hz > 25'000'000)) {
            continue;
        }
        if ((target_hz % pll_in_hz) != 0) {
            continue;
        }
        base::types::U32 const candidate_mul = target_hz / pll_in_hz;
        if ((candidate_mul >= 2) && (candidate_mul <= 32)) {
            prediv = candidate;
            mul    = candidate_mul;
            break;
        }
    }
    if (prediv == 0) {
        base::diagnostics::abort();
    }

    base::types::U32 apb_div = 0;
    for (base::types::U32 candidate = 1; candidate <= 16; candidate *= 2) {
        if ((target_hz % candidate) != 0) {
            continue;
        }
        base::types::U32 const bus_hz = target_hz / candidate;
        if (bus_hz <= 42'000'000) {
            apb_div = candidate;
            break;
        }
    }
    if (apb_div == 0) {
        base::diagnostics::abort();
    }

    base::types::U32 const bus_hz   = target_hz / apb_div;
    base::types::U32 const timer_hz = (apb_div == 1) ? bus_hz : (bus_hz * 2);
    Clocks                 plan {};
    plan.hxtal_hz   = hxtal_hz;
    plan.pll_prediv = prediv;
    plan.pll_mul    = mul;
    plan.pll_mf     = (mul <= 16) ? (mul - 2) : (mul - 1);
    plan.ahb_div    = 1;
    plan.apb1_div   = apb_div;
    plan.apb2_div   = apb_div;
    plan.cpu_hz     = target_hz;
    plan.ahb_hz     = target_hz;
    plan.apb1_hz    = bus_hz;
    plan.apb2_hz    = bus_hz;
    plan.timer0_hz  = timer_hz;
    plan.timer1_hz  = timer_hz;
    plan.timer2_hz  = timer_hz;
    plan.timer13_hz = timer_hz;
    plan.timer14_hz = timer_hz;
    plan.timer15_hz = timer_hz;
    plan.timer16_hz = timer_hz;
    return plan;
}

/**
 * @brief       Returns the flash wait-state count for one core frequency.
 *
 * @note        Compile-time only; rejects frequencies above 84 MHz. The table
 *              returns zero wait states through 84 MHz and is the single place
 *              a verified device requirement changes (Section 2.1).
 *
 * @param[in]   cpu_hz  Core clock frequency, Hz.
 *
 * @return      Required flash wait states, counts.
 */
consteval base::types::U32 flash_wait_states(base::types::U32 cpu_hz) noexcept
{
    if ((cpu_hz == 0) || (cpu_hz > 84'000'000)) {
        base::diagnostics::abort();
    }
    return 0;
}

/// Core and bus clock plan for this build.
inline constexpr Clocks CLK = make_clocks(HXTAL_HZ, CPU_TARGET_HZ);
/// Core clock frequency, Hz.
inline constexpr base::types::U32 CPU_HZ = CLK.cpu_hz;
/// Flash wait-state count for `CPU_HZ`, counts.
inline constexpr base::types::U32 FMC_WAIT_STATES = flash_wait_states(CPU_HZ);

static_assert(CLK.cpu_hz == CPU_TARGET_HZ);
static_assert(CLK.apb1_hz <= 42'000'000);
static_assert(CLK.apb2_hz <= 42'000'000);

/**
 * @brief   Virtual interrupt numbers of the registered sources.
 */
enum class Irq : base::types::U8 {
    Timer14,    ///< TIMER14 wrap interrupt.
    DmaUsart0,  ///< DMA0 channel servicing USART0.
    DmaUsart1,  ///< DMA0 channel servicing USART1.
    Usart0,     ///< USART0 global interrupt.
    Usart1,     ///< USART1 global interrupt.
    SysTick,    ///< Cortex-M4 SysTick timer.
    Exti0,      ///< EXTI line 0 (fan F3 FG).
    Exti1,      ///< EXTI line 1 (fan F5 FG).
    Exti4,      ///< EXTI line 4 (fan F2 FG).
    Exti7,      ///< EXTI line 7 (fan F1 FG).
    Exti15,     ///< EXTI line 15 (PA15 undervoltage input).
};

/**
 * @brief       Returns the interrupt's qualified name.
 *
 * @param[in]   value   Virtual interrupt number.
 *
 * @return      Qualified enumerator literal, or an empty view for an unknown
 *              value.
 */
constexpr base::collection::StringView to_text(Irq value) noexcept;

/**
 * @brief   An interrupt service routine.
 *
 * @note    Runs in interrupt context with its source acknowledged; posts the
 *          deferral through the owning service, never blocks (Section 1.3).
 */
using Isr = void (*)();

/**
 * @brief       Registers the handler of one virtual interrupt.
 *
 * @note        Init phase only. A dedicated vector stores `isr` directly; a
 *              shared vector keeps the platform dispatcher and stores `isr` in
 *              the second-level table. Registering one slot twice is a fatal
 *              initialization error, and a shared vector's sources must agree
 *              on priority. Programs the priority and enables the vector;
 *              register-only, with no allocation or lock.
 *
 * @param[in]   irq Virtual interrupt whose vector receives the handler.
 * @param[in]   isr Handler to install; must not be null.
 */
void register_isr(Irq irq, Isr isr) noexcept;

/**
 * @brief   Initializes the core clock, fault handlers and debug watchdog hold.
 *
 * @note    `main`'s first call, before any driver or task starts. Enables the
 *          configurable fault handlers (`SCB->SHCSR`), sets
 *          `DBG_CTL0.FWDGT_HOLD`, starts HXTAL with a 20 ms timeout that ends
 *          in `reboot_abnormal()` with zeroed status, writes the flash
 *          wait-state table when the plan needs one, programs the PLL and
 *          prescalers and switches the core to `CPU_TARGET_HZ`. Configures no
 *          pin, opens no peripheral clock gate and leaves `AIRCR.PRIGROUP` at
 *          its reset value.
 */
void init() noexcept;

/**
 * @brief   Performs the terminal normal reboot.
 *
 * @note    Only `main` calls it, after `schedule::idle_task()` has returned,
 *          `watchdog::prereboot()` and destructors have run, and the final
 *          watchdog feed has completed; interrupts are already masked. Drives
 *          every output latch high, returns every GPIO port to its power-on
 *          configuration and requests `AIRCR.SYSRESETREQ`; touches no driver,
 *          allocator or scheduler state. The next boot reports
 *          `ResetCause::Software`.
 */
[[noreturn]] void reboot() noexcept;

/**
 * @brief       Performs the register-only abnormal reboot.
 *
 * @note        Usable from any context, including the four fault vectors and
 *              startup before drivers exist. Masks interrupts. With a debugger
 *              attached (`DHCSR.C_DEBUGEN`) loops on `BKPT` without modifying
 *              the stacked frame or `CFSR`/`HFSR`/`MMFAR`/`BFAR`, and writes no
 *              marker. Without a debugger restores the safe pin state with
 *              register writes (every output latch high, every GPIO port
 *              cleared, skipping ports whose `RCU_AHBEN` gate is still closed),
 *              writes the retained `.noinit` marker with `cfsr`, `hfsr` and
 *              `stacked_pc`, orders it with `DSB`, then writes `AIRCR` with
 *              `VECTKEY` and `SYSRESETREQ` and spins. The next boot reports
 *              `ResetCause::Fault` with the recorded status.
 *
 * @param[in]   cfsr        Captured `CFSR` value.
 * @param[in]   hfsr        Captured `HFSR` value.
 * @param[in]   stacked_pc  Captured stacked PC value.
 */
[[noreturn]] void reboot_abnormal(base::types::U32 cfsr,
                                  base::types::U32 hfsr,
                                  base::types::U32 stacked_pc) noexcept;

/**
 * @brief   Returns the reset cause and captured fault status at startup.
 *
 * @note    Boot context; reads the retained abnormal-reboot marker and clears
 *          it after decoding. `ResetCause::Fault` carries the recorded `CFSR`,
 *          `HFSR` and stacked PC; an FWDGT timeout reports
 *          `ResetCause::Watchdog`, decoded from `RCU_RSTSCK`.
 *
 * @return  Reset cause and captured status.
 */
ResetInfo reset_info() noexcept;

extern "C" {
/**
 * @brief   Power-on entry that prepares memory and the FPU and calls `main`.
 *
 * @note    The reset vector points at this symbol by name; no module calls it.
 *          Its body is `source/platform/start.S`: copies `.data`, zeroes
 *          `.bss`, enables the FPU, paints the MSP and idle stacks and switches
 *          thread mode to the idle stack with `CONTROL.SPSEL`, leaving MSP as
 *          the interrupt stack. Calls `main` and never returns.
 */
[[noreturn]] void start() noexcept;
}

} // namespace platform

#include <platform/platform.hpp> // IWYU pragma: export
