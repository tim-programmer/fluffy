// SPDX-License-Identifier: Apache-2.0
//
// FPv4-SP (M4), FPv5-SP (M33) and FPv5-D16 (M7) instructions and lazy state saving.
// See cpu.cpp for exception entry and return and cpu_v7.cpp for system registers.
#include <algorithm>
#include <utility>

#include "core/cpu.hpp"
#include "core/fpu.hpp"

namespace fluffy {

namespace {

// Cycles beyond the first, from the Cortex-M4 TRM's table of FPU instruction timing (r0p1,
// section 7.2.3). Loads and stores take one more per word, as integer ones do, which gives
// its figures for them. Not yet measured: no Cortex-M4 board is attached.
// The FPU runs beside the core, which waits for it only to start another floating-point
// instruction or to use a result. As measured on an nRF52840, an instruction keeps the FPU
// busy for this many cycles, and its result is ready one cycle after that, except that moves,
// VABS and VNEG are ready at once and so are the flags of VCMP.
constexpr Cycle kMultiplyAccumulateBusy = 3;  // VMLA to VNMLS, and VFMA to VFNMS
constexpr Cycle kDivideBusy = 14;             // VDIV and VSQRT
constexpr Cycle kPairExtra = 1;               // VMOV with two core registers: 2 cycles

}  // namespace

void Cpu::set_fpscr(std::uint32_t value) { fpscr_ = value & kFpscrWritable; }

// CPACR allows coprocessors 10 and 11 to all, to privileged code, or to none. Anything else
// is a NOCP UsageFault.
// With the Security extension, Non-secure code also needs NSACR to allow coprocessor 10, or the
// fault goes to Secure state.
bool Cpu::fp_enabled() {
  if (security_ && !secure_ && (nsacr_ & 0x400) == 0) {
    raise(Fault::SecureNoCoprocessor);
    return false;
  }
  const std::uint32_t access = cpacr_ >> 20 & 3;
  if (access == 3 || (access == 1 && privileged())) return true;
  raise(Fault::NoCoprocessor);
  return false;
}

// Before an instruction that uses the floating-point state. False if it cannot run now.
bool Cpu::fp_check() {
  if (!fp_enabled()) return false;
  // The state left to save late may be either security state's, whichever is running.
  if (std::uint32_t& lazy = lazy_fpccr(); (lazy & kFpccrLspact) != 0) {
    if ((lazy & kFpccrSplimviol) == 0) {
      lazy_stack();
      return false;
    }
    // Armv8-M: the space is below the stack limit, so nothing is saved.
    lazy &= ~kFpccrLspact;
    fp_saved(security_ && (fpccr_ & (kFpccrSecure | kFpccrTs)) == (kFpccrSecure | kFpccrTs));
  }
  // A new floating-point context starts with FPSCR as FPDSCR says: default modes, with no
  // flags. QEMU sets all of FPSCR so. In Secure state, Armv8-M's context is also new if
  // CONTROL.SFPA is clear, as measured on an MCXN947.
  if ((fpccr_ & kFpccrAspen) != 0 && (!fpca_ || (secure_ && !sfpa_))) {
    fpscr_ = fpdscr_ & kFpscrModes;
    fpca_ = true;
    sfpa_ = sfpa_ || secure_;
  }
  // The context is now the running state's, as on the MCXN947.
  if (security_) fpccr_ = secure_ ? fpccr_ | kFpccrSecure : fpccr_ & ~kFpccrSecure;
  return true;
}

// Saves S0 to S15 and FPSCR in the space exception entry or VLSTM left for them, with the
// privilege of the code they belong to. Then the instruction runs again. Secure state's, with
// FPCCR.TS, has S16 to S31 after a reserved word, as on the MCXN947.
void Cpu::lazy_stack() {
  again();
  const bool high = security_ && (fpccr_ & (kFpccrSecure | kFpccrTs)) == (kFpccrSecure | kFpccrTs);
  const bool user = (lazy_fpccr() & kFpccrUser) != 0;
  begin(After::LazyStack, fpcar_, high ? 34 : 17, true);
  transfer_.extra = 1;  // As measured on an nRF52840.
  transfer_.user = user;
  std::copy_n(s_.begin(), 16, transfer_.data.begin());
  transfer_.data[16] = fpscr_;
  if (high) {
    transfer_.skip = 1ULL << 17;
    std::copy_n(s_.begin() + 16, 16, transfer_.data.begin() + 18);
  }
}

void Cpu::fp_transfer(Addr addr, unsigned words, unsigned first, bool store, unsigned writeback,
                      std::uint32_t written) {
  if ((addr & 3) != 0) {
    ++t_;
    raise(Fault::Unaligned);
    return;
  }
  if (m4_pipelines(addr)) --t_;
  begin(store ? After::Store : After::FpLoad, addr, words, store);
  if (watching_) watch(addr, words * 4, store);
  transfer_.registers = first;
  if (store) std::copy_n(s_.begin() + first, words, transfer_.data.begin());
  transfer_.writeback = static_cast<std::uint8_t>(writeback);
  transfer_.written = written;
}

namespace {

// Registers an FP instruction reads at once, or 0xFF.
struct FpSources {
  unsigned a = 0xFF, b = 0xFF, c = 0xFF, late = 0xFF;  // `late` is read a cycle after it starts.
};

FpSources fp_sources(const Op& op) {
  switch (op.kind) {
    case OpKind::VArith:
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmul:
        case FpOp::Vnmul:
        case FpOp::Vadd:
        case FpOp::Vsub:
        case FpOp::Vdiv:
        case FpOp::Vmaxnm:
        case FpOp::Vminnm:
          return {.b = op.b, .c = op.c};
        default:  // The accumulator is added after the product.
          return {.b = op.b, .c = op.c, .late = op.a};
      }
    case OpKind::VUnary:
    case OpKind::VCvt:
    case OpKind::VRint:
      return {.c = op.c};
    case OpKind::VSel:
      return {.b = op.b, .c = op.c};
    case OpKind::VCmp:
      return {.a = op.a, .c = (op.imm & 2) != 0 ? 0xFFU : op.c};
    case OpKind::VMovToCore:
      return {.b = op.b};
    case OpKind::VMovPair:
      return op.imm != 0 ? FpSources{.b = op.c, .c = op.c + 1U} : FpSources{};
    case OpKind::VStr:
      return op.c == 2 ? FpSources{.a = op.a, .b = op.a + 1U} : FpSources{.a = op.a};
    default:
      return {};
  }
}

}  // namespace

