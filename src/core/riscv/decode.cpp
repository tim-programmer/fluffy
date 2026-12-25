// SPDX-License-Identifier: Apache-2.0
#include "core/riscv/decode.hpp"

#include "core/riscv/config.hpp"

namespace fluffy::riscv {
namespace {

constexpr std::uint32_t sext(std::uint32_t value, unsigned bits) {
  const std::uint32_t sign = 1U << (bits - 1);
  return (value ^ sign) - sign;
}

constexpr std::uint32_t r_type(std::uint32_t funct7, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3, unsigned rd, std::uint32_t opcode) {
  return funct7 << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 | rd << 7 | opcode;
}
constexpr std::uint32_t i_type(std::uint32_t imm, unsigned rs1, std::uint32_t funct3, unsigned rd,
                               std::uint32_t opcode) {
  return (imm & 0xFFF) << 20 | rs1 << 15 | funct3 << 12 | rd << 7 | opcode;
}
constexpr std::uint32_t s_type(std::uint32_t imm, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3) {
  return (imm >> 5 & 0x7F) << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 | (imm & 0x1F) << 7 | 0x23;
}
constexpr std::uint32_t b_type(std::uint32_t imm, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3) {
  return (imm >> 12 & 1) << 31 | (imm >> 5 & 0x3F) << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 |
         (imm >> 1 & 0xF) << 8 | (imm >> 11 & 1) << 7 | 0x63;
}
constexpr std::uint32_t j_type(std::uint32_t imm, unsigned rd) {
  return (imm >> 20 & 1) << 31 | (imm >> 1 & 0x3FF) << 21 | (imm >> 11 & 1) << 20 |
         (imm >> 12 & 0xFF) << 12 | rd << 7 | 0x6F;
}

}  // namespace

std::uint32_t expand(std::uint32_t c) {
  const unsigned rd = c >> 7 & 31;
  const unsigned rs2 = c >> 2 & 31;
  const unsigned rd_short = 8 + (c >> 2 & 7);   // rd' and rs2'
  const unsigned rs1_short = 8 + (c >> 7 & 7);  // rs1' and rd'
  const std::uint32_t imm6 = sext((c >> 7 & 0x20) | (c >> 2 & 0x1F), 6);
  const unsigned shamt = (c >> 7 & 0x20) | (c >> 2 & 0x1F);
  const std::uint32_t funct3 = c >> 13 & 7;
  switch (c & 3) {
    case 0:
      switch (funct3) {
        case 0: {  // C.ADDI4SPN
          const std::uint32_t imm =
              (c >> 7 & 0x30) | (c >> 1 & 0x3C0) | (c >> 4 & 0x4) | (c >> 2 & 0x8);
          return imm == 0 ? 0 : i_type(imm, 2, 0, rd_short, 0x13);
        }
        case 2:    // C.LW
        case 6: {  // C.SW
          const std::uint32_t imm = (c >> 7 & 0x38) | (c >> 4 & 0x4) | (c << 1 & 0x40);
          return funct3 == 2 ? i_type(imm, rs1_short, 2, rd_short, 0x03)
                             : s_type(imm, rd_short, rs1_short, 2);
        }
        default:
          return 0;
      }
    case 1:
      switch (funct3) {
        case 0:  // C.ADDI and C.NOP
          return i_type(imm6, rd, 0, rd, 0x13);
        case 1:    // C.JAL
        case 5: {  // C.J
          const std::uint32_t imm =
              sext((c >> 1 & 0x800) | (c >> 7 & 0x10) | (c >> 1 & 0x300) | (c << 2 & 0x400) |
                       (c >> 1 & 0x40) | (c << 1 & 0x80) | (c >> 2 & 0xE) | (c << 3 & 0x20),
                   12);
          return j_type(imm, funct3 == 1 ? 1 : 0);
        }
        case 2:  // C.LI
          return i_type(imm6, 0, 0, rd, 0x13);
        case 3:
          if (rd == 2) {  // C.ADDI16SP
            const std::uint32_t imm = sext((c >> 3 & 0x200) | (c >> 2 & 0x10) | (c << 1 & 0x40) |
                                               (c << 4 & 0x180) | (c << 3 & 0x20),
                                           10);
            return imm == 0 ? 0 : i_type(imm, 2, 0, 2, 0x13);
          } else {  // C.LUI
            const std::uint32_t imm = imm6 << 12;
            return imm == 0 ? 0 : (imm & 0xFFFFF000) | rd << 7 | 0x37;
          }
        case 4:
          switch (c >> 10 & 3) {
            case 0:  // C.SRLI: shamt[5] is reserved on RV32.
              return shamt >= 32 ? 0 : i_type(shamt, rs1_short, 5, rs1_short, 0x13);
            case 1:  // C.SRAI
              return shamt >= 32 ? 0 : i_type(0x400 | shamt, rs1_short, 5, rs1_short, 0x13);
            case 2:  // C.ANDI
              return i_type(imm6, rs1_short, 7, rs1_short, 0x13);
            default: {
              if (c & 0x1000) return 0;                                 // RV64's C.SUBW and C.ADDW.
              static constexpr std::uint32_t kFunct3[] = {0, 4, 6, 7};  // SUB XOR OR AND
              const unsigned op = c >> 5 & 3;
              return r_type(op == 0 ? 0x20 : 0, rd_short, rs1_short, kFunct3[op], rs1_short, 0x33);
            }
          }
        default: {  // C.BEQZ and C.BNEZ
          const std::uint32_t imm = sext((c >> 4 & 0x100) | (c >> 7 & 0x18) | (c << 1 & 0xC0) |
                                             (c >> 2 & 0x6) | (c << 3 & 0x20),
                                         9);
          return b_type(imm, 0, rs1_short, funct3 == 6 ? 0 : 1);
        }
      }
    case 2:
      switch (funct3) {
        case 0:  // C.SLLI
          return shamt >= 32 ? 0 : i_type(shamt, rd, 1, rd, 0x13);
        case 2: {  // C.LWSP
          const std::uint32_t imm = (c >> 7 & 0x20) | (c >> 2 & 0x1C) | (c << 4 & 0xC0);
          return rd == 0 ? 0 : i_type(imm, 2, 2, rd, 0x03);
        }
        case 4:
          if ((c & 0x1000) == 0) {
            if (rs2 == 0) return rd == 0 ? 0 : i_type(0, rd, 0, 0, 0x67);  // C.JR
            return r_type(0, rs2, 0, 0, rd, 0x33);                         // C.MV
          }
          if (rs2 == 0)
            return rd == 0 ? 0x0010'0073 : i_type(0, rd, 0, 1, 0x67);  // C.EBREAK, C.JALR
          return r_type(0, rs2, rd, 0, rd, 0x33);                      // C.ADD
        case 6: {                                                      // C.SWSP
          const std::uint32_t imm = (c >> 7 & 0x3C) | (c >> 1 & 0xC0);
          return s_type(imm, rs2, 2, 2);
        }
        default:
          return 0;
      }
    default:
      return 0;
  }
}

Op decode(std::uint32_t bits, std::uint32_t extensions) {
  const bool compressed = (extensions & kC) != 0;
  const bool narrow = compressed && (bits & 3) != 3;
  const std::uint32_t insn = narrow ? expand(bits & 0xFFFF) : bits;
  const std::uint32_t funct3 = insn >> 12 & 7;
  const std::uint32_t funct7 = insn >> 25;
  Op op{.kind = OpKind::Slow,
        .rd = static_cast<std::uint8_t>(insn >> 7 & 31),
        .rs1 = static_cast<std::uint8_t>(insn >> 15 & 31),
        .rs2 = static_cast<std::uint8_t>(insn >> 20 & 31),
        .imm = sext(insn >> 20, 12),
        .length = static_cast<std::uint8_t>(narrow ? 2 : 4),
        .fetches = static_cast<std::uint8_t>(compressed && !narrow ? 2 : 1)};
  switch (insn & 0x7F) {
    case 0x37:
      op.kind = OpKind::Lui;
      op.imm = insn & 0xFFFFF000;
      break;
    case 0x17:
      op.kind = OpKind::Auipc;
      op.imm = insn & 0xFFFFF000;
      break;
    case 0x6F:
      op.kind = OpKind::Jal;
      op.imm = sext((insn >> 31) << 20 | (insn >> 12 & 0xFF) << 12 | (insn >> 20 & 1) << 11 |
                        (insn >> 21 & 0x3FF) << 1,
                    21);
      break;
    case 0x67:
      if (funct3 == 0) op.kind = OpKind::Jalr;
      break;
    case 0x63: {
      static constexpr OpKind kKinds[] = {OpKind::Beq, OpKind::Bne, OpKind::Slow, OpKind::Slow,
                                          OpKind::Blt, OpKind::Bge, OpKind::Bltu, OpKind::Bgeu};
      op.kind = kKinds[funct3];
      op.imm = sext((insn >> 31) << 12 | (insn >> 7 & 1) << 11 | (insn >> 25 & 0x3F) << 5 |
                        (insn >> 8 & 0xF) << 1,
                    13);
      break;
    }
    case 0x03: {
      static constexpr OpKind kKinds[] = {OpKind::Lb,  OpKind::Lh,  OpKind::Lw,   OpKind::Slow,
                                          OpKind::Lbu, OpKind::Lhu, OpKind::Slow, OpKind::Slow};
      op.kind = kKinds[funct3];
      break;
    }
    case 0x23: {
      static constexpr OpKind kKinds[] = {OpKind::Sb, OpKind::Sh, OpKind::Sw};
      if (funct3 < 3) op.kind = kKinds[funct3];
      op.imm = sext(funct7 << 5 | op.rd, 12);
      break;
    }
    case 0x13:
      switch (funct3) {
        case 1:
        case 5:
          op.imm = op.rs2;
          if (funct7 == 0) op.kind = funct3 == 1 ? OpKind::Slli : OpKind::Srli;
          if (funct7 == 0x20 && funct3 == 5) op.kind = OpKind::Srai;
          break;
        default: {
          static constexpr OpKind kKinds[] = {OpKind::Addi,  OpKind::Slow, OpKind::Slti,
                                              OpKind::Sltiu, OpKind::Xori, OpKind::Slow,
                                              OpKind::Ori,   OpKind::Andi};
          op.kind = kKinds[funct3];
        }
      }
      break;
    case 0x33:
      if (funct7 == 0) {
        static constexpr OpKind kKinds[] = {OpKind::Add, OpKind::Sll, OpKind::Slt, OpKind::Sltu,
                                            OpKind::Xor, OpKind::Srl, OpKind::Or,  OpKind::And};
        op.kind = kKinds[funct3];
      } else if (funct7 == 0x20) {
        if (funct3 == 0) op.kind = OpKind::Sub;
        if (funct3 == 5) op.kind = OpKind::Sra;
      } else if (funct7 == 1 && (extensions & kM) != 0) {
        static constexpr OpKind kKinds[] = {OpKind::Mul,   OpKind::Mulh, OpKind::Mulhsu,
                                            OpKind::Mulhu, OpKind::Div,  OpKind::Divu,
                                            OpKind::Rem,   OpKind::Remu};
        op.kind = kKinds[funct3];
      }
      break;
    case 0x0F:
      if (funct3 < 2) op.kind = OpKind::Fence;
      break;
    case 0x73:
      if ((funct3 & 2) != 0 && op.rs1 == 0) {
        op.kind = OpKind::ReadCsr;
        op.imm = insn >> 20;
      }
      break;
    default:
      break;
  }
  switch (insn & 0x7F) {
    case 0x03:
      op.address = op.rs1;
      break;
    case 0x23:
    case 0x2F:
      op.address = op.rs1;
      op.data2 = op.rs2;
      break;
    case 0x33:
    case 0x63:
      op.data2 = op.rs2;
      [[fallthrough]];
    case 0x13:
    case 0x67:
      op.data1 = op.rs1;
      break;
    case 0x73:
      if (funct3 < 4) op.data1 = op.rs1;
      break;
    default:
      break;
  }
  return op;
}

}  // namespace fluffy::riscv
