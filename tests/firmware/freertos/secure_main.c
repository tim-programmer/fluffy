// SPDX-License-Identifier: Apache-2.0
//
// The Secure side of tests/firmware/freertos built with TZ: FreeRTOS's ARM_CM33 port's
// Secure context management, two functions for Non-secure tasks to call, and a start that
// sets up the SAU and runs the Non-secure image, which holds the kernel and the C library.
// It uses no C library itself.
//
// Memory on the MCXN947 (and hw/mcxn947/board.toml), all loaded through RAM's Secure alias:
//   0x20008000  this code, at RAM's Non-secure alias, which the SAU leaves Secure.
//               LinkServer does not start programs loaded into RAMX, the other choice.
//   0x2001F000  Non-secure callable, for the gateways the linker makes.
//   0x20020000  the Non-secure image, which this file carries.
//   0x30050000  Secure data and stack.
#include <arm_cmse.h>
#include <stdint.h>

#include "secure_api.h"

#define REG(address) (*(volatile uint32_t*)(address))
#define SAU_CTRL REG(0xE000EDD0)
#define SAU_RNR REG(0xE000EDD8)
#define SAU_RBAR REG(0xE000EDDC)
#define SAU_RLAR REG(0xE000EDE0)
#define NSACR REG(0xE000ED8C)
#define CPACR REG(0xE000ED88)
#define SHCSR REG(0xE000ED24)
#define FPCCR REG(0xE000EF34)
#define AIRCR REG(0xE000ED0C)
#define VTOR_NS REG(0xE002ED08)
#define NVIC_ITNS0 REG(0xE000E380)

#define NS_IMAGE 0x20020000u
#define NS_END 0x20050000u
#define NSC_START 0x2001F000u
#define NSC_END 0x20020000u

// Semihosting, without the C library.
static void say(const char* text) {
  register uint32_t op __asm("r0") = 4;  // SYS_WRITE0
  register const char* arg __asm("r1") = text;
  __asm volatile("bkpt 0xAB" : "+r"(op) : "r"(arg) : "memory");
}
static void say_hex(uint32_t value) {
  char text[11] = "0x";
  for (int i = 0; i < 8; ++i) text[2 + i] = "0123456789abcdef"[value >> (28 - 4 * i) & 15];
  text[10] = 0;
  say(text);
}
static __attribute__((noreturn)) void stop(uint32_t code) {
  static uint32_t block[2];
  block[0] = 0x20026;  // ADP_Stopped_ApplicationExit
  block[1] = code;
  register uint32_t op __asm("r0") = 0x20;  // SYS_EXIT
  register uint32_t* arg __asm("r1") = block;
  __asm volatile("bkpt 0xAB" : "+r"(op) : "r"(arg) : "memory");
  for (;;) {
  }
}

// --- What Non-secure tasks call ---

static uint32_t count;

__attribute__((cmse_nonsecure_entry)) uint32_t secure_count(uint32_t add) {
  count += add;
  return count;
}

// Recursion, so that the Secure stack is used, and floating point kept in registers across
// the Non-secure interrupts that preempt it.
static __attribute__((noinline)) uint32_t mix(uint32_t value, uint32_t depth) {
  volatile uint32_t on_stack[8];
  for (uint32_t i = 0; i < 8; ++i) on_stack[i] = value * (i + 3) + depth;
  if (depth > 0) value ^= mix(value * 2654435761u + depth, depth - 1);
  for (uint32_t i = 0; i < 8; ++i) value = (value << 5 | value >> 27) + on_stack[i];
  return value;
}

__attribute__((cmse_nonsecure_entry)) uint32_t secure_work(uint32_t seed, uint32_t rounds) {
  uint32_t hash = seed;
  float f = (float)(seed & 0xFF) * 0.25f;
  for (uint32_t r = 0; r < rounds; ++r) {
    hash = mix(hash + r, 6);
    f = f * 0.75f + (float)(hash & 0xFF);
  }
  uint32_t bits;
  __builtin_memcpy(&bits, &f, sizeof bits);
  return hash ^ bits;
}