// When a store's data is there, as far as issuing it on the Cortex-M7 goes.
Cycle Cpu::m7_fp_stored(const Op& op) const {
  Cycle earliest = 0;
  const unsigned first = op.a & 31;
  const unsigned count = op.kind == OpKind::VStr ? op.c : op.kind == OpKind::VStm ? op.imm : 0;
  for (unsigned i = 0; i < count && first + i < 32; ++i) {
    // What an instruction calculates can be stored sooner than used, but not what was loaded.
    const Cycle done = m4_s_ready_at_[first + i];
    const Cycle loaded = m7_s_loaded_at_[first + i];
    const Cycle ready = std::max(done > 2 ? done - 2 : 0, loaded == 0 ? 0 : loaded + 1);
    if (ready > i / 2) earliest = std::max(earliest, ready - i / 2);
  }
  return earliest;
}

Cycle Cpu::m4_fp_issue(const Op& op) {
  const Cycle wanted = t_ - 1;
  if (m7_pipeline_ != nullptr && m7_info_.memory) return wanted;  // The pipeline did it.
  Cycle start = std::max(wanted, m4_fpu_free_at_);
  const FpSources sources = fp_sources(op);
  Cycle data = 0;  // When the S registers it needs are ready.
  for (const unsigned s : {sources.a, sources.b, sources.c}) {
    if (s < 32) data = std::max(data, m4_s_ready_at_[s]);
  }
  if (sources.late < 32 && m4_s_ready_at_[sources.late] > 0) {
    data = std::max(data, m4_s_ready_at_[sources.late] - 1);
  }
  // The Cortex-M33 hands an instruction to the FPU a cycle before the FP registers it
  // needs are ready, unless the core is to read them.
  const bool early = v8_ && op.kind != OpKind::VMovToCore && op.kind != OpKind::VMovPair &&
                     op.kind != OpKind::VStr && op.kind != OpKind::VStm && data > start;
  const Cycle fpu_start = std::max(start, data);
  start = std::max(start, data - (early ? 1 : 0));
  if (op.kind == OpKind::VMrs) start = std::max(start, m4_fpscr_ready_at_);
  if (op.kind == OpKind::VStm) {  // Each register is read as it is stored.
    for (unsigned i = 0; i < op.imm && op.a + i < 32; ++i) {
      const Cycle ready = m4_s_ready_at_[op.a + i];
      // The Cortex-M33 needs each a cycle sooner.
      const Cycle ahead = v8_ ? i : 1 + i;
      if (ready > ahead) start = std::max(start, ready - ahead);
    }
  }
  if (start != wanted) {
    t_ = start + 1;
    m4_pending_ &= static_cast<std::uint8_t>(~kM4Pipelining);
  }
  return early ? fpu_start : start;
}

