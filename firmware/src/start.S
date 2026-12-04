/* ARM926EJ-S (ARMv5TEJ) startup vector table and C runtime init for GP328xxA */

    .section .vectors, "ax"
    .arm
    .global _start

_start:
    ldr pc, _vec_reset
    ldr pc, _vec_undef
    ldr pc, _vec_swi
    ldr pc, _vec_pabt
    ldr pc, _vec_dabt
    nop
    ldr pc, _vec_irq
    ldr pc, _vec_fiq

_vec_reset: .word reset_handler
_vec_undef: .word default_trap
_vec_swi:   .word default_trap
_vec_pabt:  .word default_trap
_vec_dabt:  .word default_trap
_vec_irq:   .word default_trap
_vec_fiq:   .word default_trap

    .section .text.startup, "ax"
    .arm

reset_handler:
    /* Disable IRQ & FIQ, enter SVC mode (0x13) */
    msr cpsr_c, #0xD3
    ldr sp, =_stack_svc_top

    /* Setup IRQ stack (0x12) */
    msr cpsr_c, #0xD2
    ldr sp, =_stack_irq_top

    /* Setup FIQ stack (0x11) */
    msr cpsr_c, #0xD1
    ldr sp, =_stack_fiq_top

    /* Return to SVC mode (IRQ/FIQ masked) */
    msr cpsr_c, #0xD3

    /* Zero .bss */
    ldr r0, =_bss_start
    ldr r1, =_bss_end
    mov r2, #0
1:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

    /* Jump to C main() */
    bl main

default_trap:
    b default_trap
