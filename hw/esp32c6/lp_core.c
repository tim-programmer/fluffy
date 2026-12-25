// SPDX-License-Identifier: Apache-2.0
// The LP core's half of the probe. lp.c lists the tags.
#include "lp.h"

extern volatile uint32_t lp_save[9], lp_registers[32];
void lp_main(void);
void lp_fatal(void);

#define SLOT lp_save[2]
#define CAUSE lp_save[3]
#define EPC lp_save[4]
#define TVAL lp_save[5]
#define STATUS lp_save[6]
#define TRAPS lp_save[7]
#define RESUME lp_save[8]
#define RET 0x00008067u
#define CSRR_A0(n) ((n) << 20 | 2u << 12 | 10u << 7 | 0x73u)
#define CSRRW_A0(n) ((n) << 20 | 10u << 15 | 1u << 12 | 10u << 7 | 0x73u)

static void put(uint32_t tag, uint32_t value) {
  const uint32_t n = MAIL->count;
  if (n >= 640) return;
  MAIL->pairs[2 * n] = tag;
  MAIL->pairs[2 * n + 1] = value;
  MAIL->count = n + 1;
}

static void finish(uint32_t how) {
  PMU(0x178) = 1u << 31;  // The HP CPU's request, which would wake the core again at once.
  MAIL->done = how;
  LP_CPU_PWR1 = LP_CPU_PWR1 | SLEEP_REQUEST;
  for (;;) {
  }
}

void lp_fatal(void) {
  for (unsigned i = 2; i < 7; ++i) put(0x7FFFFFF0 | i, lp_save[i]);
  finish(2);
}

// Runs one instruction, made in RAM, with a0 and a1, then `next`. Goes on there if it traps.
static uint32_t code[3] __attribute__((aligned(16)));
static uint32_t try_then(uint32_t insn, uint32_t next, uint32_t a0, uint32_t a1) {
  ((volatile uint32_t*)code)[0] = insn;
  ((volatile uint32_t*)code)[1] = next;
  ((volatile uint32_t*)code)[2] = RET;
  __asm__ volatile(".word 0x0000100F" ::: "memory");
  RESUME = (uint32_t)(uintptr_t)&code[1];
  TRAPS = 0;
  const uint32_t value = ((uint32_t (*)(uint32_t, uint32_t))(uintptr_t)code)(a0, a1);
  RESUME = 0;
  return value;
}
#define NOP 0x00000013u
#define MV_A0_A2 0x00060513u
static uint32_t try(uint32_t insn, uint32_t a0, uint32_t a1) {
  return try_then(insn, NOP, a0, a1);
}

static void record(uint32_t tag, uint32_t value) {
  put(tag, value);
  put(tag | 1, TRAPS);
  if (TRAPS == 0) return;
  put(tag | 2, CAUSE);
  put(tag | 3, EPC - (uint32_t)(uintptr_t)code);
  put(tag | 4, TVAL);
  put(tag | 5, STATUS);
  put(tag | 6, SLOT);
}

static void registers(uint32_t tag) {
  for (unsigned i = 0; i < 32; ++i) put(tag | i, lp_registers[i]);
  static const uint16_t csrs[] = {0x300, 0x304, 0x305, 0x340, 0x341, 0x342, 0x343, 0x344};
  for (unsigned i = 0; i < sizeof csrs / sizeof csrs[0]; ++i) {
    if (csrs[i] != 0x305) put(tag | 0x1000 | csrs[i], try(CSRR_A0((uint32_t)csrs[i]), 0, 0));
  }
}

static void csr_read(void) {
  for (uint32_t n = 0; n < 0x1000; ++n) {
    MAIL->step = n;
    const uint32_t value = try(CSRR_A0(n), 0, 0);
    if (TRAPS == 0) put(0x22000000 | n, value);
  }
  try(CSRR_A0(0x7C0u), 0, 0);
  record(0x23000000, 0);
}

