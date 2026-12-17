// SPDX-License-Identifier: Apache-2.0
// Starting the second core, on an RP2040 or on Fluffy's generic board.
#pragma once

#include "board.h"

#define SIO 0xD0000000

// `vectors` must be in RAM, and its first two words are filled in.
static void start_core1(uint32_t entry, uint32_t* stack, const void** vectors) {
  if (!on_rp2040()) {
    vectors[0] = stack;
    vectors[1] = (const void*)entry;
    REG(0x4001F028) = (uint32_t)vectors;
    REG(0x4001F02C) = 1;
    return;
  }
  // The boot ROM waits for these words, as the datasheet describes.
  const uint32_t commands[6] = {0, 0, 1, (uint32_t)vectors, (uint32_t)stack, entry};
  for (uint32_t i = 0; i < 6;) {
    if (commands[i] == 0) {  // Empty the incoming FIFO first.
      while (REG(SIO + 0x50) & 1) (void)REG(SIO + 0x58);
      __asm volatile("sev");
    }
    while (!(REG(SIO + 0x50) & 2)) {}
    REG(SIO + 0x54) = commands[i];
    __asm volatile("sev");
    while (!(REG(SIO + 0x50) & 1)) __asm volatile("wfe");
    i = REG(SIO + 0x58) == commands[i] ? i + 1 : 0;  // Start again if it disagrees.
  }
}
