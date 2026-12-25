// SPDX-License-Identifier: Apache-2.0
// The probe for what LR.W on one of the ESP32-C6's CPUs does to the other's accesses: which of them
// wait, and which make SC.W fail. lplock_core.c is the LP core's half.
//
// Tags, for a word in HP SRAM (p = 0) or LP SRAM (1), a way w of using it (see lplock.h), and
// the word used, number f of `fars` after it:
//   0x10pw_f000  the LP core's SC.Ws that failed, of 200, while the HP CPU does that
//   0x10pw_f001  the word after them
//   0x10pw_f002  the longest that the HP CPU took for one, in cycles, and 3 the shortest
//   0x10pw_f004  the HP CPU's stores that were lost, of f005 to the word itself, as SC.W wrote over
//   them 0x11pw_f000  the HP CPU's SC.Ws that failed, of 200, while the LP core does that, 1 the
//   word 0x7FFF_FFFF  0x600DF00D, the end
#include "lplock.h"

#include "lp_host.h"

static uint32_t cycles(void) {
  uint32_t value;
  __asm__ volatile("csrr %0, 0x7E2" : "=r"(value));
  return value;
}

static int reached(uint32_t step) {
  const uint32_t start = now();
  while (MAIL->step != step) {
    if (now() - start > 16 * 5000) return 0;
  }
  return 1;
}

static volatile uint32_t shared[80] __attribute__((aligned(1024)));

int main(void) {
  static uint16_t code[64] __attribute__((aligned(16)));
  signature[0] = 0;
  __asm__ volatile("csrw 0x7E0, %0\ncsrw 0x7E1, %0" ::"r"(1));
  load();
  allow(0);
  PMU(0x178) = 0xFFFFFFFF;
  start_stage(0);
  uint32_t step = 0, state = 1;
  for (uint32_t place = 0; place < 2; ++place) {
    volatile uint32_t* const word = place == 0 ? shared : (volatile uint32_t*)0x50003800;
    for (uint32_t way = 0; way < WAYS; ++way) {
      for (uint32_t f = 0; f < FARS; ++f) {
        const uint32_t tag = 0x10000000 | place << 20 | way << 16 | f << 12;
        if (!reached(++step)) goto end;
        *word = 0;
        MAIL->unused = (uint32_t)(uintptr_t)word;
        MAIL->stop = step;
        uint32_t longest = 0, shortest = ~0u;
        while (MAIL->step == step) {
          const uint32_t from = cycles();
          disturb(way, word + fars[f]);
          __asm__ volatile("fence" ::: "memory");
          const uint32_t took = cycles() - from;
          vary(&state);
          longest = took > longest ? took : longest;
          shortest = took < shortest ? took : shortest;
        }
        put(tag, MAIL->counter);
        put(tag | 1, *word);
        put(tag | 2, longest);
        put(tag | 3, shortest);
        *word = 0;
        MAIL->stop = ++step;
        // Again, but numbered stores to the word, each read back once SC.W has had time to run.
        if (!reached(++step)) goto end;
        *word = 0;
        MAIL->stop = step;
        uint32_t lost = 0, number = 0;
        while (MAIL->step == step) {
          number += 0x10000;
          *word = number;
          for (uint32_t n = 0; n < 60; ++n) __asm__ volatile("nop");
          if (*word < number) ++lost;
          vary(&state);
        }
        put(tag | 4, lost);
        put(tag | 5, number >> 16);
        MAIL->stop = ++step;
        if (!reached(++step)) goto end;
        wait_us(20);
        put(tag | 0x01000000, far_adds(code, word, GAP, ADDS));
        put(tag | 0x01000001, *word);
        MAIL->stop = step;
      }
    }
  }
end:
  wait_us(100);
  put(0x7FFFFFFE, MAIL->done << 16 | MAIL->step);
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(50);
  put_back();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
