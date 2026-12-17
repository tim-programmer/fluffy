// SPDX-License-Identifier: Apache-2.0
// A mix of typical integer work: checksums, sorting, matrices, strings and calls. Exits with
// code 0 if the result is right.
#include <stdint.h>
#include <string.h>

static uint32_t seed = 1;
static uint32_t random32(void) { return seed = seed * 1664525u + 1013904223u; }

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

static int16_t a[16][16], b[16][16];
static int32_t c[16][16];
static int32_t values[512];
static char text[256];

int main(void) {
  uint32_t total = 0;
  for (int round = 0; round < 1000; ++round) {
    for (int i = 0; i < 512; ++i) values[i] = (int32_t)random32();
    sort(values, 0, 511);
    for (int i = 1; i < 512; ++i) {
      if (values[i - 1] > values[i]) return 1;
    }
    for (int i = 0; i < 256; ++i) ((int16_t*)a)[i] = ((int16_t*)b)[i] = (int16_t)random32();
    for (int i = 0; i < 16; ++i) {
      for (int j = 0; j < 16; ++j) {
        int32_t sum = 0;
        for (int k = 0; k < 16; ++k) sum += a[i][k] * b[k][j];
        c[i][j] = sum;
      }
    }
    memset(text, 'a' + round % 26, sizeof text - 1);
    total += crc((const uint8_t*)c, sizeof c) + (uint32_t)strlen(text);
  }
  return total == 0x0 ? 2 : 0;
}
