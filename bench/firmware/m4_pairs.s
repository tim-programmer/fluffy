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
.ifdef memory_loop
    ldr r5, =0x20000200
    add.w r8, r5, #128
    add.w r9, r5, #128
    mov.w r10, #0
.endif
.ifdef it_loop
    ldr r5, =0x20000200
    mov.w r8, #0
    movs r3, #0
.endif
loop:
.ifdef it_loop
    @ Flag-setting shifts, logical immediates and IT blocks of each length:
    @ after 16-bit and 32-bit instructions, a store and a pipelined load.
    lsrs r2, r0, #1
    ite cs
    addcs r3, r3, r2
    subcc r3, r3, r0
    tst.w r0, #4
    it ne
    eorne.w r8, r8, r3, lsl #3
    and.w r2, r0, #0xff
    asrs r2, r2, #2
    itt eq
    moveq r3, #5
    addeq r3, r2
    lsls r2, r3, #28
    it mi
    addmi r3, #1
    orr.w r8, r8, #1
    str r3, [r5]
    str r3, [r5, #4]
    it pl
    addpl r3, #2
    ldr r2, [r5]
    ldr r2, [r5, #4]
    itete ge
    addge r8, r2
    sublt r3, r3, r2
    movge r2, #7
    eorlt.w r8, r8, r2
    cmp r3, r2
    itt hi
    lsrhi r3, r3, #3
    orrhi.w r3, r3, #0x100
.endif
.ifdef memory_loop
    @ Each size, sign extension, both writebacks, a register index, and
    @ loads and stores that follow one another or an ALU operation.
    ldr r3, [r5]
    ldrh.w r2, [r5, r10, lsl #1]
    ldrsb.w r12, [r8], #1
    adds r3, r3, r2
    add r3, r12
    add r3, r7
    @ Shifted add and move, and multiplies that add a third register.
    add.w r11, r3, r10, lsl #2
    mov.w r11, r11, ror #7
    mla r11, r11, r3, r2
    smlabt r11, r3, r11, r11
    smladx r11, r3, r2, r11
    smlsd r11, r11, r3, r2
    eor.w r3, r3, r11
    strb.w r3, [r9, #1]!
    strh r3, [r5, #6]
    add.w r10, r10, #1
    str r3, [r5]
    ldr r2, [r5, #4]
    eors r3, r2
    ldrsh.w r12, [r5, #6]
    str r3, [r5, #8]
    add r3, r12
    str r3, [r5]
.endif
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
