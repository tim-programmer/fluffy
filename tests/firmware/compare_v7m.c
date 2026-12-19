// SPDX-License-Identifier: Apache-2.0
//
// Runs random Armv7E-M instruction sequences and prints hashes of everything they change.
// The same image runs on QEMU's mps2-an386 (a Cortex-M4) and on Fluffy's generic board with
// a Cortex-M4, and both must print the same. See tests/qemu/capture.sh.
//
// For TEST_M7, the reference is QEMU's mps2-an500 with FPv5-SP instructions.
// TEST_M7_DP adds double precision and conversions between the two formats.
// Every sequence ends in SVC or in a fault, which may be escalated to HardFault. The handler
// records the registers, the exception frame and the fault status, so faults are compared
// as thoroughly as anything else. Nothing here depends on timing, which QEMU does not model.
//
// Built for hard floating point, the sequences use the FPU too. Each starts with random
// floating-point registers, FPSCR, CPACR, FPCCR and CONTROL.FPCA, so exception frames with
// floating-point state, saved at once or late, are compared as well.
//
// Built with -DHW_RESULTS, as hw/nrf52 does for a real Cortex-M4F, it prints nothing, and
// leaves what it would have printed in `results` instead. DATA_BASE moves the buffers.
//
// Built for the Cortex-M33, the same image runs on QEMU's mps2-an505 and on Fluffy's board
// for it, and on an MCXN947 (hw/mcxn947) and Fluffy's board for that. With REAL_HW, for real
// hardware, MSPLIM is sometimes set just below the sequence's stack.
#include <stdint.h>
#ifndef HW_RESULTS
#include <stdio.h>
#endif

#include "common/random_v7m.h"

#ifndef CHUNKS
#define CHUNKS 16
#endif
#define TESTS_PER_CHUNK 256
#define DATA_WORDS 2048
#define STACK_WORDS 1024
#define END_WORDS (8 + 8 + 6)

#define REG(address) (*(volatile uint32_t*)(address))

// Used by the assembly below: r0-r12, sp, lr and the APSR.
uint32_t start_state[16];
// r4-r11, the exception frame, MSP, IPSR, CFSR, HFSR, MMFAR and BFAR.
uint32_t end_state[END_WORDS];
uint32_t saved_sp;
uint32_t start_limit;  // MSPLIM, on Armv8-M.
#ifdef __ARM_FP
// S0-S31, FPSCR, CPACR and CONTROL.
uint32_t start_fp[35];
// FPCCR, FPCAR and EXC_RETURN as the handler starts, then S0-S31 and FPSCR.
#define END_FP_WORDS 36
uint32_t end_fp[END_FP_WORDS];
#endif

// At fixed addresses, which appear in the hashes, so that any toolchain gives the same.
#ifndef BUFFERS
#define BUFFERS 0x20200000
#endif
#define data ((uint32_t*)BUFFERS)
#define stack ((uint32_t*)(BUFFERS + 0x2000))
#define code ((uint16_t*)(BUFFERS + 0x3000))

#ifdef HW_RESULTS
// The seed, the number of faults, each chunk's hash and, with DETAIL, the hash after each
// test of that chunk.
// With SHOW_TEST too, that test's state in `detail`: see record_detail.
__attribute__((section(".results"))) volatile struct {
  uint32_t seed, faults, chunks[CHUNKS], tests[TESTS_PER_CHUNK];
  uint32_t detail[160];
} results;
#define printf(...) ((void)0)
#endif

