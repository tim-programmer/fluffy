// SPDX-License-Identifier: Apache-2.0
//
// Runs each probe in probes.S, with the DWT cycle counter running, and records what it
// measured. The same program runs from RAM on an nRF52840 and on Fluffy.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define MAX_PROBES 320

struct probe {
  uint32_t (*run)(uint32_t* counter, uint32_t r1, uint32_t r2, uint32_t r3);
  char name[24];
};
extern const struct probe __probes[], __probes_end[];
extern const uint32_t exception_vectors[];

struct record {
  char name[24];
  uint32_t cycles;
};
__attribute__((section(".results"))) volatile struct {
  uint32_t count;
  struct record records[MAX_PROBES];
} results;

// Fixed addresses, so that the results do not depend on the compiler.
__attribute__((section(".arena.data"), aligned(64))) uint32_t probe_data[64];

uint32_t call_probe(uint32_t (*run)(uint32_t*, uint32_t, uint32_t, uint32_t), uint32_t* data);

int main(void) {
  REG(0xE000EDFC) |= 1u << 24;                    // DEMCR.TRCENA
  REG(0xE0001004) = 0;                            // CYCCNT
  REG(0xE0001000) |= 1;                           // DWT_CTRL.CYCCNTENA
  REG(0xE000ED08) = (uint32_t)exception_vectors;  // VTOR
  __asm volatile("dsb\n isb\n cpsie i");  // The loader leaves PRIMASK set. No interrupt is enabled.
  const uint32_t count = (uint32_t)(__probes_end - __probes);
  for (uint32_t i = 0; i < count && i < MAX_PROBES; ++i) {
    for (uint32_t n = 0; n < 64; ++n) probe_data[n] = n;
    probe_data[0] = (uint32_t)probe_data;
    const struct probe* p = &__probes[i];
    volatile struct record* r = &results.records[i];
    for (uint32_t c = 0; c < 24; ++c) r->name[c] = p->name[c];
    results.count = i;  // Progress, until the end.
    r->cycles = call_probe(p->run, probe_data);
  }
  results.count = count;
  return 0;
}
