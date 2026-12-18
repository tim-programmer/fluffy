// SPDX-License-Identifier: Apache-2.0
// Checks exceptions, interrupts, SysTick, the stack pointers, sleep and the UART, on any of
// the cores. The exit code is the line of the first failure, or zero.
#include <stdint.h>
#include <stdlib.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define SYST_CSR REG(0xE000E010)
#define SYST_RVR REG(0xE000E014)
#define SYST_CVR REG(0xE000E018)
#define NVIC_ISER REG(0xE000E100)
#define NVIC_ISPR REG(0xE000E200)
#define NVIC_IPR0 REG(0xE000E400)
#define SCB_ICSR REG(0xE000ED04)
#define SCB_AIRCR REG(0xE000ED0C)
#define SCB_SHPR3 REG(0xE000ED20)
#define UART_DATA REG(0x40004000)
#define UART_CTRL REG(0x40004008)
#define UART_INT REG(0x4000400C)

#define CHECK(condition)                                           \
  do {                                                             \
    if (!(condition)) exit(__LINE__ & 0xFF ? __LINE__ & 0xFF : 1); \
  } while (0)

static volatile unsigned ticks, sent, order, svc_argument, faults;
static volatile uint32_t fault_pc, fault_xpsr;
static uint32_t process_stack[64] __attribute__((aligned(8)));

void systick_handler(void) { ++ticks; }
void pendsv_handler(void) { order = order * 10 + 3; }
void irq2_handler(void) {
  order = order * 10 + 2;
  NVIC_ISPR = 1u << 3;  // More urgent, so it preempts at once.
  __asm volatile("dsb; isb");
  order = order * 10 + 4;
}
void irq3_handler(void) { order = order * 10 + 1; }
void irq1_handler(void) {
  UART_INT = 1;
  ++sent;
}
__attribute__((used)) static void svc_main(uint32_t* frame) {
  svc_argument = ((uint8_t*)frame[6])[-2];
  frame[0] += 1;
}
__attribute__((naked)) void svc_handler(void) {
  __asm volatile(
      "movs r0, #4; mov r1, lr; tst r0, r1; bne 1f; mrs r0, msp; b 2f;"
      "1: mrs r0, psp; 2: ldr r1, =svc_main; bx r1");
}
__attribute__((used)) static void fault_main(uint32_t* frame) {
  ++faults;
  fault_pc = frame[6];
  fault_xpsr = frame[7];
  frame[6] = frame[5] & ~1u;  // Return to the caller of the faulting function.
  frame[7] |= 1u << 24;
}
__attribute__((naked)) void hard_fault_handler(void) {
  __asm volatile("mrs r0, msp; ldr r1, =fault_main; bx r1");
}

static uint32_t call_svc(uint32_t value) {
  register uint32_t r0 __asm("r0") = value;
  __asm volatile("svc #0x5A" : "+r"(r0) : : "r1", "r2", "r3", "r12", "cc", "memory");
  return r0;
}

__attribute__((naked, noinline)) static void undefined_instruction(void) {
  __asm volatile("udf #0");
}
__attribute__((naked, noinline)) static void unaligned_load(void) {
  __asm volatile("movs r0, #1; ldr r0, [r0]; bx lr");
}
__attribute__((naked, noinline)) static void unmapped_load(void) {
  __asm volatile("movs r0, #0x60; lsls r0, r0, #24; ldr r0, [r0]; bx lr");
}
__attribute__((naked, noinline)) static void arm_state(void) {
  __asm volatile("movs r0, #0; bx r0");
}
__attribute__((naked, noinline)) static void masked_svc(void) {
  __asm volatile("cpsid i; svc #0; bx lr");
}

int main(void) {
#if __ARM_ARCH >= 7
  // Armv7-M allows unaligned loads unless CCR.UNALIGN_TRP is set. Its other faults become
  // HardFaults, as on Armv6-M, while their own handlers are disabled.
  REG(0xE000ED14) |= 1u << 3;
#endif
  // The first run ends in a system reset. RAM survives it, so mark that it happened.
  volatile uint32_t* marker = (uint32_t*)0x20300000;
  if (*marker != 0xC0FFEE) {
    *marker = 0xC0FFEE;
    SCB_AIRCR = 0x05FA0004;
    for (;;) {
    }
  }

  // Supervisor calls, from both stacks.
  CHECK(call_svc(10) == 11 && svc_argument == 0x5A);
  __asm volatile("msr psp, %0; isb" : : "r"(process_stack + 63));
  uint32_t result;
  __asm volatile(
      "movs r1, #2; msr control, r1; isb; movs r0, #20; svc #7; movs r1, #0; msr control, r1;"
      "isb; mov %0, r0"
      : "=r"(result)
      :
      : "r0", "r1", "r2", "r3", "r12", "cc", "memory");
  CHECK(result == 21 && svc_argument == 7);

  // Priorities, preemption and tail-chaining. PendSV is least urgent.
  SCB_SHPR3 = 0xC0u << 16;
  NVIC_IPR0 = (0x80u << 16) | (0x40u << 24);
  NVIC_ISER = (1u << 2) | (1u << 3);
  __asm volatile("cpsid i");
  NVIC_ISPR = 1u << 2;
  SCB_ICSR = 1u << 28;
  __asm volatile("dsb; isb");
  CHECK(order == 0);
  __asm volatile("cpsie i; isb");
  CHECK(order == 2143);

  // Faults.
  undefined_instruction();
  CHECK(faults == 1 && fault_pc == ((uint32_t)undefined_instruction & ~1u));
  unaligned_load();
  CHECK(faults == 2 && fault_pc == ((uint32_t)unaligned_load & ~1u) + 2);
  unmapped_load();
  CHECK(faults == 3 && fault_pc == ((uint32_t)unmapped_load & ~1u) + 4);
  arm_state();
  CHECK(faults == 4 && fault_pc == 0 && (fault_xpsr & (1u << 24)) == 0);
  masked_svc();
  __asm volatile("cpsie i");
  CHECK(faults == 5 && fault_pc == ((uint32_t)masked_svc & ~1u) + 4);

  // SysTick, asleep and awake.
  SYST_RVR = 999;
  SYST_CVR = 0;
  SYST_CSR = 7;
  while (ticks < 5) __asm volatile("wfi");
  SYST_CSR = 5;
  CHECK(ticks == 5);
  uint32_t last = SYST_CVR;
  CHECK(last < 1000);
  while ((SYST_CSR & (1u << 16)) == 0) {
  }
  CHECK((SYST_CSR & (1u << 16)) == 0);  // Cleared by reading.

  // UART, with a transmit interrupt for each character.
  NVIC_ISER = 1u << 1;
  UART_CTRL = 1 | (1u << 2);
  for (const char* text = "uart\n"; *text; ++text) {
    unsigned before = sent;
    UART_DATA = (uint32_t)*text;
    while (sent == before) __asm volatile("wfi");
  }
  CHECK(sent == 5);
  return 0;
}
