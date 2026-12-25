// SPDX-License-Identifier: Apache-2.0
// The LP core's half of the lock probe. lplock.c lists the tags.
#include "lp.h"
#include "lplock.h"

void lp_main(void);
void lp_fatal(void);

static void finish(uint32_t how) {
  PMU(0x178) = 0xFFFFFFFF;
  MAIL->done = how;
  LP_CPU_PWR1 = 1 | SLEEP_REQUEST;
  for (;;) {
  }
}
void lp_fatal(void) { finish(2); }

static void meet(uint32_t step) {
  MAIL->step = step;
  while (MAIL->stop != step) {
  }
}

void lp_main(void) {
  static uint16_t code[64] __attribute__((aligned(16)));
  uint32_t step = 0, state = 1;
  PMU(0x178) = 0xFFFFFFFF;
  for (uint32_t place = 0; place < 2; ++place) {
    for (uint32_t way = 0; way < WAYS; ++way) {
      for (uint32_t f = 0; f < FARS; ++f) {
        meet(++step);
        volatile uint32_t* const word = (volatile uint32_t*)MAIL->unused;
        // This one reserves, and the HP CPU disturbs until the next step.
        MAIL->counter = far_adds(code, word, GAP, ADDS);
        meet(++step);
        meet(++step);
        far_adds(code, word, GAP, ADDS);
        meet(++step);
        // The other way round.
        uint32_t count = 0;
        MAIL->step = ++step;
        while (MAIL->stop != step) vary(&state), disturb(way, word + fars[f]), ++count;
        MAIL->counter = count;
      }
    }
  }
  finish(1);
}
