// SPDX-License-Identifier: Apache-2.0
//
// Timing probes for the Cortex-M4F. Each reads the DWT cycle counter before and after its
// body, and returns the difference. A probe starts with:
//   r0 the cycle counter's address   r4 data, whose first word is its own address
//   r5 0   r6 1   r7 3
// and may use r1 to r10, r12, LR and the FPU. An empty body gives the overhead.
  .syntax unified
  .cpu cortex-m4
  .fpu fpv4-sp-d16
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
  mov r11, lr  // Kept for the return, as some probes use LR.
  .endm
  .macro start
  ldr r1, [r0]
  .endm
  .macro done
  ldr r2, [r0]
  subs r0, r2, r1
  bx r11
  .ltorg
  .endm
  .macro simple name:req, count:req, body:vararg
  probe \name
  start
  .rept \count
  \body
  .endr
  done
  .endm

  probe empty
  start
  done
  simple nop_16, 8, nop
  simple nopw_8, 8, nop.w
  simple adds_8, 8, adds r3, r3, r6
  simple add_dep_8, 8, add r3, r3, r6
  simple mov_imm32_4, 4, movw r3, #0x1234
  simple mul_8, 8, muls r3, r3, r6
  simple mla_8, 8, mla r3, r3, r6, r7
  simple umull_8, 8, umull r8, r9, r3, r7
  simple umlal_8, 8, umlal r8, r9, r3, r7
  simple smmla_8, 8, smmla r8, r3, r7, r8
  simple clz_8, 8, clz r3, r7
  simple ssat_8, 8, ssat r3, #8, r7
  simple qadd_8, 8, qadd r3, r3, r7
  simple sadd16_8, 8, sadd16 r3, r3, r7
  simple uxtb_8, 8, uxtb r3, r7
  simple add_shift_8, 8, add.w r3, r3, r7, lsl #3
  simple bfi_8, 8, bfi r3, r7, #4, #8

  // Division: 2 to 12 cycles, depending on the operands.
  .macro divide name:req, n:req, d:req, op=udiv
  probe \name
  ldr r8, =\n
  ldr r9, =\d
  start
  \op r3, r8, r9
  \op r3, r8, r9
  done
  .endm
  divide udiv_1_1, 1, 1
  divide udiv_255_1, 255, 1
  divide udiv_ffff_1, 0xFFFF, 1
  divide udiv_max_1, 0xFFFFFFFF, 1
  divide udiv_max_ffff, 0xFFFFFFFF, 0xFFFF
  divide udiv_max_max, 0xFFFFFFFF, 0xFFFFFFFF
  divide udiv_1_0, 1, 0
  divide udiv_0_1, 0, 1
  divide udiv_1000_7, 1000, 7
  divide udiv_100000_3, 100000, 3
  divide sdiv_m1_1, 0xFFFFFFFF, 1, sdiv
  divide sdiv_min_1, 0x80000000, 1, sdiv
  divide sdiv_min_m1, 0x80000000, 0xFFFFFFFF, sdiv
  divide sdiv_m100000_7, -100000, 7, sdiv

  // Loads and stores.
  simple ldr_4, 4, ldr r3, [r4]
  simple ldr_imm_4, 4, ldr r3, [r4, #8]
  simple ldr_reg_4, 4, ldr r3, [r4, r5]
  simple ldrw_4, 4, ldr.w r3, [r4, #12]
  simple ldrb_4, 4, ldrb r3, [r4, #1]
  simple str_4, 4, str r3, [r4, #16]
  simple strw_4, 4, str.w r3, [r4, #16]
  simple strb_4, 4, strb r3, [r4, #17]
  simple ldrd_4, 4, ldrd r8, r9, [r4, #8]
  simple strd_4, 4, strd r8, r9, [r4, #16]
  .macro body_ldr_then_use_4
  ldr r3, [r4, #8]
  adds r3, r3, #1
  .endm
  simple ldr_then_use_4, 4, body_ldr_then_use_4
  .macro body_ldr_then_addr_4
  ldr r3, [r4]
  ldr r8, [r3, #4]
  .endm
  simple ldr_then_addr_4, 4, body_ldr_then_addr_4
  .macro body_ldr_str_4
  ldr r3, [r4, #8]
  str r3, [r4, #16]
  .endm
  simple ldr_str_4, 4, body_ldr_str_4
  .macro body_str_ldr_4
  str r3, [r4, #16]
  ldr r8, [r4, #8]
  .endm
  simple str_ldr_4, 4, body_str_ldr_4
  simple ldm_2, 2, ldm r4, {r8, r9}
  simple ldm_4, 2, ldm r4, {r2, r3, r8, r9}
  simple ldm_8, 1, ldm r4, {r2, r3, r5, r6, r7, r8, r9, r10}
  simple stm_4, 2, stm r4, {r2, r3, r8, r9}
  .macro body_push_pop_4
  push {r2, r3, r8, r9}
  pop {r2, r3, r8, r9}
  .endm
  simple push_pop_4, 2, body_push_pop_4
  .macro body_push_pop_1
  push {r3}
  pop {r3}
  .endm
  simple push_pop_1, 4, body_push_pop_1

  // Branches.
  .macro body_b_4
  b 1f
  1:
  .endm
  simple b_4, 4, body_b_4
  .macro body_bw_4
  b.w 1f
  1:
  .endm
  simple bw_4, 4, body_bw_4
  .macro body_beq_taken_4
  cmp r5, r5
  beq 1f
  1:
  .endm
  simple beq_taken_4, 4, body_beq_taken_4
  .macro body_bne_not_4
  cmp r5, r5
  bne 1f
  1:
  .endm
  simple bne_not_4, 4, body_bne_not_4
  .macro body_cbz_taken_4
  cbz r5, 1f
  nop
  1:
  .endm
  simple cbz_taken_4, 4, body_cbz_taken_4
  .macro body_cbz_not_4
  cbz r6, 1f
  nop
  1:
  .endm
  simple cbz_not_4, 4, body_cbz_not_4
  .macro body_bl_4
  bl 1f
  1:
  .endm
  simple bl_4, 4, body_bl_4
  .macro body_bx_4
  adr r3, 1f + 1
  bx r3
  .balign 4
  1:
  .endm
  simple bx_4, 4, body_bx_4
  .macro body_mov_pc_4
  adr r3, 1f
  mov pc, r3
  .balign 4
  1:
  .endm
  simple mov_pc_4, 4, body_mov_pc_4
  .macro body_ldr_pc_4
  adr r3, 2f + 1
  str r3, [r4, #16]
  ldr pc, [r4, #16]
  .balign 4
  2:
  .endm
  simple ldr_pc_4, 4, body_ldr_pc_4
  .macro body_it_pass_4
  cmp r5, r5
  it eq
  addeq r3, r3, r6
  .endm
  simple it_pass_4, 4, body_it_pass_4
  .macro body_it_fail_4
  cmp r5, r5
  it ne
  addne r3, r3, r6
  .endm
  simple it_fail_4, 4, body_it_fail_4
  .macro body_itttt_8
  cmp r5, r5
  itttt eq
  addeq r3, r3, r6
  addeq r3, r3, r6
  addeq r3, r3, r6
  addeq r3, r3, r6
  .endm
  simple itttt_8, 2, body_itttt_8
  .macro body_tbb_4
  tbb [pc, r5]
  .byte 1, 0
  nop
  .endm
  simple tbb_4, 4, body_tbb_4

  // Special registers and barriers.
  simple mrs_4, 4, mrs r3, apsr
  simple msr_4, 4, msr apsr_nzcvq, r5
  simple msr_basepri_4, 4, msr basepri, r5
  simple isb_4, 4, isb
  simple dsb_4, 4, dsb
  simple dmb_4, 4, dmb

  // The FPU.
  simple vadd_8, 8, vadd.f32 s0, s1, s2
  simple vadd_dep_8, 8, vadd.f32 s0, s0, s2
  simple vmul_8, 8, vmul.f32 s0, s1, s2
  simple vmla_8, 8, vmla.f32 s0, s1, s2
  .macro body_vmla_indep_8
  vmla.f32 s0, s1, s2
  vmla.f32 s3, s4, s5
  .endm
  simple vmla_indep_8, 4, body_vmla_indep_8
  simple vfma_8, 8, vfma.f32 s0, s1, s2
  simple vdiv_4, 4, vdiv.f32 s0, s1, s2
  .macro body_vdiv_indep_4
  vdiv.f32 s0, s1, s2
  vadd.f32 s3, s4, s5
  vadd.f32 s6, s7, s8
  .endm
  simple vdiv_indep_4, 2, body_vdiv_indep_4
  simple vsqrt_4, 4, vsqrt.f32 s0, s1
  simple vabs_8, 8, vabs.f32 s0, s1
  simple vneg_8, 8, vneg.f32 s0, s1
  simple vmov_reg_8, 8, vmov.f32 s0, s1
  simple vmov_imm_8, 8, vmov.f32 s0, #1.0
  simple vcmp_8, 8, vcmp.f32 s0, s1
  .macro body_vcmp_vmrs_4
  vcmp.f32 s0, s1
  vmrs APSR_nzcv, fpscr
  .endm
  simple vcmp_vmrs_4, 4, body_vcmp_vmrs_4
  simple vcvt_8, 8, vcvt.s32.f32 s0, s1
  simple vcvt_fixed_8, 8, vcvt.f32.s32 s0, s0, #4
  simple vmov_to_core_8, 8, vmov r3, s1
  simple vmov_from_core_8, 8, vmov s1, r3
  .macro body_vmov_from_core_use_4
  vmov s1, r3
  vadd.f32 s0, s1, s2
  .endm
  simple vmov_from_core_use_4, 4, body_vmov_from_core_use_4
  .macro body_vmov_to_core_use_4
  vadd.f32 s0, s1, s2
  vmov r3, s0
  .endm
  simple vmov_to_core_use_4, 4, body_vmov_to_core_use_4
  simple vmov_pair_4, 4, vmov r2, r3, s4, s5
  simple vmov_double_4, 4, vmov d2, r2, r3
  simple vmrs_4, 4, vmrs r3, fpscr
  simple vmsr_4, 4, vmsr fpscr, r5
  simple vldr_4, 4, vldr s0, [r4, #8]
  simple vldr_d_4, 4, vldr d1, [r4, #8]
  .macro body_vldr_use_4
  vldr s0, [r4, #8]
  vadd.f32 s1, s0, s2
  .endm
  simple vldr_use_4, 4, body_vldr_use_4
  simple vstr_4, 4, vstr s0, [r4, #16]
  simple vstr_d_4, 4, vstr d1, [r4, #16]
  simple vldm_4, 2, vldm r4, {s0-s3}
  simple vldm_8, 1, vldm r4, {s0-s7}
  simple vstm_4, 2, vstm r4, {s0-s3}
  .macro body_vpush_vpop_4
  vpush {s16-s19}
  vpop {s16-s19}
  .endm
  simple vpush_vpop_4, 2, body_vpush_vpop_4

  // Cases that settle the rules the probes above suggest.
  divide udiv_1_2, 1, 2
  divide udiv_5_7, 5, 7
  divide udiv_7_ffff, 7, 0xFFFF
  divide udiv_8_1, 8, 1
  divide udiv_10_1, 0x10, 1
  divide udiv_100_1, 0x100, 1
  divide udiv_7_1, 7, 1
  divide udiv_f_1, 0xF, 1
  divide udiv_1f_1, 0x1F, 1
  divide udiv_3_1, 3, 1
  divide udiv_2_1, 2, 1
  divide udiv_max_3, 0xFFFFFFFF, 3
  divide udiv_max_7fff, 0xFFFFFFFF, 0x7FFF
  divide sdiv_m1_m1, 0xFFFFFFFF, 0xFFFFFFFF, sdiv
  divide sdiv_7_m2, 7, -2, sdiv
  .macro body_ldr_nop_4
  ldr r3, [r4, #8]
  nop
  .endm
  simple ldr_nop_4, 4, body_ldr_nop_4
  .macro body_ldr_add_4
  ldr r3, [r4, #8]
  add r8, r8, r6
  .endm
  simple ldr_add_4, 4, body_ldr_add_4
  .macro body_ldr_cmp_4
  ldr r3, [r4, #8]
  cmp r8, r6
  .endm
  simple ldr_cmp_4, 4, body_ldr_cmp_4
  .macro body_ldr_mov_4
  ldr r3, [r4, #8]
  mov r8, r6
  .endm
  simple ldr_mov_4, 4, body_ldr_mov_4
  .macro body_ldr_b_4
  ldr r3, [r4, #8]
  b 1f
  1:
  .endm
  simple ldr_b_4, 4, body_ldr_b_4
  .macro body_ldr_vadd_4
  ldr r3, [r4, #8]
  vadd.f32 s0, s1, s2
  .endm
  simple ldr_vadd_4, 4, body_ldr_vadd_4
  .macro body_ldr_vmov_4
  ldr r3, [r4, #8]
  vmov s0, r8
  .endm
  simple ldr_vmov_4, 4, body_ldr_vmov_4
  .macro body_ldr_msr_4
  ldr r3, [r4, #8]
  msr apsr_nzcvq, r5
  .endm
  simple ldr_msr_4, 4, body_ldr_msr_4
  .macro body_str_nop_4
  str r3, [r4, #16]
  nop
  .endm
  simple str_nop_4, 4, body_str_nop_4
  .macro body_str_add_4
  str r3, [r4, #16]
  add r8, r8, r6
  .endm
  simple str_add_4, 4, body_str_add_4
  simple ldr_ppb_4, 4, ldr r3, [r0]
  simple ldr_post_4, 4, ldr r3, [r4], #0
  simple ldr_pre_4, 4, ldr r3, [r4, #0]!
  simple ldr_base_4, 4, ldr r4, [r4]
  simple ldr_pc_lit_4, 4, ldr r3, =0x12345678
  .macro body_str_dep_4
  ldr r3, [r4]
  str r8, [r3, #16]
  .endm
  simple str_dep_4, 4, body_str_dep_4
  .macro body_it_after_w_4
  add.w r3, r3, r6
  it eq
  addeq r3, r3, r6
  .endm
  simple it_after_w_4, 4, body_it_after_w_4
  .macro body_it_after_ldr_4
  ldr r3, [r4, #8]
  it eq
  addeq r3, r3, r6
  .endm
  simple it_after_ldr_4, 4, body_it_after_ldr_4
  .macro body_it_pair_4
  it eq
  addeq r3, r3, r6
  it ne
  addne r3, r3, r6
  .endm
  simple it_pair_4, 4, body_it_pair_4
  .macro body_it_ldr_4
  cmp r5, r5
  it eq
  ldreq r3, [r4, #8]
  .endm
  simple it_ldr_4, 4, body_it_ldr_4
  .macro body_b_far_4
  b.w 1f
  nop.w
  nop.w
  1:
  .endm
  simple b_far_4, 4, body_b_far_4
  .macro body_b_unaligned_4
  b 1f
  nop
  1: add.w r3, r3, r6
  .endm
  simple b_unaligned_4, 4, body_b_unaligned_4
  .macro body_blx_4
  adr r3, 1f + 1
  blx r3
  .balign 4
  1:
  .endm
  simple blx_4, 4, body_blx_4
  .macro body_bx_unaligned_4
  adr r3, 1f + 1
  bx r3
  nop
  .balign 4
  nop
  1: add.w r3, r3, r6
  .endm
  simple bx_unaligned_4, 4, body_bx_unaligned_4
  .macro body_pop_pc_4
  adr r3, 1f + 1
  push {r3}
  pop {pc}
  .balign 4
  1:
  .endm
  simple pop_pc_4, 4, body_pop_pc_4
  .macro body_tbh_4
  tbh [pc, r5, lsl #1]
  .hword 2, 0
  nop
  .endm
  simple tbh_4, 4, body_tbh_4
  .macro body_tbb_add_4
  tbb [pc, r5]
  .byte 1, 0
  add r3, r3, r6
  .endm
  simple tbb_add_4, 4, body_tbb_add_4
  .macro body_isb_add_4
  isb
  add r3, r3, r6
  .endm
  simple isb_add_4, 4, body_isb_add_4
  simple mul_use_8, 8, mul r3, r3, r7
  simple mla_acc_8, 8, mla r3, r6, r7, r3
  simple smull_8, 8, smull r8, r9, r3, r7
  simple smlal_8, 8, smlal r8, r9, r3, r7
  simple vmul_dep_8, 8, vmul.f32 s0, s0, s2
  simple vsub_dep_8, 8, vsub.f32 s0, s0, s2
  .macro body_vadd_vmul_4
  vadd.f32 s0, s1, s2
  vmul.f32 s3, s0, s4
  .endm
  simple vadd_vmul_4, 4, body_vadd_vmul_4
  .macro body_vmla_vadd_4
  vmla.f32 s0, s1, s2
  vadd.f32 s3, s4, s5
  .endm
  simple vmla_vadd_4, 4, body_vmla_vadd_4
  .macro body_vmla_add_4
  vmla.f32 s0, s1, s2
  add r3, r3, r6
  .endm
  simple vmla_add_4, 4, body_vmla_add_4
  .macro body_vmla_use_4
  vmla.f32 s0, s1, s2
  vmov r3, s0
  .endm
  simple vmla_use_4, 4, body_vmla_use_4
  .macro body_vdiv_add_4
  vdiv.f32 s0, s1, s2
  add r3, r3, r6
  add r3, r3, r6
  .endm
  simple vdiv_add_4, 2, body_vdiv_add_4
  .macro body_vdiv_use_4
  vdiv.f32 s0, s1, s2
  vmov r3, s0
  .endm
  simple vdiv_use_4, 2, body_vdiv_use_4
  .macro body_vdiv_vmrs_4
  vdiv.f32 s0, s1, s2
  vmrs r3, fpscr
  .endm
  simple vdiv_vmrs_4, 2, body_vdiv_vmrs_4
  .macro body_vdiv_vldr_4
  vdiv.f32 s0, s1, s2
  vldr s3, [r4, #8]
  .endm
  simple vdiv_vldr_4, 2, body_vdiv_vldr_4
  .macro body_vdiv_vstr_4
  vdiv.f32 s0, s1, s2
  vstr s0, [r4, #16]
  .endm
  simple vdiv_vstr_4, 2, body_vdiv_vstr_4
  .macro body_vdiv_vstr_other_4
  vdiv.f32 s0, s1, s2
  vstr s3, [r4, #16]
  .endm
  simple vdiv_vstr_other_4, 2, body_vdiv_vstr_other_4
  .macro body_vdiv_vmov_4
  vdiv.f32 s0, s1, s2
  vmov s3, r3
  .endm
  simple vdiv_vmov_4, 2, body_vdiv_vmov_4
  .macro body_vldr_vmov_4
  vldr s0, [r4, #8]
  vmov r3, s0
  .endm
  simple vldr_vmov_4, 4, body_vldr_vmov_4
  .macro body_vcmp_dep_4
  vadd.f32 s0, s1, s2
  vcmp.f32 s0, s1
  .endm
  simple vcmp_dep_4, 4, body_vcmp_dep_4
  .macro body_vcmp_vmrs_use_4
  vcmp.f32 s0, s1
  vmrs APSR_nzcv, fpscr
  it eq
  addeq r3, r3, r6
  .endm
  simple vcmp_vmrs_use_4, 4, body_vcmp_vmrs_use_4
  simple vneg_dep_8, 8, vneg.f32 s0, s0
  simple vmov_dep_8, 8, vmov.f32 s0, s0
  simple vcvt_dep_8, 8, vcvt.s32.f32 s0, s0
  .macro body_vadd_vstr_4
  vadd.f32 s0, s1, s2
  vstr s0, [r4, #16]
  .endm
  simple vadd_vstr_4, 4, body_vadd_vstr_4
  .macro body_vadd_vpush_4
  vadd.f32 s16, s1, s2
  vpush {s16}
  vpop {s16}
  .endm
  simple vadd_vpush_4, 2, body_vadd_vpush_4

  // Checks of what the rules assume: branches that land on a 32-bit instruction at an odd
  // halfword, and overlaps between other kinds of instruction.
  .macro body_cbz_unaligned_4
  cbz r5, 1f
  nop
  nop
1:
  add.w r3, r3, r6
  nop
  .endm
  simple cbz_unaligned_4, 4, body_cbz_unaligned_4
  .macro body_bcond_unaligned_4
  cmp r5, r5
  beq 1f
  nop
1:
  add.w r3, r3, r6
  nop
  .endm
  simple bcond_unaligned_4, 4, body_bcond_unaligned_4
  .macro body_bl_unaligned_4
  bl 1f
  nop
1:
  add.w r3, r3, r6
  nop
  .endm
  simple bl_unaligned_4, 4, body_bl_unaligned_4
  .macro body_ldr_pc_unaligned_4
  adr r3, 1f + 1
  str r3, [r4, #16]
  ldr pc, [r4, #16]
  .balign 4
  nop
1:
  add.w r3, r3, r6
  .endm
  simple ldr_pc_unaligned_4, 4, body_ldr_pc_unaligned_4
  .macro body_pop_pc_unaligned_4
  adr r3, 1f + 1
  push {r3}
  pop {pc}
  .balign 4
  nop
1:
  add.w r3, r3, r6
  .endm
  simple pop_pc_unaligned_4, 4, body_pop_pc_unaligned_4
  .macro body_tbb_unaligned_4
  tbb [pc, r5]
  .byte 3, 0
  nop
  nop
1:
  add.w r3, r3, r6
  nop
  .endm
  simple tbb_unaligned_4, 4, body_tbb_unaligned_4
  .macro body_ldm_pc_4
  adr r9, 1f + 1
  push {r8, r9}
  pop.w {r8, pc}
  .balign 4
1:
  .endm
  simple ldm_pc_4, 4, body_ldm_pc_4
  simple vmla_mul_dep_8, 8, vmla.f32 s0, s0, s2
  .macro body_vadd_vmla_acc_4
  vadd.f32 s0, s1, s2
  vmla.f32 s0, s3, s4
  .endm
  simple vadd_vmla_acc_4, 4, body_vadd_vmla_acc_4
  .macro body_vmul_vmla_mul_4
  vmul.f32 s0, s1, s2
  vmla.f32 s3, s0, s4
  .endm
  simple vmul_vmla_mul_4, 4, body_vmul_vmla_mul_4
  simple ldrex_4, 4, ldrex r3, [r4]
  .macro body_strex_4
  ldrex r3, [r4]
  strex r8, r3, [r4]
  .endm
  simple strex_4, 4, body_strex_4
  .macro body_str_b_4
  str r3, [r4, #16]
  b 1f
1:
  .endm
  simple str_b_4, 4, body_str_b_4
  .macro body_str_mul_4
  str r3, [r4, #16]
  mul r8, r8, r6
  .endm
  simple str_mul_4, 4, body_str_mul_4
  .macro body_str_udiv_4
  str r3, [r4, #16]
  udiv r8, r7, r6
  .endm
  simple str_udiv_4, 4, body_str_udiv_4
  .macro body_nopw_it_4
  nop.w
  it eq
  addeq r3, r3, r6
  .endm
  simple nopw_it_4, 4, body_nopw_it_4
  .macro body_mul_it_4
  muls r3, r6
  it eq
  addeq r3, r3, r6
  .endm
  simple mul_it_4, 4, body_mul_it_4
  .macro body_it_it_4
  it eq
  nopeq
  it eq
  nopeq
  .endm
  simple it_it_4, 4, body_it_it_4
  .macro body_ldr_vldr_4
  ldr r3, [r4, #8]
  vldr s0, [r4, #8]
  .endm
  simple ldr_vldr_4, 4, body_ldr_vldr_4
  .macro body_vldr_ldr_4
  vldr s0, [r4, #8]
  ldr r3, [r4, #8]
  .endm
  simple vldr_ldr_4, 4, body_vldr_ldr_4
  .macro body_str_vstr_4
  str r3, [r4, #16]
  vstr s0, [r4, #20]
  .endm
  simple str_vstr_4, 4, body_str_vstr_4
  .macro body_ldrd_ldr_4
  ldrd r8, r9, [r4, #8]
  ldr r3, [r4, #8]
  .endm
  simple ldrd_ldr_4, 4, body_ldrd_ldr_4
  .macro body_ldr_ldrd_4
  ldr r3, [r4, #8]
  ldrd r8, r9, [r4, #8]
  .endm
  simple ldr_ldrd_4, 4, body_ldr_ldrd_4
  .macro body_ldr_ldm_4
  ldr r3, [r4, #8]
  ldm r4, {r8, r9}
  .endm
  simple ldr_ldm_4, 4, body_ldr_ldm_4
  .macro body_stm_ldr_4
  stm r4, {r8, r9}
  ldr r3, [r4, #8]
  .endm
  simple stm_ldr_4, 4, body_stm_ldr_4
  simple ldr_unaligned_4, 4, ldr r3, [r4, #9]
  simple str_unaligned_4, 4, str r3, [r4, #17]
  simple ldrh_unaligned_4, 4, ldrh r3, [r4, #9]
  simple ldr_sp_4, 4, ldr r3, [sp]
  .macro body_ldr_ldr_sp_4
  ldr r3, [r4, #8]
  ldr r8, [sp]
  .endm
  simple ldr_ldr_sp_4, 4, body_ldr_ldr_sp_4
  .macro body_ldr_cbz_4
  ldr r3, [r4, #8]
  cbz r6, 1f
1:
  .endm
  simple ldr_cbz_4, 4, body_ldr_cbz_4
  .macro body_ldr_it_nop_4
  ldr r3, [r4, #8]
  it eq
  nopeq
  .endm
  simple ldr_it_nop_4, 4, body_ldr_it_nop_4
  .macro body_vmrs_dep_4
  vadd.f32 s0, s1, s2
  vmrs r3, fpscr
  .endm
  simple vmrs_dep_4, 4, body_vmrs_dep_4
  .macro body_vcvt_vmov_4
  vcvt.s32.f32 s0, s1
  vmov r3, s0
  .endm
  simple vcvt_vmov_4, 4, body_vcvt_vmov_4
  .macro body_vsqrt_vadd_4
  vsqrt.f32 s0, s1
  vadd.f32 s3, s0, s2
  .endm
  simple vsqrt_vadd_4, 2, body_vsqrt_vadd_4
  .macro body_vdiv_vmla_4
  vdiv.f32 s0, s1, s2
  vmla.f32 s3, s4, s5
  .endm
  simple vdiv_vmla_4, 2, body_vdiv_vmla_4

  // Which 16-bit instructions an IT folds into.
  .macro body_adds_it_4
  adds r3, r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple adds_it_4, 4, body_adds_it_4
  .macro body_movs_it_4
  movs r3, #1
  it eq
  addeq r8, r8, r6
  .endm
  simple movs_it_4, 4, body_movs_it_4
  .macro body_mov_hi_it_4
  mov r3, r8
  it eq
  addeq r8, r8, r6
  .endm
  simple mov_hi_it_4, 4, body_mov_hi_it_4
  .macro body_mov_lo_it_4
  mov r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple mov_lo_it_4, 4, body_mov_lo_it_4
  .macro body_tst_it_4
  tst r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple tst_it_4, 4, body_tst_it_4
  .macro body_cmn_it_4
  cmn r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple cmn_it_4, 4, body_cmn_it_4
  .macro body_cmp_imm_it_4
  cmp r3, #0
  it eq
  addeq r8, r8, r6
  .endm
  simple cmp_imm_it_4, 4, body_cmp_imm_it_4
  .macro body_lsls_it_4
  lsls r3, r3, #1
  it eq
  addeq r8, r8, r6
  .endm
  simple lsls_it_4, 4, body_lsls_it_4
  .macro body_nop_it_4
  nop
  it eq
  addeq r8, r8, r6
  .endm
  simple nop_it_4, 4, body_nop_it_4
  .macro body_uxtb_it_4
  uxtb r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple uxtb_it_4, 4, body_uxtb_it_4
  .macro body_add_hi_it_4
  add r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple add_hi_it_4, 4, body_add_hi_it_4
  .macro body_rev_it_4
  rev r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple rev_it_4, 4, body_rev_it_4
  .macro body_adr_it_4
  adr r3, .
  it eq
  addeq r8, r8, r6
  .endm
  simple adr_it_4, 4, body_adr_it_4
  .macro body_add_sp_it_4
  add r3, sp, #4
  it eq
  addeq r8, r8, r6
  .endm
  simple add_sp_it_4, 4, body_add_sp_it_4
  .macro body_eors_it_4
  eors r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple eors_it_4, 4, body_eors_it_4
  .macro body_mvns_it_4
  mvns r3, r6
  it eq
  addeq r8, r8, r6
  .endm
  simple mvns_it_4, 4, body_mvns_it_4
