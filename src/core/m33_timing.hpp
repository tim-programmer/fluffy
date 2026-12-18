// SPDX-License-Identifier: Apache-2.0
//
// What the Cortex-M33's timing needs to know about an instruction: the core registers it
// reads as it starts, and the ones whose new values are ready a cycle late. As measured on
// an MCXN947: see "Cortex-M33 timing" in docs/AS-BUILT.md.
#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "core/thumb.hpp"

namespace fluffy::m33 {

constexpr std::uint16_t bit(unsigned reg) { return reg < 16 ? std::uint16_t(1U << reg) : 0; }

// The core registers an instruction needs as it starts. Values only stored, and the
// accumulators of multiplies, are needed later, and are left out.
constexpr std::uint16_t reads(const Op& op) {
  using K = OpKind;
  switch (op.kind) {
    case K::LslImm:
    case K::LsrImm:
    case K::AsrImm:
    case K::AddImm:
    case K::SubImm:
    case K::CmpImm:
    case K::Cbz:
      return bit(op.kind == K::Cbz ? op.a : op.b);
    case K::AddReg:
    case K::SubReg:
    case K::And:
    case K::Eor:
    case K::LslReg:
    case K::LsrReg:
    case K::AsrReg:
    case K::Adc:
    case K::Sbc:
    case K::RorReg:
    case K::Tst:
    case K::CmpReg:
    case K::Cmn:
    case K::Orr:
    case K::Mul:
    case K::Bic:
    case K::AddHigh:
    case K::AddToPc:
    case K::Pkh:
    case K::MulW:
    case K::Mla:
    case K::Mls:
    case K::LongMul:
    case K::Sdiv:
    case K::Udiv:
    case K::Sel:
    case K::Saturating:
    case K::Parallel:
    case K::DspMul:
    case K::Usad8:
    case K::Tbb:
      return bit(op.b) | bit(op.c);
    case K::Rsb:
    case K::Mvn:
    case K::MovHigh:
    case K::MovToPc:
    case K::Bx:
    case K::Blx:
    case K::Bxns:
    case K::Blxns:
    case K::Sxth:
    case K::Sxtb:
    case K::Uxth:
    case K::Uxtb:
    case K::Rev:
    case K::Rev16:
    case K::Revsh:
    case K::RevW:
    case K::Rev16W:
    case K::RevshW:
    case K::Clz:
    case K::Rbit:
      return bit(op.c);
    case K::StoreReg:
    case K::LoadReg:
    case K::LoadSignedReg:
      return bit(op.b) | bit(op.imm);
    case K::StoreImm:
    case K::LoadImm:
    case K::Stm:
    case K::Ldm:
    case K::Msr:
    case K::AndImm:
    case K::BicImm:
    case K::OrrImm:
    case K::OrnImm:
    case K::EorImm:
    case K::AddImmW:
    case K::AdcImm:
    case K::SbcImm:
    case K::SubImmW:
    case K::RsbImm:
    case K::TstImm:
    case K::TeqImm:
    case K::CmnImmW:
    case K::CmpImmW:
    case K::AddWide:
    case K::SubWide:
    case K::Ssat:
    case K::Usat:
    case K::Ssat16:
    case K::Usat16:
    case K::Sbfx:
    case K::Ubfx:
    case K::LoadW:
    case K::StoreW:
    case K::LoadDual:
    case K::StoreDual:
    case K::Ldrex:
    case K::Strex:
    case K::LdmW:
    case K::StmW:
    case K::VMsr:
    case K::VLdr:
    case K::VStr:
    case K::VLdm:
    case K::VStm:
    case K::Lda:
    case K::Stl:
    case K::Tt:
    case K::Vlstm:
    case K::Vlldm:
      return bit(op.b);
    case K::Push:
    case K::Pop:
    case K::PopPc:
    case K::AddSpImm:
    case K::AdjustSp:
      return bit(13);
    case K::AndShift:
    case K::BicShift:
    case K::OrrShift:
    case K::OrnShift:
    case K::EorShift:
    case K::AddShift:
    case K::AdcShift:
    case K::SbcShift:
    case K::SubShift:
    case K::RsbShift:
    case K::TstShift:
    case K::TeqShift:
    case K::CmnShift:
    case K::CmpShift:
    case K::ShiftRegW:
    case K::LoadRegW:
    case K::StoreRegW:
      return bit(op.b) | bit(op.imm & 0xF);
    case K::MovShift:
    case K::MvnShift:
      return bit(op.imm & 0xF);
    case K::Movt:
      return bit(op.a);
    case K::Bfi:
      return bit(op.a) | bit(op.b);
    case K::Extend:
      return bit(op.b) | bit(op.c);
    case K::VMovFromCore:
      return bit(op.b);
    case K::VMovPair:
      return op.imm == 0 ? bit(op.a) | bit(op.b) : 0;
    default:
      return 0;
  }
}

// The registers an instruction writes a cycle later than others would: multiplies, divides
// and most of the DSP extension.
constexpr std::uint16_t late(const Op& op) {
  using K = OpKind;
  switch (op.kind) {
    case K::Mul:
    case K::MulW:
    case K::Mla:
    case K::Mls:
    case K::Sdiv:
    case K::Udiv:
    case K::Sel:
    case K::Saturating:
    case K::Parallel:
    case K::DspMul:
    case K::Usad8:
    case K::Pkh:
    case K::Ssat16:
    case K::Usat16:
      return bit(op.a);
    case K::LongMul:
      return bit(op.a) | bit(op.imm & 0xF);
    case K::Extend: {  // All but plain extends of one value.
      const auto kind = static_cast<ExtendKind>(op.imm & 0xFF);
      const bool pair = kind == ExtendKind::Sxtb16 || kind == ExtendKind::Uxtb16;
      return op.b != 15 || pair ? bit(op.a) : 0;
    }
    default:
      return 0;
  }
}

// What the Cortex-M33's timing does with each kind of instruction, as bits.
inline constexpr std::uint8_t kLate = 1;      // May write registers a cycle late.
inline constexpr std::uint8_t kBranch = 2;    // Always branches.
inline constexpr std::uint8_t kCond = 4;      // B<c>, which may.
inline constexpr std::uint8_t kCbz = 8;       // CBZ or CBNZ, which may.
inline constexpr std::uint8_t kSpecial = 16;  // NOP, IT or MULS: see Cpu::m33_after.
inline constexpr std::uint8_t kFlags = 32;    // 16-bit, and sets the flags outside IT blocks.
inline constexpr std::uint8_t kCompare = 64;  // 16-bit, and sets the flags inside them too.
inline constexpr std::uint8_t kWide = 128;    // 32-bit.

inline constexpr auto kTraits = [] {
  std::array<std::uint8_t, 256> traits{};
  for (unsigned kind = 0; kind < 256; ++kind) {
    const auto k = static_cast<OpKind>(kind);
    std::uint8_t t = 0;
    if (late(Op{.kind = k, .a = 0, .b = 0, .imm = 0}) != 0 || k == OpKind::Extend) t |= kLate;
    switch (k) {
      case OpKind::B:
      case OpKind::BW:
      case OpKind::Bl:
      case OpKind::Bx:
      case OpKind::Blx:
      case OpKind::MovToPc:
      case OpKind::AddToPc:
      case OpKind::Tbb:
        t |= kBranch;
        break;
      case OpKind::BCond:
      case OpKind::BCondW:
        t |= kCond;
        break;
      case OpKind::Cbz:
        t |= kCbz;
        break;
      case OpKind::Nop:
      case OpKind::It:
      case OpKind::Mul:
        t |= kSpecial;
        break;
      default:
        break;
    }
    if (k >= OpKind::LslImm && k <= OpKind::Mvn) t |= kFlags;
    if (k == OpKind::CmpImm || k == OpKind::CmpReg || k == OpKind::Tst || k == OpKind::Cmn) {
      t |= kCompare;
    }
    // UDF's width is in its operands, so it goes the slow way, as a special.
    if (k == OpKind::Udf) {
      t |= kSpecial;
    } else if (is_wide_kind(Op{.kind = k})) {
      t |= kWide;
    }
    traits[kind] = t;
  }
  return traits;
}();

// How many cycles a divide takes: 4 and one for every 4 bits more that the dividend has
// than the divisor, at most 11; 2 if the dividend is zero or has fewer bits than the
// divisor; and 1 to divide by zero. For SDIV the dividend's bits are its magnitude's, and a
// negative divisor's are those of its complement.
constexpr unsigned divide_cycles(std::uint32_t n, std::uint32_t d, bool sign) {
  if (d == 0) return 1;
  const auto bits = [](std::uint32_t v) { return static_cast<unsigned>(std::bit_width(v)); };
  if (sign) {
    if (static_cast<std::int32_t>(n) < 0) n = 0 - n;
    if (static_cast<std::int32_t>(d) < 0) d = ~d;
  }
  if (n == 0) return 2;
  const unsigned nb = bits(n);
  const unsigned db = bits(d);
  if (nb < db) return 2;
  const unsigned cycles = 4 + (nb - db) / 4;
  return cycles < 11 ? cycles : 11;
}

}  // namespace fluffy::m33
