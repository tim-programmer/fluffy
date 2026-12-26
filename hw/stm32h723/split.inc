// SPDX-License-Identifier: Apache-2.0
// Replace the SVC vector with a handler reading the counter at entry.
// Start, handler and end timestamps give separate entry and return deltas.
    ldr r3, =image_base
    ldr r4, =stamp
    str r4, [r3, #44]
    vector_written r3, r4
    dsb
    isb
.macro split offset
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

    split 0
    split 1
    split 2
    split 3
    split 4
    split 5
    split 6
    split 7
    sample dep1, 1, "adds r2, #1"
    sample dep2, 2, "adds r2, #1"
    sample dep3, 3, "adds r2, #1"
    sample dep4, 4, "adds r2, #1"
    sample dep5, 5, "adds r2, #1"
    sample dep6, 6, "adds r2, #1"
    sample dep7, 7, "adds r2, #1"
    sample dep8, 8, "adds r2, #1"
    sample pair1, 1, "adds r2, #1; adds r4, #1"
    sample pair2, 2, "adds r2, #1; adds r4, #1"
    sample pair3, 3, "adds r2, #1; adds r4, #1"
    sample pair4, 4, "adds r2, #1; adds r4, #1"
    sample pair5, 5, "adds r2, #1; adds r4, #1"
    sample pair6, 6, "adds r2, #1; adds r4, #1"
    sample pair7, 7, "adds r2, #1; adds r4, #1"
    sample pair8, 8, "adds r2, #1; adds r4, #1"
    sample nop1, 1, "nop"
    sample nop2, 2, "nop"
    sample nop3, 3, "nop"
    sample nop4, 4, "nop"
    sample nop5, 5, "nop"
    sample nop6, 6, "nop"
    sample nop7, 7, "nop"
    sample nop8, 8, "nop"
    sample mul1, 1, "muls r2, r5"
    sample mul2, 2, "muls r2, r5"
    sample mul3, 3, "muls r2, r5"
    sample mul4, 4, "muls r2, r5"
    sample mul5, 5, "muls r2, r5"
    sample mul6, 6, "muls r2, r5"
    sample mul7, 7, "muls r2, r5"
    sample mul8, 8, "muls r2, r5"
