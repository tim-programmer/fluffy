// SPDX-License-Identifier: Apache-2.0
// The LP core's vectors, reset entry and trap handler. gp always holds lp_save's address.
        .option norvc
        .option norelax

        .section .text.vectors, "ax"
        .macro slot n
        j lp_vector_\n
        .endm
        .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        slot \n
        .endr

// At 0x50000080. Keeps the registers as they are at reset, but for t0.
        .globl lp_reset
lp_reset:
        la t0, lp_registers
        .irp n, 1,2,3,4,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        sw x\n, 4 * \n(t0)
        .endr
        csrr t1, mtvec
        sw t1, 0(t0)
        la gp, lp_save
        la t0, 0x50000000
        csrw mtvec, t0
        la sp, 0x50004000
        call lp_main
1:      j 1b

        .text
        .macro vector n
lp_vector_\n:
        sw t0, 0(gp)
        li t0, \n
        j lp_trap
        .endm
        .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        vector \n
        .endr

lp_trap:
        sw t1, 4(gp)
        sw t0, 8(gp)
        csrr t1, mcause
        sw t1, 12(gp)
        csrr t1, mepc
        sw t1, 16(gp)
        csrr t1, mtval
        sw t1, 20(gp)
        csrr t1, mstatus
        sw t1, 24(gp)
        lw t1, 28(gp)
        addi t1, t1, 1
        sw t1, 28(gp)
        // An interrupt: keep what is pending, turn all off in mie, and go back.
        csrr t1, mcause
        bgez t1, 3f
        csrr t1, mip
        sw t1, 36(gp)
        la t1, 0x600B2820
        lw t1, 0(t1)
        sw t1, 40(gp)
        csrw mie, zero
        lw t0, 0(gp)
        lw t1, 4(gp)
        mret
3:      lw t1, 32(gp)
        beqz t1, 1f
        csrw mepc, t1
        lw t0, 0(gp)
        lw t1, 4(gp)
        mret
1:      la sp, 0x50004000
        call lp_fatal
2:      j 2b

        .bss
        .balign 4
        .globl lp_save, lp_registers
lp_save:      .space 44  // t0, t1, slot, mcause, mepc, mtval, mstatus, count, address to go on at,
                         // and of an interrupt mip and LPPERI_INTERRUPT_SOURCE
lp_registers: .space 128
