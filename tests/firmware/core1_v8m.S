// SPDX-License-Identifier: Apache-2.0
//
// Code for the MCXN947's second core, CPU1, which dual_mcxn947.c copies to the free end of
// RAM and starts through SYSCON. It finds everything relative to itself, so it runs at
// either of RAM's aliases. Its block, at a 4 KB boundary:
//   0x000  vector table, which dual_mcxn947.c fills in
//   0x100  this code
//   0x400  results, in the order of the stores below
//   0x1000 top of the stack
// It records its identification registers and which features it has, tries a DSP and two
// floating-point instructions, takes turns with CPU0 on a counter, and sets done.
    .syntax unified
    .thumb
    .cpu cortex-m33
    .fpu fpv5-sp-d16

    .equ RESULT_CPUID, 0
    .equ RESULT_PFR1, 4
    .equ RESULT_MPU_TYPE, 8
    .equ RESULT_ICTR, 12
    .equ RESULT_MVFR0, 16
    .equ RESULT_CPACR, 20
    .equ RESULT_PRIORITY, 24
    .equ RESULT_VTOR, 28
    .equ RESULT_CONTROL, 32
    .equ RESULT_QADD, 36
    .equ RESULT_VMOV, 40
    .equ RESULT_FAULTS, 44
    .equ RESULT_FAULT_CFSR, 48
    .equ RESULT_FAULT_HFSR, 52
    // A second and third fault's are at 56 and 60, and 64 and 68.
    .equ RESULT_COUNTER, 72
    .equ RESULT_DONE, 76
    .equ RESULT_STARTED, 80

    .section .text.core1, "ax"
    .balign 4
    .global core1_code, core1_code_end, core1_reset_offset, core1_fault_offset
core1_code:

    .thumb_func
core1_reset:
    adr r7, core1_code
    sub r7, r7, #0x100
    add r7, r7, #0x400          // r7: results
    ldr r6, =0xE000E000         // r6: the system control space
    movs r0, #0
    str r0, [r7, #RESULT_FAULTS]
    // Identification and features.
    ldr r0, [r6, #0xD00]        // CPUID
    str r0, [r7, #RESULT_CPUID]
    ldr r0, [r6, #0xD44]        // ID_PFR1: Security extension in bits 7:4
    str r0, [r7, #RESULT_PFR1]
    ldr r0, [r6, #0xD90]        // MPU_TYPE
    str r0, [r7, #RESULT_MPU_TYPE]
    ldr r0, [r6, #0x004]        // ICTR
    str r0, [r7, #RESULT_ICTR]
    ldr r1, =0xE000EF40         // MVFR0
    ldr r0, [r1]
    str r0, [r7, #RESULT_MVFR0]
    ldr r1, =0xE000ED88         // CPACR: try to enable CP10 and CP11
    mov r0, #0x00F00000
    str r0, [r1]
    dsb
    isb
    ldr r0, [r1]
    str r0, [r7, #RESULT_CPACR]
    ldr r1, =0xE000E400         // NVIC_IPR0: implemented priority bits
    mov r0, #0xFF
    str r0, [r1]
    ldr r0, [r1]
    str r0, [r7, #RESULT_PRIORITY]
    movs r0, #0
    str r0, [r1]
    ldr r0, [r6, #0xD08]        // VTOR
    str r0, [r7, #RESULT_VTOR]
    mrs r0, control
    str r0, [r7, #RESULT_CONTROL]
    // A DSP instruction, then a floating-point one. Each faults if the core lacks it, and the
    // handler records why and steps over it.
    movs r0, #2
    movs r1, #3
    movs r2, #0x5A
    qadd r2, r0, r1
    str r2, [r7, #RESULT_QADD]
    vmov s0, r0
    vmov r2, s0
    str r2, [r7, #RESULT_VMOV]
    // Take turns with CPU0 on the counter: CPU0 makes it odd, and this even, 1,000 times
    // each. Exclusive accesses would not do, as the two cores' monitors do not see each
    // other's stores to RAM.
    movs r0, #1
    str r0, [r7, #RESULT_STARTED]
    ldr r3, =2001
1:  ldr r1, [r7, #RESULT_COUNTER]
    cmp r1, r0
    bne 1b
    adds r1, r0, #1
    str r1, [r7, #RESULT_COUNTER]
    adds r0, r0, #2
    cmp r0, r3
    blo 1b
    ldr r0, =0x600DC0DE
    dmb
    str r0, [r7, #RESULT_DONE]
    dsb
2:  wfi
    b 2b

    // Records the fault and steps over the 32-bit instruction that caused it.
    .thumb_func
core1_fault:
    adr r3, core1_code
    sub r3, r3, #0x100
    add r3, r3, #0x400
    ldr r2, [r3, #RESULT_FAULTS]
    adds r2, r2, #1
    str r2, [r3, #RESULT_FAULTS]
    cmp r2, #3                  // Room for three.
    it hi
    movhi r2, #3
    ldr r1, =0xE000ED28         // CFSR, then HFSR
    ldr r0, [r1]
    str r0, [r1]
    lsls r2, r2, #3
    add r2, r2, r3
    str r0, [r2, #RESULT_FAULT_CFSR - 8]
    ldr r0, [r1, #4]
    str r0, [r1, #4]
    str r0, [r2, #RESULT_FAULT_HFSR - 8]
    ldr r0, [sp, #24]
    adds r0, r0, #4
    str r0, [sp, #24]
    bx lr

    .ltorg
core1_code_end:

    .balign 4
core1_reset_offset:
    .word core1_reset - core1_code
core1_fault_offset:
    .word core1_fault - core1_code
