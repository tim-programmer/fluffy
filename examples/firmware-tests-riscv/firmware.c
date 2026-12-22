// SPDX-License-Identifier: Apache-2.0
// The low byte of the input pins selects a test at boot. Zero is interactive.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define PINS REG(0x40005000)
#define UART_DATA REG(0x40004000)
#define UART_STATE REG(0x40004004)
#define UART_CTRL REG(0x40004008)
// Reserved scratch word in RAM, outside the program's data and stack.
#define SCRATCH REG(0x80200000)

#define kInterrupt 0x80000000u
#define kExternal 11u
#define kLoadFault 5u
#define kMachineCall 11u

static volatile unsigned interrupted;

__attribute__((noinline, noreturn)) void passed(void) {
  for (;;) __asm__ volatile("wfi");
}

__attribute__((noinline, noreturn)) void failed(void) {
  for (;;) __asm__ volatile("nop");
}

uint32_t trap(uint32_t cause, uint32_t pc) {
  if (cause == (kInterrupt | kExternal)) {
    // The line stays high until the suite lowers it.
    __asm__ volatile("csrc mie, %0" ::"r"(1u << kExternal));
    interrupted = 1;
    return pc;
  }
  if (cause == kMachineCall) return pc + 4;
  if (cause == kLoadFault && PINS == 4) passed();
  failed();
}

static void send(const char* s) {
  while (*s) {
    while (UART_STATE & 1) {}
    UART_DATA = (uint32_t)*s++;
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
      __asm__ volatile("csrs mie, %0" ::"r"(1u << kExternal));
      __asm__ volatile("csrsi mstatus, 8");
      while (!interrupted) __asm__ volatile("wfi");
      return 0;
    case 3:
      SCRATCH = 0x1234;
      while (SCRATCH == 0x1234) {}
      return SCRATCH == 0x1235 ? 0 : 1;
    case 4:
      for (;;) (void)SCRATCH;
    case 5:
      SCRATCH = 0xABCD;
      for (;;) __asm__ volatile("wfi");
    case 6:
      return SCRATCH == 0xABCD ? 0 : 1;
    case 7:
      __asm__ volatile("ecall");
      return 42;
    default:
      __asm__ volatile("unimp");
      return 1;
  }
}
