.syntax unified
.cpu cortex-m7
.fpu fpv5-d16
.thumb
.section .vectors, "a"
.word 0x20020000, reset
.rept 14
.word unexpected
.endr
.text
.thumb_func
.global reset
reset:
    cpsid i
    ldr r0, =0xe000e010
    movs r1, #0
    str r1, [r0]
    msr basepri, r1
    msr faultmask, r1
    msr control, r1
    isb
    ldr r0, =0xe000e180
    mvn r1, #0
    movs r2, #8
1:  str r1, [r0, #0x100]
    str r1, [r0], #4
    subs r2, #1
    bne 1b
    ldr r0, =0xe000ed04
    ldr r1, =0x0a000000
    str r1, [r0]
    ldr r0, =0xe000ed08
    ldr r1, =0x24008000
    str r1, [r0]
    ldr r0, =0xe000ed88
    ldr r1, [r0]
    orr r1, r1, #0xf00000
    str r1, [r0]
    dsb
    isb
    ldr r0, =0xe000edfc
    ldr r1, [r0]
    orr r1, r1, #0x01000000
    str r1, [r0]
    ldr r0, =0xe0001fb0
    ldr r1, =0xc5acce55
    str r1, [r0]
    ldr r0, =0xe0001000
    ldr r1, [r0]
    orr r1, r1, #1
    str r1, [r0]
    dsb
    isb
    ldr r0, =code_load
    ldr r1, =code_start
    ldr r2, =code_end
2:  ldr r3, [r0], #4
    str r3, [r1], #4
    cmp r1, r2
    blo 2b
    dsb
    isb
    ldr r0, =0xe000e010    // Watchdog: SysTick after 2^24 cycles
    ldr r1, =0xffffff
    str r1, [r0, #4]
    str r1, [r0, #8]
    movs r1, #7
    str r1, [r0]
    cpsie i
.ifdef CLOCK
    // CLOCK=1: the core at 64 MHz, the buses at 32. 2: both at 84. 3: the core at 168, the buses at 84, which
    // is within what the default core voltage allows (DS13313, table 12). The voltage is not touched.
    ldr r0, =0x58024400    // RCC
.if CLOCK > 1
    ldr r1, =0x02020100    // PLL1 takes HSI/16 = 4 MHz.
    str r1, [r0, #0x28]
    ldr r1, =0x00010008    // Input 4-8 MHz, wide VCO, only output P.
    str r1, [r0, #0x2c]
    ldr r1, =0x01010000+((CLOCK==3)&1)*0x200+((CLOCK==2)&1)*0x600+83
    str r1, [r0, #0x30]    // 336 MHz, divided by 2 or 4.
    ldr r1, [r0]
    orr r1, r1, #0x01000000
    str r1, [r0]
4:  ldr r1, [r0]
    tst r1, #0x02000000
    beq 4b
.endif
    movw r1, #0x40         // The peripheral buses at half of AHB.
    str r1, [r0, #0x20]
    movw r1, #0x440
    str r1, [r0, #0x1c]
.if CLOCK == 2
    movs r1, #0x40
.else
    movs r1, #0x48         // AXI and AHB at half the core clock.
.endif
    str r1, [r0, #0x18]
    ldr r1, [r0, #0x18]
    dsb
.if CLOCK > 1
    movs r1, #3
    str r1, [r0, #0x10]
4:  ldr r1, [r0, #0x10]
    and r1, r1, #0x38
    cmp r1, #0x18
    bne 4b
.endif
    dsb
    isb
.endif
    ldr r0, =run
    blx r0
    cpsid i
    ldr r0, =0xe000e010
    movs r1, #0
    str r1, [r0]
    // Copy results to AXI SRAM
    ldr r0, =0x24018000
    ldr r1, =0x20010000
    movw r2, #4096-4
    add r3, r0, #16
3:  ldr r4, [r1], #4
    str r4, [r3], #4
    subs r2, #1
    bne 3b
    ldr r3, =0xe000ed14
    ldr r1, [r3]
    str r1, [r0, #4]
    ldr r3, =0xe000e008
    ldr r1, [r3]
    str r1, [r0, #8]
    ldr r1, =0x4d37524d
    str r1, [r0]
    dsb
    str r1, [r0, #12]
    dsb
    ldr r3, [r0]
    movw r3, #4096
1:  subs r3, #1
    bne 1b
    dsb
.thumb_func
.global batch_done
batch_done:
    cpsid i
    ldr r0, =0xe000e010
    movs r1, #0
    str r1, [r0]
    ldr r0, =0xe000ed04
    ldr r1, =0x02000000
    str r1, [r0]
    ldr r0, =0xe0001000
    movs r1, #0
    str r1, [r0]
    ldr r0, =0xe000edfc
    str r1, [r0]
.ifdef CLOCK
    ldr r0, =0x58024400    // Back to HSI first, then all as the bootloader left it.
    movs r1, #0
    str r1, [r0, #0x10]
4:  ldr r1, [r0, #0x10]
    tst r1, #0x38
    bne 4b
    movs r1, #0
    str r1, [r0, #0x18]
    str r1, [r0, #0x1c]
    str r1, [r0, #0x20]
    ldr r1, [r0]
    bic r1, r1, #0x01000000
    str r1, [r0]
4:  ldr r1, [r0]
    tst r1, #0x02000000
    bne 4b
    ldr r1, =0x02020200
    str r1, [r0, #0x28]
    ldr r1, =0x01ff0000
    str r1, [r0, #0x2c]
    ldr r1, =0x01010280
    str r1, [r0, #0x30]
    dsb
.endif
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
.thumb_func
unexpected:
    ldr r0, =0x24018000
    mrs r1, ipsr
    str r1, [r0, #4]
    ldr r1, [sp, #24]
    str r1, [r0, #8]
    ldr r1, =0x4641554c
    str r1, [r0]
    dsb
    ldr r0, =0x2001ffe0
    msr msp, r0
    ldr r1, =batch_done
    bic r1, #1
    str r1, [r0, #24]
    mov r1, #0x01000000
    str r1, [r0, #28]
    ldr r1, =0xe000ed28
    ldr r2, [r1]
    str r2, [r1]
    ldr lr, =0xfffffff9
    bx lr
.ltorg
.section .itcm, "ax"
.thumb_func
run:
    sub sp, #64
    push {r4-r11,lr}
    ldr r8, =0x20010000
    ldr r9, =table
    ldr r10, =table_end
1:  ldr r3, =0xe000e008
    ldr r2, [r9, #4]
    str r2, [r3]           // ACTLR
    dsb
    isb
    ldr r3, =0xe000ef78
    movs r2, #0
    str r2, [r3]           // BPIALL
    dsb
    isb
    movs r11, #REPS
2:  bl setup
    ldr r3, [r9]
    dsb
    isb
    blx r3
    subs r11, #1
    bne 2b
    adds r9, #8
    cmp r9, r10
    blo 1b
    ldr r3, =0xe000e008
    movs r2, #0
    str r2, [r3]
    dsb
    isb
    pop {r4-r11,lr}
    add sp, #64
    bx lr
.thumb_func
setup:
    ldr r6, =0x20001000
    ldr r0, =0x20000f00
    movs r1, #160
    mov r2, r6
3:  str r2, [r0], #4       // Every word points back, so loaded pointers stay valid.
    subs r1, #1
    bne 3b
    ldr r0, =0xe0001004
    movs r2, #1
    movs r4, #2
    movs r5, #3
    movs r7, #4
    movs r3, #5
    mov r12, r6
    vmov s0, r2
    bx lr
.ltorg
.macro begin align
    .balign 32
    .rept \align
    nop
    .endr
.endm
.include "body.inc"
