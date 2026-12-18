// SPDX-License-Identifier: Apache-2.0
//
// The nRF52840 on a nice!nano with Adafruit's UF2 bootloader and Nordic's S140 SoftDevice.
// Applications start at 0x26000. The bootloader, the SoftDevice and the MBR are never
// written. Results go to flash at RESULTS_BEGIN, which the bootloader's CURRENT.UF2 file
// shows, and the board then returns to the bootloader.
#pragma once
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))

#define RESULTS_BEGIN 0x000A8000u
#define RESULTS_END 0x000AC000u  // CURRENT.UF2 ends at 0xAD000.
#define FLASH_PAGE 4096u

#define NVMC_READY REG(0x4001E400)
#define NVMC_CONFIG REG(0x4001E504)
#define NVMC_ERASEPAGE REG(0x4001E508)
#define POWER_GPREGRET REG(0x4000051C)
#define AIRCR REG(0xE000ED0C)

static inline void nvmc_wait(void) {
  while ((NVMC_READY & 1) == 0) {
  }
}

// Writes a header, then `count` words, to the results area, erasing it first. Refuses any
// other address.
static inline int save_results(const uint32_t header[2], uint32_t header_count,
                               const uint32_t* words, uint32_t count) {
  if ((header_count + count) * 4 > RESULTS_END - RESULTS_BEGIN) return 0;
  for (uint32_t page = RESULTS_BEGIN; page < RESULTS_END; page += FLASH_PAGE) {
    if (page < RESULTS_BEGIN || page >= RESULTS_END) return 0;
    NVMC_CONFIG = 2;  // Erase.
    nvmc_wait();
    NVMC_ERASEPAGE = page;
    nvmc_wait();
  }
  NVMC_CONFIG = 1;  // Write.
  nvmc_wait();
  for (uint32_t i = 0; i < header_count + count; ++i) {
    const uint32_t address = RESULTS_BEGIN + i * 4;
    if (address < RESULTS_BEGIN || address >= RESULTS_END) break;
    *(volatile uint32_t*)address = i < header_count ? header[i] : words[i - header_count];
    nvmc_wait();
  }
  NVMC_CONFIG = 0;
  nvmc_wait();
  return 1;
}

// Resets into the bootloader's UF2 mode, so that CURRENT.UF2 can be read.
__attribute__((noreturn)) static inline void return_to_bootloader(void) {
  POWER_GPREGRET = 0x57;
  __asm volatile("dsb" ::: "memory");
  AIRCR = 0x05FA0004;
  for (;;) {
  }
}
