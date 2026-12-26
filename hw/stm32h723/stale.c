// SPDX-License-Identifier: Apache-2.0
//
// Leaves out one step of the data cache's maintenance around DMA1 at a time, and then does it as it
// should be done. On the STM32H723 each mistake gives wrong data. In Fluffy the data is right, and
// each is reported. Called by probe.S, with the stack in DTCM, which is not cached.
//
// The second half asks what DMA1 does in cases that the reference manual leaves open, and how long
// it takes.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CCR REG(0xE000ED14)
#define DCIMVAC REG(0xE000EF5C)
#define DCISW REG(0xE000EF60)
#define DCCMVAC REG(0xE000EF68)
#define DCCSW REG(0xE000EF6C)
#define DCCIMVAC REG(0xE000EF70)
#define DCCISW REG(0xE000EF74)
#define DC (1u << 16)
#define CYCCNT REG(0xE0001004)
#define AHB1ENR REG(0x580244D8)
#define LISR REG(0x40020000)
#define LIFCR REG(0x40020008)
#define S0CR REG(0x40020010)
#define S0NDTR REG(0x40020014)
#define S0PAR REG(0x40020018)
#define S0M0AR REG(0x4002001C)
#define S0FCR REG(0x40020024)
// From memory to memory, both of which move on.
#define COPY (2u << 6 | 1u << 9 | 1u << 10)
#define SIZES(source, target) ((source) << 11 | (target) << 13)
#define WORDS SIZES(2u, 2u)

// Which case runs, for whoever watches: twice its number, and one more if it is done right.
#define STEP REG(0x20000000)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")

enum { kWords = 64, kResults = 240 };
static volatile uint32_t* const from = (volatile uint32_t*)0x24010000;
static volatile uint32_t* const to = (volatile uint32_t*)0x24011000;

static void by_set_and_way(volatile uint32_t* operation) {
  BARRIER();
  for (uint32_t set = 0; set < 256; ++set) {
    for (uint32_t way = 0; way < 4; ++way) *operation = way << 30 | set << 5;
  }
  BARRIER();
}
static void to_range(volatile uint32_t* operation, const volatile void* start, uint32_t bytes) {
  BARRIER();
  for (uint32_t at = 0; at < bytes; at += 32) *operation = (uint32_t)(uintptr_t)start + at;
  BARRIER();
}

static void start(const volatile void* source, volatile void* target, uint32_t items,
                  uint32_t control, uint32_t fifo) {
  LIFCR = 0x3F;
  S0NDTR = items;
  S0PAR = (uint32_t)(uintptr_t)source;
  S0M0AR = (uint32_t)(uintptr_t)target;
  S0FCR = fifo;
  BARRIER();
  S0CR = control | 1;
}
static uint32_t finish(void) {
  uint32_t polls = 0;
  while ((S0CR & 1) != 0 && ++polls < 100000) {
  }
  BARRIER();
  return LISR & 0x3F;
}
static void copy(const volatile void* source, volatile void* target, uint32_t words) {
  start(source, target, words, COPY | WORDS, 3);
  finish();
}

static uint32_t value(uint32_t round, uint32_t n) { return round << 24 | 0x5A0000 | n; }

// Leaves the pattern of a round in memory, and nothing of it in the cache.
static void fill(volatile uint32_t* at, uint32_t round) {
  for (uint32_t n = 0; n < kWords; ++n) at[n] = value(round, n);
  to_range(&DCCIMVAC, at, kWords * 4);
}
static uint32_t wrong(volatile uint32_t* at, uint32_t round, uint32_t first, uint32_t step) {
  uint32_t count = 0;
  for (uint32_t n = first; n < kWords; n += step) count += at[n] != value(round, n);
  return count;
}

// The core reads a buffer, DMA fills it, and the core reads it again without an invalidate.
static uint32_t core_reads(int right) {
  fill(from, 1);
  fill(to, 2);
  wrong(to, 2, 0, 1);
  copy(from, to, kWords);
  if (right) to_range(&DCIMVAC, to, kWords * 4);
  return wrong(to, 1, 0, 1);
}

// The core changes a buffer and has DMA send it without a clean.
static uint32_t dma_reads(int right) {
  fill(from, 3);
  fill(to, 4);
  wrong(from, 3, 0, 1);
  for (uint32_t n = 0; n < kWords; ++n) from[n] = value(5, n);
  if (right) to_range(&DCCMVAC, from, kWords * 4);
  copy(from, to, kWords);
  return wrong(to, 5, 0, 1);
}

// The same, and all of the cache is cleaned.
static uint32_t dma_reads_after_all(int right) {
  fill(from, 6);
  fill(to, 7);
  wrong(from, 6, 0, 1);
  for (uint32_t n = 0; n < kWords; ++n) from[n] = value(8, n);
  if (right) by_set_and_way(&DCCSW);
  copy(from, to, kWords);
  return wrong(to, 8, 0, 1);
}

// A word of the core's shares a line with what DMA writes, and is written back later.
static uint32_t both_write(int right) {
  fill(from, 9);
  fill(to, 10);
  wrong(to, 10, 0, 1);
  for (uint32_t n = 0; n < kWords; n += 8) to[n] = value(11, n);
  if (right) to_range(&DCCIMVAC, to, kWords * 4);
  for (uint32_t n = 0; n < kWords; n += 8) copy(&from[n + 4], &to[n + 4], 4);
  to_range(&DCCIMVAC, to, kWords * 4);
  uint32_t count = wrong(to, 11, 0, 8);
  for (uint32_t n = 4; n < 8; ++n) count += wrong(to, 9, n, 8);
  return count;
}

