// SPDX-License-Identifier: Apache-2.0
// The stages of the wake probe.
#pragma once
enum { kInterrupts, kWfi, kToHp, kSleep, kTimerWake, kCount, kReserve, kReserveFar, kDisturb };

// Adds 1 to a word `tries` times with LR.W, `gap` compressed NOPs, ADDI and SC.W, made in `code`.
// Returns how many SC.Ws failed. A failed one is not tried again.
#define GAPS 14
static const uint8_t gaps[GAPS] = {0, 2, 4, 8, 16, 24, 28, 29, 30, 31, 32, 33, 34, 40};
static uint32_t far_adds(uint16_t* code, volatile uint32_t* word, uint32_t gap, uint32_t tries) {
  volatile uint16_t* at = code;
  *at++ = 0x262F, *at++ = 0x1005;  // lr.w a2, (a0)
  for (uint32_t i = 0; i < gap; ++i) *at++ = 0x0001;
  *at++ = 0x0605;                  // c.addi a2, 1
  *at++ = 0x252F, *at++ = 0x18C5;  // sc.w a0, a2, (a0)
  *at++ = 0x8082;                  // ret
  __asm__ volatile(".word 0x0000100F" ::: "memory");
  uint32_t failures = 0;
  while (tries-- != 0) {
    failures += ((uint32_t (*)(volatile uint32_t*))(uintptr_t)code)(word);
  }
  return failures;
}
