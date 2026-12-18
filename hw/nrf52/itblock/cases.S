// SPDX-License-Identifier: Apache-2.0
//
// Instructions after a barrier in an IT block. Each case starts with NZCV clear, so GT
// passes and LE fails, and returns in r0 how many of its ADDs ran.
  .syntax unified
  .cpu cortex-m4
  .thumb
  .text
  .macro case name:req
  .global \name
  .thumb_func
  .balign 4
\name:
  movs r0, #0
  msr apsr_nzcvq, r0
  .endm

  // Barriers that run, then an instruction that should not.
  case isb_ran_then_skip
  ite gt
  isbgt
  addle r0, #1
  bx lr
  case dsb_ran_then_skip
  ite gt
  dsbgt
  addle r0, #1
  bx lr
  case dmb_ran_then_skip
  ite gt
  dmbgt
  addle r0, #1
  bx lr
  // Barriers skipped, then an instruction that should be skipped too.
  case isb_skipped_then_skip
  itt le
  isble
  addle r0, #1
  bx lr
  case dsb_skipped_then_skip
  itt le
  dsble
  addle r0, #1
  bx lr
  case dmb_skipped_then_skip
  itt le
  dmble
  addle r0, #1
  bx lr
  // Barriers skipped, then an instruction that should run.
  case isb_skipped_then_run
  ite le
  isble
  addgt r0, #1
  bx lr
  // A barrier skipped, then two more: one to skip, one to run.
  case isb_skipped_then_two
  itet le
  isble
  addgt r0, #1
  addle r0, #2
  bx lr
  // Wide instructions that are not barriers, as controls.
  case and_skipped_then_skip
  itt le
  andle.w r1, r1, r1
  addle r0, #1
  bx lr
  case nop_skipped_then_skip
  itt le
  nople.w
  addle r0, #1
  bx lr
  // After an ISB that runs, does the block end, or do the conditions fall one behind?
  case isb_ran_then_skip_run
  itet gt
  isbgt
  addle r0, #1
  addgt r0, #2
  bx lr
  case isb_ran_then_skip_skip
  itee gt
  isbgt
  addle r0, #1
  addle r0, #2
  bx lr
  // A barrier that runs as the last instruction, then one outside the block.
  case isb_ran_last
  it gt
  isbgt
  adds r0, #2
  bx lr
