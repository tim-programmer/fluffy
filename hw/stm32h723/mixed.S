// SPDX-License-Identifier: Apache-2.0
.syntax unified
.cpu cortex-m7
.thumb
.text
.macro copy source, dest, end
    ldr r0, =\source
    ldr r1, =\dest
    ldr r2, =\end
1:  cmp r1, r2
    bhs 2f
    ldr r3, [r0], #4
    str r3, [r1], #4
    b 1b
2:
.endm

.global batch
.thumb_func
batch:
#ifdef MIXED_PHASES
    push {r4-r8,lr}
#else
    push {r4-r6,lr}
#endif
    copy code_load, code_start, code_end
    copy data_load, data_start, data_end
    ldr r2, =bss_end
    movs r3, #0
1:  cmp r1, r2
    bhs 2f
    str r3, [r1], #4
    b 1b
2:  dsb
    isb
    ldr r4, =0xe0001004
    ldr r6, =main
    ldr r5, [r4]
    blx r6
    ldr r1, [r4]
    subs r1, r5
    ldr r2, =mixed_checksum
    ldr r2, [r2]
    ldr r3, =0x24009000
    str r1, [r3, #64]
    str r0, [r3, #68]
    str r2, [r3, #72]
#ifdef MIXED_PHASES
    ldr r1, =phase_cycles
    ldmia r1!, {r4-r7}
    add r1, r3, #76
    stmia r1!, {r4-r7}
    movs r1, #92
#else
    movs r1, #76
#endif
    str r1, [r3, #48]
    adds r0, r3, #40
#ifdef MIXED_PHASES
    pop {r4-r8,pc}
#else
    pop {r4-r6,pc}
#endif
