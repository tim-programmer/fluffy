// SPDX-License-Identifier: Apache-2.0
// Prints through RISC-V semihosting, takes and returns from an ECALL, and exits with the
// code in EXIT_CODE. Needs nothing but RV32I and Zicsr.
#ifndef EXIT_CODE
#define EXIT_CODE 0
#endif
        .option norelax
        .text
        .globl _start
_start:
        la sp, stack_top
        la t0, handler
        csrw mtvec, t0
        la a1, hello
        call write0
        ecall                    // The handler returns past it.
        csrr t0, mcause
        li t1, 11
        bne t0, t1, failed
        la a1, trapped
        call write0
        la a1, exit_block
        li a0, 0x20              // SYS_EXIT_EXTENDED
        call semihost
failed: la a1, wrong
        call write0
        j failed

        .balign 4
handler:
        csrr t0, mepc
        addi t0, t0, 4
        csrw mepc, t0
        mret

write0: li a0, 0x04              // SYS_WRITE0
semihost:
        // The sequence must be uncompressed and must not cross a page.
        .option push
        .option norvc
        .balign 16
        slli x0, x0, 0x1f
        ebreak
        srai x0, x0, 7
        .option pop
        ret

        .data
        .balign 4
exit_block:
        .word 0x20026, EXIT_CODE  // ADP_Stopped_ApplicationExit and the code
hello:  .asciz "hello from rv32\n"
trapped:
        .asciz "ecall returned\n"
wrong:  .asciz "wrong trap\n"
        .balign 16
        .space 256
stack_top:
