// SPDX-License-Identifier: Apache-2.0
//
// Runs random Armv6-M instruction sequences and hashes everything they change. The same
// image runs from RAM on an RP2040 and on Fluffy, and the results must match. Changing how
// tests are generated means capturing again: see capture.sh.
//
// Every sequence ends in SVC, in a fault, or in a SysTick interrupt that arrives in a random
// cycle. In each case the handler records all registers and the time, so faults and
// interrupted instructions are compared as thoroughly as anything else.
#include "../common/board.h"

#ifndef SEED
#define SEED 1
#endif
#define CHUNKS 64
#define TESTS_PER_CHUNK 256
#define INSTRUCTIONS 16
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
// Placed by the linker script, where the host can find it.
__attribute__((section(".results"))) volatile struct results results;

// With -DDETAIL=<chunk>, everything about that chunk's tests, to track down a mismatch.
struct detail {
  uint16_t code[2 * INSTRUCTIONS + 2];
  uint32_t start[16];
  uint32_t end[END_WORDS];
  uint32_t interrupt_after;
  uint32_t data_hash;
  uint32_t stack_hash;
};
#ifdef DETAIL
__attribute__((section(".detail"))) volatile struct detail detail[TESTS_PER_CHUNK];
static uint32_t digest(const uint32_t* words, uint32_t count) {
  uint32_t h = 0;
  while (count-- != 0) h = h * 31 + *words++;
  return h;
}
#endif

// Used by the assembly below: r0-r12, sp, lr and flags.
uint32_t start_state[16];
// r4-r11, the exception frame, the stack pointer, the exception number and SysTick.
uint32_t end_state[END_WORDS];
uint32_t interrupt_after;  // In cycles from a fixed point before the sequence.
uint32_t saved_sp;

// Sequences can see these addresses, so the linker script fixes them. Otherwise the results
// would depend on the compiler.
__attribute__((section(".arena.data"))) static uint32_t data[DATA_WORDS];
__attribute__((section(".arena.stack"))) static uint32_t stack[STACK_WORDS];
__attribute__((section(".arena.code"))) static uint16_t code[1024];

__asm(
    ".syntax unified\n"
    ".section .text.launch, \"ax\"\n"
    ".balign 4\n"
    ".global launch\n"
    ".thumb_func\n"
    "launch:\n"  // void launch(void)
    "  push {r4-r7, lr}\n"
    "  mov r4, r8\n  mov r5, r9\n  mov r6, r10\n  mov r7, r11\n"
    "  push {r4-r7}\n"
    "  ldr r0, =saved_sp\n"
    "  mov r1, sp\n"
    "  str r1, [r0]\n"
    // Start SysTick. Its first period ends in the interrupt, and the next is very long.
    "  ldr r2, =interrupt_after\n  ldr r2, [r2]\n"
    "  ldr r3, =0xE000E010\n"
    "  ldr r0, =start_state\n"
    "  str r2, [r3, #4]\n  str r2, [r3, #8]\n"
    "  movs r1, #7\n  str r1, [r3]\n"
    "  movs r1, #0\n  mvns r1, r1\n  str r1, [r3, #4]\n"
    "  ldr r1, [r0, #60]\n  msr apsr_nzcvq, r1\n"
    "  ldr r1, [r0, #56]\n  mov lr, r1\n"
    "  ldr r1, [r0, #52]\n  mov sp, r1\n"
    "  ldr r1, [r0, #48]\n  mov r12, r1\n"
    "  ldr r1, [r0, #44]\n  mov r11, r1\n"
    "  ldr r1, [r0, #40]\n  mov r10, r1\n"
    "  ldr r1, [r0, #36]\n  mov r9, r1\n"
    "  ldr r1, [r0, #32]\n  mov r8, r1\n"
    "  ldmia r0, {r0-r7}\n"  // The base is also loaded, so it is not written back.
    "  pop {pc}\n"  // The address of the sequence is on its own stack.
    ".global capture\n"
    ".thumb_func\n"
    "capture:\n"
    "  ldr r3, =0xE000E010\n"
    "  ldr r3, [r3, #8]\n"
    "  ldr r0, =end_state\n"
    "  stmia r0!, {r4-r7}\n"
    "  mov r4, r8\n  mov r5, r9\n  mov r6, r10\n  mov r7, r11\n"
    "  stmia r0!, {r4-r7}\n"
    "  mrs r1, msp\n"
    "  mov r2, r1\n"
    "  ldmia r2!, {r4-r7}\n  stmia r0!, {r4-r7}\n"
    "  ldmia r2!, {r4-r7}\n  stmia r0!, {r4-r7}\n"
    "  mrs r2, ipsr\n"
    "  stmia r0!, {r1-r3}\n"
    // Stop SysTick, and forget its interrupt if it came too late.
    "  ldr r3, =0xE000E010\n  movs r1, #4\n  str r1, [r3]\n"
    "  ldr r3, =0xE000ED04\n  movs r1, #1\n  lsls r1, r1, #25\n  str r1, [r3]\n"
    "  dsb\n"
    // Return to launch's caller through a frame of our own.
    "  ldr r0, =saved_sp\n"
    "  ldr r0, [r0]\n"
    "  subs r0, #32\n"
    "  ldr r1, =1f\n  str r1, [r0, #24]\n"
    "  movs r1, #1\n  lsls r1, r1, #24\n  str r1, [r0, #28]\n"
    "  msr msp, r0\n"
    "  cpsie i\n"
    "  bx lr\n"
    "  .balign 4\n"
    "1:\n"
    "  pop {r4-r7}\n"
    "  mov r8, r4\n  mov r9, r5\n  mov r10, r6\n  mov r11, r7\n"
    "  pop {r4-r7, pc}\n"
    "  .ltorg\n"
    ".section .text.start, \"ax\"\n"
    ".global _start\n"
    ".thumb_func\n"
    "_start:\n"
    "  cpsie i\n"
    "  ldr r0, =__stack\n"
    "  mov sp, r0\n"
    "  bl main\n"
    "  .ltorg\n"
    ".text\n");
void launch(void);
void capture(void);

__attribute__((aligned(256), used)) static const void* vectors[16] = {
    [3] = capture,
    [11] = capture,
    [15] = capture,
};

static uint32_t state = SEED;
static uint32_t random32(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}
static uint32_t pick(uint32_t count) { return ((random32() >> 16) * count) >> 16; }

