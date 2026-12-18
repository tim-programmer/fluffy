// SPDX-License-Identifier: Apache-2.0
//
// Runs each case in cases.S and records what it returns.
#include <stdint.h>

#define CASES 13
extern uint32_t isb_ran_then_skip(void), dsb_ran_then_skip(void), dmb_ran_then_skip(void),
    isb_skipped_then_skip(void), dsb_skipped_then_skip(void), dmb_skipped_then_skip(void),
    isb_skipped_then_run(void), isb_skipped_then_two(void), and_skipped_then_skip(void),
    nop_skipped_then_skip(void), isb_ran_then_skip_run(void), isb_ran_then_skip_skip(void),
    isb_ran_last(void);

__attribute__((section(".results"))) volatile uint32_t results[CASES];

int main(void) {
  uint32_t (*const cases[CASES])(void) = {
      isb_ran_then_skip,     dsb_ran_then_skip,     dmb_ran_then_skip,     isb_skipped_then_skip,
      dsb_skipped_then_skip, dmb_skipped_then_skip, isb_skipped_then_run,  isb_skipped_then_two,
      and_skipped_then_skip, nop_skipped_then_skip, isb_ran_then_skip_run, isb_ran_then_skip_skip,
      isb_ran_last};
  for (uint32_t i = 0; i < CASES; ++i) results[i] = cases[i]();
  return 0;
}
