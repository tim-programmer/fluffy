// SPDX-License-Identifier: Apache-2.0
// Times that the other LP probes leave out, in cycles of the HP CPU: its loads from and stores to
// the LP domain's devices, stores to the LP UART's full FIFO, single frames of the LP UART, and how
// soon the PMU shows that the LP core sleeps. The LP core's half is lpuart_core.c, which only
// counts its start in a stage that it does not know. It writes (tag, value) pairs to `signature`,
// and ends at `done`, as the CPU probe does.
//
// Tags:
//   0x7100_0nnf  device nn of `devices`, or 0F for LP SRAM without its fast mode: f = 0 four loads,
//   1 twenty, 2 four stores and 3 twenty 0x7200_00nn  from store nn to a FIFO that fills up to the
//   next one 0x7300_0dnn  frame nn with divider d, from the store to the byte in the receiver's
//   FIFO, and 0x7310_0dnn  to TX_DONE, both seen by a loop 0x7400_00nn  PWR0's two flags, in the
//   top byte, and when they were read, after the LP core's last
//                store before it asks for sleep
//   0x7FFF_FFFF  0x600DF00D, the end
#include "lp_host.h"
#include "lpuart.h"

#define LPPERI_RESET REG(0x600B2804u)
#define kUartBit (1u << 26)
#define kConf0 0x0010101Cu  // Eight bits, one stop bit and loopback.
#define kFifoResets (3u << 22)

static uint32_t cycles(void) {
  uint32_t value;
  __asm__ volatile("csrr %0, 0x7E2" : "=r"(value));
  return value;
}

#define LOADS "lw t0, 0(%1)\nlw t0, 0(%1)\nlw t0, 0(%1)\nlw t0, 0(%1)\n"
#define STORES "sw %2, 0(%1)\nsw %2, 0(%1)\nsw %2, 0(%1)\nsw %2, 0(%1)\n"
#define TIME(body)                                            \
  ({                                                          \
    uint32_t from_;                                           \
    __asm__ volatile("fence\ncsrr %0, 0x7E2\n" body "fence\n" \
                     : "=&r"(from_)                           \
                     : "r"(at), "r"(value)                    \
                     : "t0", "memory");                       \
    cycles() - from_;                                         \
  })

// HP SRAM, LP SRAM and UART0 to compare with, then the devices. Each is a register that does
// nothing.
static const uint32_t devices[] = {0x4080C000, 0x50003F00, 0x60000014, 0x600B0174,
                                   0x600B0408, 0x600B0C08, 0x600B1048, 0x600B1414,
                                   0x600B2810, 0x600B3404, 0x600B3804, 0x60099804};

static void __attribute__((noinline)) accesses(uint32_t n, uint32_t at) {
  const uint32_t value = REG(at), tag = 0x71000000 | n << 4;
  uint32_t took[4];
  for (uint32_t pass = 0; pass < 2; ++pass) {  // The first fills the cache.
    took[0] = TIME(LOADS);
    took[1] = TIME(LOADS LOADS LOADS LOADS LOADS);
    took[2] = TIME(STORES);
    took[3] = TIME(STORES STORES STORES STORES STORES);
  }
  for (uint32_t i = 0; i < 4; ++i) put(tag | i, took[i]);
}

static void update(void) {
  UPDATE = 1;
  while (UPDATE & 1) {
  }
}

static void configure(uint32_t divider) {
  LPPERI_RESET = LPPERI_RESET | kUartBit;
  LPPERI_RESET = LPPERI_RESET & ~kUartBit;
  CONF0 = kConf0;
  CLKDIV = divider;
  update();
  wait_us(300);
  CONF0 = kConf0 | kFifoResets;
  update();
  CONF0 = kConf0;
  update();
  wait_us(300);
  INT_CLR = 0xFFFFFFFF;
}

int main(void) {
  signature[0] = 0;
  __asm__ volatile("csrw 0x7E0, %0\ncsrw 0x7E1, %0" ::"r"(1));
  allow(3);
  for (uint32_t n = 0; n < sizeof devices / sizeof devices[0]; ++n) accesses(n, devices[n]);
  allow(0);
  accesses(15, 0x50003F00);

  configure(25);
  static uint32_t when[41];
  for (uint32_t i = 0; i < 41; ++i) when[i] = cycles(), FIFO = i;
  for (uint32_t i = 0; i < 40; ++i) put(0x72000000 | i, when[i + 1] - when[i]);

  static const uint16_t dividers[] = {25, 50, 100, 200, 400};
  for (uint32_t d = 0; d < 5; ++d) {
    configure(dividers[d]);
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t from = cycles();
      FIFO = 0x55;
      while (received() == 0) {
      }
      const uint32_t arrived = cycles();
      while ((INT_RAW & kTxDone) == 0) {
      }
      const uint32_t done = cycles();
      (void)FIFO;
      INT_CLR = kTxDone;
      put(0x73000000 | d << 8 | i, arrived - from);
      put(0x73100000 | d << 8 | i, done - from);
      wait_us(50 + 7 * i);
    }
  }

  load();
  allow(0);
  for (uint32_t i = 0; i < 24; ++i) {
    PMU(0x178) = 0xFFFFFFFF;
    MAIL->boots = 0;
    start_stage(99);
    while (MAIL->boots == 0) {
    }
    PMU(0x178) = 0xFFFFFFFF;
    while (MAIL->done == 0) {
    }
    const uint32_t from = cycles();
    for (volatile uint32_t n = 0; n < i; ++n) {
    }
    const uint32_t flags = LP_CPU_PWR0 & 3;
    put(0x74000000 | i, flags << 24 | (cycles() - from));
    wait_us(60);
  }
  put_back();
  configure(25);
  LPPERI_RESET = LPPERI_RESET | kUartBit;
  LPPERI_RESET = LPPERI_RESET & ~kUartBit;
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
