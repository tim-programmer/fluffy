// SPDX-License-Identifier: Apache-2.0
//
// Vector table and startup for the generic board. Handlers can be overridden in C.
    .syntax unified
    .cpu cortex-m0plus
    .thumb

    .macro handler name
    .weak \name
    .thumb_set \name, unexpected
    .word \name
    .endm

    .section .vectors, "a"
    .word __stack
    .word reset
    handler nmi_handler
    handler hard_fault_handler
    .rept 7
    .word 0
    .endr
    handler svc_handler
    .word 0
    .word 0
    handler pendsv_handler
    handler systick_handler
    handler irq0_handler
    handler irq1_handler
    handler irq2_handler
    handler irq3_handler
    .rept 28
    .word unexpected
    .endr

    .text
    .thumb_func
    .global reset
reset:
#ifdef __ARM_FP
    ldr r0, =0xE000ED88 // CPACR: give everyone coprocessors 10 and 11, the FPU.
    ldr r1, =0x00F00000
    str r1, [r0]
    dsb
    isb
#endif
    ldr r0, =__data_start
    ldr r1, =__data_end
    ldr r2, =__data_load
    b 2f
1:  ldmia r2!, {r3}
    stmia r0!, {r3}
2:  cmp r0, r1
    blo 1b
    ldr r0, =_start     // The C library clears .bss, then calls main and exit.
    bx r0

    // Exits with code 70.
    .thumb_func
unexpected:
    ldr r1, =1f
    movs r0, #0x20
    bkpt 0xAB
    b .
    .balign 4
1:  .word 0x20026, 70
