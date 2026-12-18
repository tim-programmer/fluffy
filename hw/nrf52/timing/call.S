// SPDX-License-Identifier: Apache-2.0
// Calls a probe with the registers probes.S describes, keeping the caller's.
  .syntax unified
  .cpu cortex-m4
  .thumb
  .text
  .global call_probe
  .thumb_func
call_probe:  // uint32_t call_probe(run, data)
  push {r4-r11, lr}
  vpush {s16-s31}
  mov r12, r0
  mov r4, r1
  ldr r0, =0xE0001004
  movs r5, #0
  movs r6, #1
  movs r7, #3
  blx r12
  vpop {s16-s31}
  pop {r4-r11, pc}
