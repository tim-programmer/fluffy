// SPDX-License-Identifier: Apache-2.0
//
// Timing probes for exceptions: entry, return and tail-chaining, with and without a
// floating-point context, saved lazily or at once. Registered with the probes in probes.S,
// and run the same way. The handlers read the cycle counter through r0, which an exception
// leaves alone, and record what they see in the probe data, through r4.
  .syntax unified
  .cpu cortex-m4
  .fpu fpv4-sp-d16
  .thumb

  // Offsets in the probe data.
  .equ HANDLER_START, 64
  .equ HANDLER_END, 68
  .equ OPTIONS, 72      // Bit 0: the SVC handler uses the FPU. Bit 1: it pends PendSV.
  .equ FP_CYCLES, 80    // What its first FP instruction took.
  .equ PENDSV_START, 84
  .equ ICSR, 0xE000ED04
  .equ FPCCR, 0xE000EF34
  .equ ASPEN_LSPEN, 0xC0000000
  .equ ASPEN, 0x80000000

  .section .data.vectors, "aw"
  .balign 256
  .global exception_vectors
exception_vectors:
  .word 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
  .word svc_handler + 1, 0, 0
  .word pendsv_handler + 1, 0
  .space 48 * 4

  .section .probes.text, "ax"
  .balign 16
  .thumb_func
svc_handler:
  ldr r2, [r0]
  str r2, [r4, #HANDLER_START]
  ldr r3, [r4, #OPTIONS]
  lsls r2, r3, #31
  beq 1f
  ldr r2, [r0]
  vadd.f32 s0, s0, s1
  ldr r1, [r0]
  subs r1, r1, r2
  str r1, [r4, #FP_CYCLES]
1:
  lsls r2, r3, #30
  bpl 2f
  ldr r2, =ICSR
  mov r3, #1 << 28
  str r3, [r2]
2:
  ldr r2, [r0]
  str r2, [r4, #HANDLER_END]
  bx lr
  .ltorg

  .balign 16
  .thumb_func
pendsv_handler:
  ldr r2, [r0]
  str r2, [r4, #PENDSV_START]
#ifdef NO_PENDSV_ENTRY
  // The M33 probes also check where the interrupted code resumes.
  ldr r2, [sp, #24]
  str r2, [r4, #88]
#endif
  bx lr

  .macro probe name:req
  .section .probes, "a"
  .word fn_\name
  998: .ascii "\name"
  .space 24 - (. - 998b)
  .section .probes.text, "ax"
  .balign 16
  .thumb_func
fn_\name:
  mov r11, lr
  .endm

  // Sets up a probe: the SVC handler's options, and FPCCR. With an FPCCR value, an FP
  // instruction first makes a floating-point context.
  .macro setup options:req, fpccr=0
  movs r2, #\options
  str r2, [r4, #OPTIONS]
  .if \fpccr
  ldr r2, =FPCCR
  ldr r3, =\fpccr
  str r3, [r2]
  vadd.f32 s2, s2, s3
  .endif
  .endm

  // Ends a probe: no floating-point context, FPCCR as at reset, and the result in r0.
  .macro finish
  mrs r2, control
  bic r2, r2, #4
  msr control, r2
  ldr r2, =FPCCR
  ldr r3, =ASPEN_LSPEN
  str r3, [r2]
  mov r0, r12
  bx r11
  .ltorg
  .endm

  // From before SVC to the handler's first instruction.
  .macro entry name:req, options:req, fpccr=0
  probe \name
  setup \options, \fpccr
  ldr r1, [r0]
  svc #0
  ldr r2, [r4, #HANDLER_START]
  sub r12, r2, r1
  finish
  .endm

  // From the handler's last read of the counter to the instruction after SVC.
  .macro exit name:req, options:req, fpccr=0
  probe \name
  setup \options, \fpccr
  svc #0
  ldr r1, [r0]
  ldr r2, [r4, #HANDLER_END]
  sub r12, r1, r2
  finish
  .endm

  entry svc_entry, 0
  exit svc_exit, 0
  entry svc_entry_fp_lazy, 0, ASPEN_LSPEN
  exit svc_exit_fp_lazy, 0, ASPEN_LSPEN
  entry svc_entry_fp_now, 0, ASPEN
  exit svc_exit_fp_now, 0, ASPEN
  exit svc_exit_fp_saved, 1, ASPEN_LSPEN  // The handler's FP instruction saves the state.
  exit svc_exit_fp_now_used, 1, ASPEN

  // What the handler's first FP instruction takes, saving the state or not.
  .macro first_fp name:req, fpccr=0
  probe \name
  setup 1, \fpccr
  svc #0
  ldr r12, [r4, #FP_CYCLES]
  finish
  .endm
  first_fp fp_in_handler_none
  first_fp fp_in_handler_lazy, ASPEN_LSPEN
  first_fp fp_in_handler_saved, ASPEN

  // From the SVC handler's last read of the counter to PendSV's first instruction.
  .macro tail name:req, options:req, fpccr=0
  probe \name
  setup \options, \fpccr
  svc #0
  ldr r1, [r4, #HANDLER_END]
  ldr r2, [r4, #PENDSV_START]
  sub r12, r2, r1
  finish
  .endm
  tail tail_chain, 2
  tail tail_chain_fp_lazy, 2, ASPEN_LSPEN
  tail tail_chain_fp_used, 3, ASPEN_LSPEN

  // From the store that pends PendSV to its handler's first instruction. The Cortex-M33
  // takes it too late for this, so hw/mcxn947/timing has its own.
#ifndef NO_PENDSV_ENTRY
  probe pendsv_entry
  setup 0
  ldr r2, =ICSR
  mov r3, #1 << 28
  ldr r1, [r0]
  str r3, [r2]
  nop
  nop
  ldr r2, [r4, #PENDSV_START]
  sub r12, r2, r1
  finish
#endif

  // The same with the pending store followed by instructions that take longer.
  probe pendsv_entry_during_ldm
  setup 0
  ldr r2, =ICSR
  mov r3, #1 << 28
  ldr r1, [r0]
  str r3, [r2]
  ldm r4, {r5, r6, r7, r8, r9, r10}
  ldr r2, [r4, #PENDSV_START]
  sub r12, r2, r1
  movs r5, #0
  movs r6, #1
  movs r7, #3
  finish
