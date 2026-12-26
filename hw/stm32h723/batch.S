// SPDX-License-Identifier: Apache-2.0
// One sweep per iteration. The start read is 32-byte aligned except in the offset sweep.
// r0 is CYCCNT, r6 points to DTCM, or AXI SRAM if that is cached, r8 is the output cursor and r9 counts sweeps.
// The first two fields of each sample are also read by capture.py.
.syntax unified
.cpu cortex-m7
.thumb
#include "results.inc"
.section .text.batch, "ax"
.thumb_func
.global batch
batch:
    ldr r0, =0xe0001004
    ldr r6, =DATA
    str r6, [r6]
    ldr r8, =RESULTS
    movs r9, #5
repeat:
    movs r2, #1
    movs r4, #2
    movs r5, #3

.macro sample name, count, instruction, offset=0
    .balign 32
    .rept \offset
    nop
    .endr
    ldr r1, [r0]
    .rept \count
    \instruction
    .endr
    ldr r3, [r0]
    subs r3, r3, r1
    str r3, [r8], #4
.endm

#ifdef PROBE_SPLIT
#include "split.inc"
#elif defined(PROBE_PIPELINE)
#include "pipeline.inc"
#elif defined(PROBE_FLOW)
#include "flow.inc"
#else
    sample empty, 0, "nop"
    sample add1, 1, "adds r2, #1"
    sample add2, 2, "adds r2, #1"
    sample add3, 3, "adds r2, #1"
    sample add4, 4, "adds r2, #1"
    sample add5, 5, "adds r2, #1"
    sample add6, 6, "adds r2, #1"
    sample add7, 7, "adds r2, #1"
    sample add8, 8, "adds r2, #1"
    sample add12, 12, "adds r2, #1"
    sample add15, 15, "adds r2, #1"
    sample add16, 16, "adds r2, #1"
    sample add17, 17, "adds r2, #1"
    sample add24, 24, "adds r2, #1"
    sample add32, 32, "adds r2, #1"
    sample add48, 48, "adds r2, #1"
    sample add64, 64, "adds r2, #1"
    sample add16_off2, 16, "adds r2, #1", 1
    sample add16_off4, 16, "adds r2, #1", 2
    sample add16_off6, 16, "adds r2, #1", 3
    sample add16_off8, 16, "adds r2, #1", 4
    sample add16_off16, 16, "adds r2, #1", 8
    sample addw8, 8, "add.w r2, r2, #1"
    sample addw16, 16, "add.w r2, r2, #1"
    sample independent8, 4, "adds r2, #1; adds r4, #1"
    sample independent16, 8, "adds r2, #1; adds r4, #1"
    sample independent32, 16, "adds r2, #1; adds r4, #1"
    sample nop1, 1, "nop"
    sample nop2, 2, "nop"
    sample nop4, 4, "nop"
    sample nop8, 8, "nop"
    sample nop16, 16, "nop"
    sample nop32, 32, "nop"
    sample mul8, 8, "muls r2, r5"
    sample mul16, 16, "muls r2, r5"
    sample ldr1, 1, "ldr r4, [r6]"
    sample ldr8, 8, "ldr r4, [r6]"
    sample ldr_dep8, 8, "ldr r6, [r6]"
    sample str8, 8, "str r2, [r6, #4]"
    sample svc, 1, "svc #7"
    sample svc_off2, 1, "svc #7", 1
    sample svc_off4, 1, "svc #7", 2
    sample svc_off8, 1, "svc #7", 4
    sample svc_off16, 1, "svc #7", 8
    sample svc2, 2, "svc #7"
    sample svc4, 4, "svc #7"
    sample svc8, 8, "svc #7"
    sample empty_end, 0, "nop"

#endif
    subs r9, #1
    bne repeat
    publish

#ifdef PROBE_SPLIT
    .balign 32
.thumb_func
stamp:
    ldr.w r7, [r0]
    movs r2, #0
    bx lr
#endif
