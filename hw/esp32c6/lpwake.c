// SPDX-License-Identifier: Apache-2.0
// The probe for what passes between the ESP32-C6's two CPUs: interrupts each way, WFI, how the LP
// core goes to sleep and wakes, the LP timer, and words that both change with atomic instructions.
// lp_start.S and lpwake_core.c are the LP core's half. It writes (tag, value) pairs to `signature`,
// and ends at `done`, as the CPU probe does.
//
// Tags:
//   0x20nn_000f  the LP core's interrupt test nn: f = 0 mip and 1 LPPERI_INTERRUPT_SOURCE before it is
//                on in mie, 2 the interrupts taken, 3 mcause, 4 the vector, and 5 mip and
//                6 the source in the handler; 0x200F the devices' registers
//   0x21nn_0000  whether WFI test nn took an interrupt; 0x22nn what the HP CPU saw of it
//   0x23nn_000f  the LP core's interrupt to the HP CPU
//   0x24nn_000f  sleep test nn, bit 0 of nn PWR0's SLP_STALL_EN and bit 1 its SLP_RESET_EN
//   0x25, 0x26   words changed by both
//   0x27nn_000f  the LP timer
//   0x28nn_000f  times, in cycles of the HP CPU
//   0x7FFF_FFFF  0x600DF00D, the end
#include "lp_host.h"
#include "lpwake.h"

#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define MATRIX_STATUS REG(0x60010134u)
#define PMU_SOURCE 13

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

static void end_stage(uint32_t us) {
  const uint32_t start = now();
  while (MAIL->done == 0 && now() - start < 16 * us) {
  }
  const uint32_t how = MAIL->done;
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(50);
  if (how != 1) put(0x7FFF0000 | MAIL->stage, how << 16 | MAIL->step);
  for (uint32_t i = 0; i < MAIL->count; ++i) put(MAIL->pairs[2 * i], MAIL->pairs[2 * i + 1]);
}

static void to_lp(void) {
  start_stage(kInterrupts);
  for (uint32_t step = 1; step < 3; ++step) {
    if (!reached(step)) break;
    HP_LP_COMM = 1u << 31;
  }
  end_stage(20000);

  start_stage(kWfi);
  for (uint32_t test = 0; test < 3; ++test) {
    if (!reached(1 + test)) break;
    wait_us(100);
    put(0x22000000 | test << 16, LP_CPU_PWR0);
    wait_us(100);
    HP_LP_COMM = 1u << 31;
    wait_us(20);
    put(0x22000001 | test << 16, LP_CPU_PWR0);
    // Whether mcycle went on: how much it counted of about 4000.
    put(0x22000002 | test << 16, MAIL->counter > 2000);
  }
  end_stage(2000);
}

static void to_hp(void) {
  PMU(0x168) = 0xFFFFFFFF;
  PMU(0x164) = 0;
  MATRIX(PMU_SOURCE) = 5;
  REG(0x600C5000) = 1u << 5;       // INTPRI: line 5 on, a level, with priority 1.
  REG(0x600C5004) = 0;
  REG(0x600C500C + 4 * 5) = 1;
  put(0x23000000, PMU(0x15C));
  __asm__ volatile("csrw mie, %0" ::"r"(1u << 5));
  PMU(0x164) = 1u << 29;
  start_stage(kToHp);
  __asm__ volatile("wfi");  // MIE is clear, so it goes on here.
  uint32_t mip;
  __asm__ volatile("csrr %0, mip" : "=r"(mip));
  put(0x23000001, PMU(0x15C));
  put(0x23000002, PMU(0x160));
  put(0x23000003, MATRIX_STATUS);
  put(0x23000004, mip);
  PMU(0x168) = 1u << 29;
  put(0x23000005, PMU(0x15C));
  put(0x23000006, MATRIX_STATUS);
  __asm__ volatile("csrw mie, zero");
  end_stage(1000);
  // The HP CPU can set its own, and the LP core's halves of the register read as zero.
  HP_LP_COMM = 1u << 30;
  put(0x23000007, PMU(0x15C));
  put(0x23000008, HP_LP_COMM);
  PMU(0x168) = 1u << 29;
  PMU(0x164) = 0;
  MATRIX(PMU_SOURCE) = 0;
  REG(0x600C5000) = 0;
}

