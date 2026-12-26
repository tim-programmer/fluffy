// SPDX-License-Identifier: Apache-2.0
//
// Writes small functions and calls them, and leaves out one step of the caches' maintenance at a
// time before it does it as it should be done. On the STM32H723 each mistake runs old code. In
// Fluffy the new code runs, and each is reported. Called by probe.S, with the stack in DTCM.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CCR REG(0xE000ED14)
#define ICIALLU REG(0xE000EF50)
#define ICIMVAU REG(0xE000EF58)
#define DCISW REG(0xE000EF60)
#define DCCMVAU REG(0xE000EF64)
#define DCCIMVAC REG(0xE000EF70)
#define DCCISW REG(0xE000EF74)
#define DC (1u << 16)
#define IC (1u << 17)
#define AHB1ENR REG(0x580244D8)
#define LIFCR REG(0x40020008)
#define S0CR REG(0x40020010)
#define S0NDTR REG(0x40020014)
#define S0PAR REG(0x40020018)
#define S0M0AR REG(0x4002001C)
#define S0FCR REG(0x40020024)

// Which case runs, for whoever watches: twice its number, and one more if it is done right.
#define STEP REG(0x20000000)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")

enum { kLines = 32, kResults = 240 };
static volatile uint32_t* const code = (volatile uint32_t*)0x24010000;
static volatile uint32_t* const other = (volatile uint32_t*)0x24011000;

static void by_set_and_way(volatile uint32_t* operation) {
  BARRIER();
  for (uint32_t set = 0; set < 256; ++set) {
    for (uint32_t way = 0; way < 4; ++way) *operation = way << 30 | set << 5;
  }
  BARRIER();
}
static void to_range(volatile uint32_t* operation, const volatile void* start) {
  BARRIER();
  for (uint32_t n = 0; n < kLines; ++n) *operation = (uint32_t)(uintptr_t)start + 32 * n;
  BARRIER();
}

// A function in each line, that returns the round: movs r0, #round; bx lr.
static void put(volatile uint32_t* at, uint32_t round) {
  for (uint32_t n = 0; n < kLines; ++n) at[8 * n] = 0x47702000 | round;
}
// The same in memory, with nothing in the caches.
static void fill(volatile uint32_t* at, uint32_t round) {
  put(at, round);
  to_range(&DCCIMVAC, at);
  ICIALLU = 0;
  BARRIER();
}
// How many do not return it.
static uint32_t wrong(uint32_t round) {
  uint32_t count = 0;
  for (uint32_t n = 0; n < kLines; ++n)
    count += ((uint32_t(*)(void))((uint32_t)(uintptr_t)&code[8 * n] | 1))() != round;
  return count;
}

// Code that has run is written over, and only cleaned.
static uint32_t rewritten(int right) {
  fill(code, 1);
  wrong(1);
  put(code, 2);
  to_range(&DCCMVAU, code);
  if (right) to_range(&ICIMVAU, code);
  return wrong(2);
}

// New code is still in the data cache when it is called.
static uint32_t not_cleaned(int right) {
  fill(code, 3);
  (void)code[0];
  for (uint32_t n = 0; n < kLines; ++n) (void)code[8 * n];
  put(code, 4);
  if (right) to_range(&DCCMVAU, code);
  ICIALLU = 0;
  BARRIER();
  return wrong(4);
}

// DMA loads new code over what has run.
static uint32_t by_dma(int right) {
  fill(other, 6);
  fill(code, 5);
  wrong(5);
  LIFCR = 0x3F;
  S0NDTR = 8 * kLines;
  S0PAR = (uint32_t)(uintptr_t)other;
  S0M0AR = (uint32_t)(uintptr_t)code;
  S0FCR = 3;
  BARRIER();
  S0CR = 2u << 6 | 1u << 9 | 1u << 10 | 2u << 11 | 2u << 13 | 1;
  while ((S0CR & 1) != 0) {
  }
  if (right) ICIALLU = 0;
  BARRIER();
  return wrong(6);
}

// The data cache is off, but the instruction cache still has the old code.
static uint32_t data_cache_off(int right) {
  fill(code, 7);
  wrong(7);
  by_set_and_way(&DCCISW);
  CCR &= ~DC;
  BARRIER();
  put(code, 8);
  if (right) ICIALLU = 0;
  BARRIER();
  const uint32_t count = wrong(8);
  by_set_and_way(&DCISW);
  CCR |= DC;
  BARRIER();
  return count;
}

uint32_t batch(void);
uint32_t batch(void) {
  volatile uint32_t* const results = (volatile uint32_t*)0x20000100;
  volatile uint32_t* out = results;
  for (uint32_t n = 0; n < kResults; ++n) results[n] = 0;
  static uint32_t (*const kCases[])(int) = {rewritten, not_cleaned, by_dma, data_cache_off};
  const uint32_t clocks = AHB1ENR;
  AHB1ENR = clocks | 1;
  (void)AHB1ENR;
  by_set_and_way(&DCISW);
  ICIALLU = 0;
  BARRIER();
  CCR |= DC | IC;
  BARRIER();
  for (uint32_t n = 0; n < 4; ++n) {
    for (int right = 0; right < 2; ++right) {
      STEP = 2 * n + (uint32_t)right;
      *out++ = kCases[n](right);
      by_set_and_way(&DCCISW);
    }
  }
  STEP = 100;
  CCR &= ~(DC | IC);
  BARRIER();
  by_set_and_way(&DCCISW);
  ICIALLU = 0;
  LIFCR = 0x3F;
  S0FCR = 0x21;
  AHB1ENR = clocks;
  BARRIER();

  for (uint32_t n = 0; n < kResults; ++n) REG(0x24009040 + 4 * n) = results[n];
  REG(0x24009030) = 64 + 4 * kResults;
  return 0x24009028;
}
