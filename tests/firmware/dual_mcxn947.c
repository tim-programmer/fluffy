// SPDX-License-Identifier: Apache-2.0
//
// Starts the MCXN947's second core, CPU1, through SYSCON's CPUCTRL and CPBOOT, as NXP's
// device headers describe them, with core1_v8m.S, and prints what it found and how the
// two cores shared a counter. Run from RAM by hw/mcxn947/capture.sh dual, and on
// hw/mcxn947/board.toml, which must print the same.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REG(addr) (*(volatile uint32_t*)(addr))
#define SYSCON 0x50000000u  // Its Secure alias.
#define CPUCTRL REG(SYSCON + 0x800)
#define CPBOOT REG(SYSCON + 0x804)
#define CPUSTAT REG(SYSCON + 0x80C)
#define KEY 0xC0C40000u
#define CPU1CLKEN 0x8u
#define CPU1RSTEN 0x20u

// CPU1's block, in the Secure alias of RAM that the program does not use. CPU0 reaches it
// there; CPU1 is given the alias in `alias`.
#define BLOCK 0x3005F000u
#define NS_OFFSET 0x10000000u  // From the Secure alias to the Non-secure one.

extern const uint8_t core1_code[], core1_code_end[];
extern const uint32_t core1_reset_offset, core1_fault_offset;

static volatile uint32_t* const results = (volatile uint32_t*)(BLOCK + 0x400);
enum { kCounter = 18, kDone = 19, kStarted = 20, kWords = 21 };

static void print_state(const char* when) {
  printf("%s: CPUCTRL %08lx CPBOOT %08lx CPUSTAT %08lx\n", when, (unsigned long)CPUCTRL,
         (unsigned long)CPBOOT, (unsigned long)CPUSTAT);
}

// Starts CPU1 at the block through the alias `alias`, taking turns with it on the counter.
// Returns whether it finished.
static int run_core1(uint32_t alias) {
  uint32_t* table = (uint32_t*)BLOCK;
  memset(table, 0, 0x100);
  memcpy((void*)(BLOCK + 0x100), core1_code, (size_t)(core1_code_end - core1_code));
  for (int i = 0; i < kWords; ++i) results[i] = 0;
  const uint32_t code = alias + 0x100;
  table[0] = alias + 0x1000;
  table[1] = (code + core1_reset_offset) | 1;
  for (int i = 2; i < 16; ++i) table[i] = (code + core1_fault_offset) | 1;
  __asm volatile("dsb" ::: "memory");
  CPUCTRL = KEY | CPU1CLKEN | CPU1RSTEN;
  CPBOOT = alias;
  CPUCTRL = KEY | CPU1CLKEN;
  for (uint32_t wait = 0; results[kStarted] == 0; ++wait) {
    if (wait == 10000000) return 0;
  }
  // Take turns: this makes the counter odd, and CPU1 makes it even.
  for (uint32_t turn = 0; turn < 2000; turn += 2) {
    for (uint32_t wait = 0; results[kCounter] != turn; ++wait) {
      if (wait == 10000000) return 0;
    }
    results[kCounter] = turn + 1;
  }
  for (uint32_t wait = 0; wait < 10000000; ++wait) {
    if (results[kDone] == 0x600DC0DE) return 1;
  }
  return 0;
}

static void stop_core1(void) {
  CPUCTRL = KEY | CPU1CLKEN | CPU1RSTEN;
  CPUCTRL = KEY;
}

int main(void) {
  print_state("start");
  // Without the key, writes change nothing.
  CPUCTRL = CPU1CLKEN;
  print_state("no key");
  CPUCTRL = KEY | CPU1CLKEN | CPU1RSTEN;
  print_state("held");

  static const struct {
    const char* name;
    uint32_t offset;
  } aliases[] = {{"secure", 0}, {"non-secure", NS_OFFSET}};
  for (unsigned a = 0; a < 2; ++a) {
    const int finished = run_core1(BLOCK - aliases[a].offset);
    printf("%s alias: %s\n", aliases[a].name, finished ? "finished" : "did not finish");
    print_state("running");
    static const char* const names[] = {
        "CPUID",  "ID_PFR1", "MPU_TYPE", "ICTR",    "MVFR0",   "CPACR",  "IPR0",
        "VTOR",   "CONTROL", "QADD",     "VMOV",    "faults",  "CFSR",   "HFSR",
        "CFSR 2", "HFSR 2",  "CFSR 3",   "HFSR 3",  "counter", "done",   "started"};
    for (int i = 0; i < kWords; ++i) {
      printf("  %-8s %08lx\n", names[i], (unsigned long)results[i]);
    }
    stop_core1();
    print_state("stopped");
  }
  return 0;
}
