// SPDX-License-Identifier: Apache-2.0
//
// Runs a random instruction sequence on each of two cores at once, and hashes everything they
// change, including how long they take. They share data, so they compete for memory and see
// each other's writes. The same image runs from RAM on an RP2040 and on Fluffy.
//
// The first half of the chunks run to the end. In the rest, each core is also interrupted by
// its SysTick in a random cycle, and may wait for events from the other.
#define WAITS
#include "../common/board.h"
#include "../common/core1.h"
#include "../common/random_code.h"

#define CHUNKS 64
#define TESTS_PER_CHUNK 128
#define DATA_WORDS 256
#define STACK_WORDS 256
#define MAGIC 0x464C5546
#define END_WORDS (8 + 8 + 3)

struct results {
  uint32_t magic;  // Written last.
  uint32_t seed;
  uint32_t faults;
  uint32_t chunks[CHUNKS];
};
__attribute__((section(".results"))) volatile struct results results;

// What pair.S needs for each core. The layout is repeated there.
struct context {
  uint32_t start[16];  // r0-r12, sp, lr and flags.
  uint32_t interrupt_after;
  uint32_t saved_sp;
  uint32_t end[END_WORDS];  // r4-r11, the exception frame, sp, exception number and SysTick.
  uint32_t delay;
  uint32_t done;
  uint32_t spare[25];
};
_Static_assert(sizeof(struct context) == 256, "see pair.S");

// Which bank each word is in matters, so the linker script fixes all of these addresses.
__attribute__((section(".arena.shared"), aligned(256))) volatile struct context contexts[2];
__attribute__((section(".arena.shared"))) volatile uint32_t pair_go, pair_ready;
__attribute__((section(".arena.data"))) static volatile uint32_t data[DATA_WORDS];
__attribute__((section(".arena.stack"))) static volatile uint32_t stacks[2][STACK_WORDS];
__attribute__((section(".arena.code"))) static volatile uint16_t code[2][512];

#ifdef DETAIL
struct detail {
  uint32_t place[2];
  uint16_t code[2][CODE_HALFWORDS];
  struct context contexts[2];
  uint32_t hash;
};
__attribute__((section(".detail"))) volatile struct detail detail[TESTS_PER_CHUNK];
static volatile struct detail* current;
#endif

void run_pair(void);
void capture_pair(void);
void second_core(void);

__attribute__((section(".arena.shared"), aligned(256))) static const void* vectors[48];
// Stacks for pair.S on each core. Core 1 uses nothing else.
__attribute__((section(".arena.shared"), aligned(256))) uint32_t pair_stacks[2][64];

static uint32_t hash;
static void mix(uint32_t word) {
  hash = (hash ^ word) * 16777619u;
  hash ^= hash >> 15;
}

static void prepare(uint32_t core, uint32_t interrupts) {
  // Two places in striped memory, and two banks of their own.
  static volatile uint16_t* const places[4] = {
      code[0], code[1], (volatile uint16_t*)0x20040000, (volatile uint16_t*)0x20041000};
  volatile struct context* c = &contexts[core];
  volatile uint16_t* place = places[pick(2) * 2 + core];
  generate(place);
  for (uint32_t i = 0; i < STACK_WORDS; ++i) stacks[core][i] = random32();
  for (uint32_t i = 0; i < 13; ++i) c->start[i] = value();
  c->start[5] = pick(4) ? pick(32) * 4 : pick(128);
  c->start[6] = (uint32_t)(data + DATA_WORDS / 2) + (pick(16) == 0 ? pick(4) : 0);
  volatile uint32_t* sp = stacks[core] + STACK_WORDS / 2 + pick(2);
  *sp = (uint32_t)place | 1;
  c->start[13] = (uint32_t)sp;
  c->start[14] = 0x12345679;
  c->start[15] = random32() & 0xF0000000;
  c->delay = 1 + pick(8);
  // Never so early as to interrupt the code in pair.S.
  c->interrupt_after = interrupts ? 110 + pick(100) : 0xFFFFFF;
#ifdef DETAIL
  if (current) {
    current->place[core] = (uint32_t)place;
    for (uint32_t i = 0; i < CODE_HALFWORDS; ++i) current->code[core][i] = place[i];
  }
#endif
}

static void run_one(uint32_t interrupts) {
  for (uint32_t i = 0; i < DATA_WORDS; ++i) data[i] = random32();
  waits_allowed = interrupts;
  prepare(0, interrupts);
  prepare(1, interrupts);
  run_pair();
  for (uint32_t core = 0; core < 2; ++core) {
    if (contexts[core].end[17] == 3) ++results.faults;
    for (uint32_t i = 0; i < END_WORDS; ++i) mix(contexts[core].end[i]);
    for (uint32_t i = 0; i < STACK_WORDS; ++i) mix(stacks[core][i]);
  }
  for (uint32_t i = 0; i < DATA_WORDS; ++i) mix(data[i]);
}

__attribute__((used, noreturn)) int main(void) {
  start_watchdog();
  results.magic = 0;
  results.seed = SEED;
  results.faults = 0;
  // Sequences can load from anywhere near their code, so leave nothing uninitialised.
  for (uint32_t at = 0x20010000; at < 0x20014000; at += 4) REG(at) = 0;
  for (uint32_t at = 0x20040000; at < 0x20042000; at += 4) REG(at) = 0xDF00DF00;
  __asm volatile("msr psp, %0" : : "r"(0x20001000));
  vectors[3] = vectors[11] = vectors[15] = (const void*)capture_pair;
  REG(0xE000ED08) = (uint32_t)vectors;
  start_core1((uint32_t)second_core, pair_stacks[1] + 64, vectors);
  for (uint32_t chunk = 0; chunk < CHUNKS; ++chunk) {
    hash = 2166136261u;
    feed_watchdog();
    for (uint32_t i = 0; i < TESTS_PER_CHUNK; ++i) {
#ifdef DETAIL
      current = chunk == DETAIL ? &detail[i] : 0;
#endif
      run_one(chunk >= CHUNKS / 2);
#ifdef DETAIL
      if (current) {
        for (uint32_t n = 0; n < sizeof contexts / 4; ++n) {
          ((volatile uint32_t*)current->contexts)[n] = ((volatile uint32_t*)contexts)[n];
        }
        current->hash = hash;
      }
#endif
    }
    results.chunks[chunk] = hash;
  }
  results.magic = MAGIC;
  finish();
}
