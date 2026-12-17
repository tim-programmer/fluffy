// SPDX-License-Identifier: Apache-2.0
//
// Runs each probe in probes.S and records when things happened, in cycles. The same image
// runs from RAM on an RP2040 and on Fluffy, and the results must match.
#include "../common/board.h"

#define MAGIC 0x464C5546
#define LOG_ENTRIES 4
#define MAX_PROBES 512

struct probe {
  void (*run)(void);
  char name[24];
};
extern const struct probe __probes[], __probes_end[];

struct entry {
  uint32_t time;       // SysTick's count at the first instruction of the handler.
  uint32_t r6;         // Usually counts the instructions that ran.
  uint32_t pc;         // The stacked address, from the start of the probe.
  uint32_t exception;  // The exception number, and EXC_RETURN's low bits from bit 8.
};
struct record {
  char name[24];
  uint32_t time;  // At the end of the probe.
  uint32_t r6;
  struct entry log[LOG_ENTRIES];
};
struct results {
  uint32_t magic;  // Written last.
  uint32_t count;
  struct record records[MAX_PROBES];
};
__attribute__((section(".results"))) volatile struct results results;

// Shared with probes.S.
// Fixed addresses, so that results do not depend on the compiler.
__attribute__((section(".arena.data"))) uint32_t probe_data[64];
__attribute__((section(".arena.data"))) uint32_t process_stack[64];
__attribute__((section(".arena.stack"))) uint32_t probe_stack[128];
struct entry log_entries[16];
struct entry* volatile log_next;
uint32_t probe_sp, end_time, end_r6;

void run_probe(void (*run)(void));
void log_exception(void);
void log_systick(void);
void nest(void);
void recover(void);

__attribute__((aligned(256), used)) static const void* vectors[48] = {
    [3] = recover,        [11] = log_exception, [14] = log_exception,
    [15] = log_systick, [46] = nest,          [47] = log_exception,
};

__attribute__((used, noreturn)) int main(void) {
  REG(0xE000ED08) = (uint32_t)vectors;
  start_watchdog();
  results.magic = 0;
  const uint32_t count = (uint32_t)(__probes_end - __probes);
  for (uint32_t i = 0; i < count; ++i) {
    feed_watchdog();
    const struct probe* p = &__probes[i];
    volatile struct record* r = &results.records[i];
    for (uint32_t n = 0; n < 64; ++n) probe_data[n] = process_stack[n] = n;
    probe_data[0] = (uint32_t)probe_data;
    for (uint32_t n = 0; n < sizeof log_entries / 4; ++n) ((uint32_t*)log_entries)[n] = 0;
    log_next = log_entries;
    REG(0xE000E180) = 0xFFFFFFFF;  // Disable every interrupt, then allow 30 and 31,
    REG(0xE000E280) = 0xFFFFFFFF;  // which the RP2040 leaves for software to use.
    REG(0xE000E100) = 3u << 30;
    REG(0xE000E41C) = 0;  // All priorities start out equal.
    REG(0xE000ED1C) = 0;
    REG(0xE000ED20) = 0;
    REG(0xE000ED10) = 0;
    for (uint32_t n = 0; n < 8; ++n) {  // Every MPU region.
      REG(0xE000ED98) = n;
      REG(0xE000EDA0) = 0;
      REG(0xE000ED9C) = 0;
    }
    REG(0xE000ED98) = 0;
    run_probe(p->run);
    for (uint32_t n = 0; n < sizeof p->name; ++n) r->name[n] = p->name[n];
    r->time = end_time;
    r->r6 = end_r6;
    for (uint32_t n = 0; n < LOG_ENTRIES; ++n) {
      const struct entry* e = &log_entries[n];
      r->log[n].time = e->time;
      r->log[n].r6 = e->r6;
      r->log[n].pc = e->pc < 0x20000000 ? e->pc : e->pc - ((uint32_t)p->run & ~1u);
      r->log[n].exception = e->exception;
    }
  }
  results.count = count;
  results.magic = MAGIC;
  finish();
}
