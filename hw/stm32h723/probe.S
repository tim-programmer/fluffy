// SPDX-License-Identifier: Apache-2.0
// A freestanding image. The debugger stops at probe_done before semihosting.
.syntax unified
.cpu cortex-m7
.thumb
.section .vectors, "a"
.word 0x20020000, reset
.rept 9
.word unexpected
.endr
.word svc_handler
.rept 4
.word unexpected
.endr

.text
.thumb_func
.global reset
reset:
#ifdef PROBE_DFU
    // DFU enters from ROM rather than a debug reset. Quiesce SysTick.
    cpsid i
    ldr r0, =0xe000e010
    movs r1, #0
    str r1, [r0]
    msr basepri, r1
    msr faultmask, r1
    // The ROM may leave USB interrupt sources enabled or pending.
    ldr r0, =0xe000e180   // ICER
    mvn r1, #0
    movs r2, #8
1:  str r1, [r0, #0x100]  // ICPR
    str r1, [r0], #4
    subs r2, #1
    bne 1b
    ldr r0, =0x24009000
    ldr r1, =0x4d375354   // Started, for diagnosing an incomplete run.
    str r1, [r0, #44]
    ldr r0, =0xe000ed04
    ldr r1, =0x0a000000
    str r1, [r0]          // Clear pending SysTick and PendSV.
#endif
    ldr r0, =0xe000ed00
    ldr r4, [r0]
    ldr r1, =image_base
    str r1, [r0, #8]      // VTOR
    dsb
    isb
    cpsie i

    ldr r0, =0x00020003
    ldr r1, =0x00040005
    smuad r5, r0, r1      // 2*4 + 3*5
    movs r0, #119
    movs r1, #7
    udiv r6, r0, r1
    movs r7, #0

    ldr r0, =0xe000edfc   // DEMCR.TRCENA
    ldr r1, [r0]
    orr r1, r1, #0x01000000
    str r1, [r0]
#ifdef PROBE_DFU
    ldr r0, =0xe0001fb0   // DWT_LAR
    ldr r1, =0xc5acce55
    str r1, [r0]
#endif
    ldr r0, =0xe0001000   // DWT_CTRL.CYCCNTENA
    ldr r1, [r0]
    orr r1, r1, #1
    str r1, [r0]
    dsb
    isb
    adds r0, #4
    movs r2, #0
    .balign 32
    ldr r1, [r0]
    ldr r3, [r0]
    sub r8, r3, r1
    .balign 32
    ldr r1, [r0]
    .rept 16
    adds r2, #1
    .endr
    ldr r3, [r0]
    sub r9, r3, r1
    .balign 32
    ldr r1, [r0]
    svc #7
    ldr r3, [r0]
    sub r10, r3, r1

    ubfx r0, r4, #4, #12
    movw r1, #0xc27
    cmp r0, r1
    bne failed
    cmp r5, #23
    bne failed
    cmp r6, #17
    bne failed
    cmp r7, #11
    bne failed
    cmp r2, #16
    bne failed
    mrs r0, ipsr
    cbnz r0, failed
    cmp r9, r8
    bls failed
    cmp r10, r8
    bls failed
    ldr r1, =success
    ldr r11, =0x20026     // ADP_Stopped_ApplicationExit
    b probe_done
failed:
    ldr r1, =failure
    mov r11, #1
.thumb_func
.global probe_done
probe_done:
#ifdef PROBE_DFU
    // Keep the results outside the ROM bootloader workspace across SYSRESETREQ.
    ldr r0, =0x24009000
    stmia r0!, {r2,r4-r11}
    ldr r3, =0xe000ed14
    ldr r1, [r3]          // Cache state (CCR).
    str r1, [r0], #4
#ifdef PROBE_BATCH
#ifdef PROBE_ITCM
    // Relocate the position-independent batch, including its literal pool.
    ldr r0, =image_base
    movw r1, #0x8000
    movw r2, #1024
2:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, #1
    bne 2b
    dsb
    isb
    ldr r0, =batch
    uxth r0, r0
    blx r0
#elif defined(PROBE_CACHED)
    // Stack, code and data in AXI SRAM. The caches are off again, and what they held is in
    // memory, before the boot ROM reads the results.
    ldr r1, =0x24020000
    mov sp, r1
    ldr r5, =0xe000ef60   // DCISW: they start with anything in them.
    bl every_line
    ldr r4, =0xe000ed14
    ldr r1, [r4]
    orr r1, r1, #0x30000
    str r1, [r4]
    dsb
    isb
    bl batch
    ldr r4, =0xe000ed14
    ldr r1, [r4]
    bic r1, r1, #0x30000
    str r1, [r4]
    dsb
    isb
    ldr r5, =0xe000ef74   // DCCISW
    bl every_line
    ldr r1, =0x20020000
    mov sp, r1
#else
    bl batch
#endif
#endif
    ldr r1, =0x4d37524d   // Completion marker written last.
    str r1, [r0]
    dsb
    // A final write to a different doubleword lets the first marker reach SRAM.
    str r1, [r0, #16]
    dsb
    // Drain posted writes through the AXI bridge before requesting reset.
    ldr r3, [r0]
    cmp r3, r1
    bne unexpected
    movw r3, #4096
1:  subs r3, #1
    bne 1b
    dsb
#ifdef PROBE_BATCH
#ifdef PROBE_CACHED
    b 9f
// Does the operation at r5 to every line of the data cache, and empties the instruction cache.
.thumb_func
every_line:
    movw r2, #0x1fe0
1:  movs r1, #0
2:  orr r3, r2, r1, lsl #30
    str r3, [r5]
    adds r1, #1
    cmp r1, #4
    bne 2b
    subs r2, #32
    bpl 1b
    ldr r3, =0xe000ef50   // ICIALLU
    str r1, [r3]
    dsb
    isb
    bx lr
9:
#endif
.global batch_done
batch_done:
    // Re-enter the H723 system bootloader without sampling BOOT0 or running flash.
    // ST AN2606, STM32H72xxx/73xxx system memory boot mode.
    cpsid i
    ldr r0, =0xe0001000
    movs r1, #0
    str r1, [r0]
    ldr r0, =0xe000edfc
    str r1, [r0]
    ldr r0, =0x1ff09800
    ldr r2, [r0]
    ldr r3, [r0, #4]
    lsrs r1, r3, #16
    movw r4, #0x1ff0
    subs r1, r1, r4
    cmp r1, #1
    bhi unexpected
    ldr r1, =0xe000ed08
    str r0, [r1]
    msr msp, r2
    dsb
    isb
    cpsie i
    bx r3
#else
    ldr r0, =0xe000ed0c
    ldr r1, =0x05fa0004
    str r1, [r0]
    dsb
    b unexpected
#endif
#else
    movs r0, #4
    bkpt #0xab
    movs r0, #0x18
    mov r1, r11
    bkpt #0xab
#endif
.thumb_func
unexpected:
    b unexpected

.thumb_func
svc_handler:
    mrs r7, ipsr
    movs r2, #0           // Exception return must restore the stacked r2.
    bx lr

.section .rodata
success: .asciz "M7 CPUID DSP UDIV SVC DWT ok\n"
failure: .asciz "M7 probe failed\n"
