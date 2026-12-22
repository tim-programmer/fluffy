// SPDX-License-Identifier: Apache-2.0
// The mixed benchmark's parts on the ESP32-C6, each timed on its own. It writes (cycles,
// instructions) for each to `signature`, twice, and then its result, and ends at `done`.
#define main benchmark
#include "../../tests/firmware/riscv/mixed.c"
#undef main

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];

void fatal(void) {
  signature[0] = 1;
  signature[1] = trap_record[0];
  signature[2] = trap_record[1];
  for (;;) {
  }
}

static inline uint32_t counter(void) {
  uint32_t value;
  __asm__ volatile("csrr %0, 0x7E2" : "=r"(value));
  return value;
}

static uint32_t part(unsigned which) {
  switch (which) {
    case 0:
      for (int i = 0; i < 256; ++i) text[i] = (char)(' ' + random32() % 95);
      return 0;
    case 1:
      return crc((const uint8_t*)text, sizeof text);
    case 2:
      for (int i = 0; i < 512; ++i) values[i] = (int32_t)random32();
      return 0;
    case 3:
      sort(values, 0, 511);
      return (uint32_t)values[0];
    case 4:
      for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) a[i][j] = b[j][i] = (int16_t)random32();
      }
      return 0;
    default:
      for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
          int32_t sum = 0;
          for (int k = 0; k < 16; ++k) sum += a[i][k] * b[k][j];
          c[i][j] = sum;
        }
      }
      return (uint32_t)c[3][5];
  }
}

int main(void) {
  uint32_t n = 0;
  uint32_t sum = 0;
  __asm__ volatile("csrwi 0x7E1, 1");
  for (unsigned round = 0; round < 2; ++round) {
    for (unsigned which = 0; which < 6; ++which) {
      uint32_t counts[2];
      for (unsigned event = 0; event < 2; ++event) {
        const uint32_t before_seed = seed;
        __asm__ volatile("csrw 0x7E0, %0" ::"r"(1u << event));
        const uint32_t start = counter();
        sum = sum * 31 + part(which);
        counts[event] = counter() - start;
        if (event == 0) seed = before_seed;
      }
      signature[1 + 2 * n] = counts[0];
      signature[2 + 2 * n++] = counts[1];
    }
  }
  signature[1 + 2 * n] = 0x7FFFFFFF;
  signature[2 + 2 * n++] = sum;
  signature[0] = n;
  return 0;
}
