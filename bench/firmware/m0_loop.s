@ SPDX-License-Identifier: Apache-2.0
@ Assembled by compare-m4-boundaries.py with --defsym start_address=...
.syntax unified
.cpu cortex-m0plus
.thumb

.word 0x20001000
.word entry+1
.org 64
.word handler+1

.org 128
handler:
    adds r6, #1
    bx lr

.org 160
mix:                   @ Called from the loop.
    eors r4, r3
    bx lr

.org start_address
entry:
    ldr r5, =0xe000e100
    movs r4, #1
    str r4, [r5]       @ Enable IRQ 0.
    movs r0, #0
    movs r1, #23
    movs r7, #255
    ldr r5, =0x20000200
    movs r4, #0
    sub sp, #16
loop:
    @ Flag-setting arithmetic and shifts, loads and stores of each size, and
    @ a conditional branch inside the loop.
    adds r0, #1
    lsrs r2, r0, #1
    ldr r3, [r5]
    adds r3, r3, r2
    str r3, [r5, #4]
    ldrb r2, [r5, #5]
    eors r4, r2
    lsls r2, r4, #3
    asrs r2, r2, #2
    bcc skip
    adds r4, r4, r7
skip:
    strh r4, [r5, #2]
    movs r2, #2
    ldrsh r2, [r5, r2]
    ands r2, r7
    str r2, [r5]
    negs r3, r2
    muls r3, r0
    eors r4, r3
    str r4, [sp, #4]
    movs r3, r4        @ A move that sets N and Z.
    ldr r2, [sp, #4]
    adds r4, r3, r2
    movs r3, r5        @ An address made in the block.
    adds r3, #4
    ldr r2, [r3, #4]
    eors r4, r2
    ldrb r2, [r3, r1]  @ With an index as well.
    eors r4, r2
    movs r3, #8        @ A constant base.
    ldr r2, [r3, r5]
    eors r4, r2
    ldr r3, =0x20000200  @ A literal, then a load from the address it gives.
    ldr r2, [r3, #8]
    sub sp, #8
    str r2, [sp, #4]
    add r3, sp, #4
    ldr r3, [r3]
    add sp, #8
    bl mix
    cmp r0, r1
    bne loop
    wfi
.ltorg
