// SPDX-License-Identifier: Apache-2.0
// Startup, trap entry and semihosting for an RV32 hart in machine mode. The linker is given
// stack_top. trap(cause, pc) returns the address to go on from.
        .section .text
        .globl _start
_start:
        .option push
        .option norelax
        la gp, __global_pointer$
        .option pop
        la sp, stack_top
        la t0, vectors + 1               // Vectored, which is all an ESP32-C6 has.
        csrw mtvec, t0
        la t0, __bss_start
        la t1, _end
1:      bgeu t0, t1, 2f
        sw zero, 0(t0)
        addi t0, t0, 4
        j 1b
2:      call main
        // Falls through, to exit with main's result.

        .globl finish
finish:
        la a1, exit_block
        sw a0, 4(a1)
        li a0, 0x20                      // SYS_EXIT_EXTENDED
        .option push
        .option norvc
        .balign 16
        slli x0, x0, 0x1f
        ebreak
        srai x0, x0, 7
        .option pop
        j .

        // Exceptions come to the first entry, and interrupt n to entry n.
        .balign 256
vectors:
        .option push
        .option norvc
        .rept 32
        j entry
        .endr
        .option pop

entry:  addi sp, sp, -64
        sw ra, 0(sp)
        sw t0, 4(sp)
        sw t1, 8(sp)
        sw t2, 12(sp)
        sw a0, 16(sp)
        sw a1, 20(sp)
        sw a2, 24(sp)
        sw a3, 28(sp)
        sw a4, 32(sp)
        sw a5, 36(sp)
        sw a6, 40(sp)
        sw a7, 44(sp)
        sw t3, 48(sp)
        sw t4, 52(sp)
        sw t5, 56(sp)
        sw t6, 60(sp)
        csrr a0, mcause
        csrr a1, mepc
        call trap
        csrw mepc, a0
        lw ra, 0(sp)
        lw t0, 4(sp)
        lw t1, 8(sp)
        lw t2, 12(sp)
        lw a0, 16(sp)
        lw a1, 20(sp)
        lw a2, 24(sp)
        lw a3, 28(sp)
        lw a4, 32(sp)
        lw a5, 36(sp)
        lw a6, 40(sp)
        lw a7, 44(sp)
        lw t3, 48(sp)
        lw t4, 52(sp)
        lw t5, 56(sp)
        lw t6, 60(sp)
        addi sp, sp, 64
        mret

        .data
        .balign 4
exit_block:
        .word 0x20026, 0                 // ADP_Stopped_ApplicationExit and the code
