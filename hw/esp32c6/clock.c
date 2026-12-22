// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6's clock registers, PCR at 0x60096000: which settings give the CPU,
// UART0 and the system timer which rates, and what gating and resetting a device does. It
// writes (tag, value) pairs to `signature`, and ends at `done`, as the CPU probe does.
//
// Tags:
//   0x1000_0rrr  register rrr at a reset halt, and 0x1vvv_0rrr after a write
//   0x20nn_000f  CPU setting nn: f = 0 its MHz, 1 the bit time of UART0 at divider 40 in half
//                ticks of the system timer, 2 SYSCLK_CONF, 3 CPU_FREQ_CONF
//   0x30nn_0000  UART clock setting nn: the same bit time
//   0x40nn_00ff  gate and reset tests, described where they are made
//   0x7FFF_FFFF  0x600DF00D, the end
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define PCR(offset) REG(0x60096000u + (offset))
#define UART(offset) REG(0x60000000u + (offset))
#define TIMER(offset) REG(0x6000A000u + (offset))
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define UART_CONF PCR(0x00)
#define UART_SCLK PCR(0x04)
#define TIMER_CONF PCR(0x54)
#define TIMER_FUNC PCR(0x58)
#define MATRIX_CONF PCR(0x90)
#define SYSCLK PCR(0x110)
#define CPU_FREQ PCR(0x118)

static void put(uint32_t tag, uint32_t value) {
  uint32_t n = signature[0];
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
  for (;;) {
  }
}

static uint32_t cycles(void) {
  uint32_t value;
  __asm__ volatile("csrr %0, 0x7E2" : "=r"(value));
  return value;
}

// The system timer's counter 0, at 16 MHz.
static uint32_t now(void) {
  TIMER(0x04) = 1u << 30;
  while ((TIMER(0x04) & 1u << 29) == 0) {
  }
  return TIMER(0x44);
}
static void spin(uint32_t count) {
  for (volatile uint32_t i = 0; i < count; ++i) {
  }
}

static uint32_t cpu_mhz(void) {
  const uint32_t start = now(), first = cycles();
  uint32_t end;
  do end = now();
  while (end - start < 16000);
  const uint32_t ran = cycles() - first;
  return (ran * 16 + (end - start) / 2) / (end - start);
}

static void uart_setup(uint32_t divider) {
  UART(0x14) = divider;
  UART(0x20) = 0x0010001Cu | 1u << 12 | 3u << 22;
  UART(0x98) = 1;
  spin(200);
  UART(0x20) = 0x0010001Cu | 1u << 12;
  UART(0x98) = 1;
  spin(200);
  UART(0x10) = 0xFFFFFFFF;
}

// Half ticks for each bit, or 0 if nothing is sent. 60 bytes are 600 bits.
static uint32_t bit_time(void) {
  uart_setup(40);
  const uint32_t start = now();
  for (unsigned i = 0; i < 60; ++i) UART(0) = 0x55;
  while ((UART(0x04) & 1u << 14) == 0) {
    if (now() - start > 160000) return 0;
  }
  return ((now() - start) * 2 + 300) / 600;
}

int main(void) {
  signature[0] = 0;
  __asm__ volatile("csrwi 0x7E0, 1\ncsrwi 0x7E1, 1");  // mpccr counts cycles.
  static const uint16_t regs[] = {0x000, 0x004, 0x008, 0x054, 0x058, 0x090, 0x110,
                                  0x118, 0x11C, 0x120, 0x124, 0x128, 0x130, 0x134};
  for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
    put(0x10000000 | regs[i], PCR(regs[i]));
  }
  // Which bits of the clock registers can be written.
  static const struct {
    uint16_t reg;
    uint32_t value;
  } writes[] = {{0x000, 0xFFFFFFFD}, {0x004, 0xFFFFFFFF}, {0x054, 0xFFFFFFFD}, {0x058, 0xFFEFFFFF},
                {0x090, 0xFFFFFFFD}, {0x118, 0x00000303}, {0x11C, 0x00000707}, {0x120, 0x00000303}};
  for (unsigned i = 0; i < sizeof writes / sizeof writes[0]; ++i) {
    const uint32_t old = PCR(writes[i].reg);
    PCR(writes[i].reg) = writes[i].value;
    put(0x11000000 | writes[i].reg, PCR(writes[i].reg));
    PCR(writes[i].reg) = old;
  }
  const uint32_t sclk = UART_SCLK;
  put(0x20FF0000, cpu_mhz());
  put(0x20FF0001, bit_time());

  // {source, CPU_FREQ_CONF}
  static const uint32_t settings[][2] = {
      {1, 0x00000000}, {1, 0x00000100}, {1, 0x00000300}, {1, 0x00010000},
      {1, 0x00010100}, {0, 0x00000000}, {0, 0x00000001}, {0, 0x00000003},
      {0, 0x00000300}, {1, 0x00000103}, {1, 0x00000200}, {0, 0x00000002},
  };
  const uint32_t before_source = SYSCLK, before_freq = CPU_FREQ;
  for (unsigned i = 0; i < sizeof settings / sizeof settings[0]; ++i) {
    CPU_FREQ = settings[i][1];
    SYSCLK = (before_source & ~0x30000u) | settings[i][0] << 16;
    spin(100);
    CPU_FREQ = settings[i][1];  // Again, in case it matters which comes first.
    spin(100);
    put(0x20000000 | i << 16, cpu_mhz());
    put(0x20000001 | i << 16, bit_time());
    put(0x20000002 | i << 16, SYSCLK);
    put(0x20000003 | i << 16, CPU_FREQ);
  }
  CPU_FREQ = before_freq;
  SYSCLK = before_source;
  spin(100);

  // UART0's source and divider: num + 1 + b / a.