static void csr_write(void) {
  static const uint16_t csrs[] = {0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x310,
                                  0x320, 0x323, 0x33F, 0x340, 0x341, 0x342, 0x343, 0x344,
                                  0x3A0, 0x3B0, 0x7A0, 0x7A1, 0x7A2, 0xB00, 0xB02, 0xB03, 0xB80,
                                  0xF14};
  static const uint32_t patterns[] = {0xFFFFFFFF, 0x55555555, 0};
  for (unsigned i = 0; i < sizeof csrs / sizeof csrs[0]; ++i) {
    const uint32_t n = csrs[i];
    MAIL->step = n;
    const uint32_t old = try(CSRR_A0(n), 0, 0);
    if (TRAPS != 0) continue;
    for (unsigned p = 0; p < 3; ++p) {
      // MIE stays clear, as nothing here handles an interrupt.
      try(CSRRW_A0(n), n == 0x300 ? patterns[p] & ~8u : patterns[p], 0);
      const uint32_t trapped = TRAPS;
      put(0x24000000 | p << 16 | n, trapped != 0 ? 0xDEADBEEF : try(CSRR_A0(n), 0, 0));
    }
    try(CSRRW_A0(n), old, 0);
  }
}

static volatile uint32_t data[4] __attribute__((aligned(16)));

static void traps(void) {
  static const uint32_t insns[] = {
      0x00000073,  // ecall
      0x00100073,  // ebreak
      0x00019002,  // c.ebreak
      0x00010000,  // The defined illegal compressed instruction.
      0x40001013,  // slli with a reserved upper immediate
      0xFFFFFFFF,
      0x30200073 | 1u << 20,  // A reserved relative of mret.
  };
  for (unsigned i = 0; i < sizeof insns / sizeof insns[0]; ++i) {
    MAIL->step = i;
    record(0x25000000 | i << 16, try(insns[i], 0xA0A0A0A0, 0));
  }
  // lw, lh, lhu, sw, sh, lr.w, sc.w and amoadd.w, each misaligned by 1, 2 and 3.
  static const uint32_t accesses[] = {0x00052503, 0x00051503, 0x00055503, 0x00B52023,
                                      0x00B51023, 0x1005252F, 0x18B5252F, 0x00B5252F};
  const uint32_t at = (uint32_t)(uintptr_t)data;
  for (unsigned i = 0; i < sizeof accesses / sizeof accesses[0]; ++i) {
    for (uint32_t off = 1; off < 4; ++off) {
      data[0] = 0x44332211;
      data[1] = 0x88776655;
      MAIL->step = 0x100 | i << 4 | off;
      const uint32_t value = try(accesses[i], at + off, 0xDDCCBBAA);
      const uint32_t tag = 0x26000000 | i << 16 | off << 8;
      record(tag, value);
      put(tag | 8, data[0]);
      put(tag | 9, data[1]);
    }
  }
  // Jumps to an address with bit 1 set, and to one with bit 0 set, where a RET is.
  static uint16_t half[8] __attribute__((aligned(16)));
  ((volatile uint16_t*)half)[1] = 0x8382;  // c.jr t2
  MAIL->step = 0x200;
  record(0x27000000, try(0x000503E7, (uint32_t)(uintptr_t)&half[1], 0));
  record(0x27010000, try(0x000503E7, (uint32_t)(uintptr_t)&half[1] + 1, 0));
}