void Cpu::m4_fp_done(const Op& op, Cycle issue) {
  Cycle busy = 1;
  Cycle latency = 2;
  switch (op.kind) {
    case OpKind::VArith:
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmul:
        case FpOp::Vnmul:
        case FpOp::Vadd:
        case FpOp::Vsub:
        case FpOp::Vmaxnm:  // FPv5, on the Cortex-M33: estimated.
        case FpOp::Vminnm:
          break;
        case FpOp::Vdiv:
          busy = kDivideBusy;
          latency = busy + 1;
          break;
        default:
          busy = kMultiplyAccumulateBusy;
          latency = busy + 1;
          break;
      }
      break;
    case OpKind::VUnary:
      if (op.imm == 3) {
        busy = kDivideBusy;
        latency = busy + 1;
      } else {
        latency = 1;
      }
      break;
    case OpKind::VCvt:
    case OpKind::VRint:  // FPv5, on the Cortex-M33: estimated.
    case OpKind::VSel:
      break;
    case OpKind::VCmp:  // The Cortex-M33's flags take a cycle more.
      m4_fpscr_ready_at_ = issue + (v8_ ? 2 : 1);
      if (v8_) m4_fpu_free_at_ = issue + 1;
      return;
    case OpKind::VMovImm:
    case OpKind::VMovFromCore:
      m4_s_ready_at_[op.a] = issue + 1;
      return;
    case OpKind::VMovPair:
      if (op.imm == 0) {
        m4_s_ready_at_[op.c] = m4_s_ready_at_[op.c + 1U] = issue + 1;
        if (v8_) m4_fpu_free_at_ = issue + 2;  // The Cortex-M33 takes 2 cycles to move them.
      }
      return;
    case OpKind::VLdr:
    case OpKind::VLdm:  // Ready when loaded, which the core waits for.
      for (unsigned i = 0; i < (op.kind == OpKind::VLdr ? op.c : op.imm) && op.a + i < 32; ++i) {
        m4_s_ready_at_[op.a + i] = 0;
      }
      return;
    default:
      return;
  }
  m4_fpu_free_at_ = issue + busy;
  m4_s_ready_at_[op.a] = issue + latency;
  m4_fpscr_ready_at_ = issue + latency;
}

