// SPDX-License-Identifier: Apache-2.0
//
// Checks what Armv7-M adds to the system: configurable faults and their status registers,
// BASEPRI and FAULTMASK, priority grouping, bit-banding, exclusive access, the cycle counter,
// the system handler registers, STIR and the MPU. For a Cortex-M4 on the generic board.
// Prints the line of the first failure and exits with 1, or exits with 0.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define REG8(address) (*(volatile uint8_t*)(address))
#define REG16(address) (*(volatile uint16_t*)(address))
#define NVIC_ISER REG(0xE000E100)
#define NVIC_ICER REG(0xE000E180)
#define NVIC_ISPR REG(0xE000E200)
#define NVIC_ICPR REG(0xE000E280)
#define NVIC_IABR REG(0xE000E300)
#define NVIC_IPR(n) REG8(0xE000E400 + (n))
#define STIR REG(0xE000EF00)
#define CPUID REG(0xE000ED00)
#define ICSR REG(0xE000ED04)
#define VTOR REG(0xE000ED08)
#define AIRCR REG(0xE000ED0C)
#define CCR REG(0xE000ED14)
#define CPACR REG(0xE000ED88)
#define SHPR(n) REG8(0xE000ED14 + (n))  // The priority of system handler n.
#define SHCSR REG(0xE000ED24)
#define CFSR REG(0xE000ED28)
#define HFSR REG(0xE000ED2C)
#define MMFAR REG(0xE000ED34)
#define BFAR REG(0xE000ED38)
#define DEMCR REG(0xE000EDFC)
#define DWT_CTRL REG(0xE0001000)
#define DWT_CYCCNT REG(0xE0001004)
#define MPU_TYPE REG(0xE000ED90)
#define MPU_CTRL REG(0xE000ED94)
#define MPU_RNR REG(0xE000ED98)
#define MPU_RBAR REG(0xE000ED9C)
#define MPU_RASR REG(0xE000EDA0)

#define CHECK(condition)                       \
  do {                                         \
    if (!(condition)) {                        \
      printf("failed at line %d\n", __LINE__); \
      exit(1);                                 \
    }                                          \
  } while (0)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")

__attribute__((aligned(512))) static void (*vectors[128])(void);

// What the last fault was, and where.
static volatile uint32_t fault_number, fault_cfsr, fault_hfsr, fault_mmfar, fault_bfar, fault_pc,
    faults;

// Records a fault, clears its status and returns to the caller of the faulting function,
// which is a naked one that only faults and returns. It also makes the thread privileged.
__attribute__((used)) static void fault_main(uint32_t* frame) {
  uint32_t ipsr;
  __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
  ++faults;
  fault_number = ipsr;
  fault_cfsr = CFSR;
  fault_hfsr = HFSR;
  fault_mmfar = MMFAR;
  fault_bfar = BFAR;
  CFSR = fault_cfsr;
  HFSR = fault_hfsr;
  fault_pc = frame[6];
  frame[6] = frame[5] & ~1u;
  frame[7] = 1u << 24;
  __asm volatile("msr control, %0; isb" : : "r"(0));
}
__attribute__((naked)) static void fault_handler(void) {
  __asm volatile("tst lr, #4; ite eq; mrseq r0, msp; mrsne r0, psp; b fault_main");
}

// Calls a function expected to fault, and checks how.
static void expect_fault(void (*function)(void), uint32_t number, uint32_t cfsr) {
  const uint32_t before = faults;
  function();
  if (faults != before + 1 || fault_number != number || fault_cfsr != cfsr) {
    printf("fault %lu, cfsr %08lx, hfsr %08lx at %08lx\n", (unsigned long)fault_number,
           (unsigned long)fault_cfsr, (unsigned long)fault_hfsr, (unsigned long)fault_pc);
  }
  CHECK(faults == before + 1);
  CHECK(fault_number == number);
  CHECK(fault_cfsr == cfsr);
}

