// SPDX-License-Identifier: Apache-2.0
//
// The Cortex-M4's floating-point extension, FPv4-SP: its instructions, and saving its state
// late. Exception entry and return are in cpu.cpp, and its registers in cpu_v7.cpp.
#include <algorithm>

#include "core/cpu.hpp"
#include "core/fpu.hpp"

namespace fluffy {

namespace {

// Cycles beyond the first, from the Cortex-M4 TRM's table of FPU instruction timing (r0p1,
// section 7.2.3). Loads and stores take one more per word, as integer ones do, which gives
// its figures for them. Not yet measured: no Cortex-M4 board is attached.
constexpr Cycle kMultiplyAccumulateExtra = 2;  // VMLA to VNMLS, and VFMA to VFNMS: 3
constexpr Cycle kDivideExtra = 13;             // VDIV and VSQRT: 14
constexpr Cycle kPairExtra = 1;                // VMOV with two core registers: 2

}  // namespace

void Cpu::set_fpscr(std::uint32_t value) { fpscr_ = value & kFpscrWritable; }

// CPACR allows coprocessors 10 and 11 to all, to privileged code, or to none. Anything else
// is a NOCP UsageFault.
bool Cpu::fp_enabled() {
  const std::uint32_t access = cpacr_ >> 20 & 3;
  if (access == 3 || (access == 1 && privileged())) return true;
  raise(Fault::NoCoprocessor);
  return false;
}

// Before an instruction that uses the floating-point state. False if it cannot run now.
bool Cpu::fp_check() {
  if (!fp_enabled()) return false;
  if ((fpccr_ & kFpccrLspact) != 0) {
    lazy_stack();
    return false;
  }
  // A new floating-point context starts with FPSCR as FPDSCR says: default modes, with no
  // flags. QEMU sets all of FPSCR so. Not yet checked on hardware.
  if ((fpccr_ & kFpccrAspen) != 0 && !fpca_) {
    fpscr_ = fpdscr_ & kFpscrModes;
    fpca_ = true;
  }
  return true;
}

// Saves S0 to S15 and FPSCR in the space exception entry left for them, with the privilege
// of the code they belong to. Then the instruction runs again.
void Cpu::lazy_stack() {
  again();
  begin(After::LazyStack, fpcar_, 17, true);
  transfer_.user = (fpccr_ & kFpccrUser) != 0;
  std::copy_n(s_.begin(), 16, transfer_.data.begin());
  transfer_.data[16] = fpscr_;
}

void Cpu::fp_transfer(Addr addr, unsigned words, unsigned first, bool store, unsigned writeback,
                      std::uint32_t written) {
  if ((addr & 3) != 0) {
    ++t_;
    raise(Fault::Unaligned);
    return;
  }
  begin(store ? After::Store : After::FpLoad, addr, words, store);
  if (watching_) watch(addr, words * 4, store);
  transfer_.registers = first;
  if (store) std::copy_n(s_.begin() + first, words, transfer_.data.begin());
  transfer_.writeback = static_cast<std::uint8_t>(writeback);
  transfer_.written = written;
}

void Cpu::execute_fp(const Op& op) {
  using fpu::kSign;
  if (op.kind == OpKind::VUdf) {
    if (fp_enabled()) raise(Fault::Undefined);
    return;
  }
  if (!fp_check()) return;
  std::uint32_t& f = fpscr_;
  switch (op.kind) {
    case OpKind::VArith: {
      const std::uint32_t d = s_[op.a];
      const std::uint32_t n = s_[op.b];
      const std::uint32_t m = s_[op.c];
      std::uint32_t r = 0;
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmla:
          r = fpu::add(d, fpu::mul(n, m, f), f);
          break;
        case FpOp::Vmls:
          r = fpu::add(d, fpu::mul(n, m, f) ^ kSign, f);
          break;
        case FpOp::Vnmla:
          r = fpu::add(d ^ kSign, fpu::mul(n, m, f) ^ kSign, f);
          break;
        case FpOp::Vnmls:
          r = fpu::add(d ^ kSign, fpu::mul(n, m, f), f);
          break;
        case FpOp::Vmul:
          r = fpu::mul(n, m, f);
          break;
        case FpOp::Vnmul:
          r = fpu::mul(n, m, f) ^ kSign;
          break;
        case FpOp::Vadd:
          r = fpu::add(n, m, f);
          break;
        case FpOp::Vsub:
          r = fpu::sub(n, m, f);
          break;
        case FpOp::Vdiv:
          r = fpu::div(n, m, f);
          break;
        case FpOp::Vfma:
          r = fpu::fused_mul_add(d, n, m, f);
          break;
        case FpOp::Vfms:
          r = fpu::fused_mul_add(d, n ^ kSign, m, f);
          break;
        case FpOp::Vfnma:
          r = fpu::fused_mul_add(d ^ kSign, n ^ kSign, m, f);
          break;
        case FpOp::Vfnms:
          r = fpu::fused_mul_add(d ^ kSign, n, m, f);
          break;
      }
      s_[op.a] = r;
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmul:
        case FpOp::Vnmul:
        case FpOp::Vadd:
        case FpOp::Vsub:
          break;
        case FpOp::Vdiv:
          t_ += kDivideExtra;
          break;
        default:
          t_ += kMultiplyAccumulateExtra;
          break;
      }
      break;
    }
    case OpKind::VUnary: {
      const std::uint32_t m = s_[op.c];
      switch (op.imm) {
        case 0:
          s_[op.a] = m;
          break;
        case 1:
          s_[op.a] = m & ~kSign;
          break;
        case 2:
          s_[op.a] = m ^ kSign;
          break;
        default:
          s_[op.a] = fpu::sqrt(m, f);
          t_ += kDivideExtra;
          break;
      }
      break;
    }
    case OpKind::VMovImm:
      s_[op.a] = op.imm;
      break;
    case OpKind::VCmp: {
      const std::uint32_t m = (op.imm & 2) != 0 ? 0 : s_[op.c];
      const std::uint32_t flags = fpu::compare(s_[op.a], m, (op.imm & 1) != 0, f);
      f = (f & 0x0FFF'FFFF) | flags;
      break;
    }
    case OpKind::VCvt: {
      const bool flag = (op.imm & kCvtUnsigned) != 0;
      const bool by_fpscr = (op.imm & kCvtFpscrRounding) != 0;
      const unsigned size = (op.imm & kCvt16) != 0 ? 16 : 32;
      const unsigned fraction = op.imm >> kCvtFractionShift & 0xFF;
      switch (static_cast<CvtKind>(op.imm & 0xF)) {
        case CvtKind::ToFixed:
          s_[op.a] = fpu::to_fixed(s_[op.c], flag, size, fraction,
                                   by_fpscr ? fpu::rounding(f) : fpu::Rounding::Zero, f);
          break;
        case CvtKind::FromFixed:
          s_[op.a] = fpu::from_fixed(s_[op.c], flag, size, fraction,
                                     by_fpscr ? fpu::rounding(f) : fpu::Rounding::Nearest, f);
          break;
        case CvtKind::ToHalf: {
          const std::uint32_t half = fpu::to_half(s_[op.c], f);
          s_[op.a] = flag ? (s_[op.a] & 0xFFFF) | half << 16 : (s_[op.a] & 0xFFFF'0000U) | half;
          break;
        }
        case CvtKind::FromHalf: {
          const std::uint32_t m = s_[op.c];
          s_[op.a] = fpu::from_half(static_cast<std::uint16_t>(flag ? m >> 16 : m), f);
          break;
        }
      }
      break;
    }
    case OpKind::VMovToCore:
      regs_[op.a] = s_[op.b];
      break;
    case OpKind::VMovFromCore:
      s_[op.a] = regs_[op.b];
      break;
    case OpKind::VMovPair:
      if (op.imm != 0) {
        regs_[op.a] = s_[op.c];
        regs_[op.b] = s_[op.c + 1U];
      } else {
        s_[op.c] = regs_[op.a];
        s_[op.c + 1U] = regs_[op.b];
      }
      t_ += kPairExtra;
      break;
    case OpKind::VMrs:
      if (op.a == 15) {
        flag_n_ = f & 0x8000'0000U;
        flag_z_ = (f & 0x4000'0000U) != 0 ? 0 : 1;
        flag_c_ = (f & 0x2000'0000U) != 0;
        flag_v_ = (f & 0x1000'0000U) != 0;
      } else {
        regs_[op.a] = f;
      }
      break;
    case OpKind::VMsr:
      set_fpscr(regs_[op.b]);
      break;
    case OpKind::VLdr:
    case OpKind::VStr: {
      const std::uint32_t base = op.b == 15 ? (instruction_ + 4) & ~3U : regs_[op.b];
      fp_transfer(base + op.imm, op.c, op.a, op.kind == OpKind::VStr, kNoRegister, 0);
      break;
    }
    case OpKind::VLdm:
    case OpKind::VStm: {
      const std::uint32_t base = regs_[op.b];
      const std::uint32_t bytes = op.imm * 4;
      const bool decrement = (op.c & kDecrement) != 0;
      fp_transfer(decrement ? base - bytes : base, op.imm, op.a, op.kind == OpKind::VStm,
                  (op.c & kWriteback) != 0 ? op.b : kNoRegister,
                  decrement ? base - bytes : base + bytes);
      break;
    }
    default:
      break;
  }
}

}  // namespace fluffy
