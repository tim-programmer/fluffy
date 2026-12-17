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
#include "../common/random_code.h"

#define CHUNKS 64
#define TESTS_PER_CHUNK 256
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
  uint16_t code[CODE_HALFWORDS];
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

static uint32_t hash;
static void mix(uint32_t word) {
  hash = (hash ^ word) * 16777619u;
  hash ^= hash >> 15;
}

static void run_one(void) {
  generate(code);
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
        for (uint32_t n = 0; n < CODE_HALFWORDS; ++n) d->code[n] = code[n];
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
