// SPDX-License-Identifier: Apache-2.0
// uint32_t run_in(uint32_t entry, uint32_t a0, uint32_t a1, uint32_t mstatus)
// Goes to `entry` by MRET with mstatus as given, until any trap to machine mode, and records it
// in run_record: mcause, mepc, mtval, mstatus and a0. The code run may use only a0 to a5, t0 to
// t6. Returns mcause.
        .option norvc
        .option norelax
        .bss
        .balign 4
        .globl run_record
run_record:     .space 20
run_saved:      .space 16  // sp, ra, mstatus, mtvec

        .text
        .balign 256
run_vectors:
        .rept 32
        j run_trap
        .endr
run_trap:
        csrw mscratch, t0
        la t0, run_record
        sw a0, 16(t0)
        csrr a0, mcause
        sw a0, 0(t0)
        csrr t1, mepc
        sw t1, 4(t0)
        csrr t1, mtval
        sw t1, 8(t0)
        csrr t1, mstatus
        sw t1, 12(t0)
        la t0, run_saved
        lw sp, 0(t0)
        lw ra, 4(t0)
        lw t1, 12(t0)
        csrw mtvec, t1
        la t1, trap_save
        csrw mscratch, t1
        lw t1, 8(t0)
        csrw mstatus, t1
        ret

        .globl run_in
run_in:
        la t0, run_saved
        sw sp, 0(t0)
        sw ra, 4(t0)
        csrr t1, mstatus
        sw t1, 8(t0)
        csrr t1, mtvec
        sw t1, 12(t0)
        la t1, run_vectors
        csrw mtvec, t1
        csrw mepc, a0
        csrw mstatus, a3
        mv a0, a1
        mv a1, a2
        mret

        .macro snippet name
        .balign 4
        .globl \name
\name:
        .endm

        snippet s_ecall
        ecall
        snippet s_lw
        lw a0, 0(a0)
        ecall
        snippet s_lh
        lhu a0, 0(a0)
        ecall
        snippet s_lb
        lbu a0, 0(a0)
        ecall
        snippet s_sw
        sw a1, 0(a0)
        ecall
        snippet s_sb
        sb a1, 0(a0)
        ecall
        snippet s_amo
        .word 0x00B5252F  // amoadd.w a0, a1, (a0)
        ecall
        snippet s_lr
        .word 0x1005252F  // lr.w a0, (a0)
        ecall
        snippet s_wfi
        wfi
        ecall
        snippet s_mret
        mret
        ecall
        snippet s_uret
        .word 0x00200073
        ecall
        snippet s_ebreak
        ebreak
        ecall
        snippet s_fence_i
        .word 0x0000100F
        ecall
        // For machine mode: goes on to a loop until an interrupt.
        snippet s_spin
1:      addi a0, a0, 1
        j 1b
        // Sets UIE and UIE's lines from user mode, then waits for the user interrupt.
        snippet s_user_wait
        csrs ustatus, a1
1:      addi a0, a0, -1
        bnez a0, 1b
        ecall

// The handler of user interrupts: gives ucause, ustatus, uepc and uip in user_record, then
// stops the source and returns with URET.
        .balign 256
        .globl user_vectors
user_vectors:
        .rept 32
        j user_trap
        .endr
user_trap:
        la t0, user_record
        lw t1, 0(t0)
        addi t1, t1, 1
        sw t1, 0(t0)
        csrr t1, ucause
        sw t1, 4(t0)
        csrr t1, ustatus
        sw t1, 8(t0)
        csrr t1, uepc
        sw t1, 12(t0)
        csrr t1, uip
        sw t1, 16(t0)
        li t1, 0x20001C00
        sw zero, 0(t1)
        lw t1, 0(t1)
        li t1, 0x600C5090
        sw zero, 0(t1)
        lw t1, 0(t1)
        lw t1, 0(t1)
        lw t1, 0(t0)
        li t0, 4
        blt t1, t0, 1f
        csrw uie, zero      // It does not stop: give up.
1:      .word 0x00200073
        .bss
        .balign 4
        .globl user_record
user_record:    .space 20
        .text

// Loads and stores for the counter's events, with everything in a known place.
        .balign 64
        .globl event_code
event_code:     // a0 = data
        nop
        nop
        lw t0, 0(a0)
        addi t0, t0, 1      // A load hazard.
        sw t0, 4(a0)
        sw t0, 8(a0)
        lw t1, 4(a0)
        nop
        j 1f
        nop
1:      beqz zero, 2f
        nop
2:      bnez zero, 3f
3:      mul t0, t0, t0
        div t0, t0, t0
        .option rvc
        c.nop
        c.nop
        c.nop
        c.nop
        .option norvc
        li t2, 3
4:      addi t2, t2, -1
        bnez t2, 4b
        la t1, 5f
        jr t1
        nop
5:      ret
