// SPDX-License-Identifier: Apache-2.0
//
// Starts and ends the sequences on both cores. All of this runs while the cores compete for
// memory, so it is in assembly at a fixed address, and its timing does not depend on the
// compiler.
  .syntax unified
  .cpu cortex-m0plus
  .thumb

  .equ INTERRUPT_AFTER, 64
  .equ SAVED_SP, 68
  .equ END, 72
  .equ DELAY, 148
  .equ DONE, 152
  .equ CONTEXT_SIZE, 256

  .section .probes.text, "ax"
  .balign 4
  .global run_pair
  .thumb_func
run_pair:  // Called by the first core.
  push {r4-r7, lr}
  // A stack of its own, so that its place does not depend on the compiler either.
  mov r1, sp
  ldr r2, =pair_stacks + 256
  mov sp, r2
  push {r0, r1}
  ldr r0, =contexts
  movs r1, #0
  ldr r2, =pair_ready
  str r1, [r2]
  movs r4, #DONE
  str r1, [r0, r4]
  movs r3, #CONTEXT_SIZE / 2
  lsls r3, r3, #1
  adds r3, r3, r0
  movs r4, #DONE
  str r1, [r3, r4]
  ldr r3, =pair_go
  movs r1, #1
  str r1, [r3]
  dsb
  sev
1:
  ldr r1, [r2]
  cmp r1, #0
  beq 1b
  movs r1, #20  // Until the second core is asleep.
2:
  subs r1, #1
  bne 2b
  // Be the last to use every bank, so that each test starts alike.
  ldr r1, =0x20010000
  ldm r1!, {r4-r7}
  ldr r1, =0x20040F00
  ldr r4, [r1]
  ldr r1, =0x20041F00
  ldr r4, [r1]
  sev
  wfe  // Our own event.
  bl launch
  ldr r0, =contexts + CONTEXT_SIZE
  movs r2, #DONE
3:
  ldr r1, [r0, r2]
  cmp r1, #0
  beq 3b
  pop {r0, r1}
  mov sp, r1
  pop {r4-r7, pc}

  .balign 4
  .global second_core
  .thumb_func
second_core:
  ldr r3, =0x20001000
  msr psp, r3
  ldr r3, =pair_go
1:
  wfe
  ldr r1, [r3]
  cmp r1, #0
  beq 1b
  movs r1, #0
  str r1, [r3]
  sev
  wfe  // Forget any earlier event.
  ldr r2, =pair_ready
  movs r1, #1
  str r1, [r2]
  wfe
  ldr r0, =contexts + CONTEXT_SIZE
  bl launch
  b second_core

  .balign 4
  .thumb_func
launch:  // (context)
  push {r4-r7, lr}
  mov r4, r8
  mov r5, r9
  mov r6, r10
  mov r7, r11
  push {r4-r7}
  mov r1, sp
  str r1, [r0, #SAVED_SP]
  // Start SysTick. Its first period ends in the interrupt, and the next is very long.
  ldr r2, [r0, #INTERRUPT_AFTER]
  ldr r3, =0xE000E010
  str r2, [r3, #4]
  str r2, [r3, #8]
  movs r1, #7
  str r1, [r3]
  movs r1, #0
  mvns r1, r1
  str r1, [r3, #4]
  movs r1, #DELAY
  ldr r1, [r0, r1]
1:
  subs r1, #1
  bne 1b
  ldr r1, [r0, #60]
  msr apsr_nzcvq, r1
  ldr r1, [r0, #56]
  mov lr, r1
  ldr r1, [r0, #52]
  mov sp, r1
  ldr r1, [r0, #48]
  mov r12, r1
  ldr r1, [r0, #44]
  mov r11, r1
  ldr r1, [r0, #40]
  mov r10, r1
  ldr r1, [r0, #36]
  mov r9, r1
  ldr r1, [r0, #32]
  mov r8, r1
  ldmia r0, {r0-r7}
  pop {pc}  // The address of the sequence is on its own stack.

  .balign 4
  .global capture_pair
  .thumb_func
capture_pair:
  ldr r3, =0xE000E010
  ldr r3, [r3, #8]
  movs r0, #0xD0
  lsls r0, r0, #24
  ldr r0, [r0]  // Which core this is.
  lsls r0, r0, #8
  ldr r1, =contexts + END
  adds r0, r0, r1
  stmia r0!, {r4-r7}
  mov r4, r8
  mov r5, r9
  mov r6, r10
  mov r7, r11
  stmia r0!, {r4-r7}
  mrs r1, msp
  mov r2, r1
  ldmia r2!, {r4-r7}
  stmia r0!, {r4-r7}
  ldmia r2!, {r4-r7}
  stmia r0!, {r4-r7}
  mrs r2, ipsr
  stmia r0!, {r1-r3}
  // Stop SysTick, and forget its interrupt if it came too late.
  ldr r3, =0xE000E010
  movs r1, #4
  str r1, [r3]
  ldr r3, =0xE000ED04
  movs r1, #1
  lsls r1, r1, #25
  str r1, [r3]
  dsb
  movs r1, #1
  str r1, [r0, #DONE - DELAY]  // r0 is now at DELAY.
  // Return to launch's caller through a frame of our own.
  subs r0, #DELAY - SAVED_SP
  ldr r0, [r0]
  subs r0, #32
  ldr r1, =1f
  str r1, [r0, #24]
  movs r1, #1
  lsls r1, r1, #24
  str r1, [r0, #28]
  msr msp, r0
  cpsie i
  bx lr
  .balign 4
1:
  pop {r4-r7}
  mov r8, r4
  mov r9, r5
  mov r10, r6
  mov r11, r7
  pop {r4-r7, pc}
  .ltorg

  .section .text.start, "ax"
  .global _start
  .thumb_func
_start:
  cpsie i
  ldr r0, =__stack
  mov sp, r0
  bl main
  .ltorg