template <typename Word>
void Cpu::fp_data(const Op& op) {
  namespace binary64 = fpu::binary64;
  using binary64::add;
  using binary64::compare;
  using binary64::div;
  using binary64::fused_mul_add;
  using binary64::max_number;
  using binary64::min_number;
  using binary64::mul;
  using binary64::round_to_integral;
  using binary64::sqrt;
  using binary64::sub;
  using binary64::to_fixed;
  using binary64::to_half;
  using fpu::add;
  using fpu::compare;
  using fpu::div;
  using fpu::fused_mul_add;
  using fpu::max_number;
  using fpu::min_number;
  using fpu::mul;
  using fpu::round_to_integral;
  using fpu::sqrt;
  using fpu::sub;
  using fpu::to_fixed;
  using fpu::to_half;
  constexpr bool dp = sizeof(Word) == 8;
  constexpr Word kSign = Word{1} << (sizeof(Word) * 8 - 1);
  auto& f = fpscr_;
  auto read = [&](unsigned index) -> Word {
    if constexpr (dp)
      return s_[index] | (Word{s_[index + 1]} << 32);
    else
      return s_[index];
  };
  auto write = [&](Word value) {
    s_[op.a] = static_cast<std::uint32_t>(value);
    if constexpr (dp) s_[op.a + 1] = static_cast<std::uint32_t>(value >> 32);
  };
  switch (op.kind) {
    case OpKind::VArith: {
      const Word d = read(op.a);
      const Word n = read(op.b);
      const Word m = read(op.c);
      Word r = 0;
      switch (static_cast<FpOp>(op.imm)) {
        case FpOp::Vmla:
          r = add(d, mul(n, m, f), f);
          break;
        case FpOp::Vmls:
          r = add(d, mul(n, m, f) ^ kSign, f);
          break;
        case FpOp::Vnmla:
          r = add(d ^ kSign, mul(n, m, f) ^ kSign, f);
          break;
        case FpOp::Vnmls:
          r = add(d ^ kSign, mul(n, m, f), f);
          break;
        case FpOp::Vmul:
          r = mul(n, m, f);
          break;
        case FpOp::Vnmul:
          r = mul(n, m, f) ^ kSign;
          break;
        case FpOp::Vadd:
          r = add(n, m, f);
          break;
        case FpOp::Vsub:
          r = sub(n, m, f);
          break;
        case FpOp::Vdiv:
          r = div(n, m, f);
          break;
        case FpOp::Vfma:
          r = fused_mul_add(d, n, m, f);
          break;
        case FpOp::Vfms:
          r = fused_mul_add(d, n ^ kSign, m, f);
          break;
        case FpOp::Vfnma:
          r = fused_mul_add(d ^ kSign, n ^ kSign, m, f);
          break;
        case FpOp::Vfnms:
          r = fused_mul_add(d ^ kSign, n, m, f);
          break;
        case FpOp::Vmaxnm:
          r = max_number(n, m, f);
          break;
        case FpOp::Vminnm:
          r = min_number(n, m, f);
          break;
      }
      write(r);
      break;
    }
    case OpKind::VUnary: {
      const Word m = read(op.c);
      switch (op.imm) {
        case 0:
          write(m);
          break;
        case 1:
          write(m & ~kSign);
          break;
        case 2:
          write(m ^ kSign);
          break;
        default:
          write(sqrt(m, f));
          break;
      }
      break;
    }
    case OpKind::VMovImm:
      if constexpr (dp)
        write(binary64::widen(op.imm, f));
      else
        write(op.imm);
      break;
    case OpKind::VSel:
      write(condition(op.imm) ? read(op.b) : read(op.c));
      break;
    case OpKind::VRint: {
      const auto mode =
          (op.imm & kRintFpscr) != 0 ? fpu::rounding(f) : static_cast<fpu::Rounding>(op.imm & 7);
      write(round_to_integral(read(op.c), mode, (op.imm & kRintExact) != 0, f));
      break;
    }
    case OpKind::VCmp: {
      const Word m = (op.imm & 2) != 0 ? 0 : read(op.c);
      const std::uint32_t flags = compare(read(op.a), m, (op.imm & 1) != 0, f);
      f = (f & 0x0FFF'FFFF) | flags;
      break;
    }
    case OpKind::VCvt: {
      const bool flag = (op.imm & kCvtUnsigned) != 0;
      const bool by_fpscr = (op.imm & kCvtFpscrRounding) != 0;
      const unsigned size = (op.imm & kCvt16) != 0 ? 16 : 32;
      const unsigned fraction = op.imm >> kCvtFractionShift & 0xFF;
      switch (static_cast<CvtKind>(op.imm & 0xF)) {
        case CvtKind::Widen:
          if constexpr (dp) write(binary64::widen(s_[op.c], f));
          break;
        case CvtKind::Narrow:
          if constexpr (dp) s_[op.a] = binary64::narrow(read(op.c), f);
          break;
        case CvtKind::ToFixed: {
          auto mode = by_fpscr ? fpu::rounding(f) : fpu::Rounding::Zero;
          if ((op.imm & kCvtGivenRounding) != 0) {
            mode = static_cast<fpu::Rounding>(op.imm >> kCvtRoundingShift & 7);
          }
          const auto result = to_fixed(read(op.c), flag, size, fraction, mode, f);
          s_[op.a] = result;
          if (op.imm & kCvtPair) s_[op.a + 1] = !flag && (result >> 31) ? ~0U : 0;

          break;
        }
        case CvtKind::FromFixed: {
          auto mode = by_fpscr ? fpu::rounding(f) : fpu::Rounding::Nearest;
          if constexpr (dp)
            write(binary64::from_fixed(s_[op.c], flag, size, fraction, mode, f));
          else
            write(fpu::from_fixed(s_[op.c], flag, size, fraction, mode, f));
        } break;
        case CvtKind::ToHalf: {
          const std::uint32_t half = to_half(read(op.c), f);
          s_[op.a] = flag ? (s_[op.a] & 0xFFFF) | half << 16 : (s_[op.a] & 0xFFFF'0000U) | half;
          break;
        }
        case CvtKind::FromHalf: {
          const std::uint32_t half_pair = s_[op.c];
          const auto half = static_cast<std::uint16_t>(flag ? half_pair >> 16 : half_pair);
          if constexpr (dp)
            write(binary64::from_half(half, f));
          else
            write(fpu::from_half(half, f));
          break;
        }
      }
      break;
    }
    default:
      break;
  }
}

void Cpu::execute_fp(const Op& decoded) {
  Op op = decoded;
  const bool dp = (op.a & kDouble) != 0;
  op.a &= 31;
  if (op.kind == OpKind::VUdf) {
    if (fp_enabled()) raise(Fault::Undefined);
    return;
  }
  if (!fp_check()) return;
  const Cycle issue = m4_fp_issue(op);  // When the FPU starts it.
  std::uint32_t& f = fpscr_;
  switch (op.kind) {
    case OpKind::VArith:
    case OpKind::VUnary:
    case OpKind::VMovImm:
    case OpKind::VSel:
    case OpKind::VRint:
    case OpKind::VCmp:
    case OpKind::VCvt:
      if (dp)
        fp_data<std::uint64_t>(op);
      else
        fp_data<std::uint32_t>(op);
      break;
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
      // To the FPU, the Cortex-M33 goes on while the FPU takes the second cycle.
      if (!(v8_ && op.imm == 0)) t_ += kPairExtra;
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
      if (op.b == 13 && (op.c & kWriteback) != 0 &&  // SP
          below_stack_limit(decrement ? base - bytes : base + bytes)) {
        break;
      }
      fp_transfer(decrement ? base - bytes : base, op.imm, op.a, op.kind == OpKind::VStm,
                  (op.c & kWriteback) != 0 ? op.b : kNoRegister,
                  decrement ? base - bytes : base + bytes);
      break;
    }
    default:
      break;
  }
  m4_fp_done(op, issue);
  // Both S registers in a D result become available together.
  if (dp && op.kind != OpKind::VCmp) {
    const auto cvt = static_cast<CvtKind>(op.imm & 15);
    const bool single_dest =
        op.kind == OpKind::VCvt && (cvt == CvtKind::Narrow || cvt == CvtKind::ToHalf ||
                                    (cvt == CvtKind::ToFixed && !(op.imm & kCvtPair)));
    if (!single_dest) m4_s_ready_at_[op.a + 1U] = m4_s_ready_at_[op.a];
  }
  m4_fp_latest_ = std::max({m4_fp_latest_, m4_fpu_free_at_, m4_fpscr_ready_at_,
                            m4_s_ready_at_[(op.kind == OpKind::VMovPair ? op.c : op.a) & 31]});
}

// VLSTM and VLLDM, around a call from Secure to Non-secure code, if the floating-point state is
// Secure state's. VLSTM lays the state out as an exception frame does from S0: S0 to S15,
// FPSCR, a reserved word, and S16 to S31 only with FPCCR.TS. With FPCCR.LSPEN it leaves the
// state to save late at the address, as exception entry does; otherwise it saves it at once,
// and clears what it saved. Either way CONTROL.FPCA is cleared. VLLDM loads the state back, or
// if it was never saved just clears LSPACT, and sets FPCA. All as measured on an MCXN947.
void Cpu::lazy_store(Addr addr) {
  if (!config_.fpu || !sfpa_) return;
  if (!fp_enabled()) return;
  if ((lazy_fpccr() & kFpccrLspact) != 0) {  // An exception's state is still to be saved first.
    lazy_stack();
    return;
  }
  if ((fpccr_ & kFpccrLspen) != 0) {
    fpca_ = false;
    save_late(addr, false);
    return;
  }
  const bool high = fp_high_saved();
  begin(After::LazyStore, addr, high ? 34 : 17, true);
  std::copy_n(s_.begin(), 16, transfer_.data.begin());
  transfer_.data[16] = fpscr_;
  if (high) {
    transfer_.skip = 1ULL << 17;
    std::copy_n(s_.begin() + 16, 16, transfer_.data.begin() + 18);
  }
}

void Cpu::lazy_load(Addr addr) {
  if (!config_.fpu || !sfpa_) return;
  if (!fp_enabled()) return;
  if ((fpccr_ & kFpccrLspact) != 0) {
    fpca_ = true;
    fpccr_ &= ~kFpccrLspact;  // Never saved, so still in the registers.
    return;
  }
  // If Non-secure state has a deferred save pending, flush it before overwriting registers.
  if ((lazy_fpccr() & kFpccrLspact) != 0) {
    lazy_stack();
    return;
  }
  fpca_ = true;
  begin(After::LazyLoad, addr, fp_high_saved() ? 34 : 17, false);
}

}  // namespace fluffy
