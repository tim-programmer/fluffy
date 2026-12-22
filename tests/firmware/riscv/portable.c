// SPDX-License-Identifier: Apache-2.0
// The same firmware for harts with different extensions: it gives the same results on all of them,
// and checks that instructions its hart was built without trap. Exits with 0, or the number of the
// check that failed. XFLUFFY says whether the hart has that sample vendor extension.
#include <stdint.h>

#ifdef __riscv_atomic
#define ATOMIC 1
#else
#define ATOMIC 0
#endif

static volatile uint32_t last_cause;
static volatile uint32_t last_pc;
static volatile unsigned traps;

uint32_t trap(uint32_t cause, uint32_t pc);
uint32_t trap(uint32_t cause, uint32_t pc) {
  last_cause = cause;
  last_pc = pc;
  ++traps;
  return pc + 4;  // Only the four-byte instructions below trap.
}

// Runs an R-type instruction with a in a0, b in a1 and the result, or a again, in a0.
#define RUN(word, a, b, pc)                                  \
  ({                                                         \
    register uint32_t a0 __asm__("a0") = (a);                \
    register uint32_t a1 __asm__("a1") = (b);                \
    __asm__ volatile("la %1, 1f\n.balign 4\n1: .word " #word \
                     : "+r"(a0), "=&r"(pc)                   \
                     : "r"(a1)                               \
                     : "memory");                            \
    a0;                                                      \
  })

static uint32_t mix(uint32_t value) {
  for (uint32_t n = 1; n < 50; ++n) {
    value = value * 1664525u + n;
    value ^= value / (n + 2) + value % (n + 7);
    value = (uint32_t)((int32_t)value >> 1) + (uint32_t)(((uint64_t)value * n) >> 32);
  }
  return value;
}

static uint32_t expected(uint32_t value) {
  // mix() without multiplication or division instructions.
  for (uint32_t n = 1; n < 50; ++n) {
    uint32_t product = 0;
    for (int bit = 0; bit < 32; ++bit) product += (1664525u >> bit & 1) ? value << bit : 0;
    value = product + n;
    uint32_t results[2] = {0, 0};
    const uint32_t divisors[2] = {n + 2, n + 7};
    for (int which = 0; which < 2; ++which) {
      uint32_t rest = 0, quotient = 0;
      for (int bit = 31; bit >= 0; --bit) {
        rest = rest << 1 | (value >> bit & 1);
        quotient <<= 1;
        if (rest >= divisors[which]) {
          rest -= divisors[which];
          quotient |= 1;
        }
      }
      results[which] = which == 0 ? quotient : rest;
    }
    value ^= results[0] + results[1];
    uint64_t wide = 0;
    for (int bit = 0; bit < 6; ++bit) wide += (n >> bit & 1) ? (uint64_t)value << bit : 0;
    value = (uint32_t)((int32_t)value >> 1) + (uint32_t)(wide >> 32);
  }
  return value;
}

int main(void) {
  if (mix(12345) != expected(12345)) return 1;
  if (traps != 0) return 2;

  uint32_t pc;
  uint32_t word = 40;
  const uint32_t was = RUN(0x00B5252F, (uint32_t)&word, 2, pc);  // amoadd.w a0, a1, (a0)
  if (ATOMIC) {
    if (was != 40 || word != 42 || traps != 0) return 3;
  } else {
    if (was != (uint32_t)&word || word != 40) return 4;
    if (traps != 1 || last_cause != 2 || last_pc != pc) return 5;
  }

  traps = 0;
  const uint32_t rotated = RUN(0x00B5050B, 0x12345678, 36, pc);  // fluffy.rot a0, a0, a1
  if (XFLUFFY) {
    if (rotated != 0x81234567 || traps != 0) return 6;
  } else {
    if (rotated != 0x12345678) return 7;
    if (traps != 1 || last_cause != 2 || last_pc != pc) return 8;
  }
  return 0;
}