#define NAKED __attribute__((naked, noinline))
NAKED static void divide_by_zero(void) { __asm volatile("movs r1, #0; sdiv r0, r0, r1; bx lr"); }
NAKED static void undefined(void) { __asm volatile("udf #1"); }
NAKED static void arm_state(void) { __asm volatile("movs r0, #0; bx r0"); }
NAKED static void coprocessor(void) { __asm volatile(".inst.w 0xEE000A10; bx lr"); }
NAKED static void unaligned_word(void) { __asm volatile("movs r0, #2; ldr r0, [r0]; bx lr"); }
NAKED static void unaligned_double(void) {
  __asm volatile("ldr r0, =0x20000002; ldrd r0, r1, [r0]; bx lr");
}
NAKED static void unaligned_exclusive(void) {
  __asm volatile("ldr r0, =0x20000002; ldrex r0, [r0]; bx lr");
}
NAKED static void unmapped_load(void) {
  __asm volatile("ldr r0, =0x60000000; ldr r0, [r0]; bx lr");
}
NAKED static void unmapped_execute(void) { __asm volatile("ldr r0, =0x60000001; bx r0"); }

static uint32_t sdiv(int32_t a, int32_t b) {
  int32_t q;
  __asm volatile("sdiv %0, %1, %2" : "=r"(q) : "r"(a), "r"(b));
  return (uint32_t)q;
}

static void faults_test(void) {
  vectors[3] = vectors[4] = vectors[5] = vectors[6] = fault_handler;
  CHECK(sdiv(7, 0) == 0);
  CCR |= 1u << 4;  // DIV_0_TRP
  BARRIER();
  // Without its own handler enabled, a UsageFault escalates.
  SHCSR = 0;
  expect_fault(divide_by_zero, 3, 1u << 25);
  CHECK(fault_hfsr == 1u << 30);
  SHCSR = 7u << 16;  // MemManage, BusFault and UsageFault handlers enabled.
  CHECK(SHCSR == 7u << 16);
  expect_fault(divide_by_zero, 6, 1u << 25);
  CHECK(fault_hfsr == 0);
  CCR &= ~(1u << 4);
  expect_fault(undefined, 6, 1u << 16);
  expect_fault(arm_state, 6, 1u << 17);
  const uint32_t cpacr = CPACR;  // Coprocessors are off, with or without an FPU.
  CPACR = 0;
  BARRIER();
  expect_fault(coprocessor, 6, 1u << 19);
  CPACR = cpacr;
  BARRIER();
  // Unaligned words are allowed, unless trapped; doublewords and exclusives never.
  uint32_t value;
  __asm volatile("movs %0, #2; ldr %0, [%0]" : "=r"(value));
  (void)value;
  expect_fault(unaligned_double, 6, 1u << 24);
  expect_fault(unaligned_exclusive, 6, 1u << 24);
  CCR |= 1u << 3;  // UNALIGN_TRP
  expect_fault(unaligned_word, 6, 1u << 24);
  CCR &= ~(1u << 3);
  // A precise bus error, with its address.
  expect_fault(unmapped_load, 5, 1u << 9 | 1u << 15);
  CHECK(fault_bfar == 0x60000000);
  expect_fault(unmapped_execute, 5, 1u << 8);
  CHECK(fault_pc == 0x60000000);
  // The fault status clears by writing ones.
  CHECK(CFSR == 0 && HFSR == 0);
}

// The MPU: regions as small as 32 bytes, access permissions and execute never.
static uint32_t guarded[16] __attribute__((aligned(32)));
static uint16_t code[16] __attribute__((aligned(32)));
volatile uint32_t* write_address;  // Used from assembly.
NAKED static void write_guarded(void) {
  __asm volatile("ldr r0, =write_address; ldr r0, [r0]; str r0, [r0]; bx lr");
}
static void run_code(void) { ((void (*)(void))((uint32_t)code | 1))(); }

static void set_region(uint32_t number, uint32_t base, uint32_t attributes) {
  MPU_RNR = number;
  MPU_RBAR = base;
  MPU_RASR = attributes;
}

