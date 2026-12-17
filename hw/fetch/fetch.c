// SPDX-License-Identifier: Apache-2.0
//
// Shows when a core uses the bus. Core 0 runs a snippet from a RAM bank of its own, while
// core 1 makes one access to the same bank in a chosen cycle, with priority. If core 0 then
// takes longer, it wanted the bank in that cycle.
#include "../common/board.h"
#include "../common/core1.h"

#define MAGIC 0x464C5546
#define DELAYS 48
#define MAX_SNIPPETS 128

struct snippet {
  const uint16_t* code;
  uint32_t bytes;
  char name[24];
};
extern const struct snippet __probes[], __probes_end[];

struct record {
  char name[24];
  uint8_t time[DELAYS];  // Cycles taken with core 1's access after each delay.
  uint8_t alone, spare[7];
  uint8_t time1[DELAYS];  // Cycles that core 1's access took.
};
struct results {
  uint32_t magic;
  uint32_t count;
  uint32_t wake;  // Cycles from SEV on core 0 to an access by core 1.
  uint32_t spare;
  struct record records[MAX_SNIPPETS];
};
__attribute__((section(".results"))) volatile struct results results;

uint32_t snippet_data[64] __attribute__((section(".arena.data")));
extern const uint32_t pulse_code[], pulse_code_end[];
uint32_t run_snippet(uint32_t entry, volatile uint32_t* tick, uint32_t* data);
static uint32_t core1_stack[64] __attribute__((aligned(8)));

#define BANK4 0x20040000
// Core 1's code and variables.
#ifndef CORE1
#define CORE1 0x20041000
#endif
#define pulse_delay REG(CORE1 + 0xE00)
#define pulse_ready REG(CORE1 + 0xE04)
#define pulse_target REG(CORE1 + 0xE08)
#define pulse_time REG(CORE1 + 0xE0C)
#define snippet_sp REG(CORE1 + 0xE10)  // The stack pointer while a snippet runs.
#ifndef TARGET
#define TARGET (BANK4 + 0xF00)
#endif

static uint32_t measure(uint32_t delay) {
  pulse_ready = 0;
  pulse_delay = delay;
  while (!pulse_ready) {}
  for (volatile uint32_t i = 0; i < 20; ++i) {}  // Until core 1 is asleep.
  return run_snippet(BANK4 | 1, &REG(0xE000E018), snippet_data);
}

static const void* vectors[48] __attribute__((aligned(256), used));

__attribute__((used, noreturn)) int main(void) {
  vectors[11] = (const void*)(BANK4 + 0x801);
  REG(0xE000ED08) = (uint32_t)vectors;
  start_watchdog();
  results.magic = 0;
  for (uint32_t i = 0; i < 64; ++i) snippet_data[i] = (uint32_t)snippet_data;
  const uint32_t* from = pulse_code;
  for (volatile uint32_t* to = &REG(CORE1); from != pulse_code_end;) *to++ = *from++;
  REG(BANK4 + 0x800) = 0x46C04770;  // The SVC handler: bx lr, nop.
  REG(0xE000E014) = 0xFFFFFF;
  REG(0xE000E018) = 0;
  REG(0xE000E010) = 5;
#ifndef EQUAL_PRIORITY
  REG(0x40030000) = 1 << 4;  // BUSCTRL: core 1 wins.
#endif
  pulse_delay = 0;  // Nothing clears .bss.
  start_core1(CORE1 | 1, core1_stack + 64, vectors);
  const uint32_t count = (uint32_t)(__probes_end - __probes);
  for (uint32_t i = 0; i < count; ++i) {
    const struct snippet* s = &__probes[i];
    volatile struct record* r = &results.records[i];
    for (uint32_t n = 0; n < s->bytes / 2; ++n) ((volatile uint16_t*)BANK4)[n] = s->code[n];
    for (uint32_t n = 0; n < sizeof s->name; ++n) r->name[n] = s->name[n];
    feed_watchdog();
    pulse_target = CORE1 + 0xF00;  // A bank core 0 does not use.
    r->alone = (uint8_t)measure(1);
    pulse_target = TARGET;
    for (uint32_t d = 0; d < DELAYS; ++d) {
      r->time[d] = (uint8_t)measure(d + 1);
      r->time1[d] = (uint8_t)pulse_time;
    }
  }
  results.count = count;
  results.magic = MAGIC;
  finish();
}
