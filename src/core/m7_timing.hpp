// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstdint>

#include "core/m33_timing.hpp"
#include "core/thumb.hpp"

namespace fluffy::m7 {

// The execution units covered by the H723 ITCM probes. Latency is the
// distance to the next consumer. Independent operations can issue sooner.
enum class Unit : std::uint8_t {
  Other,
  Load,
  Store,
  Branch,
  Alu,
  NoWrite,
  Shift,
  Extract,
  Multiply
};

constexpr Unit unit(const Op& op) {
  using K = OpKind;
  switch (op.kind) {
    case K::B:
    case K::BCond:
      return Unit::Branch;
    case K::LoadImm:
    case K::LoadReg:
    case K::LoadW:
    case K::LoadRegW:
    case K::LoadSignedReg:
      return Unit::Load;
    case K::StoreImm:
    case K::StoreReg:
    case K::StoreW:
    case K::StoreRegW:
      return Unit::Store;
    case K::Nop:
      return op.imm == 0 ? Unit::NoWrite : Unit::Other;
    case K::Mul:
    case K::MulW:
    case K::Mla:
    case K::Mls:
    case K::DspMul:
      return Unit::Multiply;
    case K::Sbfx:
    case K::Ubfx:
      return Unit::Extract;
    case K::CmpImm:
    case K::CmpReg:
    case K::Cmn:
    case K::CmpImmW:
    case K::Tst:
      return Unit::NoWrite;
    case K::AndShift:
    case K::EorShift:
    case K::OrrShift:
    case K::BicShift:
    case K::AddShift:
    case K::SubShift:
      return (op.imm >> 8) == 0 ? Unit::Alu : Unit::Shift;
    case K::AddReg:
    case K::SubReg:
    case K::AddImm:
    case K::SubImm:
    case K::MovImm:
    case K::MovHigh:
    case K::And:
    case K::Eor:
    case K::Orr:
    case K::Bic:
    case K::Mvn:
    case K::AndImm:
    case K::EorImm:
    case K::AddImmW:
    case K::SubImmW:
    case K::AddWide:
    case K::SubWide:
    case K::MovImmW:
      return Unit::Alu;
    default:
      return Unit::Other;
  }
}

// Decode the two source dependencies once. Index 16 is always ready.
// Accumulators and store data arrive later than the address operands.
struct Issue {
  Unit unit;
  std::uint8_t first, second;
  std::uint8_t latency;

  [[nodiscard]] bool uses(unsigned reg) const { return first == reg || second == reg; }
};

constexpr Issue describe(const Op& op, bool itcm) {
  using K = OpKind;
  Unit u = unit(op);
  // Keep the AXI model limited to the operations in its timing sweeps.
  if (!itcm) {
    const bool wide = (op.kind == K::AddImmW || op.kind == K::SubImmW || op.kind == K::AddWide ||
                       op.kind == K::SubWide) &&
                      op.a < 13 && op.b < 13;
    if (!wide && op.kind != K::AddImm && op.kind != K::SubImm && op.kind != K::MovImm &&
        op.kind != K::Nop && op.kind != K::Mul && op.kind != K::LoadImm && op.kind != K::LoadReg)
      u = Unit::Other;
  }
  if (u >= Unit::Alu && u != Unit::NoWrite && op.a >= 13) u = Unit::Other;
  const auto mask = u == Unit::Other ? std::uint16_t{0} : m33::reads(op);
  const auto first = static_cast<std::uint8_t>(std::countr_zero(mask));
  const auto rest = static_cast<std::uint16_t>(mask & (mask - 1));
  const bool late = u == Unit::Multiply || u == Unit::Extract;
  return {u, first, static_cast<std::uint8_t>(std::countr_zero(rest)),
          static_cast<std::uint8_t>(late ? 2 : 1)};
}

}  // namespace fluffy::m7
