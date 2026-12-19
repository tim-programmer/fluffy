// SPDX-License-Identifier: Apache-2.0
// Inspect what the H723 ROM left for probe.S. Its startup does not write
// CONTROL, RCC, CPACR or FPCCR. No FP instruction runs in this image.
.syntax unified
.cpu cortex-m7
.thumb
.section .text.state, "ax"
.thumb_func
.global batch
batch:
    ldr r8, =0x24009040
    movs r9, #5
    ldr r0, =image_base
    ldr r1, =record
    str r1, [r0, #44]
    dsb
    isb
.macro result name, reg
    str \reg, [r8], #4
.endm
repeat:
    mrs r1, control
    result control, r1
    ldr r0, =0xe000ed88
    ldr r1, [r0]
    result cpacr, r1
    ldr r0, =0xe000ef34
    ldr r1, [r0]
    result fpccr, r1
    ldr r0, =0xe000ef90
    ldr r1, [r0]
    result itcmcr, r1
    ldr r1, [r0, #4]
    result dtcmcr, r1
    ldr r0, =0x58024400
    ldr r1, [r0]
    result rcc_cr, r1
    ldr r1, [r0, #16]
    result rcc_cfgr, r1
    ldr r1, [r0, #24]
    result rcc_d1cfgr, r1
    mrs r1, msp
    result thread_msp, r1
    svc #7
    result exc_return, r4
    result handler_msp, r5
    result handler_fpccr, r6
    subs r9, #1
    bne repeat
    ldr r0, =0x24009000
    sub r8, r8, r0
    str r8, [r0, #48]
    adds r0, #40
    bx lr
.thumb_func
record:
    mov r4, lr
    mov r5, sp
    ldr r6, =0xe000ef34
    ldr r6, [r6]
    bx lr
