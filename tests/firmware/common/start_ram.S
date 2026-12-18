// SPDX-License-Identifier: Apache-2.0
//
// Starts the C library for Cortex-M33 programs, in place of newlib's rdimon-crt0, which
// asks the debugger where the stack and heap go. LinkServer answers that with an address in
// the MCXN947's flash, and QEMU with one outside the AN505's Secure memory. This puts the
// core in its reset state, keeps the linker's stack, points VTOR at the program's vectors,
// stops a debugger from halting on faults and clears .bss, then runs main and exits with
// what it returns. startup.S has copied .data by then.
    .syntax unified
    .thumb

    .text
    .thumb_func
    .global _start
_start:
    // LinkServer starts programs with a "soft reset" that only sets SP and PC, so undo what
    // the boot ROM may have left: masks, CONTROL, stack limits and a running SysTick.
    movs r0, #0
    msr control, r0
    isb
    msr basepri, r0
    msr msplim, r0
    msr psplim, r0
    cpsie i
    cpsie f
    ldr r1, =0xE000E010     // SYST_CSR
    str r0, [r1]
    ldr r1, =0xE000ED04     // ICSR: PENDSVCLR and PENDSTCLR
    ldr r2, =0x0A000000
    str r2, [r1]
    ldr r0, =__stack
    mov sp, r0
    ldr r0, =0xE000ED08     // VTOR
    ldr r1, =__vectors
    str r1, [r0]
    // LinkServer sets DEMCR to halt on faults, but tests take faults on purpose.
    ldr r0, =0xE000EDFC     // DEMCR
    ldr r1, [r0]
    bic r1, r1, #0x7F0
    bic r1, r1, #0x1
    str r1, [r0]
    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    movs r2, #0
    b 2f
1:  str r2, [r0], #4
2:  cmp r0, r1
    blo 1b
    bl initialise_monitor_handles
    bl __libc_init_array
    bl main
    bl exit
