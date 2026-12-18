// SPDX-License-Identifier: Apache-2.0
// Uses the TICKER peripheral: checks its registers, then takes five of its interrupts.
// Exits with 0 if all is well, or the number of the check that failed.
#include <stdint.h>
#include <stdio.h>

#define REG(offset) (*(volatile uint32_t*)(0x40020000u + (offset)))
#define CTRL REG(0x00)
#define LOAD REG(0x04)
#define COUNT REG(0x08)
#define STATUS REG(0x0C)
#define EXPIRIES (*(volatile uint16_t*)(0x40020010u))
#define ID REG(0xFC)
#define NVIC_ISER (*(volatile uint32_t*)0xE000E100u)

static volatile unsigned interrupts;

void irq3_handler(void) {
  STATUS = 1;  // Write one to clear, which lowers the interrupt.
  ++interrupts;
}

int main(void) {
  if (ID != 0x71C4E001u) return 1;
  ID = 0;  // Read-only.
  if (ID != 0x71C4E001u) return 2;
  if (LOAD != 0xFFFFu) return 3;
  LOAD = 0xFFFFFFFFu;  // Only 24 bits are writable.
  if (LOAD != 0xFFFFFFu) return 4;

  LOAD = 1999;
  CTRL = 1;  // Enabled, without its interrupt.
  const uint32_t first = COUNT;
  const uint32_t second = COUNT;
  if (!(first < 2000 && second < first)) return 5;
  while ((STATUS & 1) == 0) {
  }
  STATUS = 1;
  if (STATUS != 0) return 6;

  NVIC_ISER = 1u << 3;
  CTRL = 3;
  while (interrupts < 5) __asm__ volatile("wfi");
  CTRL = 0;
  const uint16_t expiries = EXPIRIES;
  if (expiries < 6) return 7;
  if (EXPIRIES != 0) return 8;  // Cleared by reading.
  printf("ticker: %u interrupts, %u expiries\n", interrupts, (unsigned)expiries);
  return 0;
}
