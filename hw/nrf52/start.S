// SPDX-License-Identifier: Apache-2.0
//
// Starts a program in RAM: clears its .bss and its results, enables the FPU, and calls main. The flash
// loader calls _start with 0x52840 in r0, and is returned to. Anywhere else, such as on
// Fluffy, the program writes its results to standard output through semihosting, as the
// bytes the loader would have saved after its header, and exits.
  .syntax unified
  .cpu cortex-m4
  .thumb
  .section .text.start, "ax"
  // A vector table, so that a board can start the program by resetting with VTOR here.
  .word __stack, _start
  .global _start
  .thumb_func
_start:
  push {r4, lr}
  mov r4, r0
  ldr r0, =__stack - 64  // A stack of its own, as on any board.
  mov sp, r0
  ldr r0, =__bss_start
  ldr r1, =__bss_end
  bl clear
  ldr r0, =__results  // RAM is not cleared by a reset, and results may be left unwritten.
  ldr r1, =__results_end
  bl clear
#ifdef __ARM_FP
  ldr r0, =0xE000ED88  // CPACR: coprocessors 10 and 11, the FPU, for everyone.
  mov r1, #0x00F00000
  str r1, [r0]
  dsb
  isb
#endif
  bl main
  ldr r0, =0x52840
  cmp r4, r0
  bne 3f
  ldr r0, =__stack - 8
  mov sp, r0
  ldr r0, =loader_return
  ldr r0, [r0]
  bx r0
3:
  ldr r1, =write_block
  ldr r2, =__results
  str r2, [r1, #4]
  ldr r3, =__results_end
  subs r3, r3, r2
  str r3, [r1, #8]
  movs r0, #0x05  // SYS_WRITE to standard output.
  bkpt 0xAB
  movs r0, #0x18  // SYS_EXIT, with ADP_Stopped_ApplicationExit.
  ldr r1, =0x20026
  bkpt 0xAB
4:
  b 4b
  .ltorg

  // Clears the words from r0 up to r1.
  .thumb_func
clear:
  movs r2, #0
1:
  cmp r0, r1
  it lo
  strlo r2, [r0], #4
  blo 1b
  bx lr

  .section .data
  .global loader_return
loader_return: .word 0
write_block: .word 1, 0, 0  // Handle, address, length.
