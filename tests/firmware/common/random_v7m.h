// SPDX-License-Identifier: Apache-2.0
// Generates random Armv7E-M instruction sequences, for comparison with QEMU. Built for
// Armv8-M Mainline (the Cortex-M33), sequences also use what it adds: load-acquire and
// store-release, FPv5 and the stack limits. Built for the Cortex-M4, they stay as they were. Every encoding
// made here is one the architecture defines: none is UNPREDICTABLE, since two correct
// emulators may then differ. Changing anything here means capturing again. Built with
// REAL_HW, for real hardware (an nRF52840 or an MCXN947), sequences also do what QEMU models
// differently.
#pragma once

#include <stdint.h>

#ifndef SEED
#define SEED 1
#endif
#define INSTRUCTIONS 16
// Each instruction is at most two halfwords, and an IT block or exclusive pair adds four
// more instructions at most.
#define CODE_HALFWORDS (2 * (INSTRUCTIONS + 5) + 2)

static uint32_t state = SEED;
static uint32_t random32(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}
static uint32_t pick(uint32_t count) { return ((random32() >> 16) * count) >> 16; }

// Awkward values turn up often.
static uint32_t value(void) {
  static const uint32_t edges[] = {0,          1,          2,          31,         32,
                                   33,         0xFF,       0x7FFF,     0x8000,     0xFFFF,
                                   0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x80008000, 0x7F7F7F7F};
  switch (pick(4)) {
    case 0:
      return edges[pick(sizeof edges / sizeof edges[0])];
    case 1:
      return pick(64);
    default:
      return random32();
  }
}

// r5 is an offset and r6 points into the data, so that memory accesses stay in bounds.
// Neither is ever written. SP and PC are written only as instructions that use them must.
static uint32_t target(void) {
  static const uint8_t registers[] = {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 12, 14};
  return registers[pick(12)];
}
static uint32_t low_target(void) {
  const uint32_t r = pick(6);
  return r == 5 ? 7 : r;
}
static uint32_t source(void) {  // Anything but SP and PC.
  const uint32_t r = pick(14);
  return r == 13 ? 14 : r;
}
static uint32_t source_not_base(void) {  // Stores that write back cannot store the base.
  const uint32_t r = source();
  return r == 6 ? 7 : r;
}
static uint32_t low(void) { return pick(8); }
#define DATA_BASE 6
#define OFFSET 5

static uint32_t wide(uint32_t first, uint32_t second) { return first | second << 16; }

// A register list of at least two registers that a sequence may write.
static uint32_t target_list(void) {
  uint32_t list = 0;
  while (__builtin_popcount(list) < 2) list |= 1u << target();
  for (uint32_t extra = pick(6); extra != 0; --extra) list |= 1u << target();
  return list;
}
static uint32_t source_list(void) {
  uint32_t list = 0;
  while (__builtin_popcount(list) < 2) list |= 1u << source();
  return list;
}

// Data processing with a modified immediate or a shifted register (A5.3.1, A5.3.11).
static uint32_t data_processing(uint32_t shifted) {
  static const uint8_t ops[] = {0, 1, 2, 3, 4, 8, 10, 11, 13, 14};
  const uint32_t op = ops[pick(10)];
  uint32_t s = pick(2), rn = source(), rd = target();
  if ((op == 0 || op == 4 || op == 8 || op == 13) && pick(4) == 0) {
    rd = 15;  // TST, TEQ, CMN, CMP.
    s = 1;
  } else if ((op == 2 || op == 3) && pick(3) == 0) {
    rn = 15;  // MOV, MVN.
  }
  if (!shifted) {
    const uint32_t imm12 = pick(4096);
    return wide(0xF000 | (imm12 >> 11) << 10 | op << 5 | s << 4 | rn,
                (imm12 >> 8 & 7) << 12 | rd << 8 | (imm12 & 0xFF));
  }
  if (pick(8) == 0) {  // PKHBT or PKHTB.
    const uint32_t amount = pick(32);
    const uint32_t tb = amount == 0 ? 0 : pick(2);
    return wide(0xEAC0 | source(),
                (amount >> 2) << 12 | target() << 8 | (amount & 3) << 6 | tb << 5 | source());
  }
  const uint32_t amount = pick(32);
  return wide(0xEA00 | op << 5 | s << 4 | rn,
              (amount >> 2) << 12 | rd << 8 | (amount & 3) << 6 | pick(4) << 4 | source());
}

