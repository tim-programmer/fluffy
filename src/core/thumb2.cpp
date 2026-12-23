// SPDX-License-Identifier: Apache-2.0
//
// Armv7-M decoding, following the Armv7-M Architecture Reference Manual (DDI 0403),
// sections A5.2 (16-bit) and A5.3 (32-bit), and A6 for floating point. Encodings it calls
// unpredictable are decoded as the nearest sensible instruction where one exists, and as
// undefined otherwise.
#include <cstdint>

#include "core/fpu.hpp"
#include "core/thumb.hpp"

namespace fluffy {
namespace {

using K = OpKind;

constexpr std::uint32_t bits(std::uint32_t value, unsigned high, unsigned low) {
  return (value >> low) & ((1U << (high - low + 1)) - 1);
}

constexpr std::uint32_t bit(std::uint32_t value, unsigned n) { return (value >> n) & 1; }

constexpr std::uint32_t sign_extend(std::uint32_t value, unsigned width) {
  const std::uint32_t sign = 1U << (width - 1);
  return (value ^ sign) - sign;
}

// SP and PC, which most 32-bit instructions cannot use. LR is fine.
constexpr bool bad(std::uint32_t reg) { return reg == 13 || reg == 15; }

constexpr std::uint8_t u8(std::uint32_t value) { return static_cast<std::uint8_t>(value); }

constexpr Op undefined() { return {.kind = K::Udf}; }

// ThumbExpandImm (A5.3.2). Sets `rotated` if the carry comes from the value.
std::uint32_t expand_imm(std::uint32_t imm12, bool& rotated) {
  rotated = false;
  const std::uint32_t imm8 = imm12 & 0xFF;
  if (bits(imm12, 11, 10) == 0) {
    switch (bits(imm12, 9, 8)) {
      case 0:
        return imm8;
      case 1:
        return imm8 * 0x0001'0001U;
      case 2:
        return imm8 * 0x0100'0100U;
      default:
        return imm8 * 0x0101'0101U;
    }
  }
  rotated = true;
  const std::uint32_t unrotated = 0x80 | (imm12 & 0x7F);
  const std::uint32_t amount = bits(imm12, 11, 7);
  return (unrotated >> amount) | (unrotated << (32 - amount));
}

// DecodeImmShift, packed as type | amount << 8, with RRX as type 4.
std::uint32_t imm_shift(std::uint32_t type, std::uint32_t amount) {
  switch (type) {
    case 0:
      return amount << 8;
    case 1:
    case 2:
      return type | ((amount == 0 ? 32 : amount) << 8);
    default:
      return amount == 0 ? 4 | (1U << 8) : 3 | (amount << 8);
  }
}

// The data processing operation numbers shared by the immediate and register forms.
Op data_processing(unsigned op, bool s, unsigned rn, unsigned rd, bool imm_form) {
  // Order: AND BIC ORR ORN EOR ADD ADC SBC SUB RSB MOV MVN TST TEQ CMN CMP.
  int index = -1;
  bool compare = false;
  switch (op) {
    case 0x0:
      index = rd == 15 && s ? 12 : 0;
      compare = index == 12;
      break;
    case 0x1:
      index = 1;
      break;
    case 0x2:
      index = rn == 15 ? 10 : 2;
      break;
    case 0x3:
      index = rn == 15 ? 11 : 3;
      break;
    case 0x4:
      index = rd == 15 && s ? 13 : 4;
      compare = index == 13;
      break;
    case 0x8:
      index = rd == 15 && s ? 14 : 5;
      compare = index == 14;
      break;
    case 0xA:
      index = 6;
      break;
    case 0xB:
      index = 7;
      break;
    case 0xD:
      index = rd == 15 && s ? 15 : 8;
      compare = index == 15;
      break;
    case 0xE:
      index = 9;
      break;
    default:
      return undefined();
  }
  // Writing the PC or SP is unpredictable for these, except ADD and SUB to SP.
  if (!compare && rd == 15) return undefined();
  const auto first = imm_form ? K::AndImm : K::AndShift;
  return {.kind = static_cast<K>(static_cast<unsigned>(first) + static_cast<unsigned>(index)),
          .a = u8(rd),
          .b = u8(rn),
          .c = u8(s ? kS : 0)};
}

Op modified_immediate(std::uint32_t hw1, std::uint32_t hw2) {
  const unsigned rn = bits(hw1, 3, 0);
  const unsigned rd = bits(hw2, 11, 8);
  const bool s = bit(hw1, 4) != 0;
  Op op = data_processing(bits(hw1, 8, 5), s, rn, rd, true);
  if (op.kind == K::Udf) return op;
  bool rotated = false;
  op.imm = expand_imm((bit(hw1, 10) << 11) | (bits(hw2, 14, 12) << 8) | bits(hw2, 7, 0), rotated);
  if (rotated) op.c |= kCarry;
  return op;
}

Op plain_immediate(std::uint32_t hw1, std::uint32_t hw2, bool dsp) {
  const unsigned rn = bits(hw1, 3, 0);
  const auto rd = u8(bits(hw2, 11, 8));
  const std::uint32_t imm12 = (bit(hw1, 10) << 11) | (bits(hw2, 14, 12) << 8) | bits(hw2, 7, 0);
  const std::uint32_t shift = (bits(hw2, 14, 12) << 2) | bits(hw2, 7, 6);
  if (rd == 15 || (rd == 13 && bits(hw1, 8, 4) != 0x00 && bits(hw1, 8, 4) != 0x0A)) {
    return undefined();
  }
  switch (bits(hw1, 8, 4)) {
    case 0x00:
      return {.kind = K::AddWide, .a = rd, .b = u8(rn), .imm = imm12};
    case 0x0A:
      return {.kind = K::SubWide, .a = rd, .b = u8(rn), .imm = imm12};
    case 0x04:
      return {.kind = K::Movw, .a = rd, .imm = (rn << 12) | imm12};
    case 0x0C:
      return {.kind = K::Movt, .a = rd, .imm = (rn << 12) | imm12};
    case 0x10:
    case 0x12:
      if (bad(rn)) return undefined();
      if (bits(hw1, 8, 4) == 0x12 && shift == 0) {
        if (!dsp) return undefined();
        return {.kind = K::Ssat16, .a = rd, .b = u8(rn), .imm = bits(hw2, 3, 0) + 1};
      }
      return {.kind = K::Ssat,
              .a = rd,
              .b = u8(rn),
              .imm = (bits(hw2, 4, 0) + 1) | imm_shift(bit(hw1, 5) != 0 ? 2 : 0, shift) << 8};
    case 0x18:
    case 0x1A:
      if (bad(rn)) return undefined();
      if (bits(hw1, 8, 4) == 0x1A && shift == 0) {
        if (!dsp) return undefined();
        return {.kind = K::Usat16, .a = rd, .b = u8(rn), .imm = bits(hw2, 3, 0)};
      }
      return {.kind = K::Usat,
              .a = rd,
              .b = u8(rn),
              .imm = bits(hw2, 4, 0) | imm_shift(bit(hw1, 5) != 0 ? 2 : 0, shift) << 8};
    case 0x14:
    case 0x1C: {
      if (bad(rn)) return undefined();
      const std::uint32_t width = bits(hw2, 4, 0) + 1;
      if (shift + width > 32) return undefined();
      return {.kind = bits(hw1, 8, 4) == 0x14 ? K::Sbfx : K::Ubfx,
              .a = rd,
              .b = u8(rn),
              .imm = shift | (width << 8)};
    }
    case 0x16: {
      const std::uint32_t msb = bits(hw2, 4, 0);
      if (msb < shift) return undefined();
      return {.kind = K::Bfi, .a = rd, .b = u8(rn), .imm = shift | (msb << 8)};
    }
    default:
      return undefined();
  }
}

Op shifted_register(std::uint32_t hw1, std::uint32_t hw2, bool dsp) {
  const unsigned rn = bits(hw1, 3, 0);
  const unsigned rd = bits(hw2, 11, 8);
  const unsigned rm = bits(hw2, 3, 0);
  const std::uint32_t amount = (bits(hw2, 14, 12) << 2) | bits(hw2, 7, 6);
  const std::uint32_t type = bits(hw2, 5, 4);
  if (bits(hw1, 8, 5) == 0x6) {  // PKHBT, PKHTB
    if (!dsp || bit(hw1, 4) != 0 || bit(hw2, 4) != 0 || bad(rd) || bad(rn) || bad(rm)) {
      return undefined();
    }
    const bool top = bit(hw2, 5) != 0;
    return {.kind = K::Pkh,
            .a = u8(rd),
            .b = u8(rn),
            .c = u8(rm),
            .imm = (top && amount == 0 ? 32 : amount) | (top ? 1U << 8 : 0)};
  }
  Op op = data_processing(bits(hw1, 8, 5), bit(hw1, 4) != 0, rn, rd, false);
  if (op.kind == K::Udf || rm == 15) return undefined();
  op.imm = rm | imm_shift(type, amount) << 8;
  return op;
}

// Load and store multiple (A5.3.5).
Op load_store_multiple(std::uint32_t hw1, std::uint32_t hw2) {
  const std::uint32_t mode = bits(hw1, 8, 7);
  if (mode == 0 || mode == 3) return undefined();
  const bool load = bit(hw1, 4) != 0;
  const bool writeback = bit(hw1, 5) != 0;
  const unsigned rn = bits(hw1, 3, 0);
  const std::uint32_t list = hw2;
  if (rn == 15 || (list & 0x2000) != 0 || std::uint32_t(__builtin_popcount(list)) < 2) {
    return undefined();
  }
  if (load ? (list & 0xC000) == 0xC000 : (list & 0x8000) != 0) return undefined();
  if (writeback && load && (list >> rn & 1) != 0) return undefined();
  return {.kind = load ? K::LdmW : K::StmW,
          .b = u8(rn),
          .c = u8((writeback ? kWriteback : 0) | (mode == 2 ? kDecrement : 0)),
          .imm = list};
}

// Load and store dual or exclusive, and table branch (A5.3.6). Armv8-M adds TT, and loads
// that acquire and stores that release.
Op dual_exclusive(std::uint32_t hw1, std::uint32_t hw2, bool v8) {
  const std::uint32_t op1 = bits(hw1, 8, 7);
  const std::uint32_t op2 = bits(hw1, 5, 4);
  const std::uint32_t op3 = bits(hw2, 7, 4);
  const auto rn = u8(bits(hw1, 3, 0));
  const auto rt = u8(bits(hw2, 15, 12));
  const auto rt2 = u8(bits(hw2, 11, 8));
  if (v8 && hw1 == 0xE97F && hw2 == 0xE97F) return {.kind = K::Sg};
  // LDA, LDAB, LDAH, LDAEX, LDAEXB, LDAEXH and the stores, as op3 is 8 to 10 or 12 to 14.
  if (v8 && op1 == 1 && (op3 & 8) != 0) {
    const std::uint32_t size = op3 & 3;
    if (size == 3 || rn == 15 || bad(rt)) return undefined();
    const auto bytes = u8(1U << size);
    const bool exclusive = (op3 & 4) != 0;
    if (op2 == 1) {
      return {.kind = exclusive ? K::Ldrex : K::Lda, .a = rt, .b = rn, .c = bytes};
    }
    if (!exclusive) return {.kind = K::Stl, .a = rt, .b = rn, .c = bytes};
    const auto rd = u8(bits(hw2, 3, 0));
    if (bad(rd) || rd == rn || rd == rt) return undefined();
    return {.kind = K::Strex, .a = rd, .b = rn, .c = u8(bytes | (unsigned{rt} << 4))};
  }
  if (op1 == 0 && op2 == 0) {
    if (v8 && rt == 15) {  // TT, TTT, TTA and TTAT.
      if (rn == 15 || bad(rt2) || bits(hw2, 5, 0) != 0) return undefined();
      return {.kind = K::Tt, .a = rt2, .b = rn, .imm = bits(hw2, 7, 6)};
    }
    if (rn == 15 || bad(rt) || bad(rt2) || rt2 == rn || rt2 == rt) return undefined();
    return {.kind = K::Strex,
            .a = rt2,
            .b = rn,
            .c = u8(4U | (unsigned{rt} << 4)),
            .imm = bits(hw2, 7, 0) * 4};
  }
  if (op1 == 0 && op2 == 1) {
    if (rn == 15 || bad(rt)) return undefined();
    return {.kind = K::Ldrex, .a = rt, .b = rn, .c = 4, .imm = bits(hw2, 7, 0) * 4};
  }
  if (op1 == 1 && op2 == 0) {
    const auto rd = u8(bits(hw2, 3, 0));
    if (op3 != 4 && op3 != 5) return undefined();
    if (rn == 15 || bad(rt) || bad(rd) || rd == rn || rd == rt) return undefined();
    return {
        .kind = K::Strex, .a = rd, .b = rn, .c = u8((op3 == 4 ? 1U : 2U) | (unsigned{rt} << 4))};
  }
  if (op1 == 1 && op2 == 1) {
    if (op3 == 0 || op3 == 1) {
      const auto rm = u8(bits(hw2, 3, 0));
      if (rn == 13 || bad(rm)) return undefined();
      return {.kind = K::Tbb, .b = rn, .c = rm, .imm = op3};
    }
    if (op3 == 4 || op3 == 5) {
      if (rn == 15 || bad(rt)) return undefined();
      return {.kind = K::Ldrex, .a = rt, .b = rn, .c = u8(op3 == 4 ? 1 : 2)};
    }
    return undefined();
  }
  // LDRD and STRD. Post-indexing needs writeback, or it is one of the above.
  const bool index = bit(hw1, 8) != 0;
  const bool add = bit(hw1, 7) != 0;
  const bool writeback = bit(hw1, 5) != 0;
  const bool load = bit(hw1, 4) != 0;
  if (writeback && (rn == 15 || rn == rt || rn == rt2)) return undefined();
  if (load ? (bad(rt) || bad(rt2) || rt == rt2) : (rn == 15 || bad(rt) || bad(rt2))) {
    return undefined();
  }
  if (load && rn == 15 && writeback) return undefined();
  return {.kind = load ? K::LoadDual : K::StoreDual,
          .a = rt,
          .b = rn,
          .c = u8((index ? kIndex : 0) | (writeback ? kWriteback : 0) | (add ? kAdd : 0)),
          .imm = (bits(hw2, 7, 0) * 4) | (std::uint32_t{rt2} << 16)};
}

// Single loads and stores (A5.3.7 to A5.3.10).
Op load_store_single(std::uint32_t hw1, std::uint32_t hw2) {
  const std::uint32_t size_code = bits(hw1, 6, 5);
  if (size_code == 3) return undefined();
  const bool load = bit(hw1, 4) != 0;
  const bool sign = bit(hw1, 8) != 0;
  if (!load && sign) return undefined();
  if (sign && size_code == 2) return undefined();
  const auto size = u8(1U << size_code);
  const auto rn = u8(bits(hw1, 3, 0));
  const auto rt = u8(bits(hw2, 15, 12));
  const std::uint8_t flags = u8(size | (sign ? kSigned : 0));

  // Hints: a byte or halfword load to the PC is PLD, PLI or nothing.
  const auto hint_or = [&](Op op) -> Op {
    if (load && rt == 15 && size != 4) {
      const bool writes_back = (op.c & kWriteback) != 0 || (op.c & kUser) != 0;
      if (writes_back) return undefined();
      if (size != 1 || sign) return Op{.kind = K::Hint};
      // PLD keeps its address, which the Cortex-M7 looks up like a load's.
      if (op.kind == K::LoadRegW)
        return {.kind = K::Hint, .a = kPreloadReg, .b = op.b, .imm = op.imm};
      return {.kind = K::Hint,
              .a = kPreload,
              .b = op.b,
              .imm = (op.c & kAdd) != 0 ? op.imm : 0U - op.imm};
    }
    return op;
  };

  if (rn == 15) {
    if (!load) return undefined();
    return hint_or({.kind = K::LoadW,
                    .a = rt,
                    .b = 15,
                    .c = u8(flags | kIndex | (bit(hw1, 7) != 0 ? kAdd : 0)),
                    .imm = bits(hw2, 11, 0)});
  }
  if (bit(hw1, 7) != 0) {  // 12-bit positive offset.
    if (!load && rt == 15) return undefined();
    return hint_or({.kind = load ? K::LoadW : K::StoreW,
                    .a = rt,
                    .b = rn,
                    .c = u8(flags | kIndex | kAdd),
                    .imm = bits(hw2, 11, 0)});
  }
  if (bit(hw2, 11) != 0) {  // 8-bit offset, with indexing options.
    const bool index = bit(hw2, 10) != 0;
    const bool add = bit(hw2, 9) != 0;
    const bool writeback = bit(hw2, 8) != 0;
    if (!index && !writeback) return undefined();
    const bool user = index && add && !writeback;
    if (writeback && (rn == rt)) return undefined();
    if (!load && rt == 15) return undefined();
    if (user && rt == 15) return undefined();
    return hint_or({.kind = load ? K::LoadW : K::StoreW,
                    .a = rt,
                    .b = rn,
                    .c = u8(flags | (user ? kUser | kIndex | kAdd
                                          : (index ? kIndex : 0) | (writeback ? kWriteback : 0) |
                                                (add ? kAdd : 0))),
                    .imm = bits(hw2, 7, 0)});
  }
  if (bits(hw2, 11, 6) == 0) {  // Register offset.
    const auto rm = u8(bits(hw2, 3, 0));
    if (bad(rm) || (!load && rt == 15)) return undefined();
    return hint_or({.kind = load ? K::LoadRegW : K::StoreRegW,
                    .a = rt,
                    .b = rn,
                    .c = flags,
                    .imm = rm | (bits(hw2, 5, 4) << 8)});
  }
  return undefined();
}

// Data processing (register), A5.3.12, including parallel and miscellaneous operations.
Op data_register(std::uint32_t hw1, std::uint32_t hw2, bool dsp) {
  const std::uint32_t op1 = bits(hw1, 7, 4);
  const std::uint32_t op2 = bits(hw2, 7, 4);
  const auto rn = u8(bits(hw1, 3, 0));
  const auto rd = u8(bits(hw2, 11, 8));
  const auto rm = u8(bits(hw2, 3, 0));
  if (bits(hw2, 15, 12) != 0xF) return undefined();
  if (bad(rd)) return undefined();
  if ((op1 & 8) == 0 && op2 == 0) {  // LSL, LSR, ASR, ROR (register).
    if (bad(rn) || bad(rm)) return undefined();
    return {.kind = K::ShiftRegW,
            .a = rd,
            .b = rn,
            .c = u8(bit(hw1, 4) != 0 ? kS : 0),
            .imm = rm | (bits(hw1, 6, 5) << 8)};
  }
  if ((op1 & 8) == 0 && (op2 & 8) != 0) {  // Extends.
    if (op1 > 5 || bad(rm) || rn == 13) return undefined();
    if ((op1 == 2 || op1 == 3 || rn != 15) && !dsp) return undefined();
    return {.kind = K::Extend, .a = rd, .b = rn, .c = rm, .imm = op1 | (bits(hw2, 5, 4) << 8)};
  }
  if (!dsp && (op1 & 8) != 0 && (op2 & 8) == 0 && !((op1 & 0xC) == 8 && (op2 & 0xC) == 8)) {
    return undefined();
  }
  if (bad(rn) && !((op1 & 0xC) == 8 && (op2 & 0xC) == 8)) return undefined();
  if (bad(rm)) return undefined();
  if ((op1 & 8) != 0 && (op2 & 8) == 0) {  // Parallel addition and subtraction.
    const std::uint32_t operation = bits(hw1, 6, 4);
    if (operation == 3 || operation == 7) return undefined();
    const std::uint32_t variant = bits(hw2, 5, 4);  // Plain, saturating, halving.
    if (variant == 3) return undefined();
    const std::uint32_t prefix = (bit(hw2, 6) != 0 ? 3 : 0) + variant;
    return {.kind = K::Parallel, .a = rd, .b = rn, .c = rm, .imm = operation | (prefix << 4)};
  }
  if ((op1 & 0xC) == 8 && (op2 & 0xC) == 8) {  // Miscellaneous operations.
    const std::uint32_t kind = bits(hw1, 5, 4);
    const std::uint32_t sub = bits(hw2, 5, 4);
    switch (kind) {
      case 0:
        if (!dsp || bad(rn)) return undefined();
        return {.kind = K::Saturating, .a = rd, .b = rn, .c = rm, .imm = sub};
      case 1: {
        if (rn != rm) return undefined();  // Rm is given twice, and must match.
        constexpr K kinds[] = {K::RevW, K::Rev16W, K::Rbit, K::RevshW};
        return {.kind = kinds[sub], .a = rd, .c = rm};
      }
      case 2:
        if (sub != 0 || !dsp || bad(rn)) return undefined();
        return {.kind = K::Sel, .a = rd, .b = rn, .c = rm};
      default:
        if (sub != 0 || rn != rm) return undefined();
        return {.kind = K::Clz, .a = rd, .c = rm};
    }
  }
  return undefined();
}

// Multiply, multiply accumulate and absolute difference (A5.3.16).
Op multiply(std::uint32_t hw1, std::uint32_t hw2, bool dsp) {
  const std::uint32_t op1 = bits(hw1, 6, 4);
  const std::uint32_t op2 = bits(hw2, 5, 4);
  const auto rn = u8(bits(hw1, 3, 0));
  const auto ra = u8(bits(hw2, 15, 12));
  const auto rd = u8(bits(hw2, 11, 8));
  const auto rm = u8(bits(hw2, 3, 0));
  if (bits(hw2, 7, 6) != 0 || bad(rd) || bad(rn) || bad(rm) || ra == 13) return undefined();
  const auto dsp_op = [&](DspKind kind, std::uint32_t options) -> Op {
    if (!dsp) return undefined();
    return {.kind = K::DspMul,
            .a = rd,
            .b = rn,
            .c = rm,
            .imm = ra | (static_cast<std::uint32_t>(kind) << 8) | (options << 16)};
  };
  switch (op1) {
    case 0:
      if (op2 == 0) {
        if (ra == 15) return {.kind = K::MulW, .a = rd, .b = rn, .c = rm};
        return {.kind = K::Mla, .a = rd, .b = rn, .c = rm, .imm = ra};
      }
      if (op2 == 1 && ra != 15) return {.kind = K::Mls, .a = rd, .b = rn, .c = rm, .imm = ra};
      return undefined();
    case 1:
      return dsp_op(DspKind::SmulXY, bit(hw2, 5) | (bit(hw2, 4) << 1));
    case 2:
      if ((op2 & 2) != 0) return undefined();
      return dsp_op(DspKind::Smuad, op2);
    case 3:
      if ((op2 & 2) != 0) return undefined();
      return dsp_op(DspKind::SmulwY, op2 << 1);
    case 4:
      if ((op2 & 2) != 0) return undefined();
      return dsp_op(DspKind::Smusd, op2);
    case 5:
      if ((op2 & 2) != 0) return undefined();
      return dsp_op(DspKind::Smmul, op2);
    case 6:
      if ((op2 & 2) != 0 || ra == 15) return undefined();
      return dsp_op(DspKind::Smmls, op2);
    default:
      if (op2 != 0 || !dsp) return undefined();
      return {.kind = K::Usad8, .a = rd, .b = rn, .c = rm, .imm = ra};
  }
}

// Long multiply, long multiply accumulate and divide (A5.3.17).
Op long_multiply(std::uint32_t hw1, std::uint32_t hw2, bool dsp) {
  const std::uint32_t op1 = bits(hw1, 6, 4);
  const std::uint32_t op2 = bits(hw2, 7, 4);
  const auto rn = u8(bits(hw1, 3, 0));
  const auto lo = u8(bits(hw2, 15, 12));
  const auto hi = u8(bits(hw2, 11, 8));
  const auto rm = u8(bits(hw2, 3, 0));
  if (bad(rn) || bad(rm)) return undefined();
  if ((op1 == 1 || op1 == 3) && op2 == 0xF) {
    if (lo != 15 || bad(hi)) return undefined();
    return {.kind = op1 == 1 ? K::Sdiv : K::Udiv, .a = hi, .b = rn, .c = rm};
  }
  if (bad(lo) || bad(hi) || lo == hi) return undefined();
  const auto make = [&](LongKind kind, std::uint32_t options) -> Op {
    return {.kind = K::LongMul,
            .a = lo,
            .b = rn,
            .c = rm,
            .imm = hi | (static_cast<std::uint32_t>(kind) << 8) | (options << 16)};
  };
  switch (op1) {
    case 0:
      if (op2 == 0) return make(LongKind::Smull, 0);
      break;
    case 2:
      if (op2 == 0) return make(LongKind::Umull, 0);
      break;
    case 4:
      if (op2 == 0) return make(LongKind::Smlal, 0);
      if (!dsp) break;
      if ((op2 & 0xC) == 8) return make(LongKind::SmlalXY, bit(hw2, 5) | (bit(hw2, 4) << 1));
      if ((op2 & 0xE) == 0xC) return make(LongKind::Smlald, op2 & 1);
      break;
    case 5:
      if (dsp && (op2 & 0xE) == 0xC) return make(LongKind::Smlsld, op2 & 1);
      break;
    case 6:
      if (op2 == 0) return make(LongKind::Umlal, 0);
      if (op2 == 6 && dsp) return make(LongKind::Umaal, 0);
      break;
    default:
      break;
  }
  return undefined();
}

// Branches and miscellaneous control (A5.3.4).
Op branch_control(std::uint32_t hw1, std::uint32_t hw2) {
  const std::uint32_t op1 = bits(hw2, 14, 12);
  const std::uint32_t op = bits(hw1, 10, 4);
  const std::uint32_t s = bit(hw1, 10);
  if ((op1 & 5) == 5) {  // BL
    const std::uint32_t i1 = 1 ^ bit(hw2, 13) ^ s;
    const std::uint32_t i2 = 1 ^ bit(hw2, 11) ^ s;
    const std::uint32_t offset =
        (s << 24) | (i1 << 23) | (i2 << 22) | (bits(hw1, 9, 0) << 12) | (bits(hw2, 10, 0) << 1);
    return {.kind = K::Bl, .imm = sign_extend(offset, 25)};
  }
  if ((op1 & 5) == 1) {  // B, T4 encoding.
    const std::uint32_t i1 = 1 ^ bit(hw2, 13) ^ s;
    const std::uint32_t i2 = 1 ^ bit(hw2, 11) ^ s;
    const std::uint32_t offset =
        (s << 24) | (i1 << 23) | (i2 << 22) | (bits(hw1, 9, 0) << 12) | (bits(hw2, 10, 0) << 1);
    return {.kind = K::BW, .imm = sign_extend(offset, 25)};
  }
  if ((op1 & 5) == 4) return undefined();  // BLX to Arm code.
  // op1 is 0x0.
  if ((op & 0x38) != 0x38) {  // B, T3 encoding: conditional.
    const std::uint32_t offset = (s << 20) | (bit(hw2, 11) << 19) | (bit(hw2, 13) << 18) |
                                 (bits(hw1, 5, 0) << 12) | (bits(hw2, 10, 0) << 1);
    return {.kind = K::BCondW, .a = u8(bits(hw1, 9, 6)), .imm = sign_extend(offset, 21)};
  }
  if (op1 == 2 && op == 0x7F) return undefined();  // UDF.W
  if (op1 != 0) return undefined();
  switch (op) {
    case 0x38:
    case 0x39: {
      const std::uint32_t mask = bits(hw2, 11, 10);
      if (bit(hw1, 4) != 0 || bad(bits(hw1, 3, 0)) || mask == 0 || bits(hw2, 9, 8) != 0) {
        return undefined();
      }
      return {
          .kind = K::Msr, .b = u8(bits(hw1, 3, 0)), .c = u8(0x80 | mask), .imm = bits(hw2, 7, 0)};
    }
    case 0x3A: {  // Hints.
      if (bits(hw2, 10, 8) != 0) return undefined();
      switch (bits(hw2, 7, 0)) {
        case 2:
          return {.kind = K::WfeW};
        case 3:
          return {.kind = K::WfiW};
        case 4:
          return {.kind = K::SevW};
        default:
          return {.kind = K::Hint};  // NOP, YIELD, DBG and unallocated hints.
      }
    }
    case 0x3B:  // Miscellaneous control.
      switch (bits(hw2, 7, 4)) {
        case 2:
          return {.kind = K::Clrex};
        case 4:
        case 5:
        case 6:
          return {.kind = K::Barrier, .imm = bits(hw2, 7, 4)};  // DSB, DMB, ISB
        default:
          return undefined();
      }
    case 0x3E:
    case 0x3F: {
      const auto rd = u8(bits(hw2, 11, 8));
      if (bad(rd)) return undefined();
      return {.kind = K::Mrs, .a = rd, .imm = bits(hw2, 7, 0)};
    }
    default:
      return undefined();
  }
}

// FPv5's unconditional instructions, from 0xFE00: VSEL, VMAXNM, VMINNM, VRINTA, VRINTN,
// VRINTP, VRINTM and VCVT with those roundings. Single precision only.
Op floating_point_v5(std::uint32_t hw1, std::uint32_t hw2, std::uint8_t sd, std::uint8_t sn,
                     std::uint8_t sm) {
  constexpr Op kUndefined{.kind = K::VUdf};
  if ((hw1 & 0xFF00) != 0xFE00 || bit(hw2, 8) != 0 || bit(hw2, 4) != 0) {
    return kUndefined;
  }
  if (bit(hw1, 7) == 0) {
    if (bit(hw2, 6) != 0) return kUndefined;
    static constexpr std::uint32_t kConditions[] = {0x0, 0x6, 0xA, 0xC};  // EQ, VS, GE, GT
    return {.kind = K::VSel, .a = sd, .b = sn, .c = sm, .imm = kConditions[bits(hw1, 5, 4)]};
  }
  if (bits(hw1, 5, 4) == 0) {
    return {.kind = K::VArith,
            .a = sd,
            .b = sn,
            .c = sm,
            .imm = static_cast<std::uint32_t>(bit(hw2, 6) != 0 ? FpOp::Vminnm : FpOp::Vmaxnm)};
  }
  if (bits(hw1, 5, 4) != 3 || bit(hw1, 3) == 0 || bit(hw2, 6) == 0) return kUndefined;
  static constexpr fpu::Rounding kModes[] = {fpu::Rounding::TiesAway, fpu::Rounding::Nearest,
                                             fpu::Rounding::PlusInfinity,
                                             fpu::Rounding::MinusInfinity};
  const auto mode = static_cast<std::uint32_t>(kModes[bits(hw1, 1, 0)]);
  if (bit(hw1, 2) == 0) {
    if (bit(hw2, 7) != 0) return kUndefined;
    return {.kind = K::VRint, .a = sd, .c = sm, .imm = mode};
  }
  return {.kind = K::VCvt,
          .a = sd,
          .c = sm,
          .imm = static_cast<std::uint32_t>(CvtKind::ToFixed) |
                 (bit(hw2, 7) != 0 ? 0 : kCvtUnsigned) | kCvtGivenRounding |
                 mode << kCvtRoundingShift};
}

// Floating point (A6), for coprocessors 10 and 11. FPv4-SP, or with `fpv5` FPv5-SP.
Op floating_point(std::uint32_t hw1, std::uint32_t hw2, bool fpv5) {
  constexpr Op kUndefined{.kind = K::VUdf};
  const std::uint32_t d_bit = bit(hw1, 6);
  const std::uint32_t vd = bits(hw2, 15, 12);
  const auto sd = u8(vd << 1 | d_bit);
  const auto sn = u8(bits(hw1, 3, 0) << 1 | bit(hw2, 7));
  const auto sm = u8(bits(hw2, 3, 0) << 1 | bit(hw2, 5));
  if (bit(hw1, 12) != 0) {  // There is no Advanced SIMD.
    return fpv5 ? floating_point_v5(hw1, hw2, sd, sn, sm) : kUndefined;
  }
  const bool doubles = bit(hw2, 8) != 0;
  const auto convert = [](std::uint8_t to, std::uint8_t from, CvtKind kind, std::uint32_t flags) {
    return Op{.kind = K::VCvt, .a = to, .c = from, .imm = static_cast<std::uint32_t>(kind) | flags};
  };
  if (bits(hw1, 11, 8) == 0xE) {
    if (bit(hw2, 4) == 0) {  // Data processing (A6.4). Single precision only.
      if (doubles) return kUndefined;
      const bool op = bit(hw2, 6) != 0;
      const auto arith = [&](FpOp f) {
        return Op{
            .kind = K::VArith, .a = sd, .b = sn, .c = sm, .imm = static_cast<std::uint32_t>(f)};
      };
      switch (bits(hw1, 7, 4) & 0xB) {
        case 0x0:
          return arith(op ? FpOp::Vmls : FpOp::Vmla);
        case 0x1:
          return arith(op ? FpOp::Vnmla : FpOp::Vnmls);
        case 0x2:
          return arith(op ? FpOp::Vnmul : FpOp::Vmul);
        case 0x3:
          return arith(op ? FpOp::Vsub : FpOp::Vadd);
        case 0x8:
          return op ? kUndefined : arith(FpOp::Vdiv);
        case 0x9:
          return arith(op ? FpOp::Vfnma : FpOp::Vfnms);
        case 0xA:
          return arith(op ? FpOp::Vfms : FpOp::Vfma);
        case 0xB:
          break;
        default:
          return kUndefined;
      }
      const std::uint32_t opc2 = bits(hw1, 3, 0);
      if (!op) {
        return {
            .kind = K::VMovImm, .a = sd, .imm = fpu::expand_immediate(opc2 << 4 | bits(hw2, 3, 0))};
      }
      const bool bit7 = bit(hw2, 7) != 0;
      switch (opc2) {
        case 0x0:  // VMOV, VABS
          return {.kind = K::VUnary, .a = sd, .c = sm, .imm = bit7 ? 1U : 0U};
        case 0x1:  // VNEG, VSQRT
          return {.kind = K::VUnary, .a = sd, .c = sm, .imm = bit7 ? 3U : 2U};
        case 0x2:  // VCVTB, VCVTT from half precision
        case 0x3:  // and to it
          return convert(sd, sm, opc2 == 3 ? CvtKind::ToHalf : CvtKind::FromHalf,
                         bit7 ? kCvtUnsigned : 0);
        case 0x6:  // FPv5: VRINTR, VRINTZ
          if (!fpv5) return kUndefined;
          return {.kind = K::VRint,
                  .a = sd,
                  .c = sm,
                  .imm = bit7 ? static_cast<std::uint32_t>(fpu::Rounding::Zero) : kRintFpscr};
        case 0x7:  // FPv5: VRINTX. With bit 7, a conversion to double precision.
          if (!fpv5 || bit7) return kUndefined;
          return {.kind = K::VRint, .a = sd, .c = sm, .imm = kRintFpscr | kRintExact};
        case 0x4:  // VCMP, VCMPE
        case 0x5:  // with zero
          return {
              .kind = K::VCmp, .a = sd, .c = sm, .imm = (bit7 ? 1U : 0U) | (opc2 == 5 ? 2U : 0U)};
        case 0x8:  // VCVT from an integer
          return convert(sd, sm, CvtKind::FromFixed, (bit7 ? 0 : kCvtUnsigned) | kCvtFpscrRounding);
        case 0xA:  // VCVT between fixed point and floating point, in place
        case 0xB:
        case 0xE:
        case 0xF: {
          const std::uint32_t size = bit7 ? 32 : 16;
          const std::uint32_t imm = bits(hw2, 3, 0) << 1 | bit(hw2, 5);
          if (imm > size) return kUndefined;
          return convert(sd, sd, bit(opc2, 2) != 0 ? CvtKind::ToFixed : CvtKind::FromFixed,
                         (bit(opc2, 0) != 0 ? kCvtUnsigned : 0) | (size == 16 ? kCvt16 : 0) |
                             (size - imm) << kCvtFractionShift);
        }
        case 0xC:  // VCVT, VCVTR to an integer
        case 0xD:
          return convert(sd, sm, CvtKind::ToFixed,
                         (opc2 == 0xC ? kCvtUnsigned : 0) | (bit7 ? 0 : kCvtFpscrRounding));
        default:
          return kUndefined;
      }
    }
    // Transfers between core and floating-point registers (A6.6).
    const auto rt = u8(bits(hw2, 15, 12));
    const bool to_core = bit(hw1, 4) != 0;
    if (!doubles) {
      if ((hw2 & 0x6F) != 0) return kUndefined;
      const std::uint32_t a = bits(hw1, 7, 5);
      if (a == 0) {
        if (bad(rt)) return kUndefined;
        return to_core ? Op{.kind = K::VMovToCore, .a = rt, .b = sn}
                       : Op{.kind = K::VMovFromCore, .a = sn, .b = rt};
      }
      if (a == 7 && bits(hw1, 3, 0) == 1) {  // FPSCR, the only one there is.
        if (to_core) return rt == 13 ? kUndefined : Op{.kind = K::VMrs, .a = rt};
        return bad(rt) ? kUndefined : Op{.kind = K::VMsr, .b = rt};
      }
      return kUndefined;
    }
    // Half of a D register (D0 to D15 only in FPv4-SP / FPv5-SP).
    if (bits(hw1, 7, 6) != 0 || bits(hw2, 6, 5) != 0 || bits(hw2, 3, 0) != 0 || bad(rt) ||
        bit(hw2, 7) != 0) {
      return kUndefined;
    }
    const auto s = u8((bits(hw1, 3, 0)) << 1 | bit(hw1, 5));
    return to_core ? Op{.kind = K::VMovToCore, .a = rt, .b = s}
                   : Op{.kind = K::VMovFromCore, .a = s, .b = rt};
  }
  const auto rn = u8(bits(hw1, 3, 0));
  if ((bits(hw1, 8, 4) & 0x1E) == 0x04) {  // Two core registers (A6.7).
    const auto rt = u8(bits(hw2, 15, 12));
    const bool to_core = bit(hw1, 4) != 0;
    const std::uint32_t first = doubles ? (bit(hw2, 5) << 4 | bits(hw2, 3, 0)) << 1 : sm;
    if ((hw2 & 0xD0) != 0x10 || bad(rt) || bad(rn) || first >= 31 || (to_core && rt == rn)) {
      return kUndefined;
    }
    return {.kind = K::VMovPair, .a = rt, .b = rn, .c = u8(first), .imm = to_core ? 1U : 0U};
  }
  // Loads and stores (A6.5).
  const bool p = bit(hw1, 8) != 0;
  const bool u = bit(hw1, 7) != 0;
  const bool w = bit(hw1, 5) != 0;
  const bool load = bit(hw1, 4) != 0;
  const std::uint32_t imm8 = bits(hw2, 7, 0);
  const std::uint32_t first = doubles ? (d_bit << 4 | vd) << 1 : sd;
  if (p && !w) {  // VLDR, VSTR
    if ((!load && rn == 15) || (doubles && d_bit != 0)) return kUndefined;
    const std::uint32_t offset = imm8 * 4;
    return {.kind = load ? K::VLdr : K::VStr,
            .a = u8(first),
            .b = rn,
            .c = u8(doubles ? 2 : 1),
            .imm = u ? offset : 0U - offset};
  }
  // VLDM and VSTM, incrementing after or decrementing before with writeback.
  if (p == u || (doubles && (imm8 & 1) != 0) || imm8 == 0 || first + imm8 > 32 || rn == 15) {
    return kUndefined;
  }
  return {.kind = load ? K::VLdm : K::VStm,
          .a = u8(first),
          .b = rn,
          .c = u8((w ? kWriteback : 0) | (p ? kDecrement : 0)),
          .imm = imm8};
}

// Decode a double operation using the shared FPv5 opcode table. In the double
// encoding the extension bits select D16-D31, absent on a D16 implementation.
// Integer and half operands of conversions still address individual S registers.
Op fp_m7(std::uint32_t hw1, std::uint32_t hw2) {
  constexpr Op invalid{.kind = K::VUdf};
  const bool dp = bit(hw2, 8);
  if ((hw1 & 0xffbf) == 0xeeb7 && (hw2 & 0xd0) == 0xc0) {
    const auto d = u8(bits(hw2, 15, 12) * 2 + bit(hw1, 6));
    const auto m = u8(bits(hw2, 3, 0) * 2 + bit(hw2, 5));
    if ((dp ? m : d) & 1) return invalid;
    return {.kind = K::VCvt,
            .a = u8(d | kDouble),
            .c = m,
            .imm = static_cast<unsigned>(dp ? CvtKind::Narrow : CvtKind::Widen)};
  }
  if (!dp || bits(hw1, 11, 8) != 0xe || bit(hw2, 4)) return floating_point(hw1, hw2, true);
  auto op = floating_point(hw1, hw2 & ~0x100U, true);
  bool dest = true, source = true;
  if (op.kind == K::VUdf) return invalid;
  if ((op.kind == K::VArith || op.kind == K::VSel) && (op.b & 1)) return invalid;
  if (op.kind == K::VCvt) {
    const auto kind = static_cast<CvtKind>(op.imm & 15);
    const bool in_place = !bit(hw1, 12) && bit(hw1, 3) && bit(hw1, 1);
    if (!in_place) {
      dest = kind == CvtKind::FromFixed || kind == CvtKind::FromHalf;
      source = !dest;
    } else if (kind == CvtKind::ToFixed) {
      op.imm |= kCvtPair;
    }
  }
  if ((dest && (op.a & 1)) || (source && (op.c & 1))) return invalid;
  op.a |= kDouble;
  return op;
}

Op decode_wide(std::uint32_t hw1, std::uint32_t hw2, bool dsp, bool fpu, bool v8, bool fpv5) {
  // Coprocessor instructions, from 0xEC00 and 0xFC00.
  if ((hw1 & 0xEC00) == 0xEC00) {
    // VLSTM and VLLDM, which the Security extension has even without an FPU.
    if (v8 && (hw1 & 0xFFE0) == 0xEC20 && hw2 == 0x0A00) {
      const auto rn = u8(bits(hw1, 3, 0));
      if (rn == 15) return undefined();
      return {.kind = bit(hw1, 4) != 0 ? K::Vlldm : K::Vlstm, .b = rn};
    }
    if (fpu && (bits(hw2, 11, 8) & 0xE) == 0xA)
      return fpv5 && !v8 ? fp_m7(hw1, hw2) : floating_point(hw1, hw2, fpv5);
    // The coprocessor interface and custom instructions, which the core decodes as it runs
    // them, as what each coprocessor number is decides what the instruction means.
    if (v8 && bits(hw2, 11, 8) < 8) return {.kind = K::Coprocessor, .imm = hw1 << 16 | hw2};
    return {.kind = K::NoCoprocessor};
  }
  const std::uint32_t op1 = bits(hw1, 12, 11);
  const std::uint32_t op2 = bits(hw1, 10, 4);
  switch (op1) {
    case 1:
      if ((op2 & 0x64) == 0x00) return load_store_multiple(hw1, hw2);
      if ((op2 & 0x64) == 0x04) return dual_exclusive(hw1, hw2, v8);
      if ((op2 & 0x60) == 0x20) return shifted_register(hw1, hw2, dsp);
      return undefined();
    case 2:
      if (bit(hw2, 15) != 0) return branch_control(hw1, hw2);
      if ((op2 & 0x20) == 0) return modified_immediate(hw1, hw2);
      return plain_immediate(hw1, hw2, dsp);
    default:  // 3
      if ((op2 & 0x71) == 0x00 || (op2 & 0x67) == 0x01 || (op2 & 0x67) == 0x03 ||
          (op2 & 0x67) == 0x05) {
        return load_store_single(hw1, hw2);
      }
      if ((op2 & 0x70) == 0x20) return data_register(hw1, hw2, dsp);
      if ((op2 & 0x78) == 0x30) return multiply(hw1, hw2, dsp);
      if ((op2 & 0x78) == 0x38) return long_multiply(hw1, hw2, dsp);
      return undefined();
  }
}

}  // namespace

Op decode_v7m(std::uint32_t first, std::uint32_t second, bool dsp, bool fpu, bool v8, bool fpv5) {
  if (is_wide(first)) {
    Op op = decode_wide(first, second, dsp, fpu, v8, v8 || fpv5);
    if (op.kind == K::Udf) op.imm = 4;
    return op;
  }
  if ((first & 0xF500) == 0xB100) {  // CBZ, CBNZ
    return {.kind = K::Cbz,
            .a = u8(bits(first, 2, 0)),
            .c = u8(bit(first, 11)),
            .imm = (bit(first, 9) << 6) | (bits(first, 7, 3) << 1)};
  }
  if ((first & 0xFF00) == 0xBF00 && (first & 0xF) != 0) {  // IT
    const std::uint32_t cond = bits(first, 7, 4);
    if (cond == 0xF || (cond == 0xE && std::uint32_t(__builtin_popcount(first & 0xF)) != 1)) {
      return undefined();
    }
    return {.kind = K::It, .imm = bits(first, 7, 0)};
  }
  if ((first & 0xFFE8) == 0xB660) {  // CPS
    if ((first & 3) == 0) return undefined();
    return {.kind = K::CpsV7, .imm = bit(first, 4) | (bit(first, 1) << 1) | (bit(first, 0) << 2)};
  }
  if ((first & 0xFF00) == 0xDE00) return {.kind = K::Udf, .imm = 2};
  if (v8 && (first & 0xFF87) == 0x4704) return {.kind = K::Bxns, .c = u8(bits(first, 6, 3))};
  if (v8 && (first & 0xFF87) == 0x4784) return {.kind = K::Blxns, .c = u8(bits(first, 6, 3))};
  Op op = decode_v6m(first, 0);
  if (op.kind == K::Undefined) op = undefined();
  if (op.kind == K::Udf) op.imm = 2;
  return op;
}

}  // namespace fluffy
