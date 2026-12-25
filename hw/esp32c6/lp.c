// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6's LP core: how it starts, its CSRs, traps, atomics, what it can reach,
// and its clock. This half runs on the HP CPU. It copies lp_core.c's half to LP SRAM and starts it
// once for each stage, so that one that hangs does not end the others. It writes (tag, value) pairs
// to `signature`, and ends at `done`, as the CPU probe does.
//
// Tags of the HP CPU:
//   0x01nn_0000  register nn of `watched`, before anything is written
//   0x02ss_000f  stage ss: f = 0 how it ended (0 if it did not), 1 LP_CPU_PWR0 while it runs, 2 and
//                3 PWR0 and PWR1 after it, 4 PMU_LP_INT_RAW, 5 how often it has started,
//                6 the step it had come to, if it did not end
//   0x04nn_000f  start test nn, each a stage that only counts its start: bit 0 of nn leaves LP SRAM
//                in the HP CPU's fast mode, bit 1 the LP core in REE2 mode, as both are at reset, and
//                bit 2 turns the APMs' filters off: f = 0 its starts, 1 LP_AON_LPBUS,
//                2 the state of the PMU's sleep, 3 what LP_APM0 and 4 what LP_APM refused
//   0x03ss_000f  clock setting ss: the LP core's cycles in 10 ms, twice
//   0x7FFF_FFFF  0x600DF00D, the end
// Tags of the LP core:
//   0x20, 0x21   000r registers, with mtvec in place of x0, and 1ccc CSRs, at the first two starts
//   0x2200_0ccc  CSR ccc, if reading it does not trap; 0x23 the trap of one that does
//   0x24pp_0ccc  CSR ccc after writing pattern pp
//   0x25 to 0x2C an instruction's result, trap count, mcause, mepc, mtval, mstatus and vector
#include "lp_host.h"

static void end_stage(uint32_t stage, uint32_t us) {
  const uint32_t tag = 0x02000000 | stage << 16;
  const uint32_t start = now();
  const uint32_t running = LP_CPU_PWR0;
  while (MAIL->done == 0 && now() - start < 16 * us) {
  }
  const uint32_t how = MAIL->done;
  if (how == 0) LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(100);
  put(tag, how);
  put(tag | 1, running);
  put(tag | 2, LP_CPU_PWR0);
  put(tag | 3, LP_CPU_PWR1);
  put(tag | 4, PMU(0x16C));
  put(tag | 5, MAIL->boots);
  if (how == 0) put(tag | 6, MAIL->step);
  for (uint32_t i = 0; i < MAIL->count; ++i) put(MAIL->pairs[2 * i], MAIL->pairs[2 * i + 1]);
}

static void start_test(uint32_t how) {
  const uint32_t tag = 0x04000000 | how << 16;
  allow(how);
  REG(0x600998CC) = 1;  // Forget what the APMs refused.
  REG(0x600B38CC) = 1;
  MAIL->boots = 0;
  start_stage(kNothing);
  wait_us(2000);
  put(tag, MAIL->boots);
  put(tag | 1, LPBUS);
  put(tag | 2, LP_CPU_PWR0);
  put(tag | 3, REG(0x600998C8));
  put(tag | 4, REG(0x600B38C8));
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(100);
}

static void clock(uint32_t setting) {
  start_stage(kClock);
  wait_us(500);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t from = MAIL->counter;
    wait_us(10000);
    put(0x03000000 | setting << 16 | i, MAIL->counter - from);
  }
  MAIL->stop = 1;
  end_stage(kClock, 1000);
}

int main(void) {
  static const uint32_t watched[] = {
      0x600B017C, 0x600B0180, 0x600B016C, 0x600B0174, 0x600B015C, 0x600B0164,  // PMU
      0x600B0400, 0x600B0404, 0x600B0408, 0x600B040C,                          // LP_CLKRST
      0x600B1048, 0x600B1050,                                                  // LP_AON
      0x600B2800, 0x600B2804, 0x600B280C, 0x600B2810, 0x600B281C, 0x600B2820,  // LPPERI
      0x600B3400, 0x600B38C4, 0x600998C4,                                      // LP_TEE and the APMs
  };
  signature[0] = 0;
  for (uint32_t i = 0; i < sizeof watched / sizeof watched[0]; ++i) {
    put(0x01000000 | i << 16, REG(watched[i]));
  }
  load();
  for (uint32_t how = 0; how < 8; ++how) start_test(how);
  allow(0);
  MAIL->boots = 0;
  for (uint32_t stage = 0; stage < kClock; ++stage) {
    start_stage(stage);
    end_stage(stage, 40000);
  }
  const uint32_t selected = REG(0x600B0400);
  clock(0);
  REG(0x600B0400) = selected ^ 1u << 2;  // The other fast clock.
  clock(1);
  REG(0x600B0400) = selected;
  for (uint32_t i = 0; i < PLACES; ++i) {
    start_stage(kPlaces + i);
    end_stage(kPlaces + i, 2000);
  }
  put_back();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
