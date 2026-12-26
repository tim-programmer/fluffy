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
#elif defined(MIXED_CACHED)
    push {r4-r7,lr}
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
#ifdef MIXED_CACHED
    // The stack goes to AXI SRAM too, and both caches are on.
    bl caches_on
    mov r7, sp
    ldr r4, =0x24020000
    mov sp, r4
#endif
#ifdef MIXED_HALF_BUS
    // The core stays at 64 MHz and AXI goes at 32, as the lab's CLOCK=1.
    ldr r0, =0x58024400   // RCC
    movw r1, #0x40
    str r1, [r0, #0x20]   // D3CFGR
    movw r1, #0x440
    str r1, [r0, #0x1c]   // D2CFGR
    movs r1, #0x48
    str r1, [r0, #0x18]   // D1CFGR
    ldr r1, [r0, #0x18]
    dsb
    isb
#endif
    ldr r4, =0xe0001004
    ldr r6, =main
    ldr r5, [r4]
    blx r6
    ldr r1, [r4]
    subs r1, r5
#ifdef MIXED_HALF_BUS
    ldr r2, =0x58024400   // As the bootloader left it.
    movs r3, #0
    str r3, [r2, #0x18]
    str r3, [r2, #0x1c]
    str r3, [r2, #0x20]
    ldr r3, [r2, #0x18]
    dsb
    isb
#endif
#ifdef MIXED_CACHED
    mov sp, r7
    bl caches_off
#endif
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
#elif defined(MIXED_CACHED)
    pop {r4-r7,pc}
#else
    pop {r4-r6,pc}
#endif

#ifdef MIXED_CACHED
// Uses r2 to r7.
.thumb_func
caches_on:
    ldr r2, =0xe000ef60   // DCISW
    b 1f
.thumb_func
caches_off:
    ldr r2, =0xe000ed14   // CCR
    ldr r3, [r2]
    bic r3, #0x30000
    dsb
    str r3, [r2]
    dsb
    isb
    ldr r2, =0xe000ef74   // DCCISW
1:  movw r3, #0x1fe0
2:  movs r4, #0
3:  orr r5, r3, r4, lsl #30
    str r5, [r2]
    adds r4, #1
    cmp r4, #4
    bne 3b
    subs r3, #32
    bpl 2b
    movs r3, #0
    ldr r4, =0xe000ef50   // ICIALLU
    str r3, [r4]
    dsb
    isb
    uxtb r2, r2
    cmp r2, #0x74
    beq 4f
    ldr r2, =0xe000ed14
    ldr r3, [r2]
    orr r3, #0x30000
    str r3, [r2]
    dsb
    isb
4:  bx lr
.ltorg
#endif
