// SPDX-License-Identifier: Apache-2.0
// Compare register and DTCM values independently of instruction timing.
.syntax unified
.cpu cortex-m7
.thumb
.section .text.integer, "ax"
.thumb_func
.global batch
batch:
    ldr r8, =0x24009040
    movs r9, #5
    ldr r6, =0x20001000
.macro result name, instruction
    \instruction
    str r2, [r8], #4
.endm
repeat:
    ldr r0, =0x81237fff
    ldr r1, =0x0304fffc
    movs r2, #0
    msr apsr_nzcvq, r2
    result udiv, "udiv r2, r0, r1"
    result sdiv, "sdiv r2, r0, r1"
    result quotient, "udiv r2, r0, r2"
    movs r3, #0
    result divzero, "udiv r2, r0, r3"
    result smuad, "smuad r2, r0, r1"
    result smuadx, "smuadx r2, r0, r1"
    result smusd, "smusd r2, r0, r1"
    result smusdx, "smusdx r2, r0, r1"
    result smlad, "smlad r2, r0, r1, r2"
    result usad8, "usad8 r2, r0, r1"
    result sadd8, "sadd8 r2, r0, r1"
    result selected, "sel r2, r0, r1"
    result uadd16, "uadd16 r2, r0, r1"
    result lanes, "sel r2, r0, r1"
    result shadd8, "shadd8 r2, r0, r1"
    result qadd16, "qadd16 r2, r0, r1"
    result ssat, "ssat r2, #12, r0"
    result usat, "usat r2, #16, r1"
    result flags, "mrs r2, apsr"
    result clz, "clz r2, r1"
    result rev, "rev r2, r1"
    result rbit, "rbit r2, r0"
    result sbfx, "sbfx r2, r0, #12, #11"
    result ubfx, "ubfx r2, r0, #4, #17"
    result bfi, "bfi r2, r0, #10, #13"
    result bfc, "bfc r2, #2, #15"
    result sxtab, "sxtab r2, r0, r1, ror #8"
    result uxtah, "uxtah r2, r0, r1, ror #16"
    stmia r6, {r0,r1}
    result word, "ldr r2, [r6]"
    result plus1, "ldr r2, [r6, #1]"
    result plus2, "ldr r2, [r6, #2]"
    result plus3, "ldr r2, [r6, #3]"
    result half, "ldrh r2, [r6, #3]"
    result signed_half, "ldrsh r2, [r6, #3]"
    result signed_byte, "ldrsb r2, [r6, #3]"
    str r1, [r6, #1]
    result stored_low, "ldr r2, [r6]"
    result stored_high, "ldr r2, [r6, #4]"
    strh r0, [r6, #3]
    result split_low, "ldr r2, [r6]"
    result split_high, "ldr r2, [r6, #4]"
    str r6, [r6]
    ldr r3, [r6]
    result dependent, "ldr r2, [r3]"
    result exclusive, "ldrex r2, [r6]"
    result success, "strex r2, r0, [r6]"
    result cleared, "strex r2, r1, [r6]"
    result final, "ldr r2, [r6]"
    movs r2, #1
    cbnz r2, 1f
    adds r2, #64
1:
    result forward, "adds r2, #1"
    movs r3, #8
2:  adds r2, r2
    subs r3, #1
    bne 2b
    result backward, "adds r2, #1"
    cmp r2, #0
    ite ne
    movne r2, #7
    moveq r2, #9
    result predicated, "adds r2, #1"
    mov r7, lr
    bl subroutine
    mov lr, r7
    result returned, "adds r2, #1"
    subs r9, #1
    bne repeat
    ldr r0, =0x24009000
    sub r8, r8, r0
    str r8, [r0, #48]
    adds r0, #40
    bx lr
.thumb_func
subroutine:
    adds r2, #10
    bx lr
