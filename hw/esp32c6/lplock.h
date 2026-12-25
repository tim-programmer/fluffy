// SPDX-License-Identifier: Apache-2.0
// What the two halves of the lock probe share: LR.W and SC.W on one CPU while the other uses the
// same word, or one near it, in one of these ways.
#pragma once
#include "lpwake.h"

enum { kLoad, kStore, kSwap, kAdd, kPair, WAYS };
#define FARS 8
static const uint8_t fars[FARS] = {0, 1, 2, 3, 4, 7, 16, 64};  // In words.
#define ADDS 200
#define GAP 26  // Compressed NOPs. The reservation holds for 28 on both.

// A different wait each time, so that the two CPUs' loops do not keep in step.
static inline void vary(uint32_t* state) {
  *state = *state * 1103515245 + 12345;
  for (uint32_t n = *state >> 27; n != 0; --n) __asm__ volatile("nop");
}

static inline void disturb(uint32_t way, volatile uint32_t* word) {
  uint32_t old;
  switch (way) {
    case kLoad:
      __asm__ volatile("lw %0, (%1)" : "=r"(old) : "r"(word) : "memory");
      break;
    case kStore:
      __asm__ volatile("sw %0, (%1)" ::"r"(0x10000), "r"(word) : "memory");
      break;
    case kSwap:
      __asm__ volatile("amoswap.w %0, %1, (%2)" : "=&r"(old) : "r"(0x10000), "r"(word) : "memory");
      break;
    case kAdd:
      __asm__ volatile("amoadd.w %0, zero, (%1)" : "=&r"(old) : "r"(word) : "memory");
      break;
    default:
      __asm__ volatile("lr.w %0, (%1)\nsc.w %0, %0, (%1)" : "=&r"(old) : "r"(word) : "memory");
      break;
  }
}
