// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace fluffy::riscv {

// What a decoded instruction does. The immediate is final: shifted, sign-extended and, for
// branches and JAL, relative to the instruction.
enum class OpKind : std::uint8_t {
  NotDecoded,
  Slow,  // Left to Hart::execute: SYSTEM, atomics, and whatever may be illegal.
  Lui,
  Auipc,
  Jal,
  Jalr,
  Beq,
  Bne,
  Blt,
  Bge,
  Bltu,
  Bgeu,
  Lb,
  Lh,
  Lw,
  Lbu,
  Lhu,
  Sb,
  Sh,
  Sw,
  Addi,
  Slti,
  Sltiu,
  Xori,
  Ori,
  Andi,
  Slli,
  Srli,
  Srai,
  Add,
  Sub,
  Sll,
  Slt,
  Sltu,
  Xor,
  Srl,
  Sra,
  Or,
  And,
  Mul,
  Mulh,
  Mulhsu,
  Mulhu,
  Div,
  Divu,
  Rem,
  Remu,
  Fence,
  ReadCsr,  // One that writes nothing. The immediate is the CSR's number, which may not exist.
};

struct Op {
  OpKind kind = OpKind::NotDecoded;
  std::uint8_t rd = 0;
  std::uint8_t rs1 = 0;
  std::uint8_t rs2 = 0;
  std::uint32_t imm = 0;
  std::uint8_t length = 0;   // In bytes: 2 or 4.
  std::uint8_t fetches = 0;  // Accesses to fetch it.
  std::uint8_t extra = 0;    // Cycles that it adds in a pipeline, whatever comes before it.
  // The registers that it reads, or 0: as an address of memory, and otherwise.
  std::uint8_t address = 0;
  std::uint8_t data1 = 0;
  std::uint8_t data2 = 0;
};

// The 32-bit instruction that a compressed one stands for, or 0 for one that is reserved or
// needs an extension no hart has (no F or D, and none of Zcb and friends).
[[nodiscard]] std::uint32_t expand(std::uint32_t compressed);

// Whether it writes x`reg`, which is not 0. Branches and stores have no rd: its bits are of others.
constexpr bool writes(const Op& op, unsigned reg) {
  return op.rd == reg && !(op.kind >= OpKind::Beq && op.kind <= OpKind::Bgeu) &&
         !(op.kind >= OpKind::Sb && op.kind <= OpKind::Sw);
}

// Decodes an instruction for a hart with these extensions. `bits` has the 16 or 32 bits
// fetched. Whatever the result is not sure to run without a trap, or needs more than registers
// and memory, is Slow. Loads, stores and jumps can still find their address misaligned.
[[nodiscard]] Op decode(std::uint32_t bits, std::uint32_t extensions);

}  // namespace fluffy::riscv
