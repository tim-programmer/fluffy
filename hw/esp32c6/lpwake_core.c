// SPDX-License-Identifier: Apache-2.0
// The LP core's half of the wake probe. lpwake.c lists the tags.
#include "lp.h"
#include "lpwake.h"

extern volatile uint32_t lp_save[11];
void lp_main(void);
void lp_fatal(void);

#define CSR_READ(name)                                   \
  ({                                                     \
    uint32_t value_;                                     \
    __asm__ volatile("csrr %0, " #name : "=r"(value_));  \
    value_;                                              \
  })
#define CSR_WRITE(name, value) __asm__ volatile("csrw " #name ", %0" ::"r"(value) : "memory")
#define SOURCES REG(0x600B2820)

static void put(uint32_t tag, uint32_t value) {
  const uint32_t n = MAIL->count;
  MAIL->pairs[2 * n] = tag;
  MAIL->pairs[2 * n + 1] = value;
  MAIL->count = n + 1;
}

static void finish(uint32_t how) {
  PMU(0x178) = 0xFFFFFFFF;
  PMU(0x174) = 0;
  MAIL->done = how;
  LP_CPU_PWR1 = LP_CPU_PWR1 | SLEEP_REQUEST;
  for (;;) {
  }
}

void lp_fatal(void) {
  for (unsigned i = 2; i < 7; ++i) put(0x7FFFFFF0 | i, lp_save[i]);
  finish(2);
}

static void spin(uint32_t cycles) {
  const uint32_t start = CSR_READ(mcycle);
  while (CSR_READ(mcycle) - start < cycles) {
  }
}

static void say(uint32_t step) { MAIL->step = step; }

// Interrupts from one source: pending before mie has them, taken once it has, and gone again.
static void taken(uint32_t tag, uint32_t mie) {
  lp_save[7] = 0;
  lp_save[3] = 0;
  put(tag, CSR_READ(mip));
  put(tag | 1, SOURCES);
  CSR_WRITE(mie, mie);
  CSR_WRITE(mstatus, 0x1808);
  spin(100);
  CSR_WRITE(mstatus, 0x1800);
  CSR_WRITE(mie, 0);
  put(tag | 2, lp_save[7]);
  put(tag | 3, lp_save[3]);
  put(tag | 4, lp_save[2]);
  put(tag | 5, lp_save[9]);
  put(tag | 6, lp_save[10]);
}

static void interrupts(void) {
  PMU(0x178) = 0xFFFFFFFF;
  taken(0x20000000, 0xFFFFFFFF);  // Nothing.
  PMU(0x174) = 1u << 31;
  say(1);  // Now the HP CPU asks for one.
  spin(4000);
  put(0x200F0000, PMU(0x16C));
  put(0x200F0001, PMU(0x170));
  taken(0x20010000, 0xFFFFFFFF);
  taken(0x20020000, 1u << 30);
  taken(0x20030000, ~(1u << 30));
  PMU(0x178) = 1u << 31;
  spin(100);
  taken(0x20040000, 0xFFFFFFFF);
  PMU(0x174) = 0;
  say(2);  // Again, with the PMU's enable off.
  spin(4000);
  taken(0x20050000, 0xFFFFFFFF);
  PMU(0x178) = 1u << 31;
  // The LP timer's two interrupts for the LP core, by its second target.
  REG(0x600B0C44) = 0xC0000000;
  REG(0x600B0C40) = 1u << 31;
  REG(0x600B0C10) = 1u << 28;
  const uint32_t time = REG(0x600B0C14);
  REG(0x600B0C08) = time + 20;
  REG(0x600B0C0C) = 1u << 31 | (REG(0x600B0C18) & 0xFFFF);
  put(0x200F0002, REG(0x600B0C38));
  spin(20000);
  put(0x200F0003, REG(0x600B0C38));
  put(0x200F0004, REG(0x600B0C3C));
  put(0x200F0005, REG(0x600B0C28));
  put(0x200F0006, REG(0x600B0C0C));
  taken(0x20060000, 0xFFFFFFFF);
  REG(0x600B0C44) = 1u << 31;
  put(0x200F0007, REG(0x600B0C38));
  spin(100);
  taken(0x20070000, 0xFFFFFFFF);
  REG(0x600B0C40) = 0;
  // The LP UART's, "transmit FIFO empty", which is raw from the start.
  REG(0x600B140C) = 2;
  put(0x200F0008, REG(0x600B1404));
  taken(0x20080000, 0xFFFFFFFF);
  REG(0x600B140C) = 0;
}

// WFI with something pending: with MIE clear and set, and with the interrupt off in mie.
static void wfi(void) {
  PMU(0x178) = 0xFFFFFFFF;
  PMU(0x174) = 1u << 31;
  for (uint32_t test = 0; test < 3; ++test) {
    lp_save[7] = 0;
    CSR_WRITE(mie, test == 2 ? 0 : 1u << 30);
    if (test == 1) CSR_WRITE(mstatus, 0x1808);
    say(1 + test);  // The HP CPU asks 200 us after it sees this. Not for the last test's.
    const uint32_t before = CSR_READ(mcycle);
    __asm__ volatile("wfi");
    const uint32_t after = CSR_READ(mcycle);
    CSR_WRITE(mstatus, 0x1800);
    CSR_WRITE(mie, 0);
    MAIL->counter = after - before;
    put(0x21000000 | test << 16, lp_save[7]);
    PMU(0x178) = 1u << 31;
    spin(2000);
  }
}

static uint32_t add(volatile uint32_t* word, uint32_t value) {
  uint32_t old;
  __asm__ volatile("amoadd.w %0, %1, (%2)" : "=&r"(old) : "r"(value), "r"(word) : "memory");
  return old;
}

void lp_main(void) {
  lp_save[8] = 0;
  MAIL->boots = MAIL->boots + 1;
  switch (MAIL->stage) {
    case kInterrupts: interrupts(); break;
    case kWfi: wfi(); break;
    case kToHp:
      PMU(0x178) = 0xFFFFFFFF;
      spin(4000);  // The HP CPU waits in WFI by now.
      HP_LP_COMM = 1u << 30;
      break;
    case kSleep:
      // Asks for sleep, then counts. The HP CPU looks at how far it comes, wakes it and looks again.
      PMU(0x178) = 0xFFFFFFFF;
      LP_CPU_PWR1 = 1 | SLEEP_REQUEST;
      for (uint32_t n = 1;; ++n) {
        MAIL->counter = n;
        if (MAIL->stop != 0) break;
      }
      break;
    case kTimerWake: PMU(0x178) = 0xFFFFFFFF; break;
    case kCount:
      for (uint32_t* word = (uint32_t*)MAIL->unused;;) {
        PMU(0x178) = 0xFFFFFFFF;
        MAIL->step = 1;
        while (MAIL->stop == 0) {
        }
        for (uint32_t i = 0; i < 20000; ++i) add(word, 1);
        break;
      }
      break;
    case kReserveFar: {
      volatile uint32_t* const word = (volatile uint32_t*)MAIL->unused;
      static uint16_t code[64] __attribute__((aligned(16)));
      PMU(0x178) = 0xFFFFFFFF;
      for (uint32_t i = 0; i < GAPS; ++i) {
        put(0x25010000 | i << 8, far_adds(code, word, gaps[i], 1));
        MAIL->step = 2 * i + 1;  // Now the HP CPU disturbs it, until the next step.
        while (MAIL->stop != 2 * i + 1) {
        }
        MAIL->counter = far_adds(code, word, gaps[i], 200);
        MAIL->step = 2 * i + 2;
        while (MAIL->stop != 2 * i + 2) {
        }
      }
      break;
    }
    case kDisturb: {
      // The other way round.
      volatile uint32_t* const word = (volatile uint32_t*)MAIL->unused;
      PMU(0x178) = 0xFFFFFFFF;
      for (uint32_t i = 0; i < GAPS; ++i) {
        MAIL->step = 2 * i + 1;
        uint32_t added = 0;
        while (MAIL->stop != 2 * i + 1) add(word, 0x10000), ++added;
        MAIL->counter = added;
        MAIL->step = 2 * i + 2;
        while (MAIL->stop != 2 * i + 2) {
        }
      }
      break;
    }
    case kReserve: {
      // LR.W, a while for the HP CPU to write in, and SC.W.
      volatile uint32_t* const word = (volatile uint32_t*)MAIL->unused;
      uint32_t failures = 0;
      PMU(0x178) = 0xFFFFFFFF;
      for (uint32_t i = 0; i < 2000; ++i) {
        uint32_t old, failed;
        __asm__ volatile(
            "lr.w %0, (%2)\naddi %0, %0, 1\nsc.w %1, %0, (%2)"
            : "=&r"(old), "=&r"(failed) : "r"(word) : "memory");
        if (failed != 0) ++failures, --i;
      }
      put(0x25000000, failures != 0);
      break;
    }
  }
  finish(1);
}