__asm(
    ".syntax unified\n"
    ".thumb\n"
    ".text\n"
    ".balign 4\n"
    ".global launch\n"
    ".thumb_func\n"
    "launch:\n"  // void launch(void)
    "  push {r4-r11, lr}\n"
    "  ldr r0, =saved_sp\n"
    "  str sp, [r0]\n"
    "  clrex\n"
    "  movs r1, #0\n"
    "  msr basepri, r1\n"
    "  cpsie i\n"
#ifdef __ARM_FP
    "  ldr r0, =start_fp\n"
    "  vldmia r0, {s0-s31}\n"
    "  ldr r1, [r0, #128]\n  vmsr fpscr, r1\n"
    "  ldr r1, [r0, #136]\n  msr control, r1\n  isb\n"
    "  ldr r1, [r0, #132]\n  ldr r2, =0xE000ED88\n  str r1, [r2]\n  dsb\n  isb\n"
#endif
    "  ldr r0, =start_state\n"
    "  ldr r1, [r0, #60]\n  msr apsr_nzcvqg, r1\n"
    "  ldr r1, [r0, #56]\n  mov lr, r1\n"
#ifdef __ARM_ARCH_8M_MAIN__
    "  ldr r1, =start_limit\n  ldr r1, [r1]\n  msr msplim, r1\n"
#endif
    "  ldr r1, [r0, #52]\n  mov sp, r1\n"
    "  ldmia r0, {r0-r12}\n"  // The base is also loaded, so it is not written back.
    "  pop {pc}\n"            // The address of the sequence is on its own stack.
    ".global capture\n"
    ".thumb_func\n"
    "capture:\n"
#ifdef __ARM_ARCH_8M_MAIN__
    // No stack limit for what follows. A stack overflow on exception entry leaves that
    // exception pending, to be taken after this returns: so nothing stays pending.
    "  movs r1, #0\n  msr msplim, r1\n"
    "  ldr r3, =0xE000ED24\n  ldr r1, [r3]\n  bic r1, r1, #0xF000\n  str r1, [r3]\n"
#endif
    "  ldr r0, =end_state\n"
    "  stmia r0!, {r4-r11}\n"
    "  mrs r1, msp\n"
    "  ldmia r1, {r4-r11}\n"
    "  stmia r0!, {r4-r11}\n"
    "  mrs r2, ipsr\n"
    "  ldr r3, =0xE000ED28\n"
    "  ldr r4, [r3]\n  ldr r5, [r3, #4]\n  ldr r6, [r3, #12]\n  ldr r7, [r3, #16]\n"
    "  stmia r0!, {r1, r2, r4-r7}\n"
    "  str r4, [r3]\n  str r5, [r3, #4]\n"  // Clear the fault status.
    "  movs r1, #0\n  msr basepri, r1\n  cpsie i\n"
#ifdef __ARM_FP
    // Floating-point state: the first instruction here saves it, if that was left till later.
    "  ldr r3, =0xE000EF34\n  ldr r4, [r3]\n  ldr r5, [r3, #4]\n"
    "  ldr r3, =0xE000ED88\n  mov r6, #0x00F00000\n  str r6, [r3]\n  dsb\n  isb\n"
    "  ldr r0, =end_fp\n  mov r6, lr\n  stmia r0!, {r4-r6}\n  vstmia r0!, {s0-s31}\n"
    "  vmrs r1, fpscr\n  str r1, [r0]\n"
#endif
    // Return to launch's caller through a frame of our own.
    "  ldr r0, =saved_sp\n"
    "  ldr r0, [r0]\n"
    "  subs r0, #32\n"
    "  ldr r1, =1f\n  str r1, [r0, #24]\n"
    "  mov r1, #0x01000000\n  str r1, [r0, #28]\n"
    "  msr msp, r0\n"
    "  ldr lr, =0xFFFFFFF9\n"
    "  bx lr\n"
    "  .balign 4\n"
    "1:\n"
    "  pop {r4-r11, pc}\n"
    "  .ltorg\n");
void launch(void);
void capture(void);

__attribute__((aligned(256))) static void (*vectors[64])(void);

static uint32_t hash;
static void mix(uint32_t word) {
  hash = (hash ^ word) * 16777619u;
  hash ^= hash >> 15;
}

