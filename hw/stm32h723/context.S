// SPDX-License-Identifier: Apache-2.0
// FPv5-D16 results, nested SysTick, tail-chained PendSV and extended frames.
.syntax unified
.cpu cortex-m7
.fpu fpv5-d16
.thumb
.section .text.context, "ax"
.thumb_func
.global batch
batch:
    ldr r8, =0x24009040
    movs r9, #5
    ldr r0, =0xe000ed88
    ldr r1, =0x00f00000
    str r1, [r0]
    dsb
    isb
    ldr r0, =image_base
    ldr r1, =context_svc
    str r1, [r0, #44]
    ldr r1, =context_pendsv
    str r1, [r0, #56]
    ldr r1, =context_tick
    str r1, [r0, #60]
    ldr r0, =0xe000ed1c
    ldr r1, =0x80000000
    str r1, [r0]
    ldr r1, =0x00f00000
    str r1, [r0, #4]
    dsb
    isb
.macro result name, reg
    str \reg, [r8], #4
.endm
.macro pair name, reg
    vmov r1, r2, \reg
    stmia r8!, {r1,r2}
.endm
repeat:
    ldr r0, =0xe000ef40
    ldmia r0, {r1-r3}
    result mvfr0, r1
    result mvfr1, r2
    result mvfr2, r3
    movs r1, #0
    vmsr fpscr, r1
    vmov.f64 d0, #1.5
    vmov.f64 d15, #3.5
    vadd.f64 d1, d0, d15
    pair add, d1
    vsub.f64 d2, d1, d15
    pair sub, d2
    vmul.f64 d3, d1, d2
    pair mul, d3
    vdiv.f64 d4, d15, d0
    pair div, d4
    vsqrt.f64 d5, d4
    pair sqrt, d5
    vfma.f64 d5, d0, d4
    pair fma, d5
    vneg.f64 d6, d5
    pair neg, d6
    vminnm.f64 d7, d6, d4
    pair min, d7
    vrinta.f64 d8, d15
    pair round, d8
    vcvt.f32.f64 s3, d5
    vmov r1, s3
    result single, r1
    vcvt.f64.f32 d10, s3
    pair widened, d10
    vcvt.s32.f64 s5, d6
    vmov r1, s5
    result integer, r1
    vcvt.f64.s32 d11, s5
    pair converted, d11
    vcmp.f64 d0, d15
    vmrs r4, fpscr
    result flags, r4
    ldr r0, =0xe000ef34
    ldr r1, =0xc0000000
    str r1, [r0]
    svc #1
    result lazy_lr, r10
    result lazy_sp, r11
    result lazy_pending, r5
    result lazy_saved, r6
    result nested_lr, r7
    result nested_ipsr, r4
    result tail_lr, r12
    result tail_ipsr, r2
    pair lazy_restored, d0
    vmrs r1, fpscr
    result lazy_flags, r1
    ldr r1, =0x80000000
    str r1, [r0]
    svc #2
    result eager_lr, r10
    result eager_sp, r11
    result eager_pending, r5
    result eager_saved, r6
    pair eager_restored, d0
    vmrs r1, fpscr
    result eager_flags, r1
    mrs r1, msp
    result restored_sp, r1
    mrs r1, control
    result restored_control, r1
    ldr r1, =0xc0000000
    str r1, [r0]
    subs r9, #1
    bne repeat
    movs r1, #0
    msr control, r1
    isb
    ldr r0, =0x24009000
    sub r8, r8, r0
    str r8, [r0, #48]
    adds r0, #40
    bx lr
.thumb_func
context_svc:
    mov r10, lr
    mov r11, sp
    ldr r5, [r0]
    and r5, #1
    // Force lazy preservation before overwriting D0 and the condition flags.
    vmov.f64 d0, #8.0
    vcmp.f64 d0, d0
    ldr r6, [sp, #36]
    ldr r1, =0xe000ed04
    ldr r2, =0x14000000
    str r2, [r1]
    dsb
    isb
    bx lr
.thumb_func
context_tick:
    mov r7, lr
    mrs r4, ipsr
    bx lr
.thumb_func
context_pendsv:
    // Return the observations through the stacked thread registers.
    str lr, [sp, #16]
    mrs r1, ipsr
    str r1, [sp, #8]
    bx lr
