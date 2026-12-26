// SPDX-License-Identifier: Apache-2.0
// Move only the loop start across fetch boundaries. Keep iteration count,
// data and branch outcome fixed for each set of eight alignments.
    sample short_pad0, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 0
    sample short_pad1, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 1
    sample short_pad2, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 2
    sample short_pad3, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 3
    sample short_pad4, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 4
    sample short_pad5, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 5
    sample short_pad6, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 6
    sample short_pad7, 1, "movs r7, #16; 1: subs r7, #1; bne 1b", 7
    sample add_pad0, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 0
    sample add_pad1, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 1
    sample add_pad2, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 2
    sample add_pad3, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 3
    sample add_pad4, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 4
    sample add_pad5, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 5
    sample add_pad6, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 6
    sample add_pad7, 1, "movs r7, #16; 1: adds r2, #1; subs r7, #1; bne 1b", 7
    sample pair_pad0, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 0
    sample pair_pad1, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 1
    sample pair_pad2, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 2
    sample pair_pad3, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 3
    sample pair_pad4, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 4
    sample pair_pad5, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 5
    sample pair_pad6, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 6
    sample pair_pad7, 1, "movs r7, #16; 1: adds r2, #1; adds r4, #1; subs r7, #1; bne 1b", 7
// R12 points below the stack. Stores use a fixed base without writeback.
    ldr r12, =DATA + 0x3000
// Measure transfer throughput at different burst lengths in DTCM.
    sample stack1, 4, "push {r2}; pop {r2}"
    sample stack2, 4, "push {r2-r3}; pop {r2-r3}"
    sample stack3, 4, "push {r2-r4}; pop {r2-r4}"
    sample stack4, 4, "push {r2-r5}; pop {r2-r5}"
    sample stack5, 4, "push {r2-r6}; pop {r2-r6}"
    sample stack6, 4, "push {r2-r7}; pop {r2-r7}"
    sample stack7, 4, "push {r2-r7,r10}; pop {r2-r7,r10}"
    sample stack8, 4, "push {r2-r7,r10,r11}; pop {r2-r7,r10,r11}"
    sample store1, 4, "str.w r2, [r12]"
    sample store2, 4, "stmia.w r12, {r2-r3}"
    sample store3, 4, "stmia.w r12, {r2-r4}"
    sample store4, 4, "stmia.w r12, {r2-r5}"
    sample store5, 4, "stmia.w r12, {r2-r6}"
    sample store6, 4, "stmia.w r12, {r2-r7}"
    sample store7, 4, "stmia.w r12, {r2-r7,r10}"
    sample store8, 4, "stmia.w r12, {r2-r7,r10,r11}"
    sample load1, 4, "ldr.w r2, [r12]"
    sample load2, 4, "ldmia.w r12, {r2-r3}"
    sample load3, 4, "ldmia.w r12, {r2-r4}"
    sample load4, 4, "ldmia.w r12, {r2-r5}"
    sample load5, 4, "ldmia.w r12, {r2-r6}"
    sample load6, 4, "ldmia.w r12, {r2-r7}"
    sample load7, 4, "ldmia.w r12, {r2-r7,r10}"
    sample load8, 4, "ldmia.w r12, {r2-r7,r10,r11}"