static void mpu_test(void) {
  CHECK(MPU_TYPE == 8u << 8);
  // Background: everything, read and write. Region 1: 32 bytes, read-only.
  set_region(0, 0, 31u << 1 | 3u << 24 | 1);
  set_region(1, (uint32_t)guarded, 4u << 1 | 6u << 24 | 1);
  CHECK(MPU_RBAR == ((uint32_t)guarded | 1));
  CHECK(MPU_RASR == (4u << 1 | 6u << 24 | 1));
  // Region 2: the code buffer, execute never.
  code[0] = 0x4770;  // BX LR
  set_region(2, (uint32_t)code, 4u << 1 | 3u << 24 | 1u << 28 | 1);
  MPU_CTRL = 1;
  BARRIER();
  write_address = &guarded[8];  // Beyond the 32 bytes.
  write_guarded();
  CHECK(guarded[8] == (uint32_t)&guarded[8]);
  write_address = &guarded[3];
  expect_fault(write_guarded, 4, 1u << 1 | 1u << 7);
  CHECK(fault_mmfar == (uint32_t)&guarded[3]);
  expect_fault(run_code, 4, 1u << 0);
  CHECK(fault_pc == (uint32_t)code);
  // Without MemManage enabled, it escalates.
  SHCSR &= ~(1u << 16);
  expect_fault(write_guarded, 3, 1u << 1 | 1u << 7);
  CHECK(fault_hfsr == 1u << 30);
  SHCSR |= 1u << 16;
  // Executing it once allowed.
  MPU_RNR = 2;
  MPU_RASR = 4u << 1 | 3u << 24 | 1;
  BARRIER();
  run_code();
  MPU_CTRL = 0;
  BARRIER();
  guarded[3] = 5;
  CHECK(guarded[3] == 5);
}

// Interrupts and priorities.
static volatile uint32_t order, active_in_handler, rettobase_in_handler;
static void irq0(void) {
  order = order * 10 + 1;
  active_in_handler = NVIC_IABR;
  rettobase_in_handler = ICSR >> 11 & 1;
  NVIC_ISPR = 1u << 1;
  BARRIER();
  order = order * 10 + 2;
}
static void irq1(void) {
  order = order * 10 + 3;
  if (active_in_handler & 1) rettobase_in_handler = ICSR >> 11 & 1;
}
static void irq2(void) { order = order * 10 + 4; }

static void set_basepri(uint32_t value) { __asm volatile("msr basepri, %0; isb" : : "r"(value)); }
static void set_basepri_max(uint32_t value) {
  __asm volatile("msr basepri_max, %0; isb" : : "r"(value));
}
static uint32_t basepri(void) {
  uint32_t value;
  __asm volatile("mrs %0, basepri" : "=r"(value));
  return value;
}
static uint32_t faultmask(void) {
  uint32_t value;
  __asm volatile("mrs %0, faultmask" : "=r"(value));
  return value;
}

