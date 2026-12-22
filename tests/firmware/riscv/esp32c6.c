// SPDX-License-Identifier: Apache-2.0
// For esp32c6_suite.toml: interrupts on an ESP32-C6, through its matrix. The first byte of LP
// SRAM, which the suite sets, selects a test.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define SELECT REG(0x50000000u)
#define UART(offset) REG(0x60000000u + (offset))
#define UART_FIFO UART(0x00)
#define UART_INT_ENA UART(0x0C)
#define UART_INT_CLR UART(0x10)
#define UART_STATUS UART(0x1C)
#define UART_CONF1 UART(0x24)
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define LINE_ENABLE REG(0x600C5000u)
#define LINE_TYPE REG(0x600C5004u)
#define LINE_PRIORITY(line) REG(0x600C500Cu + 4u * (line))
#define LINE_CLEAR REG(0x600C50A8u)

#define kInterrupt 0x80000000u
#define kUartSource 43u
#define kFreeSource 30u  // Of a device that the board does not model.
#define kUartLine 5u
#define kFreeLine 6u

static volatile unsigned count;
static volatile uint32_t received;

__attribute__((noinline, noreturn)) void failed(void) {
  for (;;) __asm__ volatile("nop");
}

uint32_t trap(uint32_t cause, uint32_t pc) {
  if (cause == (kInterrupt | kUartLine)) {
    // UART0 holds its source high until its FIFO is read and the interrupt cleared.
    received = UART_FIFO;
    UART_INT_CLR = 1;
  } else if (cause == (kInterrupt | kFreeLine)) {
    if (LINE_TYPE & 1u << kFreeLine) {
      LINE_CLEAR = 1u << kFreeLine;
      LINE_CLEAR = 0;
    } else {
      LINE_ENABLE = 0;
    }
  } else {
    failed();
  }
  ++count;
  return pc;
}

static void send(const char* s) {
  while (*s) {
    while ((UART_STATUS >> 16 & 0xFF) >= 100) {}
    UART_FIFO = (uint8_t)*s++;
  }
}

static void route(uint32_t source, uint32_t line, uint32_t edge) {
  MATRIX(source) = line;
  LINE_TYPE = edge << line;
  LINE_PRIORITY(line) = 1;
  LINE_ENABLE = 1u << line;
  __asm__ volatile("csrs mie, %0" ::"r"(1u << line));
  __asm__ volatile("csrsi mstatus, 8");
}

int main(void) {
  switch (SELECT & 255) {
    case 1:
      UART_CONF1 = 1;  // An interrupt for each byte.
      UART_INT_CLR = 0xFFFFFFFF;
      UART_INT_ENA = 1;
      route(kUartSource, kUartLine, 0);
      send("Ready\n");
      while (count < 2) __asm__ volatile("wfi");
      send(count == 2 && received == 'k' ? "OK\n" : "FAIL\n");
      for (;;) __asm__ volatile("wfi");
    case 2:
      route(kFreeSource, kFreeLine, 1);
      while (count < 2) __asm__ volatile("wfi");
      return count == 2 ? 0 : 1;
    case 3:
      route(kFreeSource, kFreeLine, 0);
      while (count < 1) __asm__ volatile("wfi");
      return LINE_ENABLE == 0 ? 0 : 1;
    default:
      return 99;
  }
}
