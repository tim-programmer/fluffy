// SPDX-License-Identifier: Apache-2.0
#ifndef PULSE
#define PULSE ldr r3, [r4]  // What core 1 does in the chosen cycle.
#endif
#ifndef CORE1
#define CORE1 0x20041000
#endif
#ifndef HERE
#define HERE 0x20040E00  // Where snippets access data through r2.
#endif
  .syntax unified
  .cpu cortex-m0plus
  .thumb

  // r0 is SysTick's count, r1 and r2 point to data. The count is read at both ends.
  .macro snippet name:req, body, pad=0
  .section .snippets, "a"
  .balign 4
  991:
  .if \pad
  nop
  .endif
  ldr r4, [r0]
  sev
  nop
  nop
  nop
  nop
  nop
  nop
  nop
  nop
  nop
  nop
  \body
  nop
  nop
  nop
  nop
  ldr r5, [r0]
  subs r0, r4, r5
  pop {r4-r7, pc}
  .balign 4
  992:
  .section .probes, "a"
  .word 991b, 992b - 991b
  998: .ascii "\name"
  .space 24 - (. - 998b)
  .endm
  .macro both name:req, body
  snippet \name, "\body", 0
  snippet \name\()_2, "\body", 1
  .endm

  both nops, ""
  both adds4, "adds r3, #1; adds r3, #1; adds r3, #1; adds r3, #1"
  both ldr, "ldr r3, [r1]"
  both ldr2, "ldr r3, [r1]; ldr r3, [r1]"
  both ldr3, "ldr r3, [r1]; ldr r3, [r1]; ldr r3, [r1]"
  both ldr4, "ldr r3, [r1]; ldr r3, [r1]; ldr r3, [r1]; ldr r3, [r1]"
  both str, "str r3, [r1]"
  both str3, "str r3, [r1]; str r3, [r1]; str r3, [r1]"
  both ldr_nop_ldr, "ldr r3, [r1]; nop; ldr r3, [r1]"
  both ldm2, "ldm r1!, {r3, r6}"
  both ldm4, "ldm r1!, {r3, r5, r6, r7}"
  both stm4, "stm r1!, {r3, r5, r6, r7}"
  both b, "b 1f; nop; nop; nop; 1:"
  both b_odd, "b 1f; nop; nop; 1:"
  both b_next, "b 1f; 1:"
  both bcc_no, "cmp r3, r3; bne 1f; nop; nop; 1:"
  both bcc_yes, "cmp r3, r3; beq 1f; nop; nop; 1:"
  both bl, "bl 1f; nop; nop; 1:"
  both bl_odd, "bl 1f; nop; nop; nop; 1:"
  both mrs, "mrs r3, msp"
  both dsb, "dsb"
  both isb, "isb"
  both muls, "muls r3, r3"
  both ppb, "ldr r3, [r0]"
  both sio, "ldr r3, =0xD0000000; ldr r3, [r3]; b 1f; .ltorg; 1:"
  both literal, "ldr r3, 1f; b 2f; .balign 4; 1: .word 5; 2:"
  both push_pop, "push {r3, r5}; pop {r3, r5}"
  both bx, "adr r3, 1f; adds r3, #1; nop; bx r3; .balign 4; 1:"

  both svc, "svc 0"
  both cpsid, "cpsid i; cpsie i"
  both wide_nop, "dmb; nop"
  both ldr_b, "ldr r3, [r1]; b 1f; nop; nop; 1:"
  both b_ldr, "b 1f; nop; nop; 1: ldr r3, [r1]"
  both pop_pc, "adr r3, 1f; adds r3, #1; push {r3}; pop {pc}; .balign 4; 1:"
  both muls_ldr, "muls r3, r3; ldr r3, [r1]; muls r3, r3"

  // r2 points into the bank being watched, so these also show when data is accessed.
  both ldr_here, "ldr r3, [r2]"
  both str_here, "str r3, [r2]"
  both strb_here, "strb r3, [r2]"
  both str2_here, "str r3, [r2]; str r3, [r2, #4]"
  both str_ldr_here, "str r3, [r2]; ldr r3, [r2]"
  both str_nop4_here, "str r3, [r2]; nop; nop; nop; nop"
  both str_b_here, "str r3, [r2]; b 1f; nop; nop; 1:"
  both ldm4_here, "ldm r2!, {r3, r5, r6, r7}"
  both stm4_here, "stm r2!, {r3, r5, r6, r7}"
  both ldm5, "ldm r1!, {r2, r3, r5, r6, r7}"
  both stm6, "stm r1!, {r0, r2, r3, r4, r5, r6}"
  both ldm5_adds, "ldm r1!, {r2, r3, r5, r6, r7}; adds r3, #1; ldr r3, [r1]"
  both stm6_ldr, "stm r1!, {r0, r2, r3, r4, r5, r6}; ldr r3, [r1]"
  both push5_pop5, "push {r2, r3, r5, r6, r7}; pop {r2, r3, r5, r6, r7}"
  both wfe_event, "sev; wfe"
  both blx_reg, "adr r3, 1f; adds r3, #1; nop; blx r3; .balign 4; 1:"
  both mov_pc, "adr r3, 1f; nop; mov pc, r3; .balign 4; 1:"

  .text
  .balign 4
  .global run_snippet
  .thumb_func
run_snippet:  // (entry, tick, data)
  push {r4-r7, lr}
  ldr r3, =CORE1 + 0xE10
  mov r4, sp
  str r4, [r3]
  mov r3, r0
  mov r0, r1
  mov r1, r2
  ldr r2, =HERE
  bx r3
  .ltorg

  // Core 1's program, copied to its own bank.
  .section .rodata.pulse, "a"
  .balign 4
  .global pulse_code, pulse_code_end
pulse_code:
1:
  ldr r0, =CORE1 + 0xE00
  ldr r1, [r0]
  cmp r1, #0
  beq 1b
  movs r2, #0
  str r2, [r0]
  lsls r1, r1, #1
  adr r2, 3f
  adds r2, #1
  subs r2, r2, r1
  ldr r4, =CORE1 + 0xE08
  ldr r4, [r4]
  ldr r6, =0xE000E010
  movs r5, #0
  mvns r5, r5
  str r5, [r6, #4]
  movs r5, #5
  str r5, [r6]
  adds r6, #8
  sev
  wfe  // Forgets any earlier event.
  ldr r0, =CORE1 + 0xE04
  movs r1, #1
  str r1, [r0]
  wfe
  bx r2
  .balign 4
  .rept 64
  nop
  .endr
3:
  ldr r3, [r6]
  mov r8, r3
  mov r9, r6
  nop
  nop
  PULSE
  mov r3, r9
  ldr r3, [r3]
  mov r5, r8
  subs r3, r5, r3
  ldr r5, =CORE1 + 0xE0C
  str r3, [r5]
  b 1b
  .ltorg
  .balign 4
pulse_code_end:

  .section .text.start, "ax"
  .global _start
  .thumb_func
_start:
  ldr r0, =__stack
  mov sp, r0
  bl main
  .ltorg