static void atomics(void) {
  static const uint32_t operands[][2] = {{0x80000001, 0x7FFFFFFF}, {5, 0xFFFFFFFE}};
  static const uint8_t operations[] = {0, 1, 4, 8, 12, 16, 20, 24, 28};
  for (unsigned i = 0; i < sizeof operations; ++i) {
    for (unsigned o = 0; o < 2; ++o) {
      data[0] = operands[o][0];
      MAIL->step = i;
      const uint32_t old =
          try_then(0x00B5262F | (uint32_t)operations[i] << 27, MV_A0_A2, (uint32_t)(uintptr_t)data,
                   operands[o][1]);
      const uint32_t tag = 0x28000000 | (uint32_t)operations[i] << 16 | o << 8;
      record(tag, old);
      put(tag | 8, data[0]);
    }
  }
  // AMOADD.W, LR.W and SC.W in C's flow of code, in LP SRAM and in HP SRAM, with a store before
  // and loads after.
  volatile uint32_t* const words[] = {data, (volatile uint32_t*)0x4080C000};
  for (unsigned i = 0; i < 2; ++i) {
    volatile uint32_t* const word = words[i];
    const uint32_t tag = 0x29000000 | (i + 1) << 16;
    uint32_t old, failed;
    *word = 100;
    __asm__ volatile("fence\namoadd.w %0, %1, (%2)" : "=&r"(old) : "r"(11), "r"(word) : "memory");
    put(tag, old);
    put(tag | 1, *word);
    __asm__ volatile("fence" ::: "memory");
    put(tag | 2, *word);
    __asm__ volatile("lr.w %0, (%3)\nsc.w %1, %2, (%3)"
                     : "=&r"(old), "=&r"(failed) : "r"(55), "r"(word) : "memory");
    put(tag | 3, old);
    put(tag | 4, failed);
    put(tag | 5, *word);
    __asm__ volatile("amoswap.w %0, %1, (%2)\namoadd.w %0, %1, (%2)"
                     : "=&r"(old) : "r"(9), "r"(word) : "memory");
    put(tag | 6, old);
    put(tag | 7, *word);
  }
  // amoadd.w with rd the address's register, then the operand's, then x0. The old value is
  // another word's address, to show where the store goes.
  static const uint32_t same[] = {0x00B5252F, 0x00B525AF, 0x00B5202F};
  for (unsigned i = 0; i < 3; ++i) {
    const uint32_t tag = 0x29030000 | i << 8;
    data[0] = (uint32_t)(uintptr_t)&data[2];
    data[1] = data[3] = 0;
    data[2] = 0x1000;
    const uint32_t a0 = try(same[i], (uint32_t)(uintptr_t)data, 5);
    put(tag, a0 - (uint32_t)(uintptr_t)data);
    put(tag | 1, data[0] - (uint32_t)(uintptr_t)data);
    for (unsigned w = 1; w < 4; ++w) put(tag | (w + 1), data[w]);
  }
  // SC.W after LR.W: with nothing between, with a load, with a store elsewhere, at the next word,
  // again after one that worked, and with no LR.W.
  data[0] = 1;
  uint32_t a, b, c, d, e;
  __asm__ volatile(
      ".option push\n.option norvc\n"
      "lr.w t2, (%5)\nsc.w %0, %6, (%5)\nsc.w %1, %6, (%5)\n"
      "lr.w t2, (%5)\nlw t2, 8(%5)\nsc.w %2, %6, (%5)\n"
      "lr.w t2, (%5)\nsw %6, 8(%5)\nsc.w %3, %6, (%5)\n"
      "addi t3, %5, 4\nlr.w t2, (%5)\nsc.w %4, %6, (t3)\n.option pop"
      : "=&r"(a), "=&r"(b), "=&r"(c), "=&r"(d), "=&r"(e)
      : "r"(data), "r"(7)
      : "t2", "t3", "memory");
  put(0x29000000, a);
  put(0x29000001, b);
  put(0x29000002, c);
  put(0x29000003, d);
  put(0x29000004, e);
}

static void place(unsigned n) {
  // Address 0, the HP CPU's interrupt blocks, the ROM, HP SRAM, flash, LP SRAM's end and what
  // follows, HP and LP devices, and places with nothing.
  static const uint32_t places[PLACES] = {
      0,          0x20001000, 0x20001800, 0x40000000, 0x40050000, 0x40800000, 0x42000000, 0x50003FFC,
      0x50004000, 0x60000078, 0x60010000, 0x600C5000, 0x600B0180, 0x600B1000, 0x600B3000, 0x70000000};
  put(0x2A000000 | n << 16 | 0xFF, places[n]);
  MAIL->step = 1;
  record(0x2A000000 | n << 16, try(0x00052503, places[n], 0));
  if (n != 5 && n != 8 && n != 15) return;
  MAIL->step = 2;
  record(0x2B000000 | n << 16, try(0x00B52023, places[n], 0));
  if (n == 15) return;  // Never comes back.
  MAIL->step = 3;
  record(0x2C000000 | n << 16, try(0x000503E7, places[n], 0));
}

void lp_main(void) {
  RESUME = 0;
  MAIL->boots = MAIL->boots + 1;
  const uint32_t stage = MAIL->stage;
  switch (stage) {
    case kRegisters: registers(0x20000000); break;
    case kAgain: registers(0x21000000); break;
    case kCsrRead: csr_read(); break;
    case kCsrWrite: csr_write(); break;
    case kTraps: traps(); break;
    case kAtomics: atomics(); break;
    case kClock:
      while (MAIL->stop == 0) MAIL->counter = try(CSRR_A0(0xB00u), 0, 0);
      break;
    case kNothing: break;
    default: place(stage - kPlaces); break;
  }
  finish(1);
}
