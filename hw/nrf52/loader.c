// SPDX-License-Identifier: Apache-2.0
//
// The flash part of every nRF52840 program. Copies the program to RAM, runs it, saves its
// results to flash, and returns the board to its bootloader. Word 8 of the vector table is
// a tag that run.sh changes for each run, and saves with the results, so that results from
// an earlier run cannot be mistaken for new ones.
#include "nrf52.h"

#define RAM_BASE 0x20000000u
#define RAM_RESULTS 0x20020000u
#define LOADER_STACK 0x20040000u
#define MAGIC 0x464C5546u  // "FULF"

extern const uint8_t payload[], payload_end[];
void reset(void);
__attribute__((section(".vectors"), used))
const void* const vectors[16] = {(void*)LOADER_STACK, (void*)reset, [8] = (void*)0};

__attribute__((noreturn)) static void finish(void) {
  // The header: magic, tag, then the RAM program's results.
  const uint32_t header[2] = {MAGIC, REG(0x26020)};  // Word 8 of the vector table.
  save_results(header, 2, (const uint32_t*)RAM_RESULTS, (RESULTS_END - RESULTS_BEGIN) / 4 - 2);
  return_to_bootloader();
}

__attribute__((noreturn)) void reset(void) {
  __asm volatile("cpsid i");
  REG(0xE000E010) = 0;  // SysTick off.
  for (uint32_t i = 0; i < 2; ++i) {
    REG(0xE000E180 + 4 * i) = 0xFFFFFFFF;  // Every interrupt off, and none pending.
    REG(0xE000E280 + 4 * i) = 0xFFFFFFFF;
  }
  REG(0xE000ED04) = 1u << 27 | 1u << 25;  // PendSV and SysTick no longer pending.
  const uint32_t size = (uint32_t)(payload_end - payload);
  volatile uint8_t* ram = (volatile uint8_t*)RAM_BASE;
  for (uint32_t i = 0; i < size; ++i) ram[i] = payload[i];
  // The program finds where to come back in loader_return, a word of its own.
  extern const uint32_t loader_return_offset;
  *(volatile uint32_t*)(RAM_BASE + loader_return_offset) = (uint32_t)finish;
  __asm volatile("dsb; isb" ::: "memory");
  register uint32_t r0 __asm("r0") = 0x52840;
  ((void (*)(uint32_t))(RAM_BASE + 8 + 1))(r0);  // _start, after the vector table.
  finish();
}