static void priority_test(void) {
  vectors[16] = irq0;
  vectors[17] = irq1;
  vectors[18] = irq2;
  // Byte and halfword access to the priorities.
  NVIC_IPR(0) = 0x60;
  NVIC_IPR(1) = 0x40;
  REG16(0xE000E402) = 0x2080;
  CHECK(REG(0xE000E400) == 0x20804060);
  CHECK(NVIC_IPR(2) == 0x80);
  NVIC_ISER = 7;
  CHECK(NVIC_ISER == 7);

  // PRIGROUP 0: IRQ 1, more urgent, preempts IRQ 0.
  order = 0;
  NVIC_ISPR = 1;
  BARRIER();
  CHECK(order == 132);
  CHECK(active_in_handler == 1);
  CHECK(rettobase_in_handler == 0);
  // PRIGROUP 5: the same group, so it waits.
  AIRCR = 0x05FA0000 | 5u << 8;
  CHECK((AIRCR & 0xFFFF0700) == (0xFA050000 | 5u << 8));
  order = 0;
  NVIC_ISPR = 1;
  BARRIER();
  CHECK(order == 123);
  CHECK(rettobase_in_handler == 1);
  AIRCR = 0x05FA0000;
  CHECK((AIRCR & 0x700) == 0);

  // BASEPRI masks priorities as urgent as it and less so.
  order = 0;
  set_basepri(0x80);
  CHECK(basepri() == 0x80);
  NVIC_ISPR = 1u << 2;  // Priority 0x80.
  BARRIER();
  CHECK(order == 0);
  CHECK(ICSR >> 12 & 0x1FF);  // VECTPENDING
  set_basepri_max(0xA0);      // Less urgent, so no change.
  CHECK(basepri() == 0x80);
  set_basepri_max(0x90);
  CHECK(basepri() == 0x80);
  set_basepri(0x81);  // The same group as 0x80.
  CHECK(order == 0);
  set_basepri(0xA0);
  CHECK(order == 4);
  set_basepri(0);
  set_basepri_max(0x40);
  CHECK(basepri() == 0x40);
  set_basepri_max(0);
  CHECK(basepri() == 0x40);
  set_basepri(0);

  // FAULTMASK masks everything but NMI.
  order = 0;
  __asm volatile("cpsid f");
  CHECK(faultmask() == 1);
  NVIC_IPR(2) = 0;
  STIR = 2;
  BARRIER();
  CHECK(order == 0);
  __asm volatile("cpsie f; isb");
  CHECK(order == 4);
  NVIC_IPR(2) = 0x80;
  NVIC_ICER = 7;
}

// SVC, and what is visible inside its handler.
static volatile uint32_t svc_shcsr, svc_icsr;
static void svc(void) {
  svc_shcsr = SHCSR;
  svc_icsr = ICSR;
  __asm volatile("cpsid f");  // Cleared again by the return.
}
static void handler_test(void) {
  vectors[11] = svc;
  __asm volatile("svc #1");
  CHECK(svc_shcsr & 1u << 7);  // SVCALLACT
  CHECK((svc_icsr & 0x1FF) == 11);
  CHECK(svc_icsr & 1u << 11);  // RETTOBASE
  CHECK(faultmask() == 0);
  // Pending SVC through SHCSR.
  svc_icsr = 0;
  __asm volatile("cpsid i");
  SHCSR |= 1u << 15;
  CHECK(SHCSR & 1u << 15);
  __asm volatile("cpsie i; isb");
  CHECK((svc_icsr & 0x1FF) == 11);
  CHECK((SHCSR & 1u << 15) == 0);
  // System handler priorities, as bytes.
  SHPR(11) = 0xC0;
  CHECK(REG(0xE000ED1C) == 0xC0000000);
  SHPR(11) = 0;
}

// Unprivileged code: the system registers are out of reach, but for STIR if allowed.
static volatile uint32_t stir_order;
static void irq3(void) { ++stir_order; }
NAKED static void unprivileged_read(void) {
  __asm volatile("ldr r0, =0xE000ED00; ldr r0, [r0]; bx lr");
}
NAKED static void unprivileged_stir(void) {
  __asm volatile("ldr r0, =0xE000EF00; movs r1, #3; str r1, [r0]; bx lr");
}
static void drop_privilege(void) { __asm volatile("msr control, %0; isb" : : "r"(1)); }
static void unprivileged_test(void) {
  vectors[19] = irq3;
  NVIC_ISER = 1u << 3;
  drop_privilege();
  expect_fault(unprivileged_read, 5, 1u << 9 | 1u << 15);
  CHECK(fault_bfar == 0xE000ED00);
  drop_privilege();
  expect_fault(unprivileged_stir, 5, 1u << 9 | 1u << 15);
  CHECK(stir_order == 0);
  CCR |= 1u << 1;  // USERSETMPEND
  drop_privilege();
  unprivileged_stir();
  __asm volatile("msr control, %0; isb" : : "r"(0));  // Still unprivileged: ignored.
  uint32_t control;
  __asm volatile("mrs %0, control" : "=r"(control));
  CHECK(control == 1);
  // Fault our way back.
  expect_fault(unprivileged_read, 5, 1u << 9 | 1u << 15);
  CHECK(stir_order == 1);
  CCR &= ~(1u << 1);
  NVIC_ICER = 1u << 3;
}

