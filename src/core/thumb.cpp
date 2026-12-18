// SPDX-License-Identifier: Apache-2.0
//
// Encodings follow the Armv6-M Architecture Reference Manual (DDI 0419), chapters A5
// and A6. Encodings it calls unpredictable are decoded as undefined where they have no
// sensible meaning, such as an empty register list.
#include "core/thumb.hpp"

#include <array>

namespace fluffy {
namespace {

constexpr std::uint32_t bits(std::uint32_t value, unsigned high, unsigned low) {
  return (value >> low) & ((1U << (high - low + 1)) - 1);
}

constexpr std::uint32_t sign_extend(std::uint32_t value, unsigned width) {
  const std::uint32_t sign = 1U << (width - 1);
  return (value ^ sign) - sign;
}

// How the operands are laid out.
enum class Form : std::uint8_t {
  None,
  ShiftImm,    // imm5, Rm, Rd
  ThreeReg,    // Rm, Rn, Rd
  Imm3,        // imm3, Rn, Rd
  Imm8,        // Rd, imm8
  Imm8Words,   // Rd, imm8 * 4
  TwoReg,      // Rm, Rdn
  High,        // Four-bit Rm and Rdn
  RmHigh,      // Four-bit Rm
  RegOffset,   // Rm, Rn, Rt. Size in the table.
  ImmOffset,   // imm5 * size, Rn, Rt
  SpOffset,    // Rt, imm8 * 4, base is SP
  List,        // Rn, register list
  PushList,    // Register list and one extra register
  Sp7,         // imm7 * 4
  CondBranch,  // cond, imm8
  Branch,      // imm11
  Raw8,        // imm8
  Cps,
};

struct Encoding {
  std::uint16_t mask;
  std::uint16_t value;
  OpKind kind;
  Form form;
  std::uint8_t size = 0;  // Bytes transferred, for loads and stores.
};

using K = OpKind;
using F = Form;

// The first match wins, so special cases come before general ones.
constexpr auto kEncodings = std::to_array<Encoding>({
    {0xF800, 0x0000, K::LslImm, F::ShiftImm},
    {0xF800, 0x0800, K::LsrImm, F::ShiftImm},
    {0xF800, 0x1000, K::AsrImm, F::ShiftImm},
    {0xFE00, 0x1800, K::AddReg, F::ThreeReg},
    {0xFE00, 0x1A00, K::SubReg, F::ThreeReg},
    {0xFE00, 0x1C00, K::AddImm, F::Imm3},
    {0xFE00, 0x1E00, K::SubImm, F::Imm3},
    {0xF800, 0x2000, K::MovImm, F::Imm8},
    {0xF800, 0x2800, K::CmpImm, F::Imm8},
    {0xF800, 0x3000, K::AddImm, F::Imm8},
    {0xF800, 0x3800, K::SubImm, F::Imm8},
    {0xFFC0, 0x4000, K::And, F::TwoReg},
    {0xFFC0, 0x4040, K::Eor, F::TwoReg},
    {0xFFC0, 0x4080, K::LslReg, F::TwoReg},
    {0xFFC0, 0x40C0, K::LsrReg, F::TwoReg},
    {0xFFC0, 0x4100, K::AsrReg, F::TwoReg},
    {0xFFC0, 0x4140, K::Adc, F::TwoReg},
    {0xFFC0, 0x4180, K::Sbc, F::TwoReg},
    {0xFFC0, 0x41C0, K::RorReg, F::TwoReg},
    {0xFFC0, 0x4200, K::Tst, F::TwoReg},
    {0xFFC0, 0x4240, K::Rsb, F::TwoReg},
    {0xFFC0, 0x4280, K::CmpReg, F::TwoReg},
    {0xFFC0, 0x42C0, K::Cmn, F::TwoReg},
    {0xFFC0, 0x4300, K::Orr, F::TwoReg},
    {0xFFC0, 0x4340, K::Mul, F::TwoReg},
    {0xFFC0, 0x4380, K::Bic, F::TwoReg},
    {0xFFC0, 0x43C0, K::Mvn, F::TwoReg},
    {0xFF87, 0x4487, K::AddToPc, F::High},
    {0xFF00, 0x4400, K::AddHigh, F::High},
    {0xFF00, 0x4500, K::CmpReg, F::High},
    {0xFF87, 0x4687, K::MovToPc, F::High},
    {0xFF00, 0x4600, K::MovHigh, F::High},
    {0xFF80, 0x4700, K::Bx, F::RmHigh},
    {0xFF80, 0x4780, K::Blx, F::RmHigh},
    {0xF800, 0x4800, K::LdrLiteral, F::Imm8Words},
    {0xFE00, 0x5000, K::StoreReg, F::RegOffset, 4},
    {0xFE00, 0x5200, K::StoreReg, F::RegOffset, 2},
    {0xFE00, 0x5400, K::StoreReg, F::RegOffset, 1},
    {0xFE00, 0x5600, K::LoadSignedReg, F::RegOffset, 1},
    {0xFE00, 0x5800, K::LoadReg, F::RegOffset, 4},
    {0xFE00, 0x5A00, K::LoadReg, F::RegOffset, 2},
    {0xFE00, 0x5C00, K::LoadReg, F::RegOffset, 1},
    {0xFE00, 0x5E00, K::LoadSignedReg, F::RegOffset, 2},
    {0xF800, 0x6000, K::StoreImm, F::ImmOffset, 4},
    {0xF800, 0x6800, K::LoadImm, F::ImmOffset, 4},
    {0xF800, 0x7000, K::StoreImm, F::ImmOffset, 1},
    {0xF800, 0x7800, K::LoadImm, F::ImmOffset, 1},
    {0xF800, 0x8000, K::StoreImm, F::ImmOffset, 2},
    {0xF800, 0x8800, K::LoadImm, F::ImmOffset, 2},
    {0xF800, 0x9000, K::StoreImm, F::SpOffset, 4},
    {0xF800, 0x9800, K::LoadImm, F::SpOffset, 4},
    {0xF800, 0xA000, K::Adr, F::Imm8Words},
    {0xF800, 0xA800, K::AddSpImm, F::Imm8Words},
    {0xFF80, 0xB000, K::AdjustSp, F::Sp7},
    {0xFF80, 0xB080, K::AdjustSp, F::Sp7},
    {0xFFC0, 0xB200, K::Sxth, F::TwoReg},
    {0xFFC0, 0xB240, K::Sxtb, F::TwoReg},
    {0xFFC0, 0xB280, K::Uxth, F::TwoReg},
    {0xFFC0, 0xB2C0, K::Uxtb, F::TwoReg},
    {0xFFFF, 0xB400, K::Undefined, F::None},
    {0xFE00, 0xB400, K::Push, F::PushList},
    {0xFFEF, 0xB662, K::Cps, F::Cps},
    {0xFFC0, 0xBA00, K::Rev, F::TwoReg},
    {0xFFC0, 0xBA40, K::Rev16, F::TwoReg},
    {0xFFC0, 0xBAC0, K::Revsh, F::TwoReg},
    {0xFFFF, 0xBC00, K::Undefined, F::None},
    {0xFF00, 0xBC00, K::Pop, F::PushList},
    {0xFF00, 0xBD00, K::PopPc, F::PushList},
    {0xFF00, 0xBE00, K::Bkpt, F::Raw8},
    {0xFFFF, 0xBF20, K::Wfe, F::None},
    {0xFFFF, 0xBF30, K::Wfi, F::None},
    {0xFFFF, 0xBF40, K::Sev, F::None},
    {0xFF0F, 0xBF00, K::Nop, F::Raw8},  // Includes YIELD and unallocated hints: imm 0 is NOP.
    {0xF8FF, 0xC000, K::Undefined, F::None},
    {0xF800, 0xC000, K::Stm, F::List},
    {0xF8FF, 0xC800, K::Undefined, F::None},
    {0xF800, 0xC800, K::Ldm, F::List},
    {0xFF00, 0xDE00, K::Undefined, F::None},
    {0xFF00, 0xDF00, K::Svc, F::Raw8},
    {0xF000, 0xD000, K::BCond, F::CondBranch},
    {0xF800, 0xE000, K::B, F::Branch},
});

constexpr std::uint8_t low(std::uint32_t value) { return static_cast<std::uint8_t>(value); }

Op decode_wide(std::uint32_t first, std::uint32_t second) {
  if ((first & 0xF800) == 0xF000 && (second & 0xD000) == 0xD000) {
    const std::uint32_t s = bits(first, 10, 10);
    const std::uint32_t i1 = 1 ^ bits(second, 13, 13) ^ s;
    const std::uint32_t i2 = 1 ^ bits(second, 11, 11) ^ s;
    const std::uint32_t offset = (s << 24) | (i1 << 23) | (i2 << 22) | (bits(first, 9, 0) << 12) |
                                 (bits(second, 10, 0) << 1);
    return {.kind = K::Bl, .imm = sign_extend(offset, 25)};
  }
  if ((first & 0xFFE0) == 0xF380 && (second & 0xD000) == 0x8000) {
    return {.kind = K::Msr, .b = low(bits(first, 3, 0)), .imm = bits(second, 7, 0)};
  }
  if ((first & 0xFFE0) == 0xF3E0 && (second & 0xD000) == 0x8000) {
    return {.kind = K::Mrs, .a = low(bits(second, 11, 8)), .imm = bits(second, 7, 0)};
  }
  if ((first & 0xFFF0) == 0xF3B0 && (second & 0xD000) == 0x8000) {
    const std::uint32_t option = bits(second, 7, 4);
    if (option >= 4 && option <= 6) return {.kind = K::Barrier};
  }
  return {.kind = K::Undefined};
}

Op extract(const Encoding& e, std::uint32_t op) {
  Op out{.kind = e.kind};
  const std::uint8_t r0 = low(bits(op, 2, 0));
  const std::uint8_t r3 = low(bits(op, 5, 3));
  const std::uint8_t r6 = low(bits(op, 8, 6));
  const std::uint8_t r8 = low(bits(op, 10, 8));
  const std::uint32_t imm8 = bits(op, 7, 0);
  switch (e.form) {
    case F::None:
      break;
    case F::ShiftImm:
      out.a = r0;
      out.b = r3;
      out.imm = bits(op, 10, 6);
      if (out.imm == 0 && e.kind != K::LslImm) out.imm = 32;
      break;
    case F::ThreeReg:
      out.a = r0;
      out.b = r3;
      out.c = r6;
      break;
    case F::Imm3:
      out.a = r0;
      out.b = r3;
      out.imm = r6;
      break;
    case F::Imm8:
      out.a = out.b = r8;
      out.imm = imm8;
      break;
    case F::Imm8Words:
      out.a = r8;
      out.imm = imm8 * 4;
      break;
    case F::TwoReg:
      out.a = out.b = r0;
      out.c = r3;
      break;
    case F::High:
      out.a = out.b = low(r0 | (bits(op, 7, 7) << 3));
      out.c = low(bits(op, 6, 3));
      break;
    case F::RmHigh:
      out.c = low(bits(op, 6, 3));
      break;
    case F::RegOffset:
      out.a = r0;
      out.b = r3;
      out.c = e.size;
      out.imm = r6;
      break;
    case F::ImmOffset:
      out.a = r0;
      out.b = r3;
      out.c = e.size;
      out.imm = bits(op, 10, 6) * e.size;
      break;
    case F::SpOffset:
      out.a = r8;
      out.b = 13;
      out.c = e.size;
      out.imm = imm8 * 4;
      break;
    case F::List:
      out.b = r8;
      out.imm = imm8;
      break;
    case F::PushList:
      out.imm = imm8;
      if (bits(op, 8, 8) != 0) out.imm |= e.kind == K::Push ? 1U << 14 : 1U << 15;
      break;
    case F::Sp7: {
      const std::uint32_t amount = bits(op, 6, 0) * 4;
      out.imm = bits(op, 7, 7) != 0 ? 0 - amount : amount;
      break;
    }
    case F::CondBranch:
      out.a = low(bits(op, 11, 8));
      out.imm = sign_extend(imm8 << 1, 9);
      break;
    case F::Branch:
      out.imm = sign_extend(bits(op, 10, 0) << 1, 12);
      break;
    case F::Raw8:
      out.imm = imm8;
      break;
    case F::Cps:
      out.imm = bits(op, 4, 4);
      break;
  }
  return out;
}

}  // namespace

Op decode_v6m(std::uint32_t first, std::uint32_t second) {
  if (is_wide(first)) {
    Op op = decode_wide(first, second);
    // Sharing a prefix with BL and MSR makes an undefined instruction take a cycle longer.
    if (op.kind == K::Undefined) op.imm = (first & 0xF800) == 0xF000 ? 1 : 0;
    return op;
  }
  for (const Encoding& e : kEncodings) {
    if ((first & e.mask) == e.value) return extract(e, first);
  }
  return {.kind = K::Undefined};
}

}  // namespace fluffy