#ifdef DETAIL
// With -DDETAIL=<chunk>, every test of that chunk, to track down a difference.
static void show(uint32_t test) {
  printf("test %lu code", (unsigned long)test);
  for (uint32_t i = 0; i < CODE_HALFWORDS; ++i) printf(" %04x", code[i]);
  printf("\n start");
  for (uint32_t i = 0; i < 16; ++i) printf(" %08lx", (unsigned long)start_state[i]);
  printf("\n end");
  for (uint32_t i = 0; i < END_WORDS; ++i) printf(" %08lx", (unsigned long)end_state[i]);
#ifdef __ARM_FP
  printf("\n fp start");
  for (uint32_t i = 0; i < 35; ++i) printf(" %08lx", (unsigned long)start_fp[i]);
  printf("\n fp end");
  for (uint32_t i = 0; i < END_FP_WORDS; ++i) printf(" %08lx", (unsigned long)end_fp[i]);
#endif
  uint32_t d = 0, s = 0;
  for (uint32_t i = 0; i < DATA_WORDS; ++i) d = d * 31 + data[i];
  for (uint32_t i = 0; i < STACK_WORDS; ++i) s = s * 31 + stack[i];
  printf("\n memory %08lx %08lx\n", (unsigned long)d, (unsigned long)s);
}
#endif

static uint32_t faults;

