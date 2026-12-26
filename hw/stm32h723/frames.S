// SPDX-License-Identifier: Apache-2.0
// Measure basic, deferred and eager FP frames separately. Keep the same
// timestamp instructions and SVC vector for all measurements.
.syntax unified
.cpu cortex-m7
.fpu fpv5-d16
.thumb
#include "results.inc"
.section .text.frames, "ax"
.thumb_func
.global batch
batch:
    ldr r8, =RESULTS
    movs r9, #5
    ldr r0, =0xe000ed88
    ldr r1, =0x00f00000
    str r1, [r0]
    ldr r0, =image_base
    ldr r1, =stamp
    str r1, [r0, #44]
    vector_written r0, r1
    ldr r0, =0xe0001004
    ldr r4, =0xe000ef34
    dsb
    isb
.macro frame mode, offset
    .balign 32
    .rept \offset
    nop
    .endr
    ldr r1, [r0]
    svc #7
    ldr r3, [r0]
    subs r1, r7, r1
    subs r3, r3, r7
    str r1, [r8], #4
    str r3, [r8], #4
.endm
repeat:
    movs r2, #0
    msr control, r2
    isb
    ldr r1, =0xc0000000
    str r1, [r4]
    frame basic, 0
    frame basic, 1
    frame basic, 2
    frame basic, 3
    frame basic, 4
    frame basic, 5
    frame basic, 6
    frame basic, 7
    vmov.f64 d0, #1.0
    frame lazy, 0
    frame lazy, 1
    frame lazy, 2
    frame lazy, 3
    frame lazy, 4
    frame lazy, 5
    frame lazy, 6
    frame lazy, 7
    ldr r1, =0x80000000
    str r1, [r4]
    frame eager, 0
    frame eager, 1
    frame eager, 2
    frame eager, 3
    frame eager, 4
    frame eager, 5
    frame eager, 6
    frame eager, 7
    subs r9, #1
    bne repeat
    movs r2, #0
    msr control, r2
    isb
    ldr r1, =0xc0000000
    str r1, [r4]
    publish
    .balign 32
.thumb_func
stamp:
    ldr.w r7, [r0]
    movs r2, #0
    bx lr
