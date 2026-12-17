// SPDX-License-Identifier: Apache-2.0
// Generates random Armv6-M instruction sequences. Changing anything here means capturing
// again every result that depends on it.
#pragma once

#include <stdint.h>

#ifndef SEED
#define SEED 1
#endif
#define INSTRUCTIONS 16
#define CODE_HALFWORDS (2 * INSTRUCTIONS + 2)

static uint32_t state = SEED;
static uint32_t random32(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}
static uint32_t pick(uint32_t count) { return ((random32() >> 16) * count) >> 16; }

// Awkward values turn up often.
static uint32_t value(void) {
  static const uint32_t edges[] = {0, 1, 2, 31, 32, 33, 0xFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
  switch (pick(4)) {
    case 0: return edges[pick(sizeof edges / sizeof edges[0])];
    case 1: return pick(64);
    default: return random32();
  }
}

// Registers that a sequence may change. r5 is an offset and r6 points into `data`, so
// that memory accesses stay in bounds.
static uint32_t low_target(void) {
  uint32_t r = pick(6);
  return r == 5 ? 7 : r;
}
static uint32_t high_target(void) { return pick(2) ? low_target() : 8 + pick(5); }

#define BRANCH 0x10000

#ifdef WAITS
// Allows WFE, but not masking interrupts, as nothing would then end the wait.
static uint32_t waits_allowed;
#endif

// Returns one or two halfwords, the first in the low half. Branches are fixed up later.
static uint32_t any_instruction(void) {
  const uint32_t rd = low_target(), rn = pick(8), rm = pick(8);
  switch (pick(26)) {
    case 0: case 1: return pick(3) << 11 | pick(32) << 6 | rm << 3 | rd;
    case 2: case 3: return 0x1800 | pick(4) << 9 | rm << 6 | rn << 3 | rd;
    case 4: case 5: return 0x2000 | pick(4) << 11 | rd << 8 | pick(256);
    case 6: case 7: case 8: case 9: return 0x4000 | pick(16) << 6 | rm << 3 | rd;
    case 10: {
      const uint32_t r = high_target();
      return 0x4400 | (pick(2) << 9) | (r & 8) << 4 | pick(16) << 3 | (r & 7);
    }
    case 11: {  // Compare high registers. Both low is unpredictable.
      return 0x4500 | 1 << 7 | pick(16) << 3 | pick(7);
    }
    case 12: return 0x4800 | rd << 8 | pick(256);
    case 13: case 14: return 0x5000 | pick(8) << 9 | 5 << 6 | 6 << 3 | rd;
    case 15: case 16: {
      const uint32_t kind = pick(6);  // Word, byte, halfword; store, load.
      return 0x6000 + (kind << 11) + (pick(32) << 6) + (6 << 3) + rd;
    }
    case 17: return 0x9000 | pick(2) << 11 | rd << 8 | pick(16);
    case 18: return 0xA000 | pick(2) << 11 | rd << 8 | pick(256);
    case 19:
      switch (pick(5)) {
        case 0: return 0xB000 | pick(2) << 7 | pick(5);
        case 1: return 0xB400 | pick(2) << 8 | (1 + pick(255));
        case 2: return 0xBC00 | ((1 + pick(255)) & ~0x60u) | 1;
        case 3: return 0xC600 | ((1 + pick(255)) & ~0x40u) | 1;
        default: return 0xCE00 | ((1 + pick(255)) & ~0x60u) | 1;
      }
    case 20: return 0xB200 | pick(4) << 6 | rm << 3 | rd;
    case 21: {
      static const uint8_t forms[] = {0, 1, 3};
      return 0xBA00 | (uint32_t)forms[pick(3)] << 6 | rm << 3 | rd;
    }
    case 22: return BRANCH | 0xD000 | pick(14) << 8;
    case 23: return BRANCH | (pick(2) ? 0xE000 : 0xF000);
    case 24: {
      static const uint8_t readable[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 16, 20, 99};
      static const uint8_t writable[] = {0, 1, 2, 3, 5, 6, 7, 9, 16};
      switch (pick(4)) {
        case 0: return 0xF3EF | (0x8000 | rd << 8 | readable[pick(12)]) << 16;
        case 1: return 0xF380 | rn | (uint32_t)(0x8800 | writable[pick(9)]) << 16;
        case 2: return 0xF3BF | (uint32_t)(0x8F0F | (4 + pick(3)) << 4) << 16;
        default: return pick(2) ? 0xB662 | pick(2) << 4 : 0xBF00 | (pick(2) ? 0x10 : 0x40);
      }
    }
    default:
#ifdef WAITS
      if (waits_allowed && pick(3) == 0) return 0xBF20;  // WFE.
#endif
      if (pick(3) != 0) return 0xBF00;
      switch (pick(10)) {  // All of these should fault.
        case 0: return 0xDE00 | pick(256);
        case 1: return 0xB100 | pick(2) << 11 | pick(2) << 9 | pick(256);
        case 2: return 0xB800 | pick(256);
        case 3: return 0xBA80 | pick(64);
        case 4: return 0xBF01 | pick(15) | pick(16) << 4;
        case 5: return 0xE800 | pick(2048) | random32() << 16;
        case 6: return 0xF800 | pick(2048) | random32() << 16;
        case 7: return 0xF000 | pick(2048) | (random32() & 0x7FFF) << 16;
        case 8: return 0xBE00 | pick(128);
        default: return 0xDF01 + pick(255);  // An early SVC.
      }
  }
}

// With -DONLY=expression, only instructions for which the expression of `word` holds, such as
// -DONLY='(word&0xF800)==0xE000' for B. For narrowing down a difference. Some filters leave
// code that never ends, and the board then needs replugging.
static uint32_t instruction(void) {
  uint32_t word = any_instruction();
#ifdef ONLY
  while (!(ONLY)) word = any_instruction();
#endif
#ifdef WAITS
  if (waits_allowed && (word == 0xB672 || (word & 0xFFF0FFF0) == 0x8810F380)) return 0xBF00;
#endif
  return word;
}

// Writes a sequence that ends in SVC.
static void generate(volatile uint16_t* code) {
  uint32_t words[INSTRUCTIONS];
  uint32_t position[INSTRUCTIONS + 1];
  uint32_t at = 0;
  for (uint32_t i = 0; i < INSTRUCTIONS; ++i) {
    uint32_t word = instruction();
    if (word == (BRANCH | 0xF000)) word = BRANCH | 0xF000 | 1u << 31;
    words[i] = word;
    position[i] = at;
    const uint32_t wide = (word & 0xF800) >= 0xE800;
    at += wide ? 2 : 1;
  }
  position[INSTRUCTIONS] = at;
  for (uint32_t i = 0; i < INSTRUCTIONS; ++i) {
    uint32_t word = words[i];
    const uint32_t wide = (word & 0xF800) >= 0xE800;
    // Branches look like narrow words with BRANCH set. No other narrow word has it, and
    // a wide one is a branch only in the form made above.
    const uint32_t branch = wide ? word == (BRANCH | 0xF000 | 1u << 31) : (word & BRANCH) != 0;
    if (branch) {
      uint32_t to = i + 1 + pick(4);
      if (to > INSTRUCTIONS) to = INSTRUCTIONS;
      const int32_t offset = (int32_t)(position[to] - position[i]) - 2;  // In halfwords.
      if (wide) {
        const uint32_t high = offset < 0 ? 0xF7FF : 0xF000;
        word = high | (0xF800 | ((uint32_t)offset & 0x7FF)) << 16;
      } else if ((word & 0xF000) == 0xD000) {
        word = (word & 0xFF00) | ((uint32_t)offset & 0xFF);
      } else {
        word = 0xE000 | ((uint32_t)offset & 0x7FF);
      }
    }
    code[position[i]] = (uint16_t)word;
    if (wide) code[position[i] + 1] = (uint16_t)(word >> 16);
  }
  // Short sequences leave nothing from longer ones behind.
  while (at < CODE_HALFWORDS) code[at++] = 0xDF00;
}
