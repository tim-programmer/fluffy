// SPDX-License-Identifier: Apache-2.0
// Separate entry points for interpreter/translator comparisons.
#include <stdint.h>

static uint32_t working[2048];
static volatile uint32_t results[4];

uint32_t m4_alu(void) {
  uint32_t a = 0x12345678u;
  uint32_t b = 0x9abcdef0u;
  for (unsigned i = 0; i < 4000000; ++i) {
    a = (a << 7) ^ (a >> 25) ^ b;
    if (a & 1) b += a ^ i;
    else b -= a;
  }
  return a ^ b;
}

uint32_t m4_memory(void) {
  uint32_t seed = 1;
  for (unsigned i = 0; i < 2048; ++i) {
    seed = seed * 1664525u + 1013904223u;
    working[i] = seed;
  }
  for (unsigned i = 0; i < 4000000; ++i) {
    const unsigned index = (seed ^ (seed >> 16)) & 2047;
    seed += working[index] + i;
    working[index] ^= seed;
  }
  return seed;
}

uint32_t m4_dsp(void) {
  uint32_t a = 0x12345678u;
  uint32_t b = 0x9abcdef0u;
  uint32_t sum = 0;
  for (unsigned i = 0; i < 4000000; ++i) {
    __asm__ volatile("smlad %0, %1, %2, %0" : "+r"(sum) : "r"(a), "r"(b));
    a = (a << 5) | (a >> 27);
    b += sum ^ i;
  }
  return sum ^ a ^ b;
}

uint32_t m4_fp(void) {
  // Enable the FPU even when a host calls this function directly.
  volatile uint32_t* const cpacr = (volatile uint32_t*)0xe000ed88u;
  *cpacr = 0x00f00000u;
  __asm__ volatile("dsb\n\tisb" ::: "memory");
  float x = 0.25f, y = 0.5f;
  for (unsigned i = 0; i < 500000; ++i) {
    x = x * 0.999f + y * 0.001f;
    y = y * 0.998f + x * 0.002f;
  }
  union { float f; uint32_t u; } a = {x}, b = {y};
  return a.u ^ b.u;
}

int main(void) {
  results[0] = m4_alu();
  results[1] = m4_memory();
  results[2] = m4_dsp();
  results[3] = m4_fp();
  return 0;
}