#define SCLK(sel, num, b, a) (1u << 22 | (sel) << 20 | (num) << 12 | (b) << 6 | (a))
  static const uint32_t uart_clocks[] = {
      SCLK(3u, 0u, 0u, 0u), SCLK(1u, 0u, 0u, 0u),
      SCLK(1u, 1u, 0u, 0u), SCLK(1u, 3u, 0u, 0u),
      SCLK(3u, 1u, 0u, 0u), SCLK(1u, 1u, 1u, 2u),
      SCLK(1u, 1u, 1u, 4u), SCLK(1u, 1u, 3u, 4u),
      SCLK(3u, 0u, 1u, 2u), SCLK(1u, 1u, 4u, 2u),
      SCLK(1u, 1u, 1u, 0u), SCLK(1u, 1u, 0u, 5u),
      SCLK(0u, 0u, 0u, 0u), SCLK(3u, 0u, 0u, 0u) & ~(1u << 22),
  };
  for (unsigned i = 0; i < sizeof uart_clocks / sizeof uart_clocks[0]; ++i) {
    UART_SCLK = uart_clocks[i];
    spin(100);
    put(0x30000000 | i << 16, bit_time());
    put(0x30000001 | i << 16, UART(0x98));  // Whether the update is still waiting.
    UART_SCLK = sclk;
    spin(2000);
  }

  // UART0 without its bus clock: a register read and written.
  uart_setup(40);
  UART(0x0C) = 0x5;
  UART_CONF = 0;
  put(0x40000000, UART(0x0C));
  UART(0x0C) = 0xA;
  UART_CONF = 1;
  put(0x40000001, UART(0x0C));
  // Reset: held, then let go. A byte waits in the receive FIFO first.
  UART(0) = 0x33;
  spin(2000);
  put(0x40010000, UART(0x1C) & 0xFF);
  UART_CONF = 3;
  put(0x40010001, UART(0x0C));
  UART(0x0C) = 0x7;
  UART_CONF = 1;
  static const uint8_t uart_regs[] = {0x04, 0x0C, 0x14, 0x1C, 0x20, 0x24, 0x64};
  for (unsigned i = 0; i < sizeof uart_regs; ++i)
    put(0x40020000 | uart_regs[i], UART(uart_regs[i]));

  // The system timer likewise.
  TIMER(0x28) = 0x1234;
  TIMER_CONF = 0;
  put(0x40030000, TIMER(0x28));
  TIMER(0x28) = 0x5678;
  TIMER_CONF = 1;
  put(0x40030001, TIMER(0x28));
  // Without its own clock the counter stops.
  uint32_t a = now();
  TIMER_FUNC &= ~(1u << 22);
  spin(3000);
  TIMER_FUNC |= 1u << 22;
  uint32_t b = now();
  put(0x40040000, b - a < 200);
  put(0x40040001, now() - b < 200);
  // With the other source, the 17.5 MHz oscillator, it only comes close.
  put(0x40050000, TIMER_FUNC);
  spin(20000);
  put(0x40060000, now() > 1000);
  TIMER_CONF = 3;
  put(0x40060001, TIMER(0x28));
  TIMER_CONF = 1;
  spin(1000);
  put(0x40060002, TIMER(0x00));
  put(0x40060003, TIMER(0x28));
  put(0x40060004, now() < 1000);
  put(0x40060005, TIMER(0x34));
  // The CPU's divider for the crystal, with the bus's.
  static const uint8_t slow[][2] = {{0, 1}, {1, 1}, {1, 3}, {3, 3}, {3, 7}, {1, 0}};
  TIMER(0x00) = 1u << 30;
  SYSCLK = before_source & ~0x30000u;
  const uint32_t bus = PCR(0x11C);
  for (unsigned i = 0; i < sizeof slow / sizeof slow[0]; ++i) {
    PCR(0x11C) = (bus & ~0xFFu) | slow[i][1];
    CPU_FREQ = (before_freq & ~0xFFu) | slow[i][0];
    spin(100);
    put(0x40080000 | i << 8, cpu_mhz());
    put(0x40080001 | i << 8, PCR(0x11C));
  }
  PCR(0x11C) = bus;
  CPU_FREQ = before_freq;
  SYSCLK = before_source;

  // The interrupt matrix.
  const uint32_t route = MATRIX(43);
  MATRIX(43) = 9;
  MATRIX_CONF = 0;
  put(0x40070000, MATRIX(43));
  MATRIX(43) = 11;
  MATRIX_CONF = 1;
  put(0x40070001, MATRIX(43));
  MATRIX_CONF = 3;
  put(0x40070002, MATRIX(43));
  MATRIX_CONF = 1;
  put(0x40070003, MATRIX(43));
  MATRIX(43) = route;
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