// Bit-banding over SRAM.
static volatile uint32_t bits;
#define ALIAS(address, bit) \
  ((volatile uint32_t*)(0x22000000 + ((uint32_t)(address) - 0x20000000) * 32 + (bit) * 4))
static void bitband_test(void) {
  bits = 0x80000001;
  CHECK(*ALIAS(&bits, 0) == 1);
  CHECK(*ALIAS(&bits, 1) == 0);
  CHECK(*ALIAS(&bits, 31) == 1);
  *ALIAS(&bits, 4) = 3;  // Only bit 0 counts.
  *ALIAS(&bits, 0) = 0;
  CHECK(bits == 0x80000010);
  *(volatile uint8_t*)ALIAS(&bits, 9) = 1;
  CHECK(bits == 0x80000210);
  CHECK(*(volatile uint16_t*)ALIAS((uint8_t*)&bits + 1, 1) == 1);
}

// Exclusive access.
static uint32_t lock;
static uint32_t ldrex(uint32_t* address) {
  uint32_t value;
  __asm volatile("ldrex %0, [%1]" : "=r"(value) : "r"(address) : "memory");
  return value;
}
static uint32_t strex(uint32_t* address, uint32_t value) {
  uint32_t failed;
  __asm volatile("strex %0, %2, [%1]" : "=&r"(failed) : "r"(address), "r"(value) : "memory");
  return failed;
}
static void exclusive_test(void) {
  lock = 5;
  CHECK(ldrex(&lock) == 5);
  CHECK(strex(&lock, 6) == 0);
  CHECK(lock == 6);
  CHECK(strex(&lock, 7) == 1);  // The monitor is closed again.
  CHECK(lock == 6);
  ldrex(&lock);
  __asm volatile("clrex");
  CHECK(strex(&lock, 7) == 1);
  ldrex(&lock);
  __asm volatile("svc #3");  // Exceptions clear the monitor.
  CHECK(strex(&lock, 7) == 1);
  CHECK(lock == 6);
  uint8_t byte = 9;
  uint32_t failed;
  __asm volatile("ldrexb %0, [%1]" : "=r"(failed) : "r"(&byte));
  CHECK(failed == 9);
  __asm volatile("strexb %0, %2, [%1]" : "=&r"(failed) : "r"(&byte), "r"(10) : "memory");
  CHECK(failed == 0 && byte == 10);
}

// The cycle counter.
static void cycle_test(void) {
  CHECK((DWT_CTRL & 0xF0000000) != 0);  // NUMCOMP: there are comparators.
  DEMCR |= 1u << 24;
  DWT_CYCCNT = 0;
  DWT_CTRL |= 1;
  const uint32_t start = DWT_CYCCNT;
  for (volatile int i = 0; i < 100; ++i) {
  }
  const uint32_t end = DWT_CYCCNT;
  CHECK(end - start > 300 && end - start < 3000);
  DWT_CTRL &= ~1u;
  const uint32_t stopped = DWT_CYCCNT;
  for (volatile int i = 0; i < 10; ++i) {
  }
  CHECK(DWT_CYCCNT == stopped);
  DWT_CTRL |= 1;
  DEMCR &= ~(1u << 24);  // TRCENA also stops it.
  const uint32_t held = DWT_CYCCNT;
  for (volatile int i = 0; i < 10; ++i) {
  }
  DEMCR |= 1u << 24;
  CHECK(DWT_CYCCNT - held < 20);
  DWT_CTRL &= ~1u;
}

int main(void) {
  CHECK((CPUID & ~0xFu) == 0x410FC240);  // Any revision.
  vectors[0] = (void (*)(void))0x20400000;
  VTOR = (uint32_t)vectors;
  CHECK(VTOR == (uint32_t)vectors);
  faults_test();
  mpu_test();
  priority_test();
  handler_test();
  unprivileged_test();
  bitband_test();
  exclusive_test();
  cycle_test();
  return 0;
}
