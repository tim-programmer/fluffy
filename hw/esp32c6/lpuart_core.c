// SPDX-License-Identifier: Apache-2.0
// The LP core's half of the LP UART probe. lpuart.c lists the tags.
#include "lpuart.h"

extern volatile uint32_t lp_save[11];
void lp_main(void);
void lp_fatal(void);

#define CSR_READ(name)                                  \
  ({                                                    \
    uint32_t value_;                                    \
    __asm__ volatile("csrr %0, " #name : "=r"(value_)); \
    value_;                                             \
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

// An interrupt for three bytes, that the LP core itself sends.
static void interrupt(void) {
  lp_save[7] = lp_save[3] = 0;
  CONF1 = LIMITS(3, 0);
  INT_CLR = 0xFFFFFFFF;
  INT_ENA = kRxFull;
  CSR_WRITE(mie, 1u << 30);
  FIFO = 'a';
  FIFO = 'b';
  spin(1200);
  put(0x60000000, INT_ST);
  put(0x60000001, CSR_READ(mip));
  put(0x60000002, SOURCES);
  FIFO = 'c';
  spin(1200);
  put(0x60000003, INT_ST);
  put(0x60000004, CSR_READ(mip));
  put(0x60000005, SOURCES);
  CSR_WRITE(mstatus, 0x1808);
  spin(100);
  CSR_WRITE(mstatus, 0x1800);
  put(0x60000006, lp_save[7]);
  put(0x60000007, lp_save[3]);
  put(0x60000008, lp_save[2]);
  put(0x60000009, lp_save[9]);
  put(0x6000000A, lp_save[10]);
  uint32_t text = 0;
  while (received()) text = text << 8 | FIFO;
  put(0x6000000B, text);
  INT_CLR = kRxFull;
  spin(20);
  put(0x6000000C, SOURCES);
  INT_ENA = 0;
}

// Woken from WFI for each of the bytes that the HP CPU sends, which come 200 us apart.
static void wfi(void) {
  CONF1 = LIMITS(1, 0);
  INT_CLR = 0xFFFFFFFF;
  INT_ENA = kRxFull;
  CSR_WRITE(mie, 1u << 30);
  MAIL->step = 1;
  uint32_t text = 0, times = 0;
  for (uint32_t bytes = 0; bytes < 4; ++times) {
    __asm__ volatile("wfi");
    for (; received(); ++bytes) text = text << 8 | FIFO;
    INT_CLR = kRxFull;
    spin(20);
  }
  INT_ENA = 0;
  put(0x61000000, text);
  put(0x61000001, times);
}

void lp_main(void) {
  lp_save[8] = 0;
  MAIL->boots = MAIL->boots + 1;
  switch (MAIL->stage) {
    case kUartInterrupt:
      PMU(0x178) = 0xFFFFFFFF;
      interrupt();
      break;
    case kUartWfi:
      PMU(0x178) = 0xFFFFFFFF;
      wfi();
      break;
    case kUartWake:
      break;  // Only counts its starts.
  }
  finish(1);
}
