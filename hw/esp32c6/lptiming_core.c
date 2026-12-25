// SPDX-License-Identifier: Apache-2.0
// The LP core's half of the LP timing probe that lptiming.py writes. The HP CPU puts a sequence at
// SEQUENCE and a new number in `stop`. This runs it four times, keeps what it counted and says so.
#include "lp.h"

#define SEQUENCE 0x50001000
void lp_main(void);
void lp_fatal(void);

void lp_fatal(void) {
  extern volatile uint32_t lp_save[11];
  for (uint32_t i = 0; i < 4; ++i) MAIL->pairs[i] = lp_save[3 + i];
  MAIL->done = 2;
  for (;;) {
  }
}

void lp_main(void) {
  extern volatile uint32_t lp_save[11];
  lp_save[8] = 0;
  PMU(0x178) = 0xFFFFFFFF;
  __asm__ volatile("csrw mcountinhibit, zero\ncsrw mscratch, zero");
  for (uint32_t last = 0;;) {
    uint32_t next;
    while ((next = MAIL->stop) == last) {
    }
    last = next;
    for (uint32_t i = 0; i < 4; ++i) {
      MAIL->pairs[i] = ((uint32_t (*)(void))(uintptr_t)SEQUENCE)();
    }
    MAIL->step = last;
  }
}
