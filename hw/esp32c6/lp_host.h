// SPDX-License-Identifier: Apache-2.0
// What the HP CPU's halves of the LP core probes share: the signature, a clock, the LP core's image
// and starting a stage of it.
#pragma once
#include "lp.h"

extern uint32_t signature[];
extern volatile uint32_t trap_record[4], trap_count, trap_resume;
extern const uint32_t lp_image[], lp_image_end[];
__asm__(
    ".section .rodata\n.balign 4\n.globl lp_image, lp_image_end\n"
    "lp_image: .incbin \"lp_core.bin\"\n.balign 4\nlp_image_end:\n.previous");

static void put(uint32_t tag, uint32_t value) {
  const uint32_t n = signature[0];
  if (n == 1023) return;  // Full.
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
}

// The system timer's counter 0, at 16 MHz.
static uint32_t now(void) {
  REG(0x6000A004) = 1u << 30;
  while ((REG(0x6000A004) & 1u << 29) == 0) {
  }
  return REG(0x6000A044);
}
static void wait_us(uint32_t us) {
  const uint32_t start = now();
  while (now() - start < 16 * us) {
  }
}

// Whether the LP core finds LP SRAM in the HP CPU's fast mode (1), runs in REE2 mode (2), as both
// are at reset, and has the APMs' filters off (4).
#define LPBUS REG(0x600B1048)
static void allow(uint32_t how) {
  LPBUS = (LPBUS & ~(1u << 31)) | (how & 1) << 31 | 1u << 30;
  REG(0x600B3400) = (how & 2) != 0 ? 3 : 0;
  REG(0x600998C4) = (how & 4) != 0 ? 0 : 1;
  REG(0x600B38C4) = (how & 4) != 0 ? 0 : 3;
}

static void load(void) {
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(100);
  for (uint32_t i = 0; i < 0x1000; ++i) REG(0x50000000 + 4 * i) = 0;
  for (uint32_t i = 0; i < (uint32_t)(lp_image_end - lp_image); ++i) {
    REG(0x50000000 + 4 * i) = lp_image[i];
  }
}

static void start_stage(uint32_t stage) {
  MAIL->stage = stage;
  MAIL->done = MAIL->step = MAIL->count = MAIL->stop = 0;
  LP_CPU_PWR0 = LP_CPU_PWR0 | 3u << 29;  // Stall and reset it when it sleeps.
  LP_CPU_PWR1 = 1;                       // The HP CPU wakes it.
  HP_LP_COMM = 1u << 31;
}

// The PMU and the APMs keep these over a reset of the CPU: put them back.
static void put_back(void) {
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(100);
  LP_CPU_PWR1 = 0;
  allow(3);
  LP_CPU_PWR0 = LP_CPU_PWR0 & ~(3u << 29);
  PMU(0x178) = 0xFFFFFFFF;
  PMU(0x168) = 0xFFFFFFFF;
}
