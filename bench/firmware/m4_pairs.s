@ SPDX-License-Identifier: Apache-2.0
@ Assembled by compare-m4-boundaries.py with --defsym start_address=...
.syntax unified
.cpu cortex-m4
.thumb

.word 0x20001000
.word entry+1
.org 64
.word handler+1

.org 128
handler:
    adds r6, #1
    bx lr

.org start_address
entry:
    ldr r5, =0xe000e100
    movs r4, #1
    str r4, [r5]       @ Enable IRQ 0.
    movs r0, #0
    movs r1, #23
    movs r7, #255
.ifdef word_loop
    ldr r5, =0x20000200
.endif
loop:
.ifdef word_loop
    ldr r3, [r5]
    adds r3, #3
    str r3, [r5]
.endif
.if start_address != 256
    tst r0, #1
    it eq
    addeq.w r4, r4, #1
.endif
pair1: adds r0, #1
next1: cmp.w r0, #100
pair2: sbfx r2, r0, #0, #1
next2: ands r2, r7
pair3: eor.w r3, r2, r0, lsr #1
next3: bne pair4
    nop
pair4: smlabb r3, r0, r2, r3
next4: beq pair5
    nop
pair5: add.w r4, r4, #1
next5: bne pair6
    nop
pair6: cmp r0, r1
next6: bne loop
    wfi
.ltorg
