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

#ifdef MIXED_CAPTURE
volatile uint32_t mixed_checksum;
#endif

// This separate diagnostic image accumulates DWT deltas for each phase.
// The timing reads and stores alter the code layout, so compare the same
// instrumented image on hardware and in Fluffy.
#ifdef MIXED_PHASES
volatile uint32_t phase_cycles[4];
#define DWT (*(volatile uint32_t*)0xe0001004u)
#define START_PHASE() uint32_t started = DWT
#define END_PHASE(i)                    \
  do {                                  \
    uint32_t now = DWT;                  \
    phase_cycles[i] += now - started;    \
    started = DWT;                      \
  } while (0)
#else
#define START_PHASE() ((void)0)
#define END_PHASE(i) ((void)0)
#endif

#ifdef MIXED_MPU
static void enable_mpu(void) {
  volatile uint32_t* const mpu = (volatile uint32_t*)0xe000ed90u;
  // The generic board has 4 MiB each of flash and RAM. Cover both
  // explicitly, with read-only executable flash and non-executable RAM.
#if __ARM_ARCH >= 8
  *(volatile uint32_t*)0xe000edc0u = 0x44u;  // MAIR0: Normal, not cached
  mpu[2] = 0;
  mpu[3] = 3u << 1;
  mpu[4] = 0x003fffe0u | 1u;
  mpu[2] = 1;
  mpu[3] = 0x20000000u | (1u << 1) | 1u;
  mpu[4] = 0x203fffe0u | 1u;
#else
  mpu[2] = 0;
  mpu[3] = 0;
  mpu[4] = (6u << 24) | (21u << 1) | 1u;
  mpu[2] = 1;
  mpu[3] = 0x20000000u;
  mpu[4] = (1u << 28) | (3u << 24) | (21u << 1) | 1u;
#endif
  mpu[1] = 1;
  __asm__ volatile("dsb\n\tisb" ::: "memory");
}
#endif

int main(void) {
#ifdef MIXED_MPU
  enable_mpu();
#endif
  uint32_t total = 0;
  for (int round = 0; round < 1000; ++round) {
    START_PHASE();
    for (int i = 0; i < 512; ++i) values[i] = (int32_t)random32();
    END_PHASE(0);
    sort(values, 0, 511);
    for (int i = 1; i < 512; ++i) {
      if (values[i - 1] > values[i]) return 1;
    }
    END_PHASE(1);
    for (int i = 0; i < 256; ++i) ((int16_t*)a)[i] = ((int16_t*)b)[i] = (int16_t)random32();
    for (int i = 0; i < 16; ++i) {
      for (int j = 0; j < 16; ++j) {
        int32_t sum = 0;
        for (int k = 0; k < 16; ++k) sum += a[i][k] * b[k][j];
        c[i][j] = sum;
      }
    }
    END_PHASE(2);
    memset(text, 'a' + round % 26, sizeof text - 1);
    total += crc((const uint8_t*)c, sizeof c) + (uint32_t)strlen(text);
    END_PHASE(3);
  }
#ifdef MIXED_CAPTURE
  mixed_checksum = total;
#endif
  return total == 0x0 ? 2 : 0;
}
