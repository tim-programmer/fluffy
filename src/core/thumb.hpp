// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace fluffy {

enum class OpKind : std::uint8_t {
  NotDecoded,  // Marks an empty slot in the decode cache.
  Undefined,
  // Shift, add, subtract, move and compare.
  LslImm,
  LsrImm,
  AsrImm,
  AddReg,
  SubReg,
  AddImm,
  SubImm,
  MovImm,
  CmpImm,
  // Data processing.
  And,
  Eor,
  LslReg,
  LsrReg,
  AsrReg,
  Adc,
  Sbc,
  RorReg,
  Tst,
  Rsb,
  CmpReg,
  Cmn,
  Orr,
  Mul,
  Bic,
  Mvn,
  // High registers and branches.
  AddHigh,
  AddToPc,
  MovHigh,
  MovToPc,
  Bx,
  Blx,
  B,
  BCond,
  Bl,
  // Load and store.
  LdrLiteral,
  StoreReg,
  LoadReg,
  LoadSignedReg,
  StoreImm,
  LoadImm,
  Push,
  Pop,
  PopPc,
  Stm,
  Ldm,
  // Addresses and stack.
  Adr,
  AddSpImm,
  AdjustSp,
  // Extend and reverse.
  Sxth,
  Sxtb,
  Uxth,
  Uxtb,
  Rev,
  Rev16,
  Revsh,
  // System.
  Cps,
  Bkpt,
  Svc,
  Nop,
  Wfe,
  Wfi,
  Sev,
  Mrs,
  Msr,
  Barrier,
  // Never decoded, and kept last so that one comparison finds both.
  Breakpoint,  // Set by a debugger.
  Hooked,      // An instruction with a code hook, which runs first.
};

// A decoded instruction. The meaning of a, b, c and imm depends on the kind:
//   a  destination or transferred register, or condition, or access size in `c`
//   b  first operand or base register
//   c  second operand register, or access size for loads and stores
//   imm  immediate, sign-extended offset, register list, or index register
struct Op {
  OpKind kind = OpKind::NotDecoded;
  std::uint8_t a = 0;
  std::uint8_t b = 0;
  std::uint8_t c = 0;
  std::uint32_t imm = 0;
};

// True if this halfword is the first half of a 32-bit instruction.
constexpr bool is_wide(std::uint32_t first) { return (first & 0xF800) >= 0xE800; }

// Decodes an Armv6-M instruction. `second` is used only for 32-bit instructions.
[[nodiscard]] Op decode_v6m(std::uint32_t first, std::uint32_t second);

}  // namespace fluffy
