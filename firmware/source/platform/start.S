    .syntax unified
    .cpu cortex-m4
    .fpu softvfp
    .thumb

    .equ STACK_PAINT_PATTERN, 0xCCCCCCCC

    .macro VECTOR_TABLE_BODY
    .word __interrupt_stack_end
    .word start
    .word platform_default_handler
    .word platform_fault_handler
    .word platform_fault_handler
    .word platform_fault_handler
    .word platform_fault_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_default_handler
    .word platform_pendsv_handler
    .word platform_default_handler
    .rept 68
    .word platform_default_handler
    .endr
    .endm

    .section .isr_vector, "a", %progbits
    .balign 512
    .global __flash_vector_table
    .type __flash_vector_table, %object
__flash_vector_table:
    VECTOR_TABLE_BODY
    .size __flash_vector_table, . - __flash_vector_table

    .section .data.vector_table, "aw", %progbits
    .balign 512
    .global platform_vector_table
    .type platform_vector_table, %object
platform_vector_table:
    VECTOR_TABLE_BODY
    .size platform_vector_table, . - platform_vector_table

    .section .text.platform_start, "ax", %progbits
    .thumb_func
    .global start
    .type start, %function
start:
    ldr r0, =__data_load_start
    ldr r1, =__data_start
    ldr r2, =__data_end
    b start_data_check
start_data_copy:
    ldr r3, [r0], #4
    str r3, [r1], #4
start_data_check:
    cmp r1, r2
    bcc start_data_copy

    ldr r1, =__bss_start
    ldr r2, =__bss_end
    movs r3, #0
    b start_bss_check
start_bss_zero:
    str r3, [r1], #4
start_bss_check:
    cmp r1, r2
    bcc start_bss_zero

    ldr r0, =platform_vector_table
    ldr r1, =0xE000ED08
    str r0, [r1]
    dsb
    isb

    ldr r1, =0xE000ED88
    ldr r0, [r1]
    ldr r2, =0x00F00000
    orr r0, r0, r2
    str r0, [r1]
    ldr r1, =0xE000EF34
    ldr r0, [r1]
    ldr r2, =0xC0000000
    orr r0, r0, r2
    str r0, [r1]
    dsb
    isb

    ldr r0, =STACK_PAINT_PATTERN
    ldr r1, =__interrupt_stack_start
    ldr r2, =__interrupt_stack_end
    b start_interrupt_paint_check
start_interrupt_paint:
    str r0, [r1], #4
start_interrupt_paint_check:
    cmp r1, r2
    bcc start_interrupt_paint

    ldr r1, =__idle_stack_start
    ldr r2, =__idle_stack_end
    b start_idle_paint_check
start_idle_paint:
    str r0, [r1], #4
start_idle_paint_check:
    cmp r1, r2
    bcc start_idle_paint

    ldr r0, =__idle_stack_end
    bic r0, r0, #7
    msr psp, r0
    isb
    mrs r0, control
    orr r0, r0, #2
    msr control, r0
    isb
    bl main
start_returned:
    b start_returned
    .ltorg
    .size start, . - start

    .section .text.platform_fault_handler, "ax", %progbits
    .thumb_func
    .type platform_fault_handler, %function
platform_fault_handler:
    tst lr, #4
    bne platform_fault_use_psp
    mrs r3, msp
    b platform_fault_have_frame
platform_fault_use_psp:
    mrs r3, psp
platform_fault_have_frame:
    tst lr, #0x10
    beq platform_fault_extended_frame
    ldr r2, [r3, #0x18]
    b platform_fault_load_status
platform_fault_extended_frame:
    ldr r2, [r3, #0x60]
platform_fault_load_status:
    ldr r0, =0xE000ED28
    ldr r0, [r0]
    ldr r1, =0xE000ED2C
    ldr r1, [r1]
    bl platform_fault_reboot
platform_fault_hang:
    b platform_fault_hang
    .ltorg
    .size platform_fault_handler, . - platform_fault_handler

    .section .text.platform_default_handler, "ax", %progbits
    .thumb_func
    .type platform_default_handler, %function
platform_default_handler:
    b platform_default_handler
    .size platform_default_handler, . - platform_default_handler

    .section .text.platform_pendsv_handler, "ax", %progbits
    .weak platform_pendsv_handler
    .thumb_func
    .type platform_pendsv_handler, %function
platform_pendsv_handler:
    bx lr
    .size platform_pendsv_handler, . - platform_pendsv_handler