// Awkward values turn up often.
static uint32_t value(void) {
  static const uint32_t edges[] = {0, 1, 2, 31, 32, 33, 0xFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
  switch (pick(4)) {
    case 0: return edges[pick(sizeof edges / sizeof edges[0])];
    case 1: return pick(64);
    default: return random32();
  }
}

static uint32_t hash;
static void mix(uint32_t word) {
  hash = (hash ^ word) * 16777619u;
  hash ^= hash >> 15;
}

// Registers that a sequence may change. r5 is an offset and r6 points into `data`, so
// that memory accesses stay in bounds.
static uint32_t low_target(void) {
  uint32_t r = pick(6);
  return r == 5 ? 7 : r;
}
static uint32_t high_target(void) { return pick(2) ? low_target() : 8 + pick(5); }

#define BRANCH 0x10000

// Returns one or two halfwords, the first in the low half. Branches are fixed up later.
static uint32_t instruction(void) {
  const uint32_t rd = low_target(), rn = pick(8), rm = pick(8);
  switch (pick(26)) {
    case 0: case 1: return pick(3) << 11 | pick(32) << 6 | rm << 3 | rd;
    case 2: case 3: return 0x1800 | pick(4) << 9 | rm << 6 | rn << 3 | rd;
    case 4: case 5: return 0x2000 | pick(4) << 11 | rd << 8 | pick(256);
    case 6: case 7: case 8: case 9: return 0x4000 | pick(16) << 6 | rm << 3 | rd;
    case 10: {
      const uint32_t r = high_target();
      return 0x4400 | (pick(2) << 9) | (r & 8) << 4 | pick(16) << 3 | (r & 7);
    }
    case 11: {  // Compare high registers. Both low is unpredictable.
      return 0x4500 | 1 << 7 | pick(16) << 3 | pick(7);
    }
    case 12: return 0x4800 | rd << 8 | pick(256);
    case 13: case 14: return 0x5000 | pick(8) << 9 | 5 << 6 | 6 << 3 | rd;
    case 15: case 16: {
      const uint32_t kind = pick(6);  // Word, byte, halfword; store, load.
      return 0x6000 + (kind << 11) + (pick(32) << 6) + (6 << 3) + rd;
    }
    case 17: return 0x9000 | pick(2) << 11 | rd << 8 | pick(16);
    case 18: return 0xA000 | pick(2) << 11 | rd << 8 | pick(256);
    case 19:
      switch (pick(5)) {
        case 0: return 0xB000 | pick(2) << 7 | pick(5);
        case 1: return 0xB400 | pick(2) << 8 | (1 + pick(255));
        case 2: return 0xBC00 | ((1 + pick(255)) & ~0x60u) | 1;
        case 3: return 0xC600 | ((1 + pick(255)) & ~0x40u) | 1;
        default: return 0xCE00 | ((1 + pick(255)) & ~0x60u) | 1;
      }
    case 20: return 0xB200 | pick(4) << 6 | rm << 3 | rd;
    case 21: {
      static const uint8_t forms[] = {0, 1, 3};
      return 0xBA00 | (uint32_t)forms[pick(3)] << 6 | rm << 3 | rd;
    }
    case 22: return BRANCH | 0xD000 | pick(14) << 8;
    case 23: return BRANCH | (pick(2) ? 0xE000 : 0xF000);
    case 24: {
      static const uint8_t readable[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 16, 20, 99};
      static const uint8_t writable[] = {0, 1, 2, 3, 5, 6, 7, 9, 16};
      switch (pick(4)) {
        case 0: return 0xF3EF | (0x8000 | rd << 8 | readable[pick(12)]) << 16;
        case 1: return 0xF380 | rn | (uint32_t)(0x8800 | writable[pick(9)]) << 16;
        case 2: return 0xF3BF | (uint32_t)(0x8F0F | (4 + pick(3)) << 4) << 16;
        default: return pick(2) ? 0xB662 | pick(2) << 4 : 0xBF00 | (pick(2) ? 0x10 : 0x40);
      }
    }
    default:
      if (pick(3) != 0) return 0xBF00;
      switch (pick(10)) {  // All of these should fault.
        case 0: return 0xDE00 | pick(256);
        case 1: return 0xB100 | pick(2) << 11 | pick(2) << 9 | pick(256);
        case 2: return 0xB800 | pick(256);
        case 3: return 0xBA80 | pick(64);
        case 4: return 0xBF01 | pick(15) | pick(16) << 4;
        case 5: return 0xE800 | pick(2048) | random32() << 16;
        case 6: return 0xF800 | pick(2048) | random32() << 16;
        case 7: return 0xF000 | pick(2048) | (random32() & 0x7FFF) << 16;
        case 8: return 0xBE00 | pick(128);
        default: return 0xDF01 + pick(255);  // An early SVC.
      }
  }
}

static void generate(void) {
  uint32_t words[INSTRUCTIONS];
  uint32_t position[INSTRUCTIONS + 1];
  uint32_t at = 0;
  for (uint32_t i = 0; i < INSTRUCTIONS; ++i) {
    uint32_t word = instruction();
    if (word == (BRANCH | 0xF000)) word = BRANCH | 0xF000 | 1u << 31;
    words[i] = word;
    position[i] = at;
    const uint32_t wide = (word & 0xF800) >= 0xE800;
    at += wide ? 2 : 1;
  }
  position[INSTRUCTIONS] = at;
  for (uint32_t i = 0; i < INSTRUCTIONS; ++i) {
    uint32_t word = words[i];
    const uint32_t wide = (word & 0xF800) >= 0xE800;
    // Branches look like narrow words with BRANCH set. No other narrow word has it, and
    // a wide one is a branch only in the form made above.
    const uint32_t branch = wide ? word == (BRANCH | 0xF000 | 1u << 31) : (word & BRANCH) != 0;
    if (branch) {
      uint32_t to = i + 1 + pick(4);
      if (to > INSTRUCTIONS) to = INSTRUCTIONS;
      const int32_t offset = (int32_t)(position[to] - position[i]) - 2;  // In halfwords.
      if (wide) {
        const uint32_t high = offset < 0 ? 0xF7FF : 0xF000;
        word = high | (0xF800 | ((uint32_t)offset & 0x7FF)) << 16;
      } else if ((word & 0xF000) == 0xD000) {
        word = (word & 0xFF00) | ((uint32_t)offset & 0xFF);
      } else {
        word = 0xE000 | ((uint32_t)offset & 0x7FF);
      }
    }
    code[position[i]] = (uint16_t)word;
    if (wide) code[position[i] + 1] = (uint16_t)(word >> 16);
  }
  // Short sequences leave nothing from longer ones behind.
  while (at < 2 * INSTRUCTIONS + 2) code[at++] = 0xDF00;
}

static void run_one(void) {
  generate();
  for (uint32_t i = 0; i < DATA_WORDS; ++i) data[i] = stack[i] = random32();
  for (uint32_t i = 0; i < 13; ++i) start_state[i] = value();
  start_state[5] = pick(4) ? pick(32) * 4 : pick(128);
  start_state[6] = (uint32_t)(data + DATA_WORDS / 2) + (pick(16) == 0 ? pick(4) : 0);
  uint32_t* sp = stack + STACK_WORDS / 2 + pick(2);
  *sp = (uint32_t)code | 1;
  start_state[13] = (uint32_t)sp;
  start_state[14] = 0x12345679;
  start_state[15] = random32() & 0xF0000000;
  // Never so early as to interrupt launch(), whose registers depend on the compiler.
  interrupt_after = 41 + pick(90);
  __asm volatile("msr psp, %0" : : "r"(0x20001000));
  __asm volatile("dsb; isb");
  launch();
  if (end_state[17] == 3) ++results.faults;
  for (uint32_t i = 0; i < END_WORDS; ++i) mix(end_state[i]);
  for (uint32_t i = 0; i < DATA_WORDS; ++i) {
    mix(data[i]);
    mix(stack[i]);
  }
}

__attribute__((used, noreturn)) int main(void) {
  REG(0xE000ED08) = (uint32_t)vectors;
  start_watchdog();
  results.magic = 0;
  results.seed = SEED;
  results.faults = 0;
  for (uint32_t i = 0; i < 1024; ++i) code[i] = (uint16_t)(0xDF00 | (i & 0xFF));
  for (uint32_t chunk = 0; chunk < CHUNKS; ++chunk) {
    hash = 2166136261u;
    feed_watchdog();
    for (uint32_t i = 0; i < TESTS_PER_CHUNK; ++i) {
      run_one();
#ifdef DETAIL
      if (chunk == DETAIL) {
        volatile struct detail* d = &detail[i];
        for (uint32_t n = 0; n < 2 * INSTRUCTIONS + 2; ++n) d->code[n] = code[n];
        for (uint32_t n = 0; n < 16; ++n) d->start[n] = start_state[n];
        for (uint32_t n = 0; n < END_WORDS; ++n) d->end[n] = end_state[n];
        d->interrupt_after = interrupt_after;
        d->data_hash = digest(data, DATA_WORDS);
        d->stack_hash = digest(stack, STACK_WORDS);
      }
#endif
    }
    results.chunks[chunk] = hash;
  }
  results.magic = MAGIC;
  finish();
}
