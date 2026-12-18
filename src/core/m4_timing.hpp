// SPDX-License-Identifier: Apache-2.0
//
// How instructions overlap on the Cortex-M4, for its timing.
#pragma once

#include <array>

#include "core/thumb.hpp"

namespace fluffy::m4 {

// What an instruction is, for overlapping the one before it.
enum class Kind : std::uint8_t {
  Other,
  Single,  // A load or store of one word or less, which can start in the last one's data phase.
  Memory,  // Another load or store.
  Nop,     // Can run in a load's data phase too.
};

constexpr Kind kind_of(const Op& op) {
  switch (op.kind) {
    case OpKind::LdrLiteral:
    case OpKind::StoreReg:
    case OpKind::StoreImm:
    case OpKind::StoreW:
    case OpKind::StoreRegW:
    case OpKind::Ldrex:
    case OpKind::Strex:
    case OpKind::Lda:
    case OpKind::Stl:
      return Kind::Single;
    case OpKind::LoadReg:
    case OpKind::LoadSignedReg:
    case OpKind::LoadImm:
    case OpKind::LoadW:
    case OpKind::LoadRegW:
      return op.a != 15 ? Kind::Single : Kind::Memory;
    case OpKind::VLdr:
    case OpKind::VStr:
      return op.c == 1 ? Kind::Single : Kind::Memory;
    case OpKind::Nop:
    case OpKind::Hint:
      return Kind::Nop;
    default:
      if ((op.kind >= OpKind::LdrLiteral && op.kind <= OpKind::Ldm) ||
          (op.kind >= OpKind::Tbb && op.kind <= OpKind::StmW) ||
          (op.kind >= OpKind::VLdr && op.kind <= OpKind::VStm)) {
        return Kind::Memory;
      }
      return Kind::Other;
  }
}

// Whether a single load or store uses register `reg` for its address.
constexpr bool addresses_with(const Op& op, unsigned reg) {
  switch (op.kind) {
    case OpKind::StoreReg:
    case OpKind::LoadReg:
    case OpKind::LoadSignedReg:
      return op.b == reg || op.imm == reg;
    case OpKind::LoadRegW:
    case OpKind::StoreRegW:
      return op.b == reg || (op.imm & 0xF) == reg;
    case OpKind::LdrLiteral:
      return false;
    default:
      return op.b == reg;
  }
}

// The 16-bit instructions that an IT after them folds into: all but MULS, IT itself and
// the 32-bit kinds among the 16-bit ones.
inline constexpr auto kFoldsIt = [] {
  std::array<bool, 256> folds{};
  for (unsigned kind = 0; kind <= static_cast<unsigned>(OpKind::CpsV7); ++kind) {
    const Op op{.kind = static_cast<OpKind>(kind)};
    folds[kind] = !is_wide_kind(op) && op.kind != OpKind::Mul && op.kind != OpKind::It;
  }
  return folds;
}();

}  // namespace fluffy::m4