// Data processing with a plain binary immediate (A5.3.3).
static uint32_t plain_immediate(void) {
  const uint32_t rd = target(), rn = source();
  const uint32_t imm12 = pick(4096);
  const uint32_t i = imm12 >> 11, imm3 = imm12 >> 8 & 7, imm8 = imm12 & 0xFF;
  switch (pick(9)) {
    case 0:
      return wide(0xF200 | i << 10 | (pick(4) == 0 ? 15 : rn), imm3 << 12 | rd << 8 | imm8);
    case 1:
      return wide(0xF2A0 | i << 10 | (pick(4) == 0 ? 15 : rn), imm3 << 12 | rd << 8 | imm8);
    case 2:
      return wide(0xF240 | i << 10 | pick(16), imm3 << 12 | rd << 8 | imm8);  // MOVW
    case 3:
      return wide(0xF2C0 | i << 10 | pick(16), imm3 << 12 | rd << 8 | imm8);  // MOVT
    case 4: {  // SSAT and USAT, shifted left or right. A right shift of 0 is SSAT16.
      const uint32_t sh = pick(2);
      const uint32_t amount = sh ? 1 + pick(31) : pick(32);
      return wide((pick(2) ? 0xF300 : 0xF380) | sh << 5 | rn,
                  (amount >> 2) << 12 | rd << 8 | (amount & 3) << 6 | pick(32));
    }
    case 5:
      return wide((pick(2) ? 0xF320 : 0xF3A0) | rn, rd << 8 | pick(16));  // xSAT16
    case 6: {                                                             // SBFX and UBFX.
      const uint32_t lsb = pick(32);
      const uint32_t width = 1 + pick(32 - lsb);
      return wide((pick(2) ? 0xF340 : 0xF3C0) | rn,
                  (lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | (width - 1));
    }
    default: {  // BFI, and BFC with Rn = 15.
      const uint32_t lsb = pick(32);
      const uint32_t msb = lsb + pick(32 - lsb);
      return wide(0xF360 | (pick(4) == 0 ? 15 : rn),
                  (lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | msb);
    }
  }
}

// Data processing with registers (A5.3.12 to A5.3.15).
static uint32_t data_register(void) {
  const uint32_t rd = target(), rn = source(), rm = source();
  switch (pick(8)) {
    case 0:  // Shifts by a register.
      return wide(0xFA00 | pick(4) << 5 | pick(2) << 4 | rn, 0xF000 | rd << 8 | rm);
    case 1:  // Extends, with or without an addition.
      return wide(0xFA00 | pick(6) << 4 | (pick(2) ? 15 : rn),
                  0xF080 | rd << 8 | pick(4) << 4 | rm);
    case 2:
    case 3:
    case 4: {  // Parallel addition and subtraction.
      static const uint8_t ops[] = {0, 1, 2, 4, 5, 6};
      return wide(0xFA80 | ops[pick(6)] << 4 | rn,
                  0xF000 | rd << 8 | pick(2) << 6 | pick(3) << 4 | rm);
    }
    default:  // QADD, QDADD, QSUB, QDSUB, REV, REV16, RBIT, REVSH, SEL and CLZ.
      switch (pick(4)) {
        case 0:
          return wide(0xFA80 | rn, 0xF080 | rd << 8 | pick(4) << 4 | rm);
        case 1:
          return wide(0xFA90 | rm, 0xF080 | rd << 8 | pick(4) << 4 | rm);
        case 2:
          return wide(0xFAA0 | rn, 0xF080 | rd << 8 | rm);
        default:
          return wide(0xFAB0 | rm, 0xF080 | rd << 8 | rm);
      }
  }
}

// Multiplies, divides and absolute differences (A5.3.16, A5.3.17).
static uint32_t multiply(void) {
  const uint32_t rd = target(), rn = source(), rm = source();
  const uint32_t ra = pick(3) == 0 ? 15 : source();
  switch (pick(12)) {
    case 0:
      return wide(0xFB00 | rn, ra << 12 | rd << 8 | rm);  // MUL, MLA
    case 1:
      return wide(0xFB00 | rn, source() << 12 | rd << 8 | 1 << 4 | rm);  // MLS
    case 2:
      return wide(0xFB10 | rn, ra << 12 | rd << 8 | pick(4) << 4 | rm);  // SMLAxy
    case 3:
      return wide(0xFB20 | rn, ra << 12 | rd << 8 | pick(2) << 4 | rm);  // SMLAD
    case 4:
      return wide(0xFB30 | rn, ra << 12 | rd << 8 | pick(2) << 4 | rm);  // SMLAWy
    case 5:
      return wide(0xFB40 | rn, ra << 12 | rd << 8 | pick(2) << 4 | rm);  // SMLSD
    case 6:
      return wide(0xFB50 | rn, ra << 12 | rd << 8 | pick(2) << 4 | rm);  // SMMLA
    case 7:
      return wide(0xFB60 | rn, source() << 12 | rd << 8 | pick(2) << 4 | rm);  // SMMLS
    case 8:
      return wide(0xFB70 | rn, ra << 12 | rd << 8 | rm);  // USADA8
    case 9:                                               // SDIV and UDIV.
      return wide(0xFB90 | (pick(2) ? 2 : 0) << 4 | rn, 0xF0F0 | rd << 8 | rm);
    default: {  // Long multiplies, with distinct halves.
      const uint32_t lo = target();
      uint32_t hi = target();
      while (hi == lo) hi = target();
      static const uint16_t forms[] = {0x000, 0x200, 0x400, 0x600, 0x606, 0x408, 0x409,
                                       0x40A, 0x40B, 0x40C, 0x40D, 0x50C, 0x50D};
      const uint32_t form = forms[pick(13)];
      return wide(0xFB80 | (form >> 8) << 4 | rn, lo << 12 | hi << 8 | (form & 0xF) << 4 | rm);
    }
  }
}

// Single loads and stores (A5.3.7 to A5.3.10), based on r6 except for literals.
static uint32_t load_store(void) {
  const uint32_t load = pick(3) != 0;
  const uint32_t size = pick(3);  // Byte, halfword, word.
  const uint32_t sign = load && size < 2 ? pick(2) : 0;
  const uint32_t rt = load ? target() : source_not_base();
  const uint32_t first = 0xF800 | sign << 8 | size << 5 | load << 4 | DATA_BASE;
  switch (pick(5)) {
    case 0:
      return wide(first | 1 << 7, rt << 12 | pick(2048));
    case 1: {  // Offset, pre-indexed or post-indexed, or unprivileged.
      static const uint8_t forms[] = {4, 5, 7, 1, 3, 6};  // PUW: not 0 or 2.
      const uint32_t puw = forms[pick(6)];
      const uint32_t amount = (puw & 1) ? pick(64) : pick(256);
      return wide(first, rt << 12 | 1 << 11 | puw << 8 | amount);
    }
    case 2:
      return wide(first, rt << 12 | pick(4) << 4 | OFFSET);
    case 3:
      if (load) return wide((first & ~0xFu) | 15 | 1 << 7, rt << 12 | pick(1024));  // Literal.
      return wide(first | 1 << 7, rt << 12 | pick(2048));
    default:  // LDRD and STRD.
    {
      static const uint8_t forms[] = {4, 5, 1, 6, 7, 3};  // PUW with W or P.
      const uint32_t puw = forms[pick(6)];
      const uint32_t first_reg = target();
      uint32_t second = target();
      while (second == first_reg) second = target();
      const uint32_t l = pick(2);
      const uint32_t t = l ? first_reg : source_not_base();
      const uint32_t t2 = l ? second : source_not_base();
      return wide(
          0xE840 | (puw >> 2) << 8 | (puw >> 1 & 1) << 7 | (puw & 1) << 5 | l << 4 | DATA_BASE,
          t << 12 | t2 << 8 | ((puw & 1) ? pick(16) : pick(128)));
    }
  }
}

// Load and store multiple, based on r6 or the stack (A5.3.5).
static uint32_t load_store_multiple(void) {
  switch (pick(4)) {
    case 0:
      return wide(0xE92D, source_list());  // PUSH.W
    case 1:
      return wide(0xE8BD, target_list());  // POP.W
    case 2: {  // STMIA, STMDB. With writeback, the base cannot be stored.
      const uint32_t writeback = pick(2);
      uint32_t list = source_list();
      if (writeback) {
        list &= ~(1u << DATA_BASE);
        if (__builtin_popcount(list) < 2) list |= 1u << 0 | 1u << 1;
      }
      return wide((pick(2) ? 0xE880 : 0xE900) | writeback << 5 | DATA_BASE, list);
    }
    default: {
      const uint32_t first = pick(2) ? 0xE890 : 0xE910;  // LDMIA, LDMDB
      return wide(first | pick(2) << 5 | DATA_BASE, target_list());
    }
  }
}

// Hints, barriers and special registers (A5.3.4). CPS is not allowed in an IT block.
static uint32_t it_left;  // Instructions still to come in an IT block.
static uint32_t control(void) {
  switch (pick(6)) {
    case 0:
      return wide(0xF3AF, 0x8000 | pick(2));  // NOP.W, YIELD.W
    case 1: {                                 // CLREX, barriers
      uint32_t option = pick(4) == 0 ? 2 : 4 + pick(3);
#ifndef REAL_HW
      // In an IT block, an ISB that runs ends the block on a real Cortex-M4, but not on
      // QEMU or a Cortex-M33. For QEMU, a DSB instead.
      if (option == 6 && it_left != 0) option = 4;
#endif
      return wide(0xF3BF, 0x8F0F | option << 4);
    }
    case 2: {
#ifdef __ARM_ARCH_8M_MAIN__  // MSPLIM and PSPLIM too.
      static const uint8_t readable[] = {0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 16, 17, 18, 19, 20};
#else
      static const uint8_t readable[] = {0, 1, 2, 3, 5, 6, 7, 8, 16, 17, 18, 19, 20};
#endif
      return wide(0xF3EF, 0x8000 | target() << 8 |
                              readable[pick(sizeof readable / sizeof readable[0])]);
    }
    case 3:
      return wide(0xF380 | source(), 0x8000 | (1 + pick(3)) << 10);  // MSR APSR
    case 4:
      return wide(0xF380 | source(), 0x8800 | (16 + pick(3)));  // PRIMASK, BASEPRI
    default:
      return pick(2) && it_left == 0 ? 0xB662 | pick(2) << 4 : 0xBF00 | pick(2) << 4;
  }
}

// Exclusive accesses, as a pair that should succeed, or alone.
static uint32_t pending_store;  // STREX to follow the instruction returned, or zero.
// A STREX alone would fail, but if r6 has become unaligned it faults first, unless (as QEMU
// does) the failed check of the monitor comes first. So it always follows a LDREX, and for
// real hardware sometimes to another address.
static uint32_t exclusive(void) {
  const uint32_t size = pick(3);  // Byte, halfword, word.
  const uint32_t offset = pick(16) * 4;
  const uint32_t rt = target();
  uint32_t load, store;
  const uint32_t data = source();
  uint32_t status = target();
  while (status == data) status = target();
#ifdef __ARM_ARCH_8M_MAIN__
  // LDAEX and STLEX, with no offset, either or both in place of LDREX and STREX.
  if (pick(2)) {
    const uint32_t release = pick(2);
    load = pick(2) ? wide(0xE8D0 | DATA_BASE, rt << 12 | 0xF0F | (0xC + size) << 4)
                   : size == 2 ? wide(0xE850 | DATA_BASE, rt << 12 | 0xF00)
                               : wide(0xE8D0 | DATA_BASE, rt << 12 | 0xF0F | (4 + size) << 4);
    store = wide(0xE8C0 | DATA_BASE, data << 12 | 0xF00 | (release ? 0xC : 4) << 4 |
                                         size << 4 | status);
    if (size == 2 && !release) store = wide(0xE840 | DATA_BASE, data << 12 | status << 8);
    pending_store = store;
    return load;
  }
#endif
  if (size == 2) {
    load = wide(0xE850 | DATA_BASE, rt << 12 | 0xF00 | offset / 4);
    // Another address only for real hardware (REAL_HW), which does not check it. QEMU
    // does, so sequences for QEMU keep to the same one.
    const uint32_t other = pick(4) ? offset / 4 : pick(16);
#ifdef REAL_HW
    store = wide(0xE840 | DATA_BASE, data << 12 | status << 8 | other);
#else
    (void)other;
    store = wide(0xE840 | DATA_BASE, data << 12 | status << 8 | offset / 4);
#endif
  } else {
    load = wide(0xE8D0 | DATA_BASE, rt << 12 | 0xF0F | (4 + size) << 4);
    store = wide(0xE8C0 | DATA_BASE, data << 12 | 0xF00 | (4 + size) << 4 | status);
  }
  // A LDREX alone could leave the monitor open for a later STREX, after a store that QEMU
  // would notice and a real monitor need not.
  pending_store = store;
  return load;
}

#ifdef __ARM_FP
// Floating-point values, with every awkward kind often.
static uint32_t fp_value(void) {
  static const uint32_t edges[] = {
      0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x3F000000, 0x40000000, 0x7F800000,
      0xFF800000, 0x7FC00000, 0xFFC00000, 0x7F800001, 0xFFBFFFFF, 0x7FC12345, 0x7FA00000,
      0x00000001, 0x007FFFFF, 0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x4B000000,
      0x4F000000, 0xCF000000, 0x4F800000, 0x477FE000, 0x47800000, 0x33800000, 0x3FC00000,
      0x40400000, 0x3EAAAAAB, 0x00400000, 0x80000001};
  switch (pick(4)) {
    case 0:
      return edges[pick(sizeof edges / sizeof edges[0])];
    case 1:  // Near 1, with few fraction bits.
      return (random32() & 0x80000000) | (120 + pick(16)) << 23 | (random32() & 0x7F0000);
    case 2:  // Small integers, for conversions.
      return pick(2) ? pick(100) : (uint32_t)-(int32_t)pick(100);
    default:
      return random32();
  }
}

// Random modes, flags and NZCV.
static uint32_t fp_status(void) {
  uint32_t status = random32() & 0xF000009F;
  status |= pick(4) << 22;               // RMode
  if (pick(4) == 0) status |= 1u << 24;  // FZ
  if (pick(4) == 0) status |= 1u << 25;  // DN
  if (pick(8) == 0) status |= 1u << 26;  // AHP
  return status;
}

static uint32_t fp_reg(void) { return pick(32); }
// A single-precision register in the D, N or M field of a data-processing instruction.
static uint32_t fp_d(uint32_t s) { return (s & 1) << 22 | (s >> 1) << 12; }
static uint32_t fp_n(uint32_t s) { return (s & 1) << 7 | (s >> 1) << 16; }
static uint32_t fp_m(uint32_t s) { return (s & 1) << 5 | (s >> 1); }
// The two halves of a 32-bit encoding written as one number, first halfword high.
static uint32_t split(uint32_t encoding) { return wide(encoding >> 16, encoding & 0xFFFF); }

// Floating-point data processing (A6.4).
static uint32_t fp_data(void) {
  const uint32_t d = fp_d(fp_reg());
  const uint32_t m = fp_m(fp_reg());
  switch (pick(12)) {
    case 0:
    case 1:
    case 2:
    case 3: {  // Arithmetic: VMLA to VFNMS, and VDIV.
      static const uint32_t opc1[] = {0x0, 0x1, 0x2, 0x3, 0x8, 0x9, 0xA};
      const uint32_t o = opc1[pick(7)];
      const uint32_t op = o == 0x8 ? 0 : pick(2);
      return split(0xEE000A00 | o << 20 | d | fp_n(fp_reg()) | op << 6 | m);
    }
    case 4: {  // VMOV immediate
      const uint32_t imm = pick(256);
      return split(0xEEB00A00 | d | (imm >> 4) << 16 | (imm & 15));
    }
    case 5:  // VMOV, VABS, VNEG, VSQRT
      return split(0xEEB00A40 | pick(2) << 16 | d | pick(2) << 7 | m);
    case 6:  // VCVTB, VCVTT, either way
      return split(0xEEB20A40 | pick(2) << 16 | d | pick(2) << 7 | m);
    case 7:  // VCMP, VCMPE, with a register or zero
      return pick(2) ? split(0xEEB40A40 | d | pick(2) << 7 | m)
                     : split(0xEEB50A40 | d | pick(2) << 7);
    case 8:  // VCVT from an integer, signed or not
      return split(0xEEB80A40 | d | pick(2) << 7 | m);
    case 9:  // VCVT, VCVTR to an integer, signed or not
      return split(0xEEBC0A40 | pick(2) << 16 | d | pick(2) << 7 | m);
    default: {  // VCVT between fixed and floating point, in place
      const uint32_t size32 = pick(2);
      const uint32_t imm = pick(size32 ? 32 : 17);
      return split(0xEEBA0A40 | pick(2) << 18 | pick(2) << 16 | d | size32 << 7 | (imm & 1) << 5 |
                   imm >> 1);
    }
  }
}

// Transfers between core and floating-point registers (A6.6, A6.7).
static uint32_t fp_transfer(void) {
  switch (pick(6)) {
    case 0:  // VMOV Sn, Rt
      return split(0xEE000A10 | fp_n(fp_reg()) | source() << 12);
    case 1:  // VMOV Rt, Sn
      return split(0xEE100A10 | fp_n(fp_reg()) | target() << 12);
    case 2: {  // VMOV between half of a D register and Rt
      const uint32_t to_core = pick(2);
      return split(0xEE000B10 | to_core << 20 | pick(2) << 21 | pick(16) << 16 |
                   (to_core ? target() : source()) << 12);
    }
    case 3: {  // VMOV between two core registers and two S, or one D, registers
      const uint32_t to_core = pick(2);
      const uint32_t rt = to_core ? target() : source();
      uint32_t rt2 = to_core ? target() : source();
      if (to_core && rt2 == rt) rt2 = rt == 0 ? 1 : 0;
      const uint32_t doubles = pick(2);
      const uint32_t m = doubles ? pick(16) : fp_m(pick(31));
      return split(0xEC400A10 | to_core << 20 | rt2 << 16 | rt << 12 | doubles << 8 | m);
    }
    case 4:  // VMRS, to a register or the flags
      return split(0xEEF10A10 | (pick(2) ? 15 : target()) << 12);
    default:  // VMSR
      return split(0xEEE10A10 | source() << 12);
  }
}

// Floating-point loads and stores (A6.5), on r6, the stack or literals.
static uint32_t fp_memory(void) {
  const uint32_t doubles = pick(2);
  switch (pick(4)) {
    case 0:
    case 1: {  // VLDR, VSTR
      const uint32_t load = pick(2);
      const uint32_t literal = load && pick(4) == 0;
      const uint32_t first = doubles ? pick(16) : fp_reg();
      const uint32_t reg = doubles ? (first & 15) << 12 | (first >> 4) << 22 : fp_d(first);
      return split(0xED000A00 | pick(2) << 23 | load << 20 | (literal ? 15 : DATA_BASE) << 16 |
                   reg | doubles << 8 | pick(256));
    }
    case 2: {  // VLDM, VSTM: increment after, with writeback or not, or decrement before
      const uint32_t decrement = pick(2);
      const uint32_t limit = doubles ? 16 : 32;
      const uint32_t first = pick(limit);
      const uint32_t count = 1 + pick(limit - first < 8 ? limit - first : 8);
      const uint32_t reg = doubles ? (first & 15) << 12 | (first >> 4) << 22 : fp_d(first);
      return split(0xEC000A00 | (decrement ? 1u << 24 : 1u << 23) |
                   (decrement ? 1 : pick(2)) << 21 | pick(2) << 20 | DATA_BASE << 16 | reg |
                   doubles << 8 | (doubles ? 2 * count : count));
    }
    default: {  // VPUSH, VPOP
      const uint32_t limit = doubles ? 16 : 32;
      const uint32_t first = pick(limit);
      const uint32_t count = 1 + pick(limit - first < 8 ? limit - first : 8);
      const uint32_t reg = doubles ? (first & 15) << 12 | (first >> 4) << 22 : fp_d(first);
      return split((pick(2) ? 0xED2D0A00 : 0xECBD0A00) | reg | doubles << 8 |
                   (doubles ? 2 * count : count));
    }
  }
}

#if defined(__ARM_ARCH_8M_MAIN__) || defined(TEST_M7)
// FPv5: VSEL, VMAXNM, VMINNM, and VRINT and VCVT with a rounding mode given, may not
// be conditional, so in IT blocks only VRINTR, VRINTZ and VRINTX.
static uint32_t fp_v5(void) {
  const uint32_t d = fp_d(fp_reg());
  const uint32_t m = fp_m(fp_reg());
  switch (it_left != 0 ? 4 : pick(5)) {
    case 0:  // VSEL: EQ, VS, GE, GT
      return split(0xFE000A00 | pick(4) << 20 | d | fp_n(fp_reg()) | m);
    case 1:  // VMAXNM, VMINNM
      return split(0xFE800A00 | d | fp_n(fp_reg()) | pick(2) << 6 | m);
    case 2:  // VRINTA, VRINTN, VRINTP, VRINTM
      return split(0xFEB80A40 | pick(4) << 16 | d | m);
    case 3:  // VCVTA, VCVTN, VCVTP, VCVTM to an integer, signed or not
      return split(0xFEBC0A40 | pick(4) << 16 | d | pick(2) << 7 | m);
    default:  // VRINTR, VRINTZ, VRINTX
      return pick(3) == 0 ? split(0xEEB70A40 | d | m) : split(0xEEB60A40 | d | pick(2) << 7 | m);
  }
}
#endif

#ifdef TEST_M7_DP
// FPv5-D16. Both halves of a random double alias the same S registers that
// single-precision operations, transfers and exception frames use.
static uint32_t fp_double(void) {
  const uint32_t d = pick(16) << 12;
  const uint32_t n = pick(16) << 16;
  const uint32_t m = pick(16);
  switch (pick(12)) {
    case 0:
    case 1:
    case 2:
    case 3: {
      static const uint32_t opcode[] = {0, 1, 2, 3, 8, 9, 10};
      const uint32_t o = opcode[pick(7)];
      return split(0xEE000B00 | o << 20 | d | n | (o == 8 ? 0 : pick(2) << 6) | m);
    }
    case 4: // VMOV, VABS, VNEG, VSQRT
      return split(0xEEB00B40 | pick(2) << 16 | d | pick(2) << 7 | m);
    case 5: // VCMP, VCMPE
      return split(0xEEB40B40 | d | pick(2) << 7 | m);
    case 6: // Narrow or widen
      return pick(2) ? split(0xEEB70BC0 | fp_d(fp_reg()) | m)
                     : split(0xEEB70AC0 | d | fp_m(fp_reg()));
    case 7:
      return split(0xEEB80B40 | d | pick(2) << 7 | fp_m(fp_reg()));
    case 8:
      return split(0xEEBC0B40 | pick(2) << 16 | fp_d(fp_reg()) | pick(2) << 7 | m);
    case 9:
      return split(0xEEB00B00 | d | n | m);
    case 10:
      if (!it_left) return split(0xFE800B00 | d | n | pick(2) << 6 | m);
      return split(0xEEB70B40 | d | m);
    default:
      if (!it_left) return split(0xFE000B00 | pick(4) << 20 | d | n | m);
      return split(0xEEB60B40 | d | pick(2) << 7 | m);
  }
}
#endif

static uint32_t floating_point(void) {
#ifdef TEST_M7_DP
  if (pick(3) == 0) return fp_double();
#endif
  switch (pick(8)) {
    case 0:
    case 1:
    case 2:
    case 3:
      return fp_data();
    case 4:
    case 5:
      return fp_transfer();
    default:
      return fp_memory();
  }
}
#define PLAIN_KINDS_V7 22
// Whether floating-point instructions may go in IT blocks. QEMU 11.1 checks once per
// translated block whether a new floating-point context starts, at its first floating-point
// instruction, so it misses the start if that one is skipped by its condition.
static uint32_t conditional_fp = 1;
#else
#define PLAIN_KINDS_V7 16
#endif
#ifdef __ARM_ARCH_8M_MAIN__
#define PLAIN_KINDS (PLAIN_KINDS_V7 + 2)
// LDA and STL, of a byte, halfword or word, at r6.
static uint32_t acquire_release(void) {
  const uint32_t size = pick(3);
  if (pick(2)) return wide(0xE8D0 | DATA_BASE, target() << 12 | 0xF0F | (8 + size) << 4);
  return wide(0xE8C0 | DATA_BASE, source() << 12 | 0xF0F | (8 + size) << 4);
}
#elif defined(TEST_M7)
#define PLAIN_KINDS (PLAIN_KINDS_V7 + 1)
#else
#define PLAIN_KINDS PLAIN_KINDS_V7
#endif

// One instruction that is neither a branch nor an IT, so that it may go in an IT block.
static uint32_t plain_16(void);
static uint32_t plain_instruction(void) {
  switch (pick(PLAIN_KINDS)) {
#ifdef __ARM_ARCH_8M_MAIN__
    case PLAIN_KINDS_V7:
      return acquire_release();
    case PLAIN_KINDS_V7 + 1:
#ifdef __ARM_FP
      if (it_left != 0 && !conditional_fp) return plain_16();
      return fp_v5();
#else
      return acquire_release();
#endif
#elif defined(TEST_M7)
    case PLAIN_KINDS_V7:
      if (it_left != 0 && !conditional_fp) return plain_16();
      return fp_v5();
#endif
#ifdef __ARM_FP
    case 16:
    case 17:
    case 18:
    case 19:
    case 20:
    case 21:
      if (it_left != 0 && !conditional_fp) return plain_16();
      return floating_point();
#endif
    case 0:
    case 1:
      return data_processing(0);
    case 2:
    case 3:
      return data_processing(1);
    case 4:
      return plain_immediate();
    case 5:
    case 6:
      return data_register();
    case 7:
    case 8:
      return multiply();
    case 9:
    case 10:
      return load_store();
    case 11:
      return load_store_multiple();
    case 12:
      return control();
    default:
      return plain_16();
  }
}

// 16-bit instructions, other than branches, IT and CBZ.
static uint32_t plain_16(void) {
  const uint32_t rd = low_target(), rn = low(), rm = low();
  switch (pick(16)) {
    case 0:
      return pick(3) << 11 | pick(32) << 6 | rm << 3 | rd;
    case 1:
      return 0x1800 | pick(4) << 9 | rm << 6 | rn << 3 | rd;
    case 2:
      return 0x2000 | pick(4) << 11 | rd << 8 | pick(256);
    case 3:
    case 4:
      return 0x4000 | pick(16) << 6 | rm << 3 | rd;
    case 5: {  // ADD and MOV with high registers, from anything but SP and PC.
      const uint32_t r = pick(2) ? low_target() : 8 + pick(5);
      return 0x4400 | pick(2) << 9 | (r & 8) << 4 | source() << 3 | (r & 7);
    }
    case 6:
      return 0x4500 | 1 << 7 | source() << 3 | pick(7);  // CMP with a high register.
    case 7:
      return 0x4800 | rd << 8 | pick(256);
    case 8:
      return 0x5000 | pick(8) << 9 | OFFSET << 6 | DATA_BASE << 3 | rd;
    case 9:
      return 0x6000 + (pick(6) << 11) + (pick(32) << 6) + (DATA_BASE << 3) + rd;
    case 10:
      return 0x9000 | pick(2) << 11 | rd << 8 | pick(256);
    case 11:
      return 0xA000 | pick(2) << 11 | rd << 8 | pick(256);
    case 12:
      switch (pick(5)) {
        case 0:
          return 0xB000 | pick(2) << 7 | pick(5);
        case 1:
          return 0xB400 | pick(2) << 8 | (1 + pick(255));
        case 2:
          return 0xBC00 | ((1 + pick(255)) & ~0x60u) | 1;
        case 3:
          return 0xC600 | ((1 + pick(255)) & ~0x40u) | 1;
        default:
          return 0xCE00 | ((1 + pick(255)) & ~0x60u) | 1;
      }
    case 13:
      return 0xB200 | pick(4) << 6 | rm << 3 | rd;
    case 14: {
      static const uint8_t forms[] = {0, 1, 3};
      return 0xBA00 | (uint32_t)forms[pick(3)] << 6 | rm << 3 | rd;
    }
    default:
      return 0xDF01 + pick(255);  // SVC, ending the sequence early.
  }
}

// Instructions that fault. Not in IT blocks.
static uint32_t faulting(void) {
#ifdef TEST_M7
  // VADD.F64 is valid on a double-precision M7. Use an explicit UDF.W here.
  if (pick(4) == 0) return wide(0xF7F0, 0xA000 | pick(16));
#elif defined(__ARM_FP)
  if (pick(4) == 0) return wide(0xEE30, 0x0B00 | pick(16) << 12);  // VADD.F64: undefined
#endif
  switch (pick(3)) {
    case 0:
      return 0xDE00 | pick(256);  // UDF
    case 1:
      return wide(0xF7F0 | pick(16), 0xA000 | pick(4096));  // UDF.W
    default:
      return wide(0xEE00 | pick(16), low() << 12 | 0x0A10);  // VMOV, no FPU
  }
}

// Set when any_instruction returns a branch, which is given its offset later. A wide one
// is B<c>.W, B.W or BL as the low bits of its first halfword are 0, 1 or 2.
static uint32_t made_branch;

static uint32_t any_instruction(void) {
  if (pending_store != 0) {
    const uint32_t store = pending_store;
    pending_store = 0;
    return store;
  }
  if (it_left != 0) {
    const uint32_t word = plain_instruction();
    --it_left;
    return word;
  }
  switch (pick(25)) {
    case 24:
      return faulting();
    case 0: {  // IT, with a firstcond of AL only for all-then blocks.
      const uint32_t cond = pick(15);
      const uint32_t count = 1 + pick(4);
      uint32_t mask = 1u << (4 - count);
      for (uint32_t i = 1; i < count; ++i) {
        const uint32_t then = cond == 14 ? 1 : pick(2);
        mask |= (then ? (cond & 1) : (~cond & 1)) << (4 - i);
      }
      it_left = count;
      return 0xBF00 | cond << 4 | mask;
    }
    case 1:
      made_branch = 1;
      return 0xD000 | pick(14) << 8;  // B<c>
    case 2:
      made_branch = 1;
      return 0xE000;  // B
    case 3:
      made_branch = 1;
      return 0xB100 | pick(2) << 11 | low();  // CBZ, CBNZ
    case 4:
      made_branch = 1;
      return wide(0xF000 | pick(3), 0x8000);  // B<c>.W, B.W, BL
    case 5:
      return exclusive();
    default:
      return plain_instruction();
  }
}

static int is_wide_word(uint32_t word) { return (word & 0xF800) >= 0xE800; }

// Gives a branch made above its offset, in halfwords beyond the next instruction.
static uint32_t fix_branch(uint32_t word, int32_t offset) {
  const uint32_t imm = (uint32_t)offset;
  if (is_wide_word(word)) {
    switch (word & 3) {
      case 0:  // B<c>.W, with J1 = J2 = 0 for a small forward offset.
        return wide(0xF000 | pick(14) << 6 | (imm >> 11 & 0x3F), 0x8000 | (imm & 0x7FF));
      case 1:  // B.W, with J1 = J2 = 1.
        return wide(0xF000 | (imm >> 11 & 0x3FF), 0xB800 | (imm & 0x7FF));
      default:  // BL
        return wide(0xF000 | (imm >> 11 & 0x3FF), 0xF800 | (imm & 0x7FF));
    }
  }
  if ((word & 0xF500) == 0xB100) return (word & 0xFD07) | (imm & 0x20) << 4 | (imm & 0x1F) << 3;
  if ((word & 0xF000) == 0xD000) return (word & 0xFF00) | (imm & 0xFF);
  return 0xE000 | (imm & 0x7FF);
}

// Writes a sequence that ends in SVC. Branches only go forwards, so it always ends, and
// never into an IT block.
static void generate(volatile uint16_t* code) {
  enum { MOST = INSTRUCTIONS + 6 };
  uint32_t words[MOST];
  uint32_t position[MOST + 1];
  uint8_t in_block[MOST + 1];
  uint8_t branch[MOST];
  uint32_t count = 0, at = 0;
  it_left = 0;
  pending_store = 0;
  while (count < INSTRUCTIONS || it_left != 0 || pending_store != 0) {
    // Nothing branches into an IT block, or past a LDREX to its STREX.
    in_block[count] = it_left != 0 || pending_store != 0;
    made_branch = 0;
    const uint32_t word = any_instruction();
    branch[count] = (uint8_t)made_branch;
    words[count] = word;
    position[count] = at;
    at += is_wide_word(word) ? 2 : 1;
    ++count;
  }
  position[count] = at;
  in_block[count] = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t word = words[i];
    if (branch[i]) {
      const int cbz = !is_wide_word(word) && (word & 0xF500) == 0xB100;
      // CBZ cannot go to the very next instruction, so it skips at least one. Past the
      // end, it lands among the SVCs that follow.
      uint32_t to = i + 1 + (cbz ? 1 : 0) + pick(4);
      if (to > count) to = count;
      while (in_block[to]) ++to;
      int32_t offset = (int32_t)(position[to] - position[i]) - 2;
      if (cbz && offset < 0) offset = 0;
      word = fix_branch(word, offset);
    }
    code[position[i]] = (uint16_t)word;
    if (is_wide_word(word)) code[position[i] + 1] = (uint16_t)(word >> 16);
  }
  while (at < CODE_HALFWORDS) code[at++] = 0xDF00;
}
