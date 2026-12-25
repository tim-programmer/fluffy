// SPDX-License-Identifier: Apache-2.0
//
// Finds, turns on, maintains and turns off the Cortex-M7's caches as vendors' start-up code does,
// for the STM32H723's 32 KB each. Whatever the caches hold, a program that maintains them as it
// should finds the right data and code. Freestanding, for hw/stm32h723/board.toml. Exits through
// semihosting, with the line of the first failure or 0.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CCR REG(0xE000ED14)
#define CLIDR REG(0xE000ED78)
#define CTR REG(0xE000ED7C)
#define CCSIDR REG(0xE000ED80)
#define CSSELR REG(0xE000ED84)
#define ICIALLU REG(0xE000EF50)
#define ICIMVAU REG(0xE000EF58)
#define DCIMVAC REG(0xE000EF5C)
#define DCISW REG(0xE000EF60)
#define DCCMVAU REG(0xE000EF64)
#define DCCMVAC REG(0xE000EF68)
#define DCCSW REG(0xE000EF6C)
#define DCCIMVAC REG(0xE000EF70)
#define DCCISW REG(0xE000EF74)
#define CACR REG(0xE000EF9C)
#define DC (1u << 16)
#define IC (1u << 17)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")
#define CHECK(condition) \
  do {                   \
    if (!(condition)) finish(__LINE__); \
  } while (0)

int main(void);

__attribute__((noreturn)) static void finish(uint32_t code) {
  const uint32_t block[2] = {0x20026, code};  // ADP_Stopped_ApplicationExit
  register uint32_t r0 __asm("r0") = 0x20;    // SYS_EXIT_EXTENDED
  register const uint32_t* r1 __asm("r1") = block;
  __asm volatile("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
  for (;;) {
  }
}
__attribute__((noreturn)) void reset(void);
__attribute__((noreturn)) void reset(void) { finish((uint32_t)main()); }
__attribute__((noreturn)) static void fault(void) { finish(1); }

__attribute__((section(".vectors"), used)) static const uintptr_t vectors[16] = {
    0x20020000,       (uintptr_t)reset, (uintptr_t)fault, (uintptr_t)fault,
    (uintptr_t)fault, (uintptr_t)fault, (uintptr_t)fault};

// Does `operation` to every line of the data cache, by set and way.
static void by_set_and_way(volatile uint32_t* operation) {
  CSSELR = 0;
  BARRIER();
  const uint32_t size = CCSIDR;
  const uint32_t sets = (size >> 13 & 0x7FFF) + 1;
  const uint32_t ways = (size >> 3 & 0x3FF) + 1;
  CHECK(sets == 256 && ways == 4);
  for (uint32_t set = 0; set < sets; ++set) {
    for (uint32_t way = 0; way < ways; ++way) *operation = way << 30 | set << 5;
  }
  BARRIER();
}

static void to_range(volatile uint32_t* operation, const volatile void* start, uint32_t bytes) {
  const uint32_t from = (uint32_t)(uintptr_t)start;
  for (uint32_t at = from & ~31u; at < from + bytes; at += 32) *operation = at;
  BARRIER();
}

static volatile uint32_t data[2048] __attribute__((aligned(32)));
static volatile uint16_t code[16] __attribute__((aligned(32)));

static uint32_t call(void) { return ((uint32_t (*)(void))((uintptr_t)code | 1))(); }

int main(void) {
  // Both off, and branch prediction, which is always on.
  CHECK(CCR == 0x00040200);
  CHECK(CLIDR == 0x09000003);
  CHECK(CTR == 0x8303C003);
  CSSELR = 0xFFFFFFFF;  // There is only level 1.
  BARRIER();
  CHECK(CSSELR == 1);
  CHECK(CCSIDR == 0xF03FE009);
  CSSELR = 0;
  BARRIER();
  CHECK(CCSIDR == 0xF01FE019);

  ICIALLU = 0;
  BARRIER();
  CCR |= IC;
  BARRIER();
  by_set_and_way(&DCISW);
  CCR |= DC;
  BARRIER();
  CHECK(CCR == (0x00040200 | IC | DC));

  for (uint32_t n = 0; n < 2048; ++n) data[n] = n * 0x01010101;
  to_range(&DCCMVAC, data, sizeof data);
  to_range(&DCIMVAC, data, sizeof data);
  for (uint32_t n = 0; n < 2048; ++n) CHECK(data[n] == n * 0x01010101);
  for (uint32_t n = 0; n < 2048; n += 3) data[n] = ~n;
  to_range(&DCCIMVAC, data, sizeof data);
  for (uint32_t n = 0; n < 2048; ++n) CHECK(data[n] == (n % 3 == 0 ? ~n : n * 0x01010101));

  // New code is cleaned out of the data cache and dropped from the instruction cache.
  for (uint32_t value = 1; value < 5; ++value) {
    code[0] = (uint16_t)(0x2000 | value);  // movs r0, #value
    code[1] = 0x4770;                      // bx lr
    to_range(&DCCMVAU, code, sizeof code);
    if (value % 2 == 0) {
      ICIALLU = 0;
      BARRIER();
    } else {
      to_range(&ICIMVAU, code, sizeof code);
    }
    CHECK(call() == value);
  }

  // Written through, and back. Only these bits are there.
  const uint32_t cacr = CACR;
  CHECK(cacr == 0);
  CACR = 5;
  BARRIER();
  CHECK(CACR == 5);
  CACR = cacr;
  BARRIER();
  by_set_and_way(&DCCSW);

  data[5] = 0x12345678;
  BARRIER();
  CCR &= ~DC;
  BARRIER();
  by_set_and_way(&DCCISW);
  CHECK(data[5] == 0x12345678);
  CCR &= ~IC;
  BARRIER();
  ICIALLU = 0;
  BARRIER();
  CHECK(CCR == 0x00040200);
  return 0;
}