static void run_one(void) {
#ifdef __ARM_FP
  // CPACR, CONTROL.FPCA and FPCCR: chosen first, since the sequence depends on FPCA.
  start_fp[33] = pick(16) == 0 ? 0 : pick(16) == 0 ? 0x00500000 : 0x00F00000;
  start_fp[34] = start_fp[33] != 0 ? pick(2) << 2 : 0;
  conditional_fp = start_fp[34] != 0;
#ifdef __ARM_ARCH_8M_MAIN__
  // In Secure state, a new context also starts if CONTROL.SFPA is clear. With SFPA set and
  // FPCA clear, an MCXN947 sets FPCA at the first floating-point instruction, and QEMU does
  // not: so for QEMU, SFPA only with FPCA.
#ifdef REAL_HW
  if (start_fp[33] != 0) start_fp[34] |= pick(2) << 3;
#else
  if (start_fp[34] != 0) start_fp[34] |= pick(2) << 3;
#endif
  conditional_fp = start_fp[34] == 0xC;
#endif
  uint32_t fpccr = (pick(4) != 0 ? 1u << 31 : 0) | (pick(4) != 0 ? 1u << 30 : 0);
#if !defined(REAL_HW) && !defined(__ARM_ARCH_8M_MAIN__)
  // A real Cortex-M4 saves state late only with ASPEN as well as LSPEN. QEMU needs LSPEN
  // alone, as a Cortex-M33 does, so for QEMU's Cortex-M4 LSPEN goes with ASPEN.
  if ((fpccr & 1u << 31) == 0) fpccr = 0;
#endif
#endif
  generate(code);
  for (uint32_t i = 0; i < DATA_WORDS; ++i) data[i] = random32();
  for (uint32_t i = 0; i < STACK_WORDS; ++i) stack[i] = random32();
  for (uint32_t i = 0; i < 13; ++i) start_state[i] = value();
  start_state[OFFSET] = pick(4) ? pick(32) * 4 : pick(128);
  start_state[DATA_BASE] = (uint32_t)(data + DATA_WORDS / 2) + (pick(16) == 0 ? 1 + pick(3) : 0);
  uint32_t* sp = stack + STACK_WORDS / 2 + pick(2);
  *sp = (uint32_t)code | 1;
  start_state[13] = (uint32_t)sp;
#if defined(__ARM_ARCH_8M_MAIN__) && defined(REAL_HW)
  // QEMU stacks none of a frame that would go below the limit, where an MCXN947 stacks the
  // words above it. So only for real hardware.
  start_limit = pick(4) == 0 ? (uint32_t)sp - 8 * pick(16) : 0;
#endif
  start_state[14] = value();
  start_state[15] = random32() & 0xF80F0000u;  // NZCVQ and GE.
#ifdef __ARM_FP
  for (uint32_t i = 0; i < 32; ++i) start_fp[i] = fp_value();
  start_fp[32] = fp_status();
  // Sometimes no FPU, or one for privileged code only, which this is. FPCA is set only with
  // an FPU. ASPEN and LSPEN are usually set.
  REG(0xE000EF34) = fpccr;
#endif
  // The trap for unaligned access, and which faults have handlers. Not the trap for division
  // by zero: when it is taken, QEMU 11.1 can lose earlier writes to the destination register.
  REG(0xE000ED14) = 0x200 | (pick(4) == 0 ? 1u << 3 : 0);
  REG(0xE000ED24) = pick(2) << 16 | pick(2) << 17 | pick(2) << 18;
  __asm volatile("dsb; isb" ::: "memory");
  launch();
  if (end_state[17] != 11) ++faults;
  // The fault address registers count only when valid.
  if ((end_state[18] & 0x80) == 0) end_state[20] = 0;
  if ((end_state[18] & 0x8000) == 0) end_state[21] = 0;
  for (uint32_t i = 0; i < END_WORDS; ++i) mix(end_state[i]);
#ifdef __ARM_FP
  end_fp[0] &= ~0x400u;  // QEMU sets FPCCR bit 10, Armv8-M's UFRDY, which Armv7-M lacks.
  // Once saved by exception entry, S0-S15 and FPSCR are UNKNOWN. QEMU clears them. An
  // MCXN947 clears them after a late save too, but QEMU does not.
#if defined(__ARM_ARCH_8M_MAIN__) && !defined(REAL_HW)
  if ((end_fp[2] & 0x10) == 0) {
#else
  if ((end_fp[2] & 0x10) == 0 && (end_fp[0] & 1u << 30) == 0) {
#endif
    for (uint32_t i = 3; i < 3 + 16; ++i) end_fp[i] = 0;
    end_fp[35] = 0;
  }
  for (uint32_t i = 0; i < END_FP_WORDS; ++i) mix(end_fp[i]);
#endif
  for (uint32_t i = 0; i < DATA_WORDS; ++i) mix(data[i]);
  for (uint32_t i = 0; i < STACK_WORDS; ++i) mix(stack[i]);
}

#if defined(HW_RESULTS) && defined(SHOW_TEST)
// The code, the state at the start and end, and hashes of the data and the stack.
static void record_detail(void) {
  volatile uint32_t* out = results.detail;
  for (uint32_t i = 0; i < CODE_HALFWORDS; i += 2) *out++ = code[i] | (uint32_t)code[i + 1] << 16;
  for (uint32_t i = 0; i < 16; ++i) *out++ = start_state[i];
  for (uint32_t i = 0; i < END_WORDS; ++i) *out++ = end_state[i];
#ifdef __ARM_FP
  for (uint32_t i = 0; i < 35; ++i) *out++ = start_fp[i];
  for (uint32_t i = 0; i < END_FP_WORDS; ++i) *out++ = end_fp[i];
#endif
  uint32_t d = 0, s = 0;
  for (uint32_t i = 0; i < DATA_WORDS; ++i) d = d * 31 + data[i];
  for (uint32_t i = 0; i < STACK_WORDS; ++i) s = s * 31 + stack[i];
  *out++ = d;
  *out++ = s;
}
#endif

int main(void) {
  vectors[3] = vectors[4] = vectors[5] = vectors[6] = vectors[11] = capture;
  REG(0xE000ED08) = (uint32_t)vectors;
  for (uint32_t i = 0; i < 1024; ++i) code[i] = (uint16_t)(0xDF00 | (i & 0xFF));
  printf("seed %u\n", SEED);
  for (uint32_t chunk = 0; chunk < CHUNKS; ++chunk) {
    hash = 2166136261u;
    for (uint32_t i = 0; i < TESTS_PER_CHUNK; ++i) {
      run_one();
#ifdef DETAIL
      if (chunk == DETAIL) show(i);
#ifdef HW_RESULTS
      if (chunk == DETAIL) results.tests[i] = hash;
#ifdef SHOW_TEST
      if (chunk == DETAIL && i == SHOW_TEST) record_detail();
#endif
#endif
#endif
    }
#ifdef DETAIL
    if (chunk == DETAIL) printf("\n");
#endif
    printf("chunk %lu %08lx\n", (unsigned long)chunk, (unsigned long)hash);
#ifdef HW_RESULTS
    results.chunks[chunk] = hash;
#endif
  }
  printf("faults %lu\n", (unsigned long)faults);
#ifdef HW_RESULTS
  results.seed = SEED;
  results.faults = faults;
#endif
  REG(0xE000ED14) = 0x200;
  REG(0xE000ED24) = 0;
  return 0;
}
