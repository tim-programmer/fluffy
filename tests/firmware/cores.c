// SPDX-License-Identifier: Apache-2.0
// Runs on three cores of the generic board, and exits with 0 if they can start, stop, wake and
// interrupt each other as CoreControl describes, or with the number of the first check that
// failed.
#include <stdint.h>

#define REG(addr) (*(volatile uint32_t*)(addr))
#define CONTROL 0x4001F000
#define ID REG(CONTROL + 0x00)
#define COUNT REG(CONTROL + 0x04)
#define PENDING REG(CONTROL + 0x08)
#define CLEAR REG(CONTROL + 0x0C)
#define VECTORS(n) REG(CONTROL + 0x20 + 8 * (n))
#define RUN(n) REG(CONTROL + 0x24 + 8 * (n))
#define NVIC_ISER REG(0xE000E100)
#define CORE_IRQ 2

struct shared {
  uint32_t id[3];
  uint32_t started[3];
  uint32_t interrupts;
  uint32_t ready;
  uint32_t woke;
  uint32_t count;
};
static volatile struct shared shared;

static uint32_t stacks[3][128] __attribute__((aligned(8)));
static const void* vectors[3][32] __attribute__((aligned(256)));

static void interrupted(void) {
  CLEAR = 1U << ID;
  ++shared.interrupts;
}

// Core 1: records its ID, takes interrupts from core 0, then sleeps with them masked until
// core 0 sends an event.
static void core1(void) {
  shared.id[1] = ID;
  NVIC_ISER = 1U << CORE_IRQ;
  shared.started[1] = 1;
  __asm volatile("sev");
  while (shared.interrupts == 0) __asm volatile("wfe");
  __asm volatile("cpsid i");
  shared.ready = 1;
  __asm volatile("sev");
  __asm volatile("wfe");  // Clears the event that core 1 has just sent itself.
  __asm volatile("wfe");
  shared.woke = 1;
  for (;;) __asm volatile("wfe");
}

// Core 2: records its ID, then counts until it is stopped.
static void core2(void) {
  shared.id[2] = ID;
  shared.started[2] = 1;
  __asm volatile("sev");
  for (;;) ++shared.count;
}

static void start(unsigned core, void (*entry)(void)) {
  vectors[core][0] = stacks[core] + 128;
  vectors[core][1] = (const void*)entry;
  vectors[core][16 + CORE_IRQ] = (const void*)interrupted;
  VECTORS(core) = (uint32_t)vectors[core];
  RUN(core) = 1;
  while (!shared.started[core]) __asm volatile("wfe");
}

static void delay(void) {
  for (volatile int i = 0; i < 200; ++i) {
  }
}

int main(void) {
  for (int i = 0; i < 3; ++i) shared.id[i] = shared.started[i] = 99;
  shared.started[1] = shared.started[2] = 0;
  shared.interrupts = shared.ready = shared.woke = shared.count = 0;

  if (ID != 0) return 1;
  if (COUNT != 3) return 2;
  start(1, core1);
  start(2, core2);
  if (shared.id[1] != 1) return 3;
  if (shared.id[2] != 2) return 4;

  // An interrupt raised by another core.
  PENDING = 1U << 1;
  while (shared.interrupts == 0) {
  }
  delay();
  if (shared.interrupts != 1) return 5;
  if (PENDING != 0) return 6;

  // A masked interrupt does not end WFE, but an event does.
  while (!shared.ready) {
  }
  delay();
  PENDING = 1U << 1;
  delay();
  if (shared.woke) return 7;
  __asm volatile("sev");
  delay();
  if (!shared.woke) return 8;
  if (shared.interrupts != 1) return 9;  // Still masked.

  // Stopping a core.
  RUN(2) = 0;
  const uint32_t stopped = shared.count;
  delay();
  if (shared.count != stopped || stopped == 0) return 10;
  return 0;
}
