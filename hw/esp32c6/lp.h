// SPDX-License-Identifier: Apache-2.0
// What the two halves of the ESP32-C6's LP core probe share, at 0x50002000 in LP SRAM.
#pragma once
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define PMU(offset) REG(0x600B0000u + (offset))
#define LP_CPU_PWR0 PMU(0x17C)
#define LP_CPU_PWR1 PMU(0x180)
#define HP_LP_COMM PMU(0x184)
#define SLEEP_REQUEST (1u << 31)

struct mail {
  uint32_t stage;    // What the LP core is to do. The HP CPU writes it.
  uint32_t boots;    // How often the LP core has started.
  uint32_t step;     // How far a stage has come, for one that hangs.
  uint32_t done;     // 1 at a stage's end, 2 after a trap that was not expected.
  uint32_t counter;  // The LP core's mcycle, in the clock stage.
  uint32_t stop;     // Ends the clock stage.
  uint32_t count;    // Pairs in `pairs`.
  uint32_t unused;
  uint32_t pairs[2 * 640];
};
#define MAIL ((volatile struct mail*)0x50002000)

enum { kRegisters, kAgain, kCsrRead, kCsrWrite, kTraps, kAtomics, kClock, kNothing, kPlaces };
#define PLACES 16