// The core's own word is in a line that it invalidates.
static uint32_t dropped(int right) {
  fill(to, 12);
  wrong(to, 12, 0, 1);
  for (uint32_t n = 0; n < kWords; n += 8) to[n] = value(13, n);
  to_range(right ? &DCCIMVAC : &DCIMVAC, to, kWords * 4);
  return wrong(to, 13, 0, 8);
}

static uint32_t timed(uint32_t items, uint32_t control, uint32_t fifo) {
  fill(from, 14);
  fill(to, 15);
  const uint32_t before = CYCCNT;
  start(from, to, items, control, fifo);
  while ((S0CR & 1) != 0) {
  }
  return CYCCNT - before;
}

uint32_t batch(void);
uint32_t batch(void) {
  volatile uint32_t* const results = (volatile uint32_t*)0x20000100;
  volatile uint32_t* out = results;
  for (uint32_t n = 0; n < kResults; ++n) results[n] = 0;
  static uint32_t (*const kCases[])(int) = {core_reads, dma_reads, dma_reads_after_all, both_write,
                                            dropped};
  const uint32_t clocks = AHB1ENR;
  AHB1ENR = clocks | 1;
  (void)AHB1ENR;
  by_set_and_way(&DCISW);
  CCR |= DC;
  BARRIER();
  for (uint32_t n = 0; n < 5; ++n) {
    for (int right = 0; right < 2; ++right) {
      STEP = 2 * n + (uint32_t)right;
      *out++ = kCases[n](right);
      by_set_and_way(&DCCISW);
    }
  }
  STEP = 100;
  CCR &= ~DC;
  BARRIER();
  by_set_and_way(&DCCISW);

  // Cycles for so many items of each width, by the FIFO's threshold.
  static const uint16_t kItems[] = {4, 16, 64};
  for (uint32_t n = 0; n < 3; ++n) *out++ = timed(kItems[n], COPY | WORDS, 3);
  for (uint32_t fifo = 0; fifo < 3; ++fifo) *out++ = timed(64, COPY | WORDS, fifo);
  for (uint32_t s = 0; s < 3; ++s) {
    for (uint32_t t = 0; t < 3; ++t) *out++ = timed(64, COPY | SIZES(s, t), 3);
  }
  // With bursts of 4 words on both sides.
  *out++ = timed(64, COPY | WORDS | 1u << 21 | 1u << 23, 3);

  // Nothing to do.
  S0FCR = 0x21;
  *out++ = S0FCR;
  start(from, to, 0, COPY | WORDS, 0x21);
  for (uint32_t n = 0; n < 1000; ++n) (void)CYCCNT;
  *out++ = S0CR;
  *out++ = S0FCR;
  *out++ = LISR;
  S0CR = 0;
  *out++ = finish();
  *out++ = S0CR;
  // An odd address, and a word at a halfword's.
  fill(from, 16);
  fill(to, 17);
  start((volatile uint8_t*)from + 1, to, 4, COPY | WORDS, 3);
  *out++ = finish();
  *out++ = to[0];
  *out++ = S0PAR;
  start(from, (volatile uint8_t*)to + 34, 4, COPY | WORDS, 3);
  *out++ = finish();
  *out++ = to[8];
  *out++ = to[9];
  *out++ = S0M0AR;
  // DTCM, which it cannot reach.
  start((void*)0x20001000, to, 4, COPY | WORDS, 3);
  *out++ = finish();
  *out++ = S0NDTR;
  *out++ = S0CR;
  // A burst that half a FIFO has no room for.
  start(from, to, 16, COPY | WORDS | 1u << 23, 1);
  *out++ = finish();
  *out++ = S0NDTR;
  *out++ = S0CR;
  // CIRC is not allowed, and goes round all the same.
  start(from, to, 16, COPY | WORDS | 1u << 8, 3);
  for (uint32_t n = 0; n < 1000; ++n) (void)CYCCNT;
  *out++ = LISR;
  *out++ = S0CR;
  S0CR = COPY | WORDS;
  *out++ = finish();
  *out++ = S0CR;
  // Stopped early.
  fill(to, 18);
  start(from, to, 4096, COPY | WORDS, 3);
  S0CR = COPY | WORDS;
  *out++ = finish();
  const uint32_t moved = 4096 - S0NDTR;
  *out++ = moved != 0 && moved < kWords;
  *out++ = S0CR;
  uint32_t good = 0;
  while (good < kWords && to[good] == value(16, good)) ++good;
  *out++ = good - moved;
  // Registers written meanwhile.
  start(from, to, 4096, COPY | WORDS, 3);
  S0PAR = 0x24012340;
  *out++ = S0PAR;
  S0NDTR = 77;
  *out++ = S0NDTR > 77;
  *out++ = S0CR;
  *out++ = LISR;
  S0CR = COPY | 1;
  *out++ = S0CR;
  *out++ = LISR;
  S0CR = 0;
  finish();
  // From a peripheral, which asks for nothing.
  start(from, to, 16, 1u << 9 | 1u << 10 | WORDS, 0x21);
  for (uint32_t n = 0; n < 1000; ++n) (void)CYCCNT;
  *out++ = S0CR;
  *out++ = LISR;
  *out++ = S0NDTR;
  S0CR = 0;
  *out++ = finish();
  S0FCR = 0x21;
  LIFCR = 0x3F;
  AHB1ENR = clocks;
  BARRIER();

  for (uint32_t n = 0; n < kResults; ++n) REG(0x24009040 + 4 * n) = results[n];
  REG(0x24009030) = 64 + 4 * kResults;
  return 0x24009028;
}
