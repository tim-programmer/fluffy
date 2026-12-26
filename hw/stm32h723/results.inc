// SPDX-License-Identifier: Apache-2.0
// Keep recording traffic off the instruction bus in the DTCM profile.
#ifdef PROBE_DTCM
#define RESULTS 0x20002000
#else
#define RESULTS 0x24009040
#endif
#ifdef PROBE_CACHED
#define DATA 0x24018000
#else
#define DATA 0x20001000
#endif
// A vector was written to \at + 44, which this changes. The instruction cache reads it from memory.
.macro vector_written at, with
#ifdef PROBE_CACHED
    adds \at, #44
    ldr \with, =0xe000ef68   // DCCMVAC
    str \at, [\with]
    dsb
    str \at, [\with, #-16]   // ICIMVAU
#endif
.endm
.macro publish
#ifdef PROBE_DTCM
    ldr r1, =RESULTS
    mov r2, r8
    ldr r8, =0x24009040
1:  ldr r3, [r1], #4
    str r3, [r8], #4
    cmp r1, r2
    blo 1b
#endif
    ldr r0, =0x24009000
    sub r8, r8, r0
    str r8, [r0, #48]
    adds r0, #40
    bx lr
.endm