static void sleeps(void) {
  for (uint32_t how = 0; how < 4; ++how) {
    const uint32_t tag = 0x24000000 | how << 16;
    MAIL->boots = MAIL->counter = 0;
    MAIL->stage = kSleep;
    MAIL->done = MAIL->step = MAIL->count = MAIL->stop = 0;
    LP_CPU_PWR0 = (LP_CPU_PWR0 & ~(3u << 29)) | how << 29;
    LP_CPU_PWR1 = 1;
    HP_LP_COMM = 1u << 31;
    wait_us(500);
    for (uint32_t i = 0; i < 10; ++i) {
      put(tag | i << 4, MAIL->boots);
      put(tag | i << 4 | 1, MAIL->counter);
      put(tag | i << 4 | 2, LP_CPU_PWR0);
      put(tag | i << 4 | 3, PMU(0x16C));
      put(tag | i << 4 | 4, MAIL->done);
      put(tag | i << 4 | 5, LP_CPU_PWR1);
      if (i == 3) HP_LP_COMM = 1u << 31;
      if (i == 7) MAIL->stop = 1;
      wait_us(200);
    }
    for (uint32_t i = 0; i < MAIL->count; ++i) put(MAIL->pairs[2 * i], MAIL->pairs[2 * i + 1]);
    LP_CPU_PWR0 = LP_CPU_PWR0 | 3u << 29;
    LP_CPU_PWR1 = SLEEP_REQUEST;
    wait_us(100);
  }
}

static uint32_t add(volatile uint32_t* word, uint32_t value) {
  uint32_t old;
  __asm__ volatile("amoadd.w %0, %1, (%2)" : "=&r"(old) : "r"(value), "r"(word) : "memory");
  return old;
}

static volatile uint32_t shared __attribute__((aligned(16)));

static void counts(void) {
  volatile uint32_t* const words[] = {&shared, (volatile uint32_t*)0x50003F00};
  for (uint32_t i = 0; i < 2; ++i) {
    *words[i] = 0;
    MAIL->unused = (uint32_t)(uintptr_t)words[i];
    start_stage(kCount);
    if (reached(1)) MAIL->stop = 1;
    for (uint32_t n = 0; n < 20000; ++n) add(words[i], 1);
    end_stage(50000);
    put(0x26000000 | i << 16, *words[i]);

    *words[i] = 0;
    start_stage(kReserve);
    uint32_t added = 0;
    while (MAIL->done == 0 && added < 2000000) added = add(words[i], 0x10000) + 1 != 0 ? added + 1 : 0;
    end_stage(20000);
    put(0x26000001 | i << 16, *words[i] - (added << 16));
  }
}

// LR.W and SC.W with a gap between, on each CPU, while the other changes the word with AMOADD.W.
static void reservation(volatile uint32_t* word, uint32_t place) {
  static uint16_t code[64] __attribute__((aligned(16)));
  MAIL->unused = (uint32_t)(uintptr_t)word;
  start_stage(kReserveFar);
  for (uint32_t i = 0; i < GAPS; ++i) {
    const uint32_t tag = 0x25020000 | place << 12 | i << 4;
    if (!reached(2 * i + 1)) break;
    *word = 0;
    MAIL->stop = 2 * i + 1;
    uint32_t added = 0, longest = 0;
    while (MAIL->step != 2 * i + 2) {
      const uint32_t from = cycles();
      add(word, 0x10000);
      const uint32_t took = cycles() - from;
      longest = took > longest ? took : longest;
      ++added;
    }
    const uint32_t failures = MAIL->counter;
    put(tag, failures);
    put(tag | 1, *word - (added << 16) - (200 - failures));  // Updates lost.
    put(tag | 2, longest);
    put(tag | 3, added);
    MAIL->stop = 2 * i + 2;
  }
  end_stage(1000);
  start_stage(kDisturb);
  for (uint32_t i = 0; i < GAPS; ++i) {
    const uint32_t tag = 0x25030000 | place << 12 | i << 4;
    if (!reached(2 * i + 1)) break;
    wait_us(20);
    *word = 0;
    const uint32_t failures = far_adds(code, word, gaps[i], 1000);
    MAIL->stop = 2 * i + 1;
    if (!reached(2 * i + 2)) break;
    put(tag, failures);
    put(tag | 1, (*word & 0xFFFF) - (1000 - failures));
    put(tag | 3, MAIL->counter);
    MAIL->stop = 2 * i + 2;
  }
  end_stage(1000);
}

