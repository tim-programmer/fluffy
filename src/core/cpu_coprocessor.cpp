// SPDX-License-Identifier: Apache-2.0
// The Cortex-M33's coprocessor interface, and custom instructions (the Custom Datapath
// Extension, CDE), for coprocessors 0 to 7. What an instruction means depends on what the
// number is configured as, so it is decoded here as it runs rather than ahead.
#include <stdexcept>

#include "core/cpu.hpp"

namespace fluffy {
namespace {

constexpr unsigned kApsrNzcv = 15;  // As a register of MRC and CDE: the flags.
constexpr unsigned kSp = 13;
constexpr std::uint32_t kFlags = 0xF000'0000;

constexpr std::uint32_t field(std::uint32_t value, unsigned high, unsigned low) {
  return value >> low & ((1U << (high - low + 1)) - 1);
}

}  // namespace

void Cpu::attach(unsigned number, Coprocessor* coprocessor) {
  if (number >= 8 || (config_.coprocessors >> number & 1) == 0) {
    throw std::invalid_argument("the core has no coprocessor " + std::to_string(number));
  }
  coprocessors_[number] = coprocessor;
}

// As for the FPU: CPACR allows the coprocessor to all, to privileged code or to none, and
// Non-secure code also needs NSACR to allow it, or the fault goes to Secure state. A number
// the core does not have has no CPACR bits, so it faults the same way; this was measured on
// an MCXN947 for MCR, MRC, MCRR, MRRC, CDP, LDC and STC.
bool Cpu::coprocessor_enabled(unsigned number) {
  if ((config_.coprocessors >> number & 1) == 0) {
    raise(Fault::NoCoprocessor);
    return false;
  }
  if (security_ && !secure_ && (nsacr_ >> number & 1) == 0) {
    raise(Fault::SecureNoCoprocessor);
    return false;
  }
  const std::uint32_t access = cpacr_ >> (2 * number) & 3;
  if (access == 3 || (access == 1 && privileged())) return true;
  raise(Fault::NoCoprocessor);
  return false;
}

void Cpu::execute_coprocessor(std::uint32_t instruction) {
  const std::uint32_t hw1 = instruction >> 16;
  const std::uint32_t hw2 = instruction & 0xFFFF;
  const unsigned number = field(hw2, 10, 8);
  if (!coprocessor_enabled(number)) return;

  using Kind = CoprocessorCall::Kind;
  CoprocessorCall call{.number = static_cast<std::uint8_t>(number),
                       .two = field(hw1, 12, 12) != 0,
                       .secure = secure_ || !security_,
                       .privileged = privileged()};
  // The core registers or floating-point registers the instruction uses; kNone if not.
  constexpr unsigned kNone = 99;
  unsigned rd = kNone;
  unsigned rn = kNone;
  unsigned rm = kNone;
  bool valid = true;
  const bool custom = (config_.custom_instructions >> number & 1) != 0;
  const bool core_space = (hw1 & 0xEF00) == 0xEE00;  // MCR, MRC and CDP, or CX1 to CX3.

  // A core register for CDE: R0 to R12, LR, or the flags; or with `dual`, an even pair
  // below R12.
  const auto cde_register = [&](unsigned r, bool pair) {
    if (pair ? (r % 2 != 0 || r > 10) : r == kSp) valid = false;
    return r;
  };
  if (custom && core_space) {
    call.dual = field(hw2, 6, 6) != 0;
    if (field(hw1, 7, 7) != 0) {
      call.kind = Kind::Cx3;
      call.imm = field(hw1, 6, 4) << 3 | field(hw2, 7, 7) << 2 | field(hw2, 5, 4);
      rn = cde_register(field(hw1, 3, 0), false);
      rm = cde_register(field(hw2, 15, 12), false);
      rd = cde_register(field(hw2, 3, 0), call.dual);
    } else if (field(hw1, 6, 6) != 0) {
      call.kind = Kind::Cx2;
      call.imm = field(hw1, 5, 4) << 7 | field(hw2, 7, 7) << 6 | field(hw2, 5, 0);
      rn = cde_register(field(hw1, 3, 0), false);
      rd = cde_register(field(hw2, 15, 12), call.dual);
    } else {
      call.kind = Kind::Cx1;
      call.imm = field(hw1, 5, 0) << 7 | field(hw2, 7, 7) << 6 | field(hw2, 5, 0);
      rd = cde_register(field(hw2, 15, 12), call.dual);
    }
    call.to_flags = rd == kApsrNzcv;
  } else if (custom) {
    // VCX1 to VCX3, in the space of LDC and STC. Bit 6 set is the M-profile Vector Extension's
    // form, which the M33 does not have. Registers are S0 to S31, or with bit 24 D0 to D15.
    call.dual = field(hw1, 8, 8) != 0;
    const auto fp_register = [&](unsigned v, unsigned extra) {
      if (call.dual && extra != 0) valid = false;
      return call.dual ? v : v << 1 | extra;
    };
    if (field(hw2, 6, 6) != 0 || !config_.fpu) valid = false;
    rd = fp_register(field(hw2, 15, 12), field(hw1, 6, 6));
    if (field(hw1, 7, 7) != 0) {
      call.kind = Kind::Vcx3;
      call.imm = field(hw1, 5, 4) << 1 | field(hw2, 4, 4);
      rn = fp_register(field(hw1, 3, 0), field(hw2, 7, 7));
      rm = fp_register(field(hw2, 3, 0), field(hw2, 5, 5));
    } else if (field(hw1, 5, 5) == 0) {
      valid = false;
    } else if (field(hw1, 4, 4) != 0) {
      call.kind = Kind::Vcx2;
      call.imm = field(hw1, 3, 0) << 2 | field(hw2, 7, 7) << 1 | field(hw2, 4, 4);
      rm = fp_register(field(hw2, 3, 0), field(hw2, 5, 5));
    } else {
      call.kind = Kind::Vcx1;
      call.imm = field(hw1, 3, 0) << 7 | field(hw2, 7, 7) << 6 | field(hw2, 5, 0);
    }
    call.to_flags = false;
  } else if (core_space && field(hw2, 4, 4) != 0) {  // MCR and MRC
    const bool read = field(hw1, 4, 4) != 0;
    call.kind = read ? Kind::Mrc : Kind::Mcr;
    call.opc1 = static_cast<std::uint8_t>(field(hw1, 7, 5));
    call.crn = static_cast<std::uint8_t>(field(hw1, 3, 0));
    call.opc2 = static_cast<std::uint8_t>(field(hw2, 7, 5));
    call.crm = static_cast<std::uint8_t>(field(hw2, 3, 0));
    const unsigned rt = field(hw2, 15, 12);
    if (rt == kSp || (!read && rt == kApsrNzcv)) valid = false;
    call.to_flags = read && rt == kApsrNzcv;
    (read ? rd : rn) = rt;
  } else if (core_space) {  // CDP
    call.kind = Kind::Cdp;
    call.opc1 = static_cast<std::uint8_t>(field(hw1, 7, 4));
    call.crn = static_cast<std::uint8_t>(field(hw1, 3, 0));
    call.crd = static_cast<std::uint8_t>(field(hw2, 15, 12));
    call.opc2 = static_cast<std::uint8_t>(field(hw2, 7, 5));
    call.crm = static_cast<std::uint8_t>(field(hw2, 3, 0));
  } else if ((hw1 & 0xEFE0) == 0xEC40) {  // MCRR and MRRC
    const bool read = field(hw1, 4, 4) != 0;
    call.kind = read ? Kind::Mrrc : Kind::Mcrr;
    call.opc1 = static_cast<std::uint8_t>(field(hw2, 7, 4));
    call.crm = static_cast<std::uint8_t>(field(hw2, 3, 0));
    const unsigned rt = field(hw2, 15, 12);
    const unsigned rt2 = field(hw1, 3, 0);
    if (rt >= kSp || rt2 >= kSp || (read && rt == rt2)) valid = false;
    rd = rn = rt;
    rm = rt2;
  } else {
    // LDC and STC, which the interface does not carry. Not measured: the MCXN947's one
    // coprocessor is not used here.
    valid = false;
  }
  if (!valid) {
    raise(Fault::Undefined);
    return;
  }

  const bool vector = call.kind == Kind::Vcx1 || call.kind == Kind::Vcx2 ||
                      call.kind == Kind::Vcx3;
  if (vector && !fp_check()) return;
  const auto core_read = [&](unsigned r) -> std::uint64_t {
    return r == kApsrNzcv ? apsr() & kFlags : regs_[r];
  };
  const auto fp_read = [&](unsigned r) -> std::uint64_t {
    return call.dual ? s_[2 * r] | std::uint64_t{s_[2 * r + 1]} << 32 : s_[r];
  };
  switch (call.kind) {
    case Kind::Mcr:
      call.n = regs_[rn];
      break;
    case Kind::Mcrr:
      call.n = regs_[rn] | std::uint64_t{regs_[rm]} << 32;
      break;
    case Kind::Cx1:
    case Kind::Cx2:
    case Kind::Cx3:
      call.d = call.dual ? regs_[rd] | std::uint64_t{regs_[rd + 1]} << 32 : core_read(rd);
      if (rn != kNone) call.n = core_read(rn);
      if (rm != kNone) call.m = core_read(rm);
      break;
    case Kind::Vcx1:
    case Kind::Vcx2:
    case Kind::Vcx3:
      call.d = fp_read(rd);
      if (rn != kNone) call.n = fp_read(rn);
      if (rm != kNone) call.m = fp_read(rm);
      break;
    default:
      break;
  }

  Coprocessor* coprocessor = coprocessors_[number];
  // A coprocessor the core has, but that is not modelled, refuses everything.
  if (coprocessor == nullptr || !coprocessor->execute(call)) {
    raise(Fault::Undefined);
    return;
  }

  const auto low = static_cast<std::uint32_t>(call.d);
  const auto high = static_cast<std::uint32_t>(call.d >> 32);
  switch (call.kind) {
    case Kind::Mrc:
    case Kind::Cx1:
    case Kind::Cx2:
    case Kind::Cx3:
      if (call.to_flags) {
        set_apsr((apsr() & ~kFlags) | (low & kFlags));
      } else if (rd != kNone) {
        regs_[rd] = low;
        if (call.dual) regs_[rd + 1] = high;
      }
      break;
    case Kind::Mrrc:
      regs_[rd] = low;
      regs_[rm] = high;
      break;
    case Kind::Vcx1:
    case Kind::Vcx2:
    case Kind::Vcx3:
      if (call.dual) {
        s_[2 * rd] = low;
        s_[2 * rd + 1] = high;
      } else {
        s_[rd] = low;
      }
      break;
    default:
      break;
  }
  t_ += call.stall;
}

}  // namespace fluffy
