// SPDX-License-Identifier: Apache-2.0
// Startup, trap handler and the probes that trap, for the ESP32-C6 RAM image.
// Everything here is assembled without compressed instructions so that each CSR probe has a
// fixed size; the C code around it is compressed.
        .option norvc
        .option norelax

        .section .text.start, "ax"
        .globl _start
_start:
        la sp, stack_top
        la t0, bss_start
        la t1, bss_end
1:      bgeu t0, t1, 2f
        sw zero, 0(t0)
        addi t0, t0, 4
        j 1b
2:      la t0, trap_save
        csrw mscratch, t0
        la t0, trap_entry
        csrw mtvec, t0
        call main
        .globl done
        .type done, @function
done:   j done
        .size done, . - done

// What firmware sees of the last trap, and how to go on from it. trap_resume is 0 for an
// unexpected trap, 1 to skip each instruction that traps until firmware sets it back to 0, or an
// address to go on at once.
        .bss
        .balign 4
        .globl trap_save, trap_record, trap_count, trap_resume
trap_save:      .space 16
trap_record:    .space 16  // mcause, mepc, mtval, mstatus
trap_count:     .space 4
trap_resume:    .space 4

        .text
        .balign 256
        .globl trap_entry
trap_entry:
        csrrw t0, mscratch, t0
        sw t1, 0(t0)
        sw t2, 4(t0)
        csrr t1, mcause
        sw t1, 16(t0)
        csrr t1, mepc
        sw t1, 20(t0)
        csrr t1, mtval
        sw t1, 24(t0)
        csrr t1, mstatus
        sw t1, 28(t0)
        lw t1, 32(t0)
        addi t1, t1, 1
        sw t1, 32(t0)
        lw t1, 36(t0)
        beqz t1, trap_fatal
        li t2, 1
        beq t1, t2, 4f
        sw zero, 36(t0)  // An address is used once; skipping lasts until firmware clears it.
        j 3f
4:
        // Skip the instruction: two bytes, or four if its low bits are 11.
        csrr t1, mepc
        lhu t2, 0(t1)
        andi t2, t2, 3
        addi t1, t1, 2
        xori t2, t2, 3
        bnez t2, 3f
        addi t1, t1, 2
3:      csrw mepc, t1
        lw t1, 0(t0)
        lw t2, 4(t0)
        csrrw t0, mscratch, t0
        mret

trap_fatal:
        la sp, stack_top
        call fatal
        j done

// Sets trap_resume to `value`. Clobbers t0 and t1.
        .macro resume value
        li t0, \value
        la t1, trap_resume
        sw t0, 0(t1)
        .endm

// uint32_t probe_lw(uint32_t address): the word loaded, or 0x5EA15EA1 if the load traps.
        .macro load_probe name, insn
        .globl \name
\name:  resume 1
        mv a1, a0
        li a0, 0x5EA15EA1
        \insn a0, 0(a1)
        ret
        .endm
        load_probe probe_lw, lw
        load_probe probe_lh, lh
        load_probe probe_lhu, lhu
        load_probe probe_lb, lb
        load_probe probe_lbu, lbu

// void probe_sw(uint32_t address, uint32_t value)
        .macro store_probe name, insn
        .globl \name
\name:  resume 1
        \insn a1, 0(a0)
        ret
        .endm
        store_probe probe_sw, sw
        store_probe probe_sh, sh
        store_probe probe_sb, sb

// void probe_jump(uint32_t address): jumps there and comes back through the trap.
        .globl probe_jump
probe_jump:
        la t0, 1f
        la t1, trap_resume
        sw t0, 0(t1)
        jalr t2, 0(a0)
1:      ret

        .globl probe_ecall, probe_ebreak, probe_c_ebreak, probe_c_illegal, probe_illegal
probe_ecall:
        resume 1
        ecall
        ret
probe_ebreak:
        resume 1
        ebreak
        ret
probe_c_ebreak:
        resume 1
        .half 0x9002  // c.ebreak
        .half 0x0001  // c.nop, to keep the next instruction aligned
        ret
probe_c_illegal:
        resume 1
        .half 0x0000  // The defined illegal compressed instruction.
        .half 0x0001
        ret
probe_illegal:
        resume 1
        .word 0x40001013  // SLLI with a reserved upper immediate.
        ret

// uint32_t probe_mret(uint32_t mstatus): MRET with mstatus set to the argument, returning
// mstatus afterwards. MPP stays machine mode, so execution goes on at the label.
        .globl probe_mret
probe_mret:
        csrr t2, mstatus
        csrw mstatus, a0
        la t0, 1f
        csrw mepc, t0
        mret
1:      csrr a0, mstatus
        csrw mstatus, t2
        ret

// CSR probes, 16 bytes each, numbered by csr_list in probe.c's order:
//   csr_reads + 16 * i:  uint32_t (void), the CSR's value, or 0xDEADBEEF if the read traps.
//   csr_writes + 16 * i: uint32_t (uint32_t v), writes v, reads back and puts the old value back.
        .macro csrs op
        \op 0xF11
        \op 0xF12
        \op 0xF13
        \op 0xF14
        \op 0xF15
        \op 0x300
        \op 0x301
        \op 0x302
        \op 0x303
        \op 0x304
        \op 0x305
        \op 0x306
        \op 0x30A
        \op 0x310
        \op 0x320
        \op 0x323
        \op 0x340
        \op 0x341
        \op 0x342
        \op 0x343
        \op 0x344
        \op 0x3A0
        \op 0x3B0
        \op 0x7A0
        \op 0x7A1
        \op 0x7B0
        \op 0x7E0
        \op 0x7E1
        \op 0xB00
        \op 0xB02
        \op 0xB03
        \op 0xB80
        \op 0xB82
        \op 0xC00
        \op 0xC01
        \op 0xC02
        \op 0x100
        \op 0x180
        \op 0x7E2
        .endm
        .macro csr_read number
        .balign 16
        li a0, 0xDEADBEEF
        csrr a0, \number
        ret
        .endm
        .macro csr_write number
        .balign 16
        csrrw t0, \number, a0
        csrr a0, \number
        csrw \number, t0
        ret
        .endm
        .balign 16
        .globl csr_reads, csr_writes
csr_reads:
        csrs csr_read
        .balign 16
csr_writes:
        csrs csr_write