static uint32_t lp_time(void) {
  REG(0x600B0C10) = 1u << 28;
  return REG(0x600B0C14);
}

static void timer(void) {
  // Its rate, in counts in 10 ms, and its registers.
  static const uint16_t offsets[] = {0x00, 0x04, 0x08, 0x0C, 0x10, 0x24, 0x28, 0x2C, 0x30,
                                     0x34, 0x38, 0x3C, 0x40, 0x44, 0x3FC};
  for (uint32_t i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
    put(0x27000000 | offsets[i], REG(0x600B0C00 + offsets[i]));
  }
  const uint32_t from = lp_time();
  wait_us(10000);
  put(0x27010000, lp_time() - from);
  put(0x27010001, REG(0x600B0C1C) != 0);  // The second buffer.
  // The LP core woken by the timer's second target.
  MAIL->boots = MAIL->done = MAIL->count = 0;
  MAIL->stage = kTimerWake;
  REG(0x600B0C44) = 0xC0000000;
  LP_CPU_PWR1 = 1u << 4;
  const uint32_t at = lp_time() + 300;
  REG(0x600B0C08) = at;
  REG(0x600B0C0C) = 1u << 31;
  wait_us(500);
  put(0x27020000, MAIL->boots);
  const uint32_t start = now();
  while (MAIL->done == 0 && now() - start < 16 * 10000) {
  }
  put(0x27020001, lp_time() - at < 20);
  wait_us(1000);
  put(0x27020002, MAIL->boots != 0);
  put(0x27020003, MAIL->boots > 1);  // The interrupt is still raw, so it wakes again and again?
  put(0x27020004, REG(0x600B0C38));
  REG(0x600B0C44) = 1u << 31;
  wait_us(100);
  const uint32_t boots = MAIL->boots;
  wait_us(500);
  put(0x27020005, MAIL->boots != boots);
  put(0x27020006, REG(0x600B0C38));
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(100);
}

static void times(void) {
  // From the HP CPU's request to the LP core's first store, where it counts its starts, and from
  // its request for sleep to LP_CPU_STALL_RDY.
  for (uint32_t i = 0; i < 6; ++i) {
    MAIL->boots = 0;
    MAIL->done = 0;
    MAIL->stage = kTimerWake;
    LP_CPU_PWR1 = 1;
    const uint32_t start = cycles();
    HP_LP_COMM = 1u << 31;
    while (MAIL->boots == 0 && cycles() - start < 100000) {
    }
    const uint32_t started = cycles();
    while (MAIL->done == 0 && cycles() - start < 100000) {
    }
    const uint32_t ended = cycles();
    while ((LP_CPU_PWR0 & 3) == 0 && cycles() - start < 100000) {
    }
    const uint32_t asleep = cycles();
    put(0x28000000 | i << 16, started - start);
    put(0x28000001 | i << 16, asleep - ended);
    put(0x28000002 | i << 16, LP_CPU_PWR0);
    wait_us(50 + 7 * i);
  }
}

int main(void) {
  signature[0] = 0;
  __asm__ volatile("csrw 0x7E0, %0\ncsrw 0x7E1, %0" ::"r"(1));
  load();
  allow(0);
  PMU(0x168) = 0xFFFFFFFF;
  PMU(0x178) = 0xFFFFFFFF;
  to_lp();
  to_hp();
  sleeps();
  counts();
  reservation(&shared, 0);
  reservation((volatile uint32_t*)0x50003F00, 1);
  timer();
  times();
  put_back();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
