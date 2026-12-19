// SPDX-License-Identifier: Apache-2.0
// mixed.c's work on two cores of the generic board at once, each on its own data, to measure
// how fast busy cores run together. Core 0 starts core 1 through CoreControl, does its share,
// and waits for core 1. Exits with code 0 if both results are right.
#include <stdint.h>
#include <string.h>

#define REG(addr) (*(volatile uint32_t*)(addr))
#define CONTROL 0x4001F000
#define ID REG(CONTROL + 0x00)
#define VECTORS(n) REG(CONTROL + 0x20 + 8 * (n))
#define RUN(n) REG(CONTROL + 0x24 + 8 * (n))

#ifndef ROUNDS
#define ROUNDS 1000  // As mixed.c. The tests build it with fewer.
#endif

struct work {
  uint32_t seed;
  int16_t a[16][16], b[16][16];
  int32_t c[16][16];
  int32_t values[512];
  char text[256];
};

static struct work work[2];
static volatile uint32_t result[2];
static volatile uint32_t done[2];

static uint32_t random32(struct work* w) { return w->seed = w->seed * 1664525u + 1013904223u; }

static uint32_t crc(const uint8_t* bytes, unsigned size) {
  uint32_t value = ~0u;
  while (size--) {
    value ^= *bytes++;
    for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xEDB88320u & -(value & 1));
  }
  return ~value;
}

static void sort(int32_t* v, int low, int high) {
  if (low >= high) return;
  const int32_t pivot = v[(low + high) / 2];
  int i = low, j = high;
  while (i <= j) {
    while (v[i] < pivot) ++i;
    while (v[j] > pivot) --j;
    if (i <= j) {
      const int32_t t = v[i];
      v[i++] = v[j];
      v[j--] = t;
    }
  }
  sort(v, low, j);
  sort(v, i, high);
}

// The same as mixed.c's main, on one core's data. Returns 0 if the sort ever failed.
static uint32_t run(struct work* w) {
  uint32_t total = 0;
  w->seed = 1;
  for (int round = 0; round < ROUNDS; ++round) {
    for (int i = 0; i < 512; ++i) w->values[i] = (int32_t)random32(w);
    sort(w->values, 0, 511);
    for (int i = 1; i < 512; ++i) {
      if (w->values[i - 1] > w->values[i]) return 0;
    }
    for (int i = 0; i < 256; ++i) ((int16_t*)w->a)[i] = ((int16_t*)w->b)[i] = (int16_t)random32(w);
    for (int i = 0; i < 16; ++i) {
      for (int j = 0; j < 16; ++j) {
        int32_t sum = 0;
        for (int k = 0; k < 16; ++k) sum += w->a[i][k] * w->b[k][j];
        w->c[i][j] = sum;
      }
    }
    memset(w->text, 'a' + round % 26, sizeof w->text - 1);
    total += crc((const uint8_t*)w->c, sizeof w->c) + (uint32_t)strlen(w->text);
  }
  return total;
}

static void core1(void) {
  result[1] = run(&work[1]);
  done[1] = 1;
  __asm volatile("sev");
  for (;;) __asm volatile("wfe");
}

static uint32_t stack1[256] __attribute__((aligned(8)));
static const void* vectors1[32] __attribute__((aligned(256)));

int main(void) {
  if (ID != 0) return 3;
  vectors1[0] = stack1 + 256;
  vectors1[1] = (const void*)core1;
  VECTORS(1) = (uint32_t)vectors1;
  RUN(1) = 1;
  result[0] = run(&work[0]);
  while (!done[1]) __asm volatile("wfe");
  // Both cores did the same work from the same seed.
  if (result[0] == 0 || result[0] != result[1]) return 1;
  return 0;
}