// --- Faults ---

void secure_fault_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if (exc_return & 4) __asm volatile("mrs %0, psp" : "=r"(frame));
  say("secure fault: exception ");
  say_hex(ipsr);
  say(" EXC_RETURN ");
  say_hex(exc_return);
  say(" CFSR ");
  say_hex(REG(0xE000ED28));
  say(" SFSR ");
  say_hex(REG(0xE000EDE4));
  say(" PC ");
  say_hex((exc_return & 0x40) ? frame[6] : 0);
  say("\n");
  stop(1);
}
__attribute__((naked)) void secure_fault_entry(void) {
  __asm volatile("mov r0, lr\n mrs r1, ipsr\n mrs r2, msp\n b secure_fault_c\n");
}

// --- Start ---

extern uint32_t __stack[], __bss_start__[], __bss_end__[];
void secure_reset(void);

__attribute__((section(".vectors"), used)) const void* const secure_vectors[16] = {
    __stack,           secure_reset,       secure_fault_entry, secure_fault_entry,
    secure_fault_entry, secure_fault_entry, secure_fault_entry, secure_fault_entry,
};

typedef void __attribute__((cmse_nonsecure_call)) (*ns_entry)(void);

__attribute__((noreturn)) void secure_main(void) {
  for (uint32_t* p = __bss_start__; p < __bss_end__; ++p) *p = 0;
  REG(0xE000ED08) = (uint32_t)secure_vectors;
  CPACR = 0x00F00000;
  // As LinkServer's reset leaves things: no SysTick, no masks, no halting on faults.
  REG(0xE000E010) = 0;
  REG(0xE000EDFC) &= ~0x7F1u;
  SHCSR |= 0xF0000;  // MemManage, BusFault, UsageFault and SecureFault have handlers.

  SAU_RNR = 0;  // The Non-secure image.
  SAU_RBAR = NS_IMAGE;
  SAU_RLAR = ((NS_END - 1) & ~0x1Fu) | 1;
  SAU_RNR = 1;  // The gateways.
  SAU_RBAR = NSC_START;
  SAU_RLAR = ((NSC_END - 1) & ~0x1Fu) | 2 | 1;
  SAU_CTRL = 1;
  NVIC_ITNS0 = 1;  // Interrupt 0 is the Non-secure test's.
  // What the port's SecureInit_EnableNSFPUAccess and SecureInit_DePrioritizeNSExceptions do,
  // which they do only from a handler: the FPU for Non-secure code, with LSPEN its to set
  // (LSPENS clear); S16 to S31 saved too when Non-secure exceptions interrupt Secure code
  // (TS); and Non-secure priorities below Secure ones (PRIS).
  NSACR |= 0xC00;
  FPCCR = (FPCCR & ~(1u << 29)) | 1u << 26;
  AIRCR = 0x05FA0000 | (AIRCR & 0xFFFF & ~(1u << 14)) | 1u << 14;
  __asm volatile("dsb\n isb" ::: "memory");

  const uint32_t* ns_vectors = (const uint32_t*)NS_IMAGE;
  VTOR_NS = NS_IMAGE;
  __asm volatile("msr msp_ns, %0" ::"r"(ns_vectors[0]));
  ((ns_entry)cmse_nsfptr_create(ns_vectors[1]))();
  say("the Non-secure image returned\n");
  stop(1);
}

__attribute__((naked)) void secure_reset(void) {
  __asm volatile(
      "ldr r0, =__stack\n mov sp, r0\n"
      "movs r0, #0\n msr control, r0\n msr msplim, r0\n msr psplim, r0\n"
      "msr basepri, r0\n cpsie i\n cpsie f\n isb\n"
      "b secure_main\n");
}
