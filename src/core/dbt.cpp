// SPDX-License-Identifier: Apache-2.0
#include "core/dbt.hpp"

#include <algorithm>
#include <bit>
#include <optional>
#include <utility>
#ifdef FLUFFY_DBT_PROFILE
#include <cstdio>
#endif

#include "core/m33_timing.hpp"
#include "core/m4_timing.hpp"

namespace fluffy::dbt {
namespace {

// A single load or store, with what the translator adds around it.
struct Single {
  Access access;
  bool sign = false;
  bool writeback = false;
  std::uint32_t delta = 0;  // Added to the base register by writeback.
};

// Loads and stores of one core register without PC, SP or a privilege
// override. All other forms stay in access_v7.
std::optional<Single> single(const Op& op) {
  using K = OpKind;
  const auto general = [](unsigned r) { return r < 13 || r == 14; };
  Single s;
  auto& access = s.access;
  access.size = op.c & 7;
  // SP is as good a base as any for an offset: where a block adjusts it, the block knows
  // by how much.
  const bool wide = op.kind == K::StoreW || op.kind == K::LoadW;
  const bool stack = op.b == 13 && (op.kind == K::StoreImm || op.kind == K::LoadImm ||
                                    (wide && (op.c & kWriteback) == 0));
  if ((access.size != 1 && access.size != 2 && access.size != 4) || !general(op.a) ||
      !(general(op.b) || stack))
    return {};
  access.word.base = op.b;
  access.loaded = op.a;
  switch (op.kind) {
    case K::StoreImm:
    case K::LoadImm:
      access.store = op.kind == K::StoreImm;
      access.word.offset = op.imm;
      break;
    case K::StoreW:
    case K::LoadW: {
      access.store = op.kind == K::StoreW;
      if (op.c & kUser) return {};
      const std::uint32_t offset = (op.c & kAdd) ? op.imm : 0U - op.imm;
      if (op.c & kIndex) {
        access.word.offset = offset;
      } else if (!(op.c & kWriteback)) {
        return {};
      }
      if (op.c & kWriteback) {
        if (op.a == op.b) return {};
        s.writeback = true;
        s.delta = offset;
      }
      s.sign = (op.c & kSigned) != 0;
      break;
    }
    case K::StoreReg:
    case K::StoreRegW:
    case K::LoadReg:
    case K::LoadSignedReg:
    case K::LoadRegW:
      access.store = op.kind == K::StoreReg || op.kind == K::StoreRegW;
      if ((op.c & ~(7 | kSigned)) || (op.imm >> 8) > 3 || !general(op.imm & 15)) return {};
      access.word.index = static_cast<std::uint8_t>(op.imm & 15);
      access.word.shift = static_cast<std::uint8_t>(op.imm >> 8);
      s.sign = op.kind == K::LoadSignedReg || (op.c & kSigned) != 0;
      break;
    default:
      return {};
  }
  return s;
}

// A load or store of several registers, in the order of their words.
struct Several {
  std::array<std::uint8_t, 9> registers;
  unsigned words;
  std::uint8_t base;
  bool store;
  std::uint32_t offset;  // Of the first word, from the base.
  std::uint32_t change;  // To the base.
};
std::optional<Several> several(const Op& op) {
  const auto listed = [](std::uint32_t list, std::uint8_t base, bool store, bool down,
                         bool changes) -> std::optional<Several> {
    Several s{{}, 0, base, store, 0, 0};
    const std::uint32_t size = 4 * static_cast<std::uint32_t>(std::popcount(list));
    if (size == 0 || size > 4 * s.registers.size()) return {};
    // The second condition always holds. Without it, GCC warns of an overflow on Windows.
    for (; list != 0 && s.words < s.registers.size(); list &= list - 1)
      s.registers[s.words++] = static_cast<std::uint8_t>(std::countr_zero(list));
    if (down) s.offset = 0U - size;
    if (changes) s.change = down ? 0U - size : size;
    return s;
  };
  const auto general = [](unsigned r) { return r < 13 || r == 14; };
  switch (op.kind) {
    case OpKind::Push:
      return listed(op.imm, 13, true, true, true);
    case OpKind::Pop:
    case OpKind::PopPc:
      return listed(op.imm, 13, false, false, true);
    case OpKind::LoadW:
      // LDR PC,[SP],#4, which returns as POP {PC} does.
      if (op.a != 15 || op.b != 13 || op.imm != 4 || op.c != (4 | kAdd | kWriteback)) return {};
      return listed(1U << 15, 13, false, false, true);
    case OpKind::Stm:
      return listed(op.imm, op.b, true, false, true);
    case OpKind::Ldm:
      return listed(op.imm, op.b, false, false, (op.imm >> op.b & 1) == 0);
    case OpKind::StmW:
    case OpKind::LdmW: {
      const bool store = op.kind == OpKind::StmW, changes = (op.c & kWriteback) != 0;
      if ((op.imm >> 13 & 1) != 0 || (store && (op.imm >> 15) != 0) || op.b == 15 ||
          (changes && (op.imm >> op.b & 1) != 0))
        return {};
      return listed(op.imm, op.b, store, (op.c & kDecrement) != 0, changes);
    }
    case OpKind::StoreDual:
    case OpKind::LoadDual: {
      const auto second = static_cast<std::uint8_t>(op.imm >> 16);
      const std::uint32_t distance = op.imm & 0xFFFF;
      const std::uint32_t offset = (op.c & kAdd) != 0 ? distance : 0U - distance;
      const bool changes = (op.c & kWriteback) != 0;
      if (op.b == 15 || !general(op.a) || !general(second) ||
          (changes && (op.a == op.b || second == op.b)))
        return {};
      return Several{{op.a, second},
                     2,
                     op.b,
                     op.kind == OpKind::StoreDual,
                     (op.c & kIndex) != 0 ? offset : 0,
                     changes ? offset : 0};
    }
    default:
      return {};
  }
}

// A floating-point instruction that a block can hold, single precision but
// for loads and stores of a D register.
struct Floating {
  Operation operation;  // Not for a load or store.
  FpStep step;
  bool checked = false;  // The result can be one that the interpreter must give.
};
std::optional<Floating> floating(const Op& op, bool m33) {
  const auto bit = [](unsigned s) { return 1U << (s & 31); };
  const auto registers = [](std::uint32_t kind, const Op& o) {
    return Operation{
        Kind::Float,
        Flags::Keep,
        kNone,
        kNone,
        kNone,
        kind | std::uint32_t{o.a} << 8 | std::uint32_t{o.b} << 16 | std::uint32_t{o.c} << 24};
  };
  const auto general = [](unsigned r) { return r < 13 || r == 14; };
  Floating f;
  f.step.m33 = m33;
  f.step.early = m33;
  switch (op.kind) {
    case OpKind::VArith: {
      if ((op.a & kDouble) != 0) return {};
      std::uint32_t kind = 0;
      bool accumulates = true;
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmul:
          kind = kFloatMultiply;
          accumulates = false;
          break;
        case FpOp::Vnmul:
          kind = kFloatNegatedMultiply;
          accumulates = false;
          break;
        case FpOp::Vadd:
          kind = kFloatAdd;
          accumulates = false;
          break;
        case FpOp::Vsub:
          kind = kFloatSubtract;
          accumulates = false;
          break;
        case FpOp::Vmla:
          kind = kFloatMultiplyAdd;
          break;
        case FpOp::Vmls:
          kind = kFloatMultiplySubtract;
          break;
        case FpOp::Vnmla:
          kind = kFloatNegatedMultiplyAdd;
          break;
        case FpOp::Vnmls:
          kind = kFloatNegatedMultiplySubtract;
          break;
        case FpOp::Vfma:
          kind = kFloatFused;
          break;
        case FpOp::Vfms:
          kind = kFloatFused + 1;
          break;
        case FpOp::Vfnma:
          kind = kFloatFused + 2;
          break;
        case FpOp::Vfnms:
          kind = kFloatFused + 3;
          break;
        case FpOp::Vdiv:
          kind = kFloatDivide;
          accumulates = false;
          break;
        case FpOp::Vmaxnm:
          kind = kFloatMaximum;
          accumulates = false;
          break;
        case FpOp::Vminnm:
          kind = kFloatMinimum;
          accumulates = false;
          break;
        default:
          return {};
      }
      if (kind >= kFloatFused && kind < kFloatDivide && !host_fuses()) return {};
      f.operation = registers(kind, op);
      f.step.reads = bit(op.b) | bit(op.c);
      if (accumulates) {
        // Read at once if it is a factor too.
        f.step.late = bit(op.a) & ~f.step.reads;
        f.step.reads |= bit(op.a);
      }
      f.step.writes = bit(op.a);
      f.step.busy = accumulates ? 3 : kind == kFloatDivide ? 14 : 1;
      f.step.latency = f.step.status = f.step.busy + 1;
      f.checked = true;
      return f;
    }
    case OpKind::VUnary:
      if ((op.a & kDouble) != 0 || op.imm > 3) return {};
      f.operation = registers(kFloatCopy + op.imm, op);
      f.step.reads = bit(op.c);
      f.step.writes = bit(op.a);
      f.step.busy = 1;
      if (op.imm == 3) {
        f.step.busy = 14;
        f.step.latency = 15;
        f.checked = true;
      }
      f.step.status = f.step.latency;
      return f;
    case OpKind::VCvt: {
      // Between an integer of 32 bits and a number, with no fraction bits.
      constexpr std::uint32_t kPlain = 15 | kCvtUnsigned | kCvtFpscrRounding;
      if ((op.a & kDouble) != 0 || (op.imm & ~kPlain) != 0) return {};
      const std::uint32_t with_sign = (op.imm & kCvtUnsigned) != 0 ? 1 : 0;
      const bool nearest = (op.imm & kCvtFpscrRounding) != 0;
      if (static_cast<CvtKind>(op.imm & 15) == CvtKind::FromFixed) {
        f.operation = registers(kFloatFromInteger + with_sign, op);
      } else if (static_cast<CvtKind>(op.imm & 15) == CvtKind::ToFixed) {
        f.operation = registers(kFloatToInteger + with_sign + (nearest ? 2 : 0), op);
        f.checked = true;
      } else {
        return {};
      }
      f.step.reads = bit(op.c);
      f.step.writes = bit(op.a);
      f.step.busy = 1;
      f.step.latency = f.step.status = 2;
      return f;
    }
    case OpKind::VCmp: {
      if ((op.a & kDouble) != 0) return {};
      const bool zero = (op.imm & 2) != 0;
      f.operation = {Kind::FloatCompare, Flags::Keep, kNone, kNone, kNone, zero ? 32U : op.c};
      f.operation.s = op.a;
      f.step.reads = bit(op.a) | (zero ? 0 : bit(op.c));
      f.step.busy = m33 ? 1 : 0;
      f.step.status = m33 ? 2 : 1;
      f.checked = true;
      return f;
    }
    case OpKind::VSel:
      if ((op.a & kDouble) != 0) return {};
      f.operation = {Kind::FloatSelect,
                     Flags::Keep,
                     kNone,
                     kNone,
                     kNone,
                     std::uint32_t{op.b} | std::uint32_t{op.c} << 8 | op.imm << 16};
      f.operation.s = op.a;
      f.step.reads = bit(op.b) | bit(op.c);
      f.step.writes = bit(op.a);
      f.step.busy = 1;
      f.step.latency = f.step.status = 2;
      return f;
    case OpKind::VMrs:
      if (op.a == 15) {
        f.operation = {Kind::FloatFlags, Flags::NZCV, kNone, kNone, kNone, 0};
      } else if (general(op.a)) {
        f.operation = {Kind::FloatStatus, Flags::Keep, op.a, kNone, kNone, 0};
      } else {
        return {};
      }
      f.step.reads_status = true;
      f.step.early = false;
      return f;
    case OpKind::VMovImm:
      if ((op.a & kDouble) != 0) return {};
      f.operation = {Kind::FloatConstant, Flags::Keep, kNone, kNone, kNone, op.imm};
      f.operation.s = op.a;
      f.step.writes = bit(op.a);
      return f;
    case OpKind::VMovFromCore:
      if (!general(op.b)) return {};
      f.operation = {Kind::FloatFromCore, Flags::Keep, kNone, op.b, kNone, 0};
      f.operation.s = op.a;
      f.step.writes = bit(op.a);
      return f;
    case OpKind::VMovToCore:
      if (!general(op.a)) return {};
      f.operation = {Kind::FloatToCore, Flags::Keep, op.a, kNone, kNone, 0};
      f.operation.s = op.b;
      f.step.reads = bit(op.b);
      f.step.early = false;
      return f;
    case OpKind::VLdr:
    case OpKind::VStr: {
      const std::uint32_t moved = (op.c == 2 ? 3U : 1U) << op.a;
      f.step.early = false;
      (op.kind == OpKind::VLdr ? f.step.writes : f.step.reads) = moved;
      f.step.words = op.c;
      return f;
    }
    case OpKind::VLdm:
    case OpKind::VStm: {
      if (op.imm > 8) return {};
      const std::uint32_t moved = ((1U << op.imm) - 1) << op.a;
      f.step.early = false;
      (op.kind == OpKind::VLdm ? f.step.writes : f.step.reads) = moved;
      f.step.words = static_cast<std::uint8_t>(op.imm);
      if (op.kind == OpKind::VStm) f.step.stored = op.a;
      return f;
    }
    default:
      return {};
  }
}

// Branches decoded early, so that the target is fetched during the instruction before if that
// takes more than a cycle.
constexpr bool fetches_early(OpKind kind) {
  return kind == OpKind::B || kind == OpKind::BCond || kind == OpKind::Bl || kind == OpKind::BW ||
         kind == OpKind::BCondW;
}

// Data processing with a shifted register, but for MVN and ORN of one that is shifted.
std::optional<Operation> lower_shifted(const Op& op) {
  using K = OpKind;
  const auto a = op.a, b = op.b;
  const auto m = static_cast<std::uint8_t>(op.imm & 15);
  const std::uint32_t type = op.imm >> 8 & 255, amount = op.imm >> 16;
  const bool sets = (op.c & kS) != 0;
  const Flags logical = sets ? Flags::NZ : Flags::Keep;
  const Flags sum = sets ? Flags::NZCV : Flags::Keep;
  if (type == 0 && amount == 0) {
    switch (op.kind) {
      case K::AndShift:
        return Operation{Kind::And, logical, a, b, m, 0};
      case K::BicShift:
        return Operation{Kind::AndNot, logical, a, b, m, 0};
      case K::OrrShift:
        return Operation{Kind::Or, logical, a, b, m, 0};
      case K::EorShift:
        return Operation{Kind::Xor, logical, a, b, m, 0};
      case K::AddShift:
        return Operation{Kind::Add, sum, a, b, m, 0};
      case K::AdcShift:
        return Operation{Kind::AddCarry, sum, a, b, m, 0};
      case K::SbcShift:
        return Operation{Kind::SubCarry, sum, a, b, m, 0};
      case K::SubShift:
        return Operation{Kind::Sub, sum, a, b, m, 0};
      case K::RsbShift:
        return Operation{Kind::Sub, sum, a, m, b, 0};
      case K::MovShift:
        return Operation{Kind::Move, logical, a, kNone, m, 0};
      case K::MvnShift:
        return Operation{Kind::Xor, logical, a, m, kNone, ~0U};
      case K::TstShift:
        return Operation{Kind::And, Flags::NZ, kNone, b, m, 0};
      case K::TeqShift:
        return Operation{Kind::Xor, Flags::NZ, kNone, b, m, 0};
      case K::CmnShift:
        return Operation{Kind::Add, Flags::NZCV, kNone, b, m, 0};
      case K::CmpShift:
        return Operation{Kind::Sub, Flags::NZCV, kNone, b, m, 0};
      default:
        return {};
    }
  }
  if (type > 3 || amount == 0 || amount >= 32) return {};
  const std::uint32_t shift = type | amount << 8;
  switch (op.kind) {
    case K::MovShift:
      return Operation{Kind::Shift, sets ? Flags::NZC : Flags::Keep, a, kNone, m, shift};
    case K::AddShift:
      return Operation{Kind::AddShift, sum, a, b, m, shift};
    case K::SubShift:
      return Operation{Kind::SubShift, sum, a, b, m, shift};
    case K::RsbShift:
      return Operation{Kind::SubFromShift, sum, a, b, m, shift};
    case K::AdcShift:
      return Operation{Kind::AddCarryShift, sum, a, b, m, shift};
    case K::SbcShift:
      return Operation{Kind::SubCarryShift, sum, a, b, m, shift};
    case K::CmnShift:
      return Operation{Kind::AddShift, Flags::NZCV, kNone, b, m, shift};
    case K::CmpShift:
      return Operation{Kind::SubShift, Flags::NZCV, kNone, b, m, shift};
    case K::AndShift:
    case K::BicShift:
    case K::OrrShift:
    case K::EorShift:
      return Operation{op.kind == K::AndShift   ? Kind::AndShift
                       : op.kind == K::BicShift ? Kind::AndNotShift
                       : op.kind == K::OrrShift ? Kind::OrShift
                                                : Kind::XorShift,
                       sets ? Flags::NZC : Flags::Keep,
                       a,
                       b,
                       m,
                       shift};
    case K::TstShift:
      return Operation{Kind::AndShift, Flags::NZC, kNone, b, m, shift};
    case K::TeqShift:
      return Operation{Kind::XorShift, Flags::NZC, kNone, b, m, shift};
    default:
      return {};
  }
}

// Only register operations with a fixed one-cycle cost. SP and PC have
// special read/write semantics and never become native register offsets.
std::optional<Operation> lower(const Op& op) {
  using K = OpKind;
  const auto a = op.a, b = op.b, c = op.c;
  const auto imm = op.imm;
  switch (op.kind) {
    case K::MovImm:
      return Operation{Kind::Move, Flags::NZ, a, kNone, kNone, imm};
    case K::MovHigh:
      return Operation{Kind::Move, Flags::Keep, a, kNone, c, 0};
    case K::AddReg:
      return Operation{Kind::Add, Flags::NZCV, a, b, c, 0};
    case K::AddHigh:
      return Operation{Kind::Add, Flags::Keep, a, b, c, 0};
    case K::SubReg:
      return Operation{Kind::Sub, Flags::NZCV, a, b, c, 0};
    case K::CmpReg:
      return Operation{Kind::Sub, Flags::NZCV, kNone, b, c, 0};
    case K::Rsb:  // From zero, which no `lhs` means.
      return Operation{Kind::Sub, Flags::NZCV, a, kNone, c, 0};
    case K::Mul:
      return Operation{Kind::Multiply, Flags::NZ, a, b, c, 0};
    case K::CmpImm:
    case K::CmpImmW:
      return Operation{Kind::Sub, Flags::NZCV, kNone, b, kNone, imm};
    case K::AddImm:
    case K::AddImmW:
    case K::SubImm:
    case K::SubImmW: {
      const bool add = op.kind == K::AddImm || op.kind == K::AddImmW;
      const bool flags = !is_wide_kind(op) || (c & kS) != 0;
      return Operation{
          add ? Kind::Add : Kind::Sub, flags ? Flags::NZCV : Flags::Keep, a, b, kNone, imm};
    }
    case K::And:
      return Operation{Kind::And, Flags::NZ, a, b, c, 0};
    case K::Orr:
      return Operation{Kind::Or, Flags::NZ, a, b, c, 0};
    case K::Eor:
      return Operation{Kind::Xor, Flags::NZ, a, b, c, 0};
    case K::Bic:
      return Operation{Kind::AndNot, Flags::NZ, a, b, c, 0};
    case K::Mvn:
      return Operation{Kind::Xor, Flags::NZ, a, c, kNone, ~0U};
    case K::Tst:
      return Operation{Kind::And, Flags::NZ, kNone, b, c, 0};
    case K::Cmn:
      return Operation{Kind::Add, Flags::NZCV, kNone, b, c, 0};
    case K::Adc:
      return Operation{Kind::AddCarry, Flags::NZCV, a, b, c, 0};
    case K::Sbc:
      return Operation{Kind::SubCarry, Flags::NZCV, a, b, c, 0};
    case K::Sxth:
    case K::Sxtb:
    case K::Uxth:
    case K::Uxtb: {
      const bool sign = op.kind == K::Sxth || op.kind == K::Sxtb;
      const std::uint32_t width = op.kind == K::Sxth || op.kind == K::Uxth ? 16 : 8;
      return Operation{
          sign ? Kind::ExtractSigned : Kind::Extract, Flags::Keep, a, c, kNone, width << 8};
    }
    case K::AndShift:
    case K::BicShift:
    case K::OrrShift:
    case K::EorShift:
    case K::AddShift:
    case K::AdcShift:
    case K::SbcShift:
    case K::SubShift:
    case K::RsbShift:
    case K::MovShift:
    case K::MvnShift:
    case K::TstShift:
    case K::TeqShift:
    case K::CmnShift:
    case K::CmpShift:
      return lower_shifted(op);
    case K::Movw:
      return Operation{Kind::Move, Flags::Keep, a, kNone, kNone, imm};
    case K::RsbImm:
      return Operation{Kind::Sub, (c & kS) ? Flags::NZCV : Flags::Keep, a, kNone, b, imm};
    case K::AddWide:
    case K::SubWide:
      if (b == 15) return {};
      return Operation{
          op.kind == K::AddWide ? Kind::Add : Kind::Sub, Flags::Keep, a, b, kNone, imm};
    case K::Clz:
      return Operation{Kind::LeadingZeros, Flags::Keep, a, c, kNone, 0};
    case K::Extend: {
      const auto kind = static_cast<ExtendKind>(imm & 255);
      const bool sign = kind == ExtendKind::Sxth || kind == ExtendKind::Sxtb;
      const bool half = kind == ExtendKind::Sxth || kind == ExtendKind::Uxth;
      const std::uint32_t width = half ? 16 : 8, from = (imm >> 8) * 8;
      if (b != 15 || kind == ExtendKind::Sxtb16 || kind == ExtendKind::Uxtb16 || from + width > 32)
        return {};
      return Operation{
          sign ? Kind::ExtractSigned : Kind::Extract, Flags::Keep, a, c, kNone, from | width << 8};
    }
    case K::LslImm:
    case K::LsrImm:
    case K::AsrImm:
      // LSL #0 is a move that keeps C. LSR and ASR #32 shift everything out.
      if (imm == 0 && op.kind == K::LslImm) return Operation{Kind::Move, Flags::NZ, a, kNone, b, 0};
      if (imm == 0 || imm >= 32) return {};
      return Operation{
          Kind::Shift, Flags::NZC,
          a,           kNone,
          b,           (op.kind == K::LslImm ? 0U : op.kind == K::LsrImm ? 1U : 2U) | imm << 8};
    case K::TstImm:
      if (c & kCarry) return {};
      return Operation{Kind::And, Flags::NZ, kNone, b, kNone, imm};
    case K::AndImm:
    case K::BicImm:
    case K::OrrImm:
    case K::EorImm:
    case K::MvnImm:
    case K::MovImmW: {
      // A modified immediate can set C, which stays in the interpreter.
      if ((c & kS) && (c & kCarry)) return {};
      const auto flags = (c & kS) ? Flags::NZ : Flags::Keep;
      if (op.kind == K::MovImmW || op.kind == K::MvnImm)
        return Operation{Kind::Move, flags, a, kNone, kNone, op.kind == K::MvnImm ? ~imm : imm};
      return Operation{op.kind == K::OrrImm   ? Kind::Or
                       : op.kind == K::EorImm ? Kind::Xor
                                              : Kind::And,
                       flags,
                       a,
                       b,
                       kNone,
                       op.kind == K::BicImm ? ~imm : imm};
    }
    case K::MulW:
      return Operation{Kind::Multiply, Flags::Keep, a, b, c, 0};
    case K::Mla:
      return Operation{Kind::Multiply, Flags::Keep, a, b, c, 0, static_cast<std::uint8_t>(imm)};
    case K::DspMul: {
      const auto kind = static_cast<DspKind>(imm >> 8 & 255);
      const bool adds = (imm & 255) != 15;
      if (kind == DspKind::Smuad || kind == DspKind::Smusd) {
        return Operation{Kind::Multiply,
                         Flags::Keep,
                         a,
                         b,
                         c,
                         kMultiplyDual | (kind == DspKind::Smusd ? kMultiplySubtracts : 0) |
                             ((imm >> 16 & 1) ? kMultiplyExchange : 0),
                         adds ? static_cast<std::uint8_t>(imm & 255) : kNone};
      }
      // SMULxy and SMLAxy. The other forms stay in the interpreter.
      if (kind != DspKind::SmulXY) return {};
      return Operation{Kind::Multiply,
                       Flags::Keep,
                       a,
                       b,
                       c,
                       kMultiplyHalves | (imm >> 16 & 3) | (adds ? kMultiplySaturates : 0),
                       adds ? static_cast<std::uint8_t>(imm & 255) : kNone};
    }
    case K::Sbfx:
    case K::Ubfx:
      return Operation{
          op.kind == K::Sbfx ? Kind::ExtractSigned : Kind::Extract, Flags::Keep, a, b, kNone, imm};
    case K::BCond:
    case K::BCondW:
      if (a >= 14) return {};
      return Operation{Kind::Branch, Flags::Keep, kNone, kNone, kNone, a};
    case K::B:
    case K::BW:
      return Operation{Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
    default:
      return {};
  }
}

// The long multiplies that give the low half, and then the high one. UMAAL and the dual ones stay
// in the interpreter.
std::optional<std::array<Operation, 2>> multiply_long(const Op& op) {
  if (op.kind != OpKind::LongMul) return {};
  const auto high = static_cast<std::uint8_t>(op.imm & 255);
  std::uint32_t options = 0;
  bool adds = false;
  switch (static_cast<LongKind>(op.imm >> 8 & 255)) {
    case LongKind::Smull:
      break;
    case LongKind::Umull:
      options = kMultiplyUnsigned;
      break;
    case LongKind::Smlal:
      adds = true;
      break;
    case LongKind::Umlal:
      options = kMultiplyUnsigned;
      adds = true;
      break;
    case LongKind::SmlalXY:
      options = kMultiplyHalves | (op.imm >> 16 & 3);
      adds = true;
      break;
    default:
      return {};
  }
  // A carry out of the low half is in the high one of the sum with `acc`.
  return std::array{Operation{Kind::MultiplyLong, Flags::Keep, op.a, op.b, op.c, options,
                              adds ? op.a : kNone},
                    Operation{Kind::TopHalf, Flags::Keep, high, adds ? high : kNone, kNone, 0}};
}

// What can run under a condition in an IT block: operations that leave the
// host's ECX alone, which holds the condition.
bool conditional(Kind kind) {
  switch (kind) {
    case Kind::Move:
    case Kind::Add:
    case Kind::Sub:
    case Kind::And:
    case Kind::Or:
    case Kind::Xor:
    case Kind::XorShift:
    case Kind::AddShift:
    case Kind::AndShift:
    case Kind::OrShift:
    case Kind::AndNotShift:
    case Kind::SubFromShift:
    case Kind::Shift:
    case Kind::Extract:
    case Kind::ExtractSigned:
      return true;
    default:
      return false;
  }
}

}  // namespace

#ifdef FLUFFY_DBT_PROFILE
Profile profile;
Profile::~Profile() { print(); }

void Profile::print() const {
  const auto line = [](const char* name, std::uint64_t value) {
    std::fprintf(stderr, "dbt %s %llu\n", name, static_cast<unsigned long long>(value));
  };
  const auto table = [](const char* name, const std::uint64_t* values, unsigned size) {
    for (unsigned i = 0; i < size; ++i) {
      if (values[i])
        std::fprintf(stderr, "dbt %s %u %llu\n", name, i,
                     static_cast<unsigned long long>(values[i]));
    }
  };
  table("length", lengths, 17);
  table("finished", finished, 256);
  table("stopped", stopped, 256);
  table("interpreted", interpreted, 256);
  table("condition", conditions, 16);
  line("full", full);
  line("taken", taken);
  line("pending_after", pending_after);
  line("follows", follows);
  line("follows_same_page", follows_same_page);
  line("rejected_deadline", rejected_deadline);
  line("rejected_memory", rejected_memory);
  line("failed", failed);
  line("warming", warming);
  line("gate_it", gate_it);
  line("gate_mpu", gate_mpu);
  line("gate_hooked", gate_hooked);
  line("gate_page", gate_page);
  line("no_budget", no_budget);
  line("translations", translations);
  line("bytes", bytes);
}
#endif

Page::~Page() { clear(); }

void Page::clear() {
  budget_ += static_cast<unsigned>(blocks_.size());
  if (origin_.dispatch != nullptr) {
    for (const auto& block : blocks_) origin_.dispatch->forget(block->address | 1);
  }
  blocks_.clear();
  memory_.clear();
  entries_.fill(0);
  splits_.reset();
  floats_ = false;
}

const Block* Page::other(const Ops& ops, const Block& block, std::uint8_t state) {
  std::uint8_t& entry = block.others[state == kM33OddTarget ? 3U : state / 2U + (state & 1U)];
  if (entry >= kFirstBlock) return blocks_[entry - kFirstBlock].get();
  if (entry < kCold && ++entry == kCold) return compile(ops, block.index, entry, state);
  return nullptr;
}

const Block* Page::compile(const Ops& ops, unsigned index, std::uint8_t& entry,
                           std::uint8_t exact) {
  if (!budget_ || blocks_.size() >= 256 - kFirstBlock) {
    FLUFFY_DBT_COUNT(no_budget);
    return nullptr;
  }
  constexpr unsigned kLimit = 16;
  // One instruction makes eleven operations at most: POP's nine words, SP's and the jump.
  constexpr unsigned kMost = 11;
  std::array<Operation, kLimit + 5 * kMost> ir;
  unsigned size = 0;
  Block block;
  block.index = static_cast<std::uint16_t>(index);
  block.address = address_ + index * 2;
  if (core_ == Core::M33 && exact != kAnyState) {
    block.m33_entry = M33Entry::Exactly;
    block.m33_from = block.m33_state = exact;
  }
  // What each register holds, in terms of the registers at entry, so that an address made
  // in the block can still be checked before it: `reg` plus `add`, or with no `reg` a
  // constant.
  struct Value {
    std::uint8_t reg;
    std::uint32_t add;
  };
  constexpr std::uint8_t kUnknown = 0xfe;
  static_assert(kUnknown != kNone);
  std::array<Value, 16> values;
  for (unsigned r = 0; r < values.size(); ++r) values[r] = {static_cast<std::uint8_t>(r), 0};
  const auto follow = [&](const Operation& item) {
    if (item.dst == kNone) return;
    Value& value = values[item.dst];
    if (item.cond != kNone) {
      value.reg = kUnknown;
    } else if (item.kind == Kind::Move) {
      value = item.rhs == kNone ? Value{kNone, item.imm} : values[item.rhs];
    } else if ((item.kind == Kind::Add || item.kind == Kind::Sub) && item.rhs == kNone &&
               item.lhs != kNone) {
      value = values[item.lhs];
      value.add += item.kind == Kind::Add ? item.imm : 0U - item.imm;
    } else {
      value.reg = kUnknown;
    }
  };
  std::uint32_t fp_used = 0;  // S registers.
  bool computes = false;      // Of them.
  unsigned fp_end = 0;        // When the last floating-point instruction ended.
  // What the instruction before allows this one, as m4_before decides it.
  enum class Before { Other, Load, Store } before = Before::Other;
  unsigned loaded = kNone;
  std::uint32_t stack = 0;  // What has been added to SP.
  const auto valid = [](unsigned r) { return r < 13 || r == 14 || r == kNone; };
  while (block.count < kLimit && index + block.bytes / 2 < ops.size()) {
    const auto& op = ops[index + block.bytes / 2];
    if (block.count != 0 && splits_[index + block.bytes / 2]) break;
    if (size + kMost > ir.size()) break;
    const unsigned start = block.cycles;
    bool paired = false;  // On the Cortex-M33, with the instruction before.
    const bool m4 = core_ == Core::M4, m33 = core_ == Core::M33;
    // Armv6-M translates 16-bit ones, and BL.
    if (core_ == Core::M0Plus && is_wide_kind(op) && op.kind != OpKind::Bl) break;
    const std::uint8_t traits = m33::kTraits[static_cast<unsigned>(op.kind)];
    const bool nop = m33 && op.kind == OpKind::Nop && op.imm == 0;
    const bool barrier = (m4 || m33) && op.kind == OpKind::Barrier;
    if (m33) {
      if (op.kind == OpKind::Udf) break;
      // Its cycles depend on how the instruction before issued. As the first, it is timed for
      // one that a branch leads to, or that follows one not issued alone. As the second, for a
      // first that is not a branch's target at an odd halfword.
      const bool pairs = nop || op.kind == OpKind::BCond || op.kind == OpKind::It;
      if (block.m33_entry == M33Entry::Exactly) {
        if (block.count == 0) block.m33_joins = pairs && (exact & kM33Alone) != 0;
      } else if (pairs || op.kind == OpKind::B) {
        if (block.count == 0) {
          block.m33_entry = M33Entry::NotAlone;
          block.m33_state = (index & 1) != 0 ? kM33OddTarget : std::uint8_t{0};
        } else if (block.count == 1 && block.m33_entry == M33Entry::Any) {
          block.m33_entry = M33Entry::EvenTarget;
        }
      }
    }
    // The address of this instruction, for what is relative to the PC.
    const std::uint32_t here = index * 2 + block.bytes;
    std::optional<Operation> item;
    std::optional<std::uint32_t> literal;
    if (op.kind == OpKind::Bl) {
      if (code_ == nullptr) break;
      ir[size++] = {Kind::Move, Flags::Keep, 14, kNone, kNone, (address_ + here + 4) | 1};
      follow(ir[size - 1]);
      item = Operation{Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
    } else if (op.kind == OpKind::Cbz) {
      if (!m4 && !m33) break;
      item = Operation{Kind::BranchZero, Flags::Keep, kNone, op.a, kNone, op.c != 0 ? 1U : 0U};
    } else if (op.kind == OpKind::Bx || op.kind == OpKind::Blx) {
      if (!valid(op.c) || (op.kind == OpKind::Blx && code_ == nullptr)) break;
      ir[size++] = {Kind::Target, Flags::Keep, kNone, op.c, kNone, 0};
      if (op.kind == OpKind::Blx)
        ir[size++] = {Kind::Move, Flags::Keep, 14, kNone, kNone, (address_ + here + 2) | 1};
      item = Operation{Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
      block.indirect = true;
      // As the Cortex-M4's branches to an address in a register, it refills.
      block.taken_extra = m4 ? 2 : 1;
    } else if (nop || barrier) {
      // Nothing, but it can take a cycle, or up to three.
      block.barrier = block.barrier || barrier;
    } else if (op.kind == OpKind::Movt && valid(op.a)) {
      if (const Value low = values[op.a]; low.reg == kNone) {
        item = Operation{Kind::Move, Flags::Keep, op.a,
                         kNone,      kNone,       (low.add & 0xFFFF) | op.imm << 16};
      } else {
        ir[size++] = {Kind::And, Flags::Keep, op.a, op.a, kNone, 0xFFFF};
        item = Operation{Kind::Or, Flags::Keep, op.a, op.a, kNone, op.imm << 16};
      }
    } else if (const auto halves = multiply_long(op)) {
      ir[size++] = halves->front();
      follow(ir[size - 1]);
      item = halves->back();
    } else if (op.kind == OpKind::AdjustSp) {
      item = Operation{Kind::Add, Flags::Keep, 13, 13, kNone, op.imm};
    } else if (op.kind == OpKind::AddSpImm && valid(op.a)) {
      item = Operation{Kind::Add, Flags::Keep, op.a, 13, kNone, op.imm};
    } else if (op.kind == OpKind::Adr && code_ != nullptr && valid(op.a)) {
      item = Operation{Kind::Move, Flags::Keep, op.a,
                       kNone,      kNone,       address_ + ((here + 4) & ~3U) + op.imm};
    } else if (op.kind == OpKind::LdrLiteral && code_ != nullptr && valid(op.a)) {
      // From this page, whose translations go when it changes.
      const std::uint32_t at = ((here + 4) & ~3U) + op.imm;
      if (at + 4 > bytes_) break;
      literal = std::uint32_t{code_[at]} | std::uint32_t{code_[at + 1]} << 8 |
                std::uint32_t{code_[at + 2]} << 16 | std::uint32_t{code_[at + 3]} << 24;
    } else {
      item = lower(op);
      // MOV and ADD of high registers may read SP.
      const bool reads_sp = op.kind == OpKind::MovHigh || op.kind == OpKind::AddHigh ||
                            op.kind == OpKind::AddShift || op.kind == OpKind::AddImmW ||
                            op.kind == OpKind::SubImmW || op.kind == OpKind::AddWide ||
                            op.kind == OpKind::SubWide;
      const auto readable = [&](unsigned r) { return valid(r) || (reads_sp && r == 13); };
      if (item &&
          (!valid(item->dst) || !readable(item->lhs) || !readable(item->rhs) || !valid(item->acc)))
        break;
    }
    const bool loads_pc = op.kind == OpKind::LoadW && op.a == 15;
    const auto many = loads_pc && !m4 ? std::nullopt : several(op);
    if (auto f = m4 || m33 ? floating(op, m33) : std::nullopt) {
      if (block.cycles > 200) break;  // An FpState counts to 255.
      // A block must be undone if a result is doubtful, so what can give one follows no store.
      if (f->checked && block.stores) break;
      // Whether what the block computed is inexact is not known before its end.
      if (f->operation.kind == Kind::FloatStatus && computes) break;
      computes = computes || f->operation.kind == Kind::Float;
      const std::uint32_t used = fp_used | f->step.reads | f->step.writes;
      if (std::popcount(used) > static_cast<int>(kFloatRegisters)) break;
      const bool several = op.kind == OpKind::VLdm || op.kind == OpKind::VStm;
      const bool transfers = several || op.kind == OpKind::VLdr || op.kind == OpKind::VStr;
      const bool store = op.kind == OpKind::VStr || op.kind == OpKind::VStm;
      // With one word, the instruction after may overlap it.
      const unsigned words = f->step.words;
      const std::uint32_t offset = !several                   ? op.imm
                                   : (op.c & kDecrement) != 0 ? 0U - words * 4
                                                              : 0U;
      if (transfers && op.b == 15) {
        const std::uint32_t at = ((here + 4) & ~3U) + op.imm;
        if (code_ == nullptr || at + words * 4 > bytes_) break;
        for (unsigned i = 0; i < words; ++i) {
          std::uint32_t value = 0;
          for (unsigned j = 0; j < 4; ++j) value |= std::uint32_t{code_[at + 4 * i + j]} << 8 * j;
          Operation load{Kind::FloatConstant, Flags::Keep, kNone, kNone, kNone, value};
          load.s = static_cast<std::uint8_t>(op.a + i);
          ir[size++] = load;
        }
        block.literals = true;
      } else if (transfers) {
        if (block.words == Block::kAccesses || (!valid(op.b) && op.b != 13)) break;
        const Value origin = values[op.b];
        if (origin.reg == kUnknown) break;
        auto& access = block.accesses[block.words];
        access = {};
        access.word.base = origin.reg;
        access.word.offset = origin.add + offset;
        access.size = 4;
        access.count = static_cast<std::uint8_t>(words);
        access.loaded = kNone;
        access.store = store;
        access.at = static_cast<std::uint8_t>(block.bytes / 2);
        for (unsigned i = 0; i < words; ++i) {
          Operation move{
              store ? Kind::FloatStore : Kind::FloatLoad, Flags::Keep, kNone, kNone, kNone,
              block.words | 4U << 8 | i << kWordShift};
          move.s = static_cast<std::uint8_t>(op.a + i);
          ir[size++] = move;
        }
        if (several && (op.c & kWriteback) != 0) {
          ir[size++] = {Kind::Add, Flags::Keep,
                        op.b,      op.b,
                        kNone,     (op.c & kDecrement) != 0 ? 0U - words * 4 : words * 4};
          follow(ir[size - 1]);
        }
        if (store) block.stores = true;
      } else {
        ir[size++] = f->operation;
        follow(f->operation);
      }
      fp_used = used;
      block.fp = true;
      if (m33 && (block.m33_late & m33::reads(op)) != 0) ++block.cycles;
      if (transfers) {
        // Its address phase is in the data phase of a single load or store before it, unless
        // it has to wait or the address uses what that loaded. On the Cortex-M33 those of
        // several words overlap too.
        f->step.overlaps = (m33 || (words == 1 && !several)) &&
                           (before == Before::Store ||
                            (before == Before::Load && !m4::addresses_with(op, loaded)));
      } else if (before == Before::Store ||
                 (m33 && before == Before::Load && (m33::reads(op) & m33::bit(loaded)) == 0)) {
        --block.cycles;  // It runs in the data phase of a store before it.
      }
      f->step.gap =
          static_cast<std::int8_t>(static_cast<int>(block.cycles) - static_cast<int>(fp_end));
      f->step.place = static_cast<std::uint8_t>(block.count);
      block.cycles = fp_end = f->step.run(block.cycles, block.fp_state);
      block.fp_steps.push_back(f->step);
      if (transfers && op.b != 15)
        block.accesses[block.words++].phase = static_cast<std::uint8_t>(block.cycles - words);
      const bool single = transfers && (m33 || words == 1);
      block.last_accesses = single;
      before = !single ? Before::Other : store ? Before::Store : Before::Load;
      loaded = kLoadsFloat;
      if (single) block.last_loaded = store ? kNone : kLoadsFloat;
      block.fp_written |= f->step.writes;
    } else if (op.kind == OpKind::It) {
      // All of an IT block joins, or none of it. On the M4 whether IT folds
      // into the instruction before depends on that one's cycles, which for
      // the block's first depend on how the block is entered.
      std::array<Operation, 4> body;
      std::array<std::uint8_t, 4> sizes{};
      std::uint8_t last_it = 0;
      unsigned length = 0;
      unsigned bytes = 2;
      bool ok = true;
      std::uint8_t needs = 0;
      bool m4_folds = block.last_cycles == 1 && block.last_words == 0 &&
                      m4::kFoldsIt[static_cast<unsigned>(block.last)];
      if (m4 && block.count == 0) {
        needs = kM4Folds;
        m4_folds = exact == kM4Folds;
      } else if (m4 && block.count == 1) {
        ok = !block.last_accesses;
        if (m4_folds) {
          needs = kM4Apart;
          m4_folds = exact != 0;
        }
      }
      // On the Cortex-M33 it takes no time after a 16-bit instruction issued alone, and leaves
      // what that one left. Otherwise it is one itself.
      const bool folds = m33 && (block.m33_state & kM33Alone) != 0;
      unsigned cycles = block.cycles, own = 1;  // The last one's.
      Before pending = m33 ? before : Before::Other;
      std::uint16_t late = block.m33_late;
      std::uint8_t state = block.m33_state;
      if (m33 && !folds) {
        if (before == Before::Other) ++cycles;
        pending = Before::Other;
        late = 0;
      }
      // On the M4 it runs in the data phase of a store before it. Otherwise it takes
      // no time after a 16-bit instruction that took one cycle of its own.
      if (m4 && before != Before::Store && !m4_folds) ++cycles;
      FpState fp_state = block.fp_state;
      std::vector<FpStep> fp_steps;
      std::uint32_t used = fp_used, written = 0;
      unsigned end = fp_end;
      for (std::uint32_t it = op.imm; ok && it != 0;
           it = (it & 7) == 0 ? 0 : (it & 0xE0) | (it << 1 & 0x1F)) {
        const unsigned at = index + (block.bytes + bytes) / 2;
        const unsigned cond = it >> 4;
        auto inner = at < ops.size() ? lower(ops[at]) : std::nullopt;
        // A move between S registers.
        if (at < ops.size() && ops[at].kind == OpKind::VUnary && ops[at].imm == 0 && cond < 14) {
          const auto move = floating(ops[at], m33);
          ok = move.has_value();
          if (!ok) break;
          FpStep step = move->step;
          used |= step.reads | step.writes;
          written |= step.writes;
          step.conditional = true;
          const unsigned from = cycles - (pending == Before::Other ? 0 : 1);
          step.gap = static_cast<std::int8_t>(static_cast<int>(from) - static_cast<int>(end));
          step.place = static_cast<std::uint8_t>(block.count + 1 + length);
          ok = std::popcount(used) <= static_cast<int>(kFloatRegisters) &&
               step.settled(from, fp_state);
          if (!ok) break;
          own = from + 1 - cycles;
          cycles = end = step.run(from, fp_state);
          fp_steps.push_back(step);
          pending = Before::Other;
          late = 0;
          state = 0;
          Operation select{Kind::FloatSelect,
                           Flags::Keep,
                           kNone,
                           kNone,
                           kNone,
                           std::uint32_t{ops[at].c} | (ops[at].a & 31U) << 8 | cond << 16};
          select.s = ops[at].a & 31;
          last_it = static_cast<std::uint8_t>(it);
          sizes[length] = 4;
          bytes += 4;
          body[length++] = select;
          continue;
        }
        // Narrow instructions leave the flags alone in an IT block, but for comparisons.
        // The rest must do so anyway, or write no register.
        const bool compares = inner && inner->dst == kNone;
        ok = inner && cond != 15 && conditional(inner->kind) && valid(inner->dst) &&
             valid(inner->lhs) && valid(inner->rhs) &&
             (compares || inner->flags == Flags::Keep || !is_wide_kind(ops[at]));
        if (!ok) break;
        if (!compares) inner->flags = Flags::Keep;
        if (cond != 14) {
          inner->cond = static_cast<std::uint8_t>(cond);
          inner->acc = inner->dst;
        }
        if (m33) {
          // What it reads makes a difference only if it is not skipped.
          std::uint16_t waits = late;
          if (pending == Before::Load) waits |= m33::bit(loaded);
          ok = (waits & m33::reads(ops[at])) == 0;
          if (!ok) break;
          own = pending == Before::Other ? 1 : 0;
          cycles += own;
          pending = Before::Other;
          late = m33::late(ops[at]);
          state = is_wide_kind(ops[at])
                      ? std::uint8_t{0}
                      : static_cast<std::uint8_t>(kM33Alone | (compares ? kM33Flags : 0));
        } else {
          ++cycles;  // One each, run or skipped.
        }
        last_it = static_cast<std::uint8_t>(it);
        sizes[length] = is_wide_kind(ops[at]) ? 4 : 2;
        bytes += sizes[length];
        body[length++] = *inner;
      }
      if (!ok || block.count + 1 + length > kLimit) break;
      if (needs != 0) {
        block.m4_needs = needs;
        block.m4_from = m4_folds ? needs : std::uint8_t{0};
      }
      block.cycles = cycles;
      if (m33) {
        block.m33_state = state;
        block.m33_late = late;
      }
      if (!fp_steps.empty()) {
        block.fp = true;
        block.fp_state = fp_state;
        block.fp_steps.insert(block.fp_steps.end(), fp_steps.begin(), fp_steps.end());
        block.fp_written |= written;
        fp_used = used;
        fp_end = end;
      }
      for (unsigned i = 0; i < length; ++i) {
        ir[size++] = body[i];
        follow(body[i]);
      }
      block.last_cycles = static_cast<std::uint8_t>(own);
      block.last_words = 0;
      block.count += 1 + length;
      block.last_offset = block.bytes + bytes - sizes[length - 1];
      block.bytes += bytes;
      block.last = OpKind::It;  // As the instruction loop records it.
      block.last_it = last_it;
      before = Before::Other;
      block.last_accesses = false;
      continue;
    } else if (m33 && (block.m33_state & kM33Alone) != 0 && (nop || op.kind == OpKind::BCond)) {
      // It issues with the instruction before, if it does not branch: what that one leaves for
      // the next to wait for or to overlap stays.
      if (item) {
        ir[size++] = *item;
        // Taken, it can overlap a load or store, and is decoded early unless the instruction
        // before set the flags.
        block.taken_extra = static_cast<std::uint8_t>(1 - (before != Before::Other ? 1 : 0) +
                                                      ((block.m33_state & kM33Flags) != 0 ? 1 : 0));
      }
      block.m33_state &= static_cast<std::uint8_t>(~kM33Alone);
      paired = true;
    } else if (item || nop || barrier) {
      if (item) {
        ir[size++] = *item;
        follow(*item);
      }
      // It runs in the data phase of a store before it.
      if (m4 && before == Before::Store) --block.cycles;
      if (m4 && barrier && op.imm == kIsb) block.cycles += 2;
      if (m33) {
        // The Cortex-M33 waits a cycle for a late result of the instruction before. It runs
        // in the data phase of a store, and of a load whose result it does not read.
        if ((block.m33_late & m33::reads(op)) != 0) ++block.cycles;
        if (before == Before::Store ||
            (before == Before::Load && (m33::reads(op) & m33::bit(loaded)) == 0))
          --block.cycles;
        if (op.kind == OpKind::Mul || barrier) ++block.cycles;
      }
      ++block.cycles;
      before = Before::Other;
      block.last_accesses = false;
    } else if (literal) {
      // A load as the ones below are, of what is known now.
      ir[size++] = {Kind::Move, Flags::Keep, op.a, kNone, kNone, *literal};
      follow(ir[size - 1]);
      if ((m4 || m33) &&
          (before == Before::Store || (before == Before::Load && !m4::addresses_with(op, loaded))))
        --block.cycles;
      block.cycles += 2;
      before = Before::Load;
      loaded = op.a;
      block.last_accesses = true;
      block.last_loaded = op.a;
      block.literals = true;
    } else if (many) {
      if (block.words == Block::kAccesses) break;
      if (many->store) block.stores = true;
      const Value origin = values[many->base];
      if (origin.reg == kUnknown) break;
      auto& access = block.accesses[block.words];
      const unsigned words = many->words;
      access = {};
      access.word.base = origin.reg;
      access.word.offset = origin.add + many->offset;
      access.size = 4;
      access.count = static_cast<std::uint8_t>(words);
      access.loaded = kNone;
      access.store = many->store;
      access.at = static_cast<std::uint8_t>(block.bytes / 2);
      const std::uint8_t last = many->registers[words - 1];
      const bool returns = !many->store && last == 15;
      for (unsigned word = 0; word < words; ++word) {
        const std::uint8_t r = many->registers[word];
        const std::uint32_t slot = block.words | 4U << 8 | word << kWordShift;
        if (many->store) {
          ir[size++] = {Kind::Store, Flags::Keep, kNone, r, kNone, slot};
        } else if (r == 15) {
          ir[size++] = {Kind::LoadTarget, Flags::Keep, kNone, kNone, kNone, slot};
        } else {
          ir[size++] = {Kind::Load, Flags::Keep, r, kNone, kNone, slot};
          values[r].reg = kUnknown;
        }
      }
      if (many->change != 0) {
        ir[size++] = {Kind::Add, Flags::Keep, many->base, many->base, kNone, many->change};
        follow(ir[size - 1]);
      }
      if (returns) {
        ir[size++] = {Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
        block.indirect = true;
        block.taken_extra = m4 && !loads_pc ? 3 : 2;
      }
      if (m33) {
        // As single ones overlap. Nothing overlaps these on the other cores.
        if ((block.m33_late & m33::reads(op)) != 0) ++block.cycles;
        if (before == Before::Store || (before == Before::Load && !m4::addresses_with(op, loaded)))
          --block.cycles;
      }
      access.phase = static_cast<std::uint8_t>(block.cycles + 1);
      block.cycles += 1 + words;
      before = !m33 || returns ? Before::Other : many->store ? Before::Store : Before::Load;
      loaded = many->store ? kNone : last;
      block.last_accesses = before != Before::Other;
      block.last_loaded = static_cast<std::uint8_t>(loaded);
      ++block.words;
    } else {
      const auto s = single(op);
      if (!s || block.words == Block::kAccesses) break;
      // The address must come from the registers as they are at entry.
      const auto word = s->access.word;
      const Value origin = values[word.base];
      const Value scaled = word.index == kNone ? Value{kNone, 0} : values[word.index];
      if (origin.reg == kUnknown || scaled.reg == kUnknown) break;
      // A constant base needs an index to stand in for it, or a constant one.
      if (origin.reg == kNone && scaled.reg != kNone && word.shift != 0) break;
      auto& access = block.accesses[block.words];
      access = s->access;
      access.at = static_cast<std::uint8_t>(block.bytes / 2);
      access.word.base = origin.reg == kNone ? scaled.reg : origin.reg;
      access.word.index = origin.reg == kNone ? kNone : scaled.reg;
      access.word.offset = word.offset + origin.add + (scaled.add << word.shift);
      if (access.store) block.stores = true;
      const std::uint32_t slot =
          block.words | std::uint32_t{access.size} << 8 | (s->sign ? kSignedLoad : 0);
      const Operation adjust{Kind::Add, Flags::Keep, word.base, word.base, kNone, s->delta};
      if (access.store) {
        ir[size++] = {Kind::Store, Flags::Keep, kNone, access.loaded, kNone, slot};
        if (s->writeback) ir[size++] = adjust;
      } else {
        if (s->writeback) ir[size++] = adjust;
        ir[size++] = {Kind::Load, Flags::Keep, access.loaded, kNone, kNone, slot};
      }
      if (s->writeback) follow(adjust);
      if (!access.store) values[access.loaded].reg = kUnknown;
      // Its address phase is in the data phase of a load or store before it,
      // unless the address uses what that loaded.
      if (m33 && (block.m33_late & m33::reads(op)) != 0) ++block.cycles;
      if ((m4 || m33) &&
          (before == Before::Store || (before == Before::Load && !m4::addresses_with(op, loaded))))
        --block.cycles;
      access.phase = static_cast<std::uint8_t>(++block.cycles);
      ++block.cycles;
      before = access.store ? Before::Store : Before::Load;
      loaded = access.loaded;
      block.last_accesses = true;
      block.last_loaded = access.store ? kNone : access.loaded;
      ++block.words;
    }
    if (m33 && values[13].add != stack) {
      // The Cortex-M33 checks each change against the stack limit.
      stack = values[13].add;
      const auto change = static_cast<std::int32_t>(stack);
      block.sp_lowest = block.moves_sp ? std::min(block.sp_lowest, change) : change;
      block.moves_sp = true;
    }
    ++block.count;
    block.earlier_cycles = block.last_cycles;
    block.last_cycles = static_cast<std::uint8_t>(block.cycles - start);
    // The interpreter counts one before its words, for the branch or IT that follows.
    block.last_words = many && !loads_pc ? static_cast<std::uint8_t>(block.last_cycles - 1)
                       : op.kind == OpKind::VLdr || op.kind == OpKind::VStr ? op.c
                       : op.kind == OpKind::VLdm || op.kind == OpKind::VStm
                           ? static_cast<std::uint8_t>(op.imm)
                           : 0;
    block.last_cycles = static_cast<std::uint8_t>(block.last_cycles - block.last_words);
    block.last_offset = block.bytes;
    block.bytes += is_wide_kind(op) ? 4U : 2U;
    block.last = op.kind;
    block.restartable = op.kind == OpKind::Pop || op.kind == OpKind::Ldm || op.kind == OpKind::LdmW;
    block.last_it = 0;
    if (m33 && !paired) {
      // As Cpu::m33_after, for one that does not branch.
      if (op.kind == OpKind::B) {
        // Decoded early after a 16-bit instruction issued alone.
        block.taken_extra = (block.m33_state & kM33Alone) != 0 ? 0 : 1;
      }
      const bool flags = (traits & (m33::kFlags | m33::kCompare)) != 0;
      block.m33_state = (traits & m33::kWide) != 0 || (block.m33_state & kM33OddTarget) != 0
                            ? std::uint8_t{0}
                            : static_cast<std::uint8_t>(kM33Alone | (flags ? kM33Flags : 0));
      block.m33_late = op.kind == OpKind::Mul ? std::uint16_t{0} : m33::late(op);
    }
    if (block.indirect) break;
    if (op.kind == OpKind::Bl) {
      // From the instruction after it. Armv6-M takes a cycle more over it than over B.
      block.displacement = op.imm;
      if (core_ == Core::M0Plus) block.taken_extra = 2;
      break;
    }
    if (op.kind == OpKind::BW || op.kind == OpKind::BCondW) {
      block.displacement = op.imm;
      break;
    }
    if (op.kind == OpKind::BCond || op.kind == OpKind::B || op.kind == OpKind::Cbz) {
      block.displacement = 2 + op.imm;
      // CBZ and CBNZ are not decoded early, so they refill: 3 cycles taken.
      if (op.kind == OpKind::Cbz) block.taken_extra = m33 ? 1 : 2;
      break;
    }
  }
  if (block.count == 0 || size == 0) return nullptr;
  if (core_ == Core::M4 && block.count == 1 && fetches_early(block.last)) {
    // The instruction before a branch says whether its target was fetched early.
    block.m4_needs = kM4Short;
    block.m4_from = exact == kM4Short ? kM4Short : std::uint8_t{0};
    block.earlier_cycles = block.m4_from != 0 ? 1 : 2;
  }
  // At an odd halfword that a branch led to, the first does not issue alone.
  if (core_ == Core::M33 && block.count == 1 && block.m33_entry == M33Entry::Any &&
      block.m33_state != 0)
    block.m33_entry = M33Entry::EvenTarget;
  for (unsigned i = 0; i < block.words; ++i) {
    auto& access = block.accesses[i];
    (access.store ? block.stores : block.loads) = true;
    // Only a block's last instruction may change the code being run.
    access.guarded = access.store && !(block.last_accesses && block.last_loaded == kNone &&
                                       access.at * 2U == block.last_offset);
  }
#ifdef FLUFFY_DBT_PROFILE
  block.natural = block.indirect || block.last == OpKind::BCond || block.last == OpKind::B ||
                  block.last == OpKind::Cbz || block.last == OpKind::BCondW ||
                  block.last == OpKind::BW;
  if (!block.natural && block.count < kLimit && index + block.bytes / 2 < ops.size())
    block.stop = ops[index + block.bytes / 2].kind;
#endif
  blocks_.push_back(std::make_unique<Block>(block));
  auto& result = *blocks_.back();
  if (!emit(std::span(ir).first(size), result, memory_)) {
    blocks_.pop_back();
    if (!memory_.sealed()) {
      // The host would not make the code executable. Where it never does, no block has been
      // made and the interpreter runs everything; blocks made before could not run again.
      if (!blocks_.empty()) std::abort();
      memory_.clear();
    }
    return nullptr;
  }
  // What goes on through Dispatch does not know how it enters.
  if (origin_.dispatch != nullptr && block.m4_needs == 0) enter(result, origin_, memory_);
  floats_ = floats_ || block.fp;
  --budget_;
  entry = static_cast<std::uint8_t>(kFirstBlock + blocks_.size() - 1);
  return &result;
}

std::uint8_t FpState::last() const {
  return std::max({free, status, *std::max_element(ready.begin(), ready.end())});
}

FpState FpState::after(int cycles) const {
  const auto left = [&](std::uint8_t at) {
    return static_cast<std::uint8_t>(std::max(at - cycles, 0));
  };
  FpState result{left(free), left(status), {}};
  std::transform(ready.begin(), ready.end(), result.ready.begin(), left);
  return result;
}

bool FpStep::settled(unsigned cycles, const FpState& state) const {
  if (state.free > cycles || state.status > cycles) return false;
  // What it writes is ready if FPSCR is.
  for (std::uint32_t left = reads; left != 0; left &= left - 1)
    if (state.ready[static_cast<unsigned>(std::countr_zero(left))] > cycles) return false;
  return true;
}

unsigned FpStep::run(unsigned cycles, FpState& state) const {
  // The FPU starts it a cycle before the core's cycle for it ends, or when it is free and what
  // it reads is ready, if that is later. The accumulator of a product may be a cycle later
  // still, and VSTM reads each register as it stores it.
  const unsigned start = std::max(cycles, unsigned{state.free});
  unsigned data = reads_status ? state.status : 0;
  for (std::uint32_t left = reads; left != 0; left &= left - 1) {
    const auto s = static_cast<unsigned>(std::countr_zero(left));
    const unsigned ahead = stored != kNone ? (m33 ? 0 : 1) + s - stored : late >> s & 1;
    const unsigned ready = state.ready[s];
    data = std::max(data, ready - std::min(ready, ahead));
  }
  const unsigned issue = std::max(start, data);
  const unsigned handed = early && data > start ? data - 1 : issue;
  const auto at = [&](unsigned more) { return static_cast<std::uint8_t>(issue + more); };
  if (busy != 0) state.free = at(busy);
  if (status != 0) state.status = at(status);
  // What it loads is ready when it ends.
  for (std::uint32_t left = writes; left != 0; left &= left - 1)
    state.ready[static_cast<unsigned>(std::countr_zero(left))] =
        words != 0 ? std::uint8_t{0} : at(latency);
  return handed + 1 + words - (overlaps && handed == cycles ? 1 : 0);
}

namespace {
// The cycles that the block takes more with the FPU `waiting` at entry. None if that changes
// how long either of its last two instructions takes, which what follows can depend on, or
// how it leaves the FPU.
std::optional<unsigned> fp_waits(const Block& block, FpState waiting) {
  FpState ready;
  unsigned cycles = 0, usual = 0;
  for (const FpStep& step : block.fp_steps) {
    cycles = static_cast<unsigned>(static_cast<int>(cycles) + step.gap);
    usual = static_cast<unsigned>(static_cast<int>(usual) + step.gap);
    const unsigned more = cycles - usual;
    if (step.conditional && !step.settled(cycles, waiting)) return {};
    cycles = step.run(cycles, waiting);
    usual = step.run(usual, ready);
    if (cycles - usual != more && step.place + 2U >= block.count) return {};
  }
  const unsigned more = cycles - usual;
  if (waiting.after(static_cast<int>(block.cycles + more)) !=
      block.fp_state.after(static_cast<int>(block.cycles)))
    return {};
  return more;
}
}  // namespace

// The cycles between the two blocks follow m4_before for the second one's
// first instruction, given what the first block leaves pending.
void Page::connect(const Ops& ops, Block& block, bool taken, const Block& to) {
  const unsigned exit = std::exchange(block.exits[taken], std::uint16_t{0});
  const Op& first = ops[to.index];
  int delta = 0;
  // The second block starts with a load or store whose address phase is in the data phase of
  // the one that ends the first, unless the address uses what that loaded.
  const auto pipelined = [&] {
    return block.last_loaded == kNone || !m4::addresses_with(first, block.last_loaded);
  };
  bool overlaps = false;
  if (core_ == Core::M0Plus) {
    // Nothing carries over from one instruction to the next.
  } else if (core_ == Core::M33) {
    // As Cpu::m33_before for the second block's first instruction.
    const bool odd = (to.index & 1) != 0;
    const std::uint8_t fresh = odd ? kM33OddTarget : std::uint8_t{0};
    const std::uint8_t state = taken ? fresh : m33_entry_state(block.m33_state);
    if ((to.m33_entry == M33Entry::EvenTarget && state == kM33OddTarget) ||
        (to.m33_entry == M33Entry::NotAlone && state != fresh) ||
        (to.m33_entry == M33Entry::Exactly && state != to.m33_from) ||
        (to.m33_joins && (block.last_accesses || block.m33_late != 0)))
      return;
    if (taken) {
      if (odd && is_wide_kind(first)) delta = 1;
    } else if (block.last_accesses) {
      const auto kind = m4::kind_of(first);
      if ((block.m33_late & m33::reads(first)) != 0) return;
      if (kind == m4::Kind::Single || kind == m4::Kind::Memory) {
        overlaps = pipelined();
      } else if (block.last_loaded == kNone || kind == m4::Kind::Nop ||
                 (m33::reads(first) & m33::bit(block.last_loaded)) == 0)
        delta = -1;
    } else if ((block.m33_late & m33::reads(first)) != 0) {
      delta = 1;
    }
  } else if (taken) {
    // A wide instruction at a target that is not word aligned waits for its
    // second half, if the target was not fetched early.
    if ((to.index & 1) != 0 && is_wide_kind(first)) {
      if (block.last == OpKind::Cbz) {
        delta = 1;  // Never fetched early.
      } else {
        // That depends on how a two-instruction block was entered.
        if (block.count == 2) return;
        if (block.earlier_cycles <= 1) delta = 1;
      }
    }
  } else if (block.last_accesses) {
    switch (m4::kind_of(first)) {
      case m4::Kind::Single:
        overlaps = pipelined();
        break;
      case m4::Kind::Memory:
        break;
      case m4::Kind::Nop:
        delta = -1;
        break;
      case m4::Kind::Other:
        if (block.last_loaded == kNone) delta = -1;
        break;
    }
  }
  if (overlaps) {
    // Not if the FPU makes it wait, seen from the cycle that it starts in.
    if (!to.fp_steps.empty() && to.fp_steps.front().place == 0) {
      FpState waiting = block.fp_state.after(static_cast<int>(block.cycles) - 1), ready;
      if (to.fp_steps.front().run(0, waiting) != to.fp_steps.front().run(0, ready)) return;
    }
    delta = -1;
  }
  // Every link must use up some of the budget.
  if (static_cast<int>(block.cycles) + (taken ? block.taken_extra : 0) + delta < 1) return;
  const bool near = block.address / DirectWindow::kPageSize == to.address / DirectWindow::kPageSize;
  if (to.m4_needs != 0) {
    // Nor if this block has one instruction, whose cycles depend on how it was entered itself.
    if (!near || block.count == 1) return;
    const bool several = block.last_words != 0;
    const unsigned before = block.last_cycles + (taken && !several ? block.taken_extra : 0U);
    const bool folds = !taken && !several && before == 1 && delta == 0 &&
                       m4::kFoldsIt[static_cast<unsigned>(block.last)];
    const unsigned state =
        (before <= 1 ? kM4Short : 0U) | (folds ? kM4Folds : 0U) | (delta == 0 ? kM4Apart : 0U);
    if ((state & to.m4_needs) != to.m4_from) return;
  }
  // A block is timed for an FPU that has finished what came before it. If it has not, the
  // link adds what the block waits for that.
  const FpState waiting = block.fp_state.after(static_cast<int>(block.cycles) +
                                               (taken ? block.taken_extra : 0) + delta);
  if (waiting.last() != 0) {
    if (!near) return;  // The other page may come to hold anything.
    const std::optional<unsigned> waits = fp_waits(to, waiting);
    if (!waits) return;
    delta += static_cast<int>(*waits);
  }
  if (!near) {
    // The other page may come to hold other code, so on the Cortex-M4 only where what is
    // there makes no difference to the cycles between.
    const bool fixed =
        core_ == Core::M0Plus || (taken ? (to.index & 1) == 0 : !block.last_accesses);
    if (origin_.dispatch != nullptr && fixed)
      link_far(block, exit, taken, to.address | 1, delta, memory_);
    return;
  }
  dbt::link(block, exit, taken, to, delta, memory_);
}
}  // namespace fluffy::dbt
