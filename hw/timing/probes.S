// SPDX-License-Identifier: Apache-2.0
//
// Timing probes. A probe starts with these registers, and SysTick counting down from
// 0xFFFFFF without interrupts:
//   r0 0xE000ED00   r1 0xE000E100 (ISER)   r2 1 << 28 (pends PendSV)   r3 1 << 31 (IRQ 31)
//   r4 data, whose first word is its own address   r5 0xE000E010 (SysTick)   r6 0
//   r7 0xE000E200 (ISPR)
  .syntax unified
  .cpu cortex-m0plus
  .thumb

  .macro probe name:req
  .section .probes, "a"
  .word fn_\name
  998: .ascii "\name"
  .space 24 - (. - 998b)
  .section .probes.text, "ax"
  .balign 16
  .thumb_func
fn_\name:
  .endm
  .macro done
  ldr r5, =probe_end + 1
  bx r5
  .ltorg
  .endm
  .macro simple name:req, body
  probe \name
  \body
  done
  .endm
  .macro count n
  .rept \n
  adds r6, #1
  .endr
  .endm
  .macro pendsv
  str r2, [r0, #4]
  .endm
  .macro irq31
  str r3, [r7]
  .endm
  .macro irq30
  lsrs r3, r3, #1
  str r3, [r7]
  .endm
  // Interrupts once, a given number of cycles after SysTick starts.
  .macro timer cycles
  movs r6, #\cycles
  str r6, [r5, #4]
  str r6, [r5, #8]
  movs r6, #7
  str r6, [r5]
  movs r6, #0
  mvns r6, r6
  str r6, [r5, #4]
  movs r6, #0
  .endm
  // Priorities of PendSV and SysTick, from 0 (most urgent) to 3.
  .macro system_priorities psv, tick
  ldr r6, =(\psv << 22 | \tick << 30)
  str r6, [r0, #0x20]
  movs r6, #0
  .endm
  .macro irq_priorities p30, p31
  ldr r6, =(\p30 << 22 | \p31 << 30)
  ldr r5, =0xE000E41C
  str r6, [r5]
  movs r6, #0
  .endm
  .macro use_process_stack
  ldr r6, =process_stack + 128
  msr psp, r6
  movs r6, #2
  msr control, r6
  isb
  movs r6, #0
  .endm
  .macro drop_privilege
  movs r6, #1
  msr control, r6
  isb
  movs r6, #0
  .endm

// --- Instructions ---

  simple empty
  simple nop, "nop"
  simple adds, "adds r6, #1"
  simple muls, "muls r6, r2, r6"
  simple rev, "rev r6, r6"
  simple sev, "sev"
  simple cpsie, "cpsie i"
  simple adr, "add r6, pc, #0"
  simple ldr, "ldr r6, [r4]"
  simple ldrb, "ldrb r6, [r4]"
  simple ldrsh, "ldrsh r6, [r4, r6]"
  simple str, "str r6, [r4]"
  simple strb, "strb r6, [r4]"
  simple ldr_literal, "ldr r6, =0x12345678"
  simple ldr_system, "ldr r6, [r0]"
  simple str_system, "str r6, [r1]"
  simple ldm1, "ldm r4!, {r6}"
  simple ldm4, "ldm r4!, {r0-r3}"
  simple stm1, "stm r4!, {r6}"
  simple stm4, "stm r4!, {r0-r3}"
  simple mrs, "mrs r6, msp"
  simple msr, "msr psp, r4"
  simple dsb, "dsb"
  simple dmb, "dmb"
  simple isb, "isb"
  simple b, "b 1f; 1:"
  simple bne_not_taken, "cmp r6, r6; bne 1f; 1:"
  simple beq_taken, "cmp r6, r6; beq 1f; 1:"
  simple bl, "bl 1f; 1:"
  simple add_pc, "movs r6, #2; add pc, r6; nop; nop"
  probe two_loads
  ldr r6, [r4]
  ldr r6, [r6]
  done
  probe push_pop
  push {r0-r3}
  pop {r0-r3}
  done
  probe bx
  adr r6, 1f
  adds r6, #1
  bx r6
  .balign 4
  1:
  done
  probe blx
  adr r6, 1f
  adds r6, #1
  blx r6
  .balign 4
  1:
  done
  probe mov_pc
  adr r6, 1f
  mov pc, r6
  .balign 4
  1:
  done
  probe pop_pc
  adr r6, 1f
  adds r6, #1
  push {r5, r6}
  pop {r5, pc}
  .balign 4
  1:
  done

  // Loads just before branches, and branches to each kind of address.
  .macro jump name:req, before, target_align=0, after
  probe \name
  \before
  .balign 4
  .if \target_align
  nop
  .endif
  1: \after
  done
  .endm
  jump ldr_literal_bx, "ldr r6, =1f + 1; bx r6"
  jump ldr_literal_bx_2, "ldr r6, =1f + 1; bx r6", 1
  jump nop_ldr_literal_bx, "nop; ldr r6, =1f + 1; bx r6"
  jump ldr_nop_bx, "ldr r6, =1f + 1; nop; bx r6"
  jump ldr_other_bx, "adr r6, 1f; adds r6, #1; ldr r5, [r4]; bx r6"
  jump ldr_other_bx_2, "nop; adr r6, 1f; adds r6, #1; ldr r5, [r4]; bx r6"
  jump ldr_mov_pc, "ldr r6, =1f; mov pc, r6"
  jump ldr_blx, "ldr r6, =1f + 1; blx r6"
  jump ldr_b, "ldr r6, [r4]; b 1f"
  jump str_bx, "adr r6, 1f; adds r6, #1; str r5, [r4]; bx r6"
  jump bx_2, "ldr r6, =1f + 1; nop; nop; bx r6", 1
  jump bx_high, "adr r6, 1f; adds r6, #1; mov r12, r6; bx r12"
  simple ldr_literal_ldr, "ldr r6, =0xE000ED00; ldr r6, [r6]"
  simple ldr_literal_ldr_ram, "ldr r6, =probe_data; ldr r6, [r6]"
  simple nop_ldr_literal_ldr, "nop; ldr r6, =0xE000ED00; ldr r6, [r6]"

// --- Faults ---

  simple udf, "udf #0"
  simple udf_wide, ".short 0xF7F0, 0xA000"
  simple undefined_f0, ".short 0xF000, 0x0000"
  simple undefined_e8, ".short 0xE800, 0x0000"
  simple undefined_f8, ".short 0xF800, 0x0000"
  simple undefined_ba, ".short 0xBA80"
  simple ldr_unaligned, "movs r6, #1; ldr r6, [r4, r6]"
  simple ldm_unaligned, "adds r4, #1; ldm r4!, {r0, r1}"
  simple stm_unaligned, "adds r4, #1; stm r4!, {r0, r1}"
  .macro unmapped name:req, body
  probe \name
  movs r4, #3
  lsls r4, #28
  \body
  done
  .endm
  unmapped ldr_unmapped, "ldr r6, [r4]"
  unmapped ldr_unmapped_nops, "ldr r6, [r4]; nop; nop"
  unmapped ldrb_unmapped, "ldrb r6, [r4]"
  unmapped str_unmapped, "str r6, [r4]"
  unmapped str_unmapped_count, "str r6, [r4]; adds r6, #1; adds r6, #1; adds r6, #1"
  unmapped ldm_unmapped, "ldm r4!, {r0-r2}"
  unmapped stm_unmapped, "stm r4!, {r0-r2}"
  .macro bad_stack name:req, body
  probe stack_unmapped_\name
  movs r4, #3
  lsls r4, #28
  mov sp, r4
  \body
  done
  .endm
  bad_stack svc, "svc #0"
  bad_stack udf, "udf #0"
  bad_stack pendsv, "pendsv; nop; nop; nop"
  simple branch_to_arm, "movs r6, #0; bx r6"
  simple svc_masked, "cpsid i; svc #0"

// --- Interrupts raised by software ---

  .macro raise prefix, trigger
  probe \prefix\()_adds
  \trigger
  count 8
  done
  probe \prefix\()_branches
  \trigger
  b 1f
  1: b 2f
  2: b 3f
  3: count 4
  done
  probe \prefix\()_loads
  \trigger
  .rept 6
  ldr r6, [r4]
  .endr
  done
  probe \prefix\()_ldm
  \trigger
  ldm r4, {r4, r6}
  count 6
  done
  probe \prefix\()_stm
  \trigger
  adds r6, #1
  stm r4!, {r0-r3}
  count 6
  done
  probe \prefix\()_dsb
  \trigger
  dsb
  count 6
  done
  probe \prefix\()_mrs
  \trigger
  adds r6, #1
  mrs r6, msp
  count 6
  done
  probe \prefix\()_bl
  \trigger
  bl 1f
  1: count 6
  done
  .irp n, 0, 1, 2
  probe \prefix\()_cpsid\n
  \trigger
  count \n
  cpsid i
  count 4
  cpsie i
  count 4
  done
  .endr
  .endm
  raise pendsv, pendsv
  raise irq, irq31

  .macro unmask name:req, body
  probe \name
  cpsid i
  pendsv
  dsb
  \body
  count 6
  done
  .endm
  unmask cpsie_adds, "cpsie i"
  unmask cpsie_cpsid, "cpsie i; cpsid i; nop; cpsie i"
  unmask cpsie_nop_cpsid, "cpsie i; nop; cpsid i; nop; cpsie i"
  unmask cpsie_ldr, "cpsie i; ldr r6, [r4]"
  unmask cpsie_b, "cpsie i; b 1f; 1:"
  unmask msr_primask, "msr primask, r6"
  unmask msr_primask_ldr, "msr primask, r6; ldr r6, [r4]"
  probe enable_pending
  subs r7, #0x80
  str r3, [r7]
  adds r7, #0x80
  irq31
  dsb
  str r3, [r1]
  count 8
  done

// --- Several exceptions ---

  simple svc, "svc #0"
  probe tail_chain
  cpsid i
  pendsv
  irq31
  dsb
  cpsie i
  count 6
  done
  probe pendsv_svc
  pendsv
  svc #0
  count 6
  done
  probe preempt
  irq_priorities 2, 1
  irq30
  count 8
  done
  probe nested_equal
  irq_priorities 1, 1
  irq30
  count 8
  done
  probe nested_lower
  irq_priorities 1, 2
  irq30
  count 8
  done

  // A timer interrupt around the entry to, and the return from, PendSV.
  .macro race name, psv, tick, at
  probe \name\()_\at
  system_priorities \psv, \tick
  timer \at
  pendsv
  count 12
  done
  .endm
  .altmacro
  .macro races from, to
  .set at, \from
  .rept \to - \from
  race late_urgent, 2, 1, %at
  race late_equal, 1, 1, %at
  race late_lower, 1, 2, %at
  .set at, at + 1
  .endr
  .endm
  races 6, 80
  .noaltmacro

// --- Sleep ---

  simple sev_wfe, "sev; wfe; adds r6, #1"
  probe wfi_pending
  cpsid i
  pendsv
  wfi
  count 4
  cpsie i
  count 4
  done
  .macro sleeps at
  probe wfi_\at
  timer \at
  wfi
  count 6
  done
  probe wfi_masked_\at
  cpsid i
  timer \at
  wfi
  count 2
  cpsie i
  count 6
  done
  probe wfe_\at
  sev
  wfe
  timer \at
  wfe
  count 6
  done
  probe sleep_on_exit_\at
  movs r6, #2
  str r6, [r0, #0x10]
  timer \at
  pendsv
  count 6
  done
  .endm
  .altmacro
  .set at, 8
  .rept 10
  sleeps %at
  .set at, at + 1
  .endr
  sleeps 100
  .noaltmacro

  // SysTick around PendSV's return to sleep.
  .macro sleep_after_pendsv at
  probe sleep_on_exit_\at
  movs r6, #2
  str r6, [r0, #0x10]
  timer \at
  pendsv
  count 6
  done
  .endm
  .altmacro
  .set at, 48
  .rept 26
  sleep_after_pendsv %at
  .set at, at + 1
  .endr
  .noaltmacro

  // SysTick itself, with the value read into r6.
  .macro tick name:req, body
  probe \name
  \body
  ldr r6, [r5, #8]
  done
  .endm
  tick tick_stop, "str r6, [r5]"
  tick tick_stop_nops, "str r6, [r5]; nop; nop"
  tick tick_restart, "str r6, [r5]; movs r6, #5; str r6, [r5]"
  tick tick_restart_nops, "str r6, [r5]; movs r6, #5; str r6, [r5]; nop; nop; nop"
  tick tick_rewrite, "movs r6, #5; str r6, [r5]"
  tick tick_clear, "str r6, [r5, #8]"
  tick tick_clear_nop, "str r6, [r5, #8]; nop"
  tick tick_clear_nops, "str r6, [r5, #8]; nop; nop"
  .macro tick_reload nops
  probe tick_reload_\nops
  movs r6, #3
  str r6, [r5, #4]
  str r6, [r5, #8]
  .rept \nops
  nop
  .endr
  ldr r6, [r5, #8]
  ldr r4, [r5]
  lsrs r4, #16
  lsls r4, #8
  orrs r6, r4
  done
  .endm
  .irp n, 0, 1, 2, 3, 4, 5, 6, 7
  tick_reload \n
  .endr

// --- Stacks and privilege ---

  probe process_stack
  use_process_stack
  svc #0
  mrs r6, control
  done
  probe process_stack_irq
  use_process_stack
  pendsv
  count 6
  done
  probe process_stack_udf
  use_process_stack
  udf #0
  done
  probe unaligned_stack
  sub sp, #4
  svc #0
  mov r6, sp
  lsls r6, r6, #29
  svc #0
  add sp, #4
  movs r6, #0
  done
  probe unprivileged_svc
  drop_privilege
  svc #0
  count 2
  done
  probe unprivileged_system
  drop_privilege
  ldr r6, [r0]
  done
  probe unprivileged_masking
  pendsv
  dsb
  drop_privilege
  cpsid i
  mrs r6, primask
  svc #0
  mrs r6, msp
  svc #0
  mrs r6, control
  svc #0
  done
  probe unprivileged_msr
  drop_privilege
  msr control, r6
  isb
  mrs r6, control
  svc #0
  ldr r6, [r0]
  done

// --- Single-cycle I/O port ---

  // The RP2040 has one at 0xD0000000. The register at offset 0x80 just holds its value.
  .macro io name:req, body
  probe io_\name
  ldr r4, =0xD0000080
  movs r6, #0x55
  str r6, [r4]
  \body
  done
  .endm
  io none, ""
  io ldr, "ldr r6, [r4]"
  io str, "str r5, [r4]"
  io ldr_ldr, "ldr r6, [r4]; ldr r6, [r4]"
  io str_ldr, "str r5, [r4]; ldr r6, [r4]"
  io ldr_nop, "ldr r6, [r4]; nop"
  io ldr_memory, "ldr r6, [r4]; ldr r3, [sp]"
  io ldm, "ldm r4!, {r0, r1}"
  io stm, "stm r4!, {r0, r1}"
  io ldr_unaligned, "adds r4, #1; ldr r6, [r4]"
  .irp n, 0, 1, 2, 3
  io irq_ldr\n, "irq31; count \n; ldr r6, [r4]; nop; nop; nop"
  io irq_str\n, "irq31; count \n; str r6, [r4]; nop; nop; nop"
  io irq_ldrs\n, "irq31; count \n; ldr r6, [r4]; ldr r6, [r4]; ldr r6, [r4]; ldr r6, [r4]"
  .endr

// --- Memory protection unit ---

  // Sets up one region. Size is log2 of the size in bytes.
  .macro region number, base, size, ap, xn=0, disabled=0
  ldr r5, =0xE000ED98
  movs r6, #\number
  str r6, [r5]
  ldr r6, =\base
  str r6, [r5, #4]
  ldr r6, =(\xn << 28 | \ap << 24 | \disabled << 8 | (\size - 1) << 1 | 1)
  str r6, [r5, #8]
  .endm
  .macro mpu_on control=5
  ldr r5, =0xE000ED94
  movs r6, #\control
  str r6, [r5]
  dsb
  isb
  movs r6, #0
  .endm
  // One region over the data, which is 256 bytes.
  .macro mpu name:req, ap, body
  probe mpu_\name
  region 0, probe_data, 8, \ap
  mpu_on
  \body
  done
  .endm
  mpu read_only_load, 6, "ldr r6, [r4]"
  mpu read_only_store, 6, "str r6, [r4]"
  mpu privileged_ro_store, 5, "str r6, [r4]"
  mpu none_load, 0, "ldr r6, [r4]"
  mpu none_loadb, 0, "ldrb r6, [r4]"
  mpu none_store, 0, "str r6, [r4]; adds r6, #1; adds r6, #1"
  mpu none_unaligned, 0, "adds r4, #1; ldr r6, [r4]"
  mpu none_ldm, 0, "ldm r4!, {r0-r2}"
  mpu none_stm, 0, "stm r4!, {r0-r2}"
  mpu ldm_into, 0, "subs r4, #8; ldm r4!, {r0-r3}"
  mpu ldm_past, 0, "adds r4, #252; ldm r4!, {r0-r3}"
  mpu outside, 0, "subs r4, #4; ldr r6, [r4]"
  mpu after, 0, "adds r4, #255; adds r4, #1; ldr r6, [r4]; movs r6, #0"
  mpu full_unprivileged, 3, "drop_privilege; ldr r6, [r4]"
  mpu unprivileged_load, 1, "ldr r6, [r4]; drop_privilege; ldr r6, [r4]"
  mpu stack, 0, "add r4, sp, #0; ldr r5, =probe_data + 128; mov sp, r5; svc #0"
  mpu registers, 0, "ldr r5, =0xE000ED90; ldr r0, [r5]; ldr r1, [r5, #4]; ldr r2, [r5, #8]; ldr r3, [r5, #12]; ldr r4, [r5, #16]; lsls r1, #16; eors r0, r1; lsls r2, #20; eors r0, r2; eors r0, r3; eors r0, r4; mov r6, r0"
  .macro readback name:req, offset, value
  probe mpu_bits_\name
  ldr r5, =0xE000ED90
  movs r6, #3
  str r6, [r5, #8]
  ldr r6, =\value
  str r6, [r5, #\offset]
  ldr r6, [r5, #\offset]
  movs r4, #0
  str r4, [r5, #\offset]
  done
  .endm
  readback type, 0, 0xFFFFFFFF
  readback control, 4, 0xFFFFFFF8
  readback control_masked, 4, 0x00000006
  readback number, 8, 0xFFFFFFFF
  readback base, 12, 0xFFFFFFE0
  readback base_valid, 12, 0xFFFFFFF5
  readback attributes, 16, 0xFFFFFFFE
  readback attrs_low, 16, 0x03000002
  probe mpu_base_valid_selects
  ldr r5, =0xE000ED98
  ldr r6, =0x20000015
  str r6, [r5, #4]
  ldr r6, [r5]
  done
  probe mpu_overlap_allows
  region 0, probe_data, 8, 0
  region 1, probe_data, 8, 3
  mpu_on
  ldr r6, [r4]
  done
  probe mpu_overlap_denies
  region 5, probe_data, 8, 3
  region 6, 0x20000000, 18, 0
  region 7, 0x20008000, 15, 3
  mpu_on
  ldr r6, [r4]
  done
  probe mpu_subregion_off
  region 0, probe_data, 8, 0, 0, 1
  mpu_on
  ldr r6, [r4]
  ldr r6, [r4, #32]
  done
  probe mpu_no_default
  region 0, 0x20000000, 18, 3
  mpu_on 1
  ldr r6, [r4]
  movs r4, #0
  ldr r6, [r4]
  done
  probe mpu_no_default_system
  region 0, 0x20000000, 18, 3
  mpu_on 1
  ldr r6, [r0]
  done
  probe mpu_unpriv_fetch
  region 0, probe_data, 8, 3
  mpu_on
  movs r5, #1
  msr control, r5
  isb
  count 4
  done
  probe mpu_primask_still_on
  region 0, probe_data, 8, 0
  mpu_on
  cpsid i
  ldr r6, [r4]
  done
  // Puts BX LR in the data, and calls it.
  .macro mpu_call name:req, ap, xn
  probe mpu_call_\name
  ldr r6, =0x47704770
  str r6, [r4]
  region 0, probe_data, 8, \ap, \xn
  mpu_on
  adds r5, r4, #1
  blx r5
  count 2
  done
  .endm
  mpu_call allowed, 3, 0
  mpu_call read_only, 6, 0
  mpu_call never, 3, 1
  mpu_call none, 0, 0
  probe branch_to_never
  ldr r5, =0x40000001
  bx r5
  done
  // Runs off the end of one 256-byte region into one that cannot be executed.
  .macro mpu_run_into name:req, gap, body
  probe mpu_into_\name
  region 0, 1f, 8, 3, 1
  mpu_on
  b 2f
  .ltorg
  .balign 256
  .space \gap
  2: \body
  .balign 2
  1:
  count 4
  done
  .endm
  mpu_run_into narrow, 250, "adds r6, #1; adds r6, #1; adds r6, #1"
  mpu_run_into branch, 252, "adds r6, #1; b 3f; 3:"
  probe mpu_into_wide
  region 0, 1f, 8, 3, 1
  mpu_on
  b 2f
  .ltorg
  .balign 256
  .space 252
  2: adds r6, #1
  .short 0xF3BF
  1:
  .short 0x8F4F
  count 4
  done

// --- Running a probe ---

  .text
  .balign 4

  .global run_probe
  .thumb_func
run_probe:
  push {r4-r7, lr}
  mov r4, r8
  mov r5, r9
  mov r6, r10
  mov r7, r11
  push {r4-r7}
  ldr r1, =probe_sp
  mov r2, sp
  str r2, [r1]
  mov r12, r0
  ldr r0, =probe_stack + 512
  mov sp, r0
  ldr r0, =0xE000ED00
  ldr r1, =0xE000E100
  ldr r2, =1 << 28
  ldr r3, =1 << 31
  ldr r4, =probe_data
  ldr r5, =0xE000E010
  ldr r7, =0xE000E200
  ldr r6, =0xFFFFFF
  str r6, [r5, #4]
  str r6, [r5, #8]
  movs r6, #5
  str r6, [r5]
  movs r6, #0
  bx r12

  .thumb_func
probe_end:
  ldr r7, =0xE000E018
  ldr r7, [r7]  // Faults if unprivileged, which is also a way to get here.
  .thumb_func
probe_stop:
  cpsid i
  ldr r5, =0xE000E010
  movs r4, #4
  str r4, [r5]
  ldr r5, =0xE000ED94
  movs r4, #0
  str r4, [r5]
  ldr r5, =0xE000ED04
  ldr r4, =1 << 27 | 1 << 25
  str r4, [r5]
  ldr r5, =0xE000E280
  ldr r4, =3 << 30
  str r4, [r5]
  dsb
  movs r4, #0
  msr control, r4
  isb
  cpsie i
  ldr r5, =probe_sp
  ldr r5, [r5]
  mov sp, r5
  ldr r5, =end_time
  str r7, [r5]
  ldr r5, =end_r6
  str r6, [r5]
  pop {r4-r7}
  mov r8, r4
  mov r9, r5
  mov r10, r6
  mov r11, r7
  pop {r4-r7, pc}
  .ltorg

  // Uses r0 to r3 only, which the hardware has saved.
  .macro log_this
  ldr r3, =0xE000E018
  ldr r3, [r3]
  ldr r2, =log_next
  ldr r1, [r2]
  adds r1, #16
  str r1, [r2]
  subs r1, #16
  stm r1!, {r3, r6}
  mov r2, lr
  lsrs r0, r2, #3
  mrs r0, msp
  bcc 1f
  mrs r0, psp
  1:
  lsrs r3, r0, #24
  cmp r3, #0x20
  bhi 1f  // The stack is not memory, so there is no frame.
  ldr r0, [r0, #24]
  1:
  mrs r3, ipsr
  lsls r2, r2, #28
  lsrs r2, r2, #20
  orrs r3, r2
  stm r1!, {r0, r3}
  .endm

  .global log_exception
  .thumb_func
log_exception:
  log_this
  bx lr
  .ltorg

  // Also stops SLEEPONEXIT, or the probe would never end.
  .global log_systick
  .thumb_func
log_systick:
  log_this
  ldr r0, =0xE000ED00
  movs r1, #0
  str r1, [r0, #0x10]
  bx lr
  .ltorg

  // IRQ 30 raises IRQ 31 from its handler.
  .global nest
  .thumb_func
nest:
  log_this
  ldr r0, =0xE000E200
  ldr r1, =1 << 31
  str r1, [r0]
  count 8
  bx lr
  .ltorg

  // HardFault ends the probe, whatever state it was in.
  .global recover
  .thumb_func
recover:
  log_this
  ldr r7, =0xE000E018
  ldr r7, [r7]
  movs r0, #0
  msr control, r0
  ldr r1, =0xE000ED94  // The MPU may forbid what follows. It is off in this handler.
  str r0, [r1]
  dsb
  isb
  ldr r0, =probe_sp
  ldr r0, [r0]
  subs r0, #32
  ldr r1, =probe_stop
  str r1, [r0, #24]
  ldr r1, =1 << 24
  str r1, [r0, #28]
  msr msp, r0
  ldr r0, =0xFFFFFFF9
  bx r0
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
