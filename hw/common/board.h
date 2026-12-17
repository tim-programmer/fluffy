// SPDX-License-Identifier: Apache-2.0
// Starting and stopping a program that runs from RAM on an RP2040 or on Fluffy.
#pragma once

#include <stdint.h>

extern uint32_t __stack;

#define REG(address) (*(volatile uint32_t*)(address))

// "Mu", then 1: the RP2040 boot ROM.
static uint32_t on_rp2040(void) { return (REG(0x10) & 0xFFFFFF) == 0x01754D; }

__attribute__((noreturn)) static void finish(void);

// If the program hangs, the watchdog resets the chip after about eight seconds. The boot ROM
// then calls finish(), which returns to the USB bootloader, so nobody has to press a button.
#define WATCHDOG 0x40058000
static void feed_watchdog(void) {
  if (on_rp2040()) REG(WATCHDOG + 0x04) = 0xFFFFFF;
}
static void start_watchdog(void) {
  if (!on_rp2040()) return;
  const uint32_t entry = (uint32_t)finish | 1;
  REG(WATCHDOG + 0x1C) = 0xB007C0D3;
  REG(WATCHDOG + 0x20) = entry ^ (0u - 0xB007C0D3u);
  REG(WATCHDOG + 0x24) = (uint32_t)&__stack;
  REG(WATCHDOG + 0x28) = entry;
  REG(0x40010008) = 0x1FFFC;         // Reset everything but the oscillators.
  REG(WATCHDOG + 0x2C) = 1 << 9 | 6;  // Count microseconds, roughly.
  feed_watchdog();
  REG(WATCHDOG) = 1u << 30;
}

__attribute__((noreturn)) static void finish(void) {
  if (on_rp2040()) {
    REG(WATCHDOG) = 0;
    REG(WATCHDOG + 0x1C) = 0;
    typedef void* (*lookup)(uint16_t* table, uint32_t name);
    typedef void (*reset_to_usb)(uint32_t, uint32_t);
    const uint32_t table = *(volatile uint16_t*)0x14;
    const uint32_t find = *(volatile uint16_t*)0x18;
    ((reset_to_usb)((lookup)find)((uint16_t*)table, 'U' | 'B' << 8))(0, 0);
  } else {
    register uint32_t operation __asm("r0") = 0x18;
    register uint32_t reason __asm("r1") = 0x20026;
    __asm volatile("bkpt 0xAB" : "+r"(operation) : "r"(reason) : "memory");
  }
  for (;;) {}
}
