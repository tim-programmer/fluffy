// SPDX-License-Identifier: Apache-2.0
// The low byte of the input pins selects a test at boot. Zero is interactive.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define PINS REG(0x40005000)
#define UART_DATA REG(0x40004000)
#define UART_STATE REG(0x40004004)
#define UART_CTRL REG(0x40004008)
#define ISER REG(0xE000E100)
// Reserved scratch word in RAM, outside the C runtime's data and stack.
#define SCRATCH REG(0x20010000)

static volatile unsigned interrupted;
void irq3_handler(void) { interrupted = 1; }

__attribute__((noinline, noreturn)) void passed(void) {
  for (;;) __asm volatile("wfi");
}

__attribute__((noinline, noreturn)) void failed(void) {
  for (;;) __asm volatile("nop");
}

void hard_fault_handler(void) {
  if (PINS == 4) passed();
  failed();
}

static void send(const char* s) {
  while (*s) {
    while (UART_STATE & 1) {}
    UART_DATA = *s++;
  }
}

int main(void) {
  switch (PINS & 255) {
    case 0:
      UART_CTRL = 3;
      send("Ready\n");
      while (!(UART_STATE & 2)) {}
      send(UART_DATA == 'y' ? "OK\n" : "FAIL\n");
      return 0;
    case 1:
      while (!(PINS & 0x100)) {}
      if (PINS == 0x101) passed();
      failed();
    case 2:
      ISER = 1 << 3;
      while (!interrupted) __asm volatile("wfi");
      return 0;
    case 3:
      SCRATCH = 0x1234;
      while (SCRATCH == 0x1234) {}
      return SCRATCH == 0x1235 ? 0 : 1;
    case 4:
      (void)SCRATCH;
      failed();
    case 5:
      SCRATCH = 0xABCD;
      for (;;) __asm volatile("wfi");
    case 6:
      return SCRATCH == 0xABCD ? 0 : 1;
    default:
      return 42;
  }
}
