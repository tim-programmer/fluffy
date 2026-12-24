// SPDX-License-Identifier: Apache-2.0
//
// The Armv8-M Security extension: security attribution by the SAU and the system's IDAU, the
// two security states and the registers banked between them, the instructions that cross
// between the states, and the Security extension's own registers. Exception entry and return
// across the states are in cpu.cpp, with the rest of exception handling.
//
// What the MCXN947 was seen to do is noted where it decided something. See "The Security
// extension" in docs/AS-BUILT.md.
#include <algorithm>
#include <cstring>
#include <utility>

#include "core/cpu.hpp"

namespace fluffy {

namespace {

constexpr unsigned kSp = 13;
constexpr unsigned kLr = 14;

constexpr Addr kSauCtrl = 0xE000'EDD0;
constexpr Addr kSauType = 0xE000'EDD4;
constexpr Addr kSauRnr = 0xE000'EDD8;
constexpr Addr kSauRbar = 0xE000'EDDC;
constexpr Addr kSauRlar = 0xE000'EDE0;
constexpr Addr kSfsr = 0xE000'EDE4;
constexpr Addr kSfar = 0xE000'EDE8;
constexpr Addr kNsacr = 0xE000'ED8C;
constexpr Addr kItns = 0xE000'E380;
constexpr Addr kItnsEnd = 0xE000'E3C0;
constexpr unsigned kSauRegions = 8;

}  // namespace

// --- Attribution ---

// The SAU's answer, then the IDAU's, and the more secure of the two. The stretch of addresses
// with the same answer is narrowed by every region boundary on the way.
Cpu::Attribution Cpu::attribute(Addr addr) const {
  Attribution a;
  if ((addr >> 28) == 0xE) {  // Always exempt.
    a.security = Security::Exempt;
    a.low = 0xE000'0000;
    a.high = 0xEFFF'FFFF;
    return a;
  }
  if (addr < 0xE000'0000) {
    a.high = 0xDFFF'FFFF;
  } else {
    a.low = 0xF000'0000;
  }
  const auto narrow = [&](std::uint64_t first, std::uint64_t last) {
    if (addr >= first && addr <= last) {
      a.low = std::max<Addr>(a.low, static_cast<Addr>(first));
      a.high = std::min<Addr>(a.high, static_cast<Addr>(last));
      return true;
    }
    if (last < addr) a.low = std::max<Addr>(a.low, static_cast<Addr>(last + 1));
    if (first > addr) a.high = std::min<Addr>(a.high, static_cast<Addr>(first - 1));
    return false;
  };

  Security idau = Security::NonSecure;
  for (const IdauRegion& r : config_.idau) {
    if (r.size == 0) continue;
    if (narrow(r.base, std::uint64_t{r.base} + r.size - 1)) {
      idau = r.security;
      a.idau_region = r.number;
    }
  }
  if (idau == Security::Exempt) {
    a.security = Security::Exempt;
    return a;
  }

  Security sau = Security::Secure;
  if ((sau_ctrl_ & 1) == 0) {
    sau = (sau_ctrl_ & 2) != 0 ? Security::NonSecure : Security::Secure;  // ALLNS
  } else {
    unsigned matches = 0;
    for (unsigned i = 0; i < kSauRegions; ++i) {
      if ((sau_rlar_[i] & 1) == 0) continue;
      if (narrow(sau_rbar_[i] & ~0x1FU, sau_rlar_[i] | 0x1FU)) {
        ++matches;
        a.sau_region = static_cast<int>(i);
        sau = (sau_rlar_[i] & 2) != 0 ? Security::NonSecureCallable : Security::NonSecure;
      }
    }
    if (matches != 1) {  // No region, or overlapping ones: Secure.
      sau = Security::Secure;
      a.sau_region = -1;
    }
  }
  a.security = std::max(idau, sau);
  return a;
}

bool Cpu::data_allowed(Addr addr) {
  if (secure_) {
    set_data_range(0, 0xFFFF'FFFF);
    return true;
  }
  const Attribution a = attribute(addr);
  if (a.security != Security::NonSecure && a.security != Security::Exempt) return false;
  set_data_range(a.low, a.high);
  return true;
}

bool Cpu::data_secure(Addr addr) {
  if (!secure_) return false;
  if (addr < attributed_.low || addr > attributed_.high) attributed_ = attribute(addr);
  return attributed_.security != Security::NonSecure;
}

bool Cpu::can_access(Addr addr, std::size_t size, bool write) const {
  if (size == 0) return true;
  constexpr std::uint64_t kSpace = std::uint64_t{1} << 32;
  if (size > kSpace || addr > kSpace - size) return false;
  const std::uint64_t end = std::uint64_t{addr} + size;
  std::uint64_t cur = addr;
  while (cur < end) {
    const auto a32 = static_cast<Addr>(cur);
    if ((a32 >> 20) == 0xE00) return false;
    std::uint64_t step_end = end;
    if (security_ && !secure_) {
      const Attribution a = attribute(a32);
      if (a.security != Security::NonSecure && a.security != Security::Exempt) return false;
      step_end = std::min<std::uint64_t>(step_end, std::uint64_t{a.high} + 1);
    }
    if (protection_on()) {
      const Mpu::Access access = write ? Mpu::Access::Write : Mpu::Access::Read;
      const bool priv = privileged();
      for (std::uint64_t p = cur; p < step_end;) {
        if (!mpu_.allows(static_cast<Addr>(p), access, priv)) return false;
        const std::uint64_t next = (p & ~std::uint64_t{31}) + 32;
        p = std::min(next, step_end);
      }
    }
    cur = step_end;
  }
  return true;
}

// Secure code may run from Secure and Non-secure-callable memory, and Non-secure code from
// Non-secure memory. Non-secure code may enter Secure state only at an SG instruction in
// Non-secure-callable memory, which is where the change happens: SG itself then does nothing.
bool Cpu::fetch_allowed(bool allow_sg) {
  const Attribution a = attribute(pc_);
  Fault cause = Fault::InvalidEntry;
  if (a.security == Security::Exempt || (a.security == Security::NonSecure) != secure_) {
    fetch_low_ = a.low;
    fetch_high_ = a.high;
    return true;
  }
  if (secure_) {
    cause = Fault::InvalidTransition;
  } else if (a.security == Security::NonSecureCallable) {
    if (!allow_sg) {
      instruction_ = pc_;
      instruction_it_ = itstate_;
      ++t_;
      raise(cause);
      return false;
    }
    const DirectWindow* w = window(pc_);
    if (w == nullptr || std::uint64_t{pc_} + 4 > w->base + w->size) {
      // No direct window: defer SG recognition to After::Fetch over the bus.
      return true;
    }
    std::uint16_t half[2] = {0, 0};
    std::memcpy(half, w->data + (pc_ - w->base), 4);
    if (half[0] == 0xE97F && half[1] == 0xE97F && itstate_ == 0) {
      // Marks the return address as Non-secure, as the MCXN947 does.
      regs_[kLr] &= ~1U;
      switch_state(true);
      fetch_low_ = a.low;
      fetch_high_ = a.high;
      return true;
    }
  }
  instruction_ = pc_;
  instruction_it_ = itstate_;
  ++t_;
  raise(cause);
  return false;
}

// --- The two states ---

// Exchanges the registers of the current state with the other's.
void Cpu::switch_state(bool secure) {
  if (secure == secure_ || !security_) return;
  Banked& b = other_;
  const std::uint32_t msp = process_stack_ ? other_sp_ : regs_[kSp];
  const std::uint32_t psp = process_stack_ ? regs_[kSp] : other_sp_;
  const bool spsel = spsel_;
  spsel_ = b.spsel;
  process_stack_ = spsel_ && !handler_mode();
  regs_[kSp] = process_stack_ ? b.psp : b.msp;
  other_sp_ = process_stack_ ? b.msp : b.psp;
  b.msp = msp;
  b.psp = psp;
  b.spsel = spsel;
  std::swap(unprivileged_thread_, b.unprivileged_thread);
  std::swap(primask_, b.primask);
  std::swap(basepri_, b.basepri);
  std::swap(faultmask_, b.faultmask);
  std::swap(msplim_, b.msplim);
  std::swap(psplim_, b.psplim);
  std::swap(vtor_, b.vtor);
  std::swap(ccr_, b.ccr);
  std::swap(cpacr_, b.cpacr);
  std::swap(mmfar_, b.mmfar);
  std::swap(fpdscr_, b.fpdscr);
  const std::uint32_t fpccr = fpccr_ & kFpccrBanked;
  fpccr_ = (fpccr_ & ~kFpccrBanked) | b.fpccr;
  b.fpccr = fpccr;
  std::swap(sleep_on_exit_, b.sleep_on_exit);
  std::swap(send_event_on_pend_, b.send_event_on_pend);
  std::swap(mpu_, b.mpu);
  constexpr std::uint32_t kBankedCfsr = 0xFFFF'00FFU;  // MMFSR and UFSR
  const std::uint32_t cfsr = cfsr_ & kBankedCfsr;
  cfsr_ = (cfsr_ & ~kBankedCfsr) | b.cfsr;
  b.cfsr = cfsr;
  secure_ = secure;
  forget_attribution();
  if (secure_) {
    set_data_range(0, 0xFFFF'FFFF);
  }
  prefetched_ = kNotPrefetched;
  attention_ = true;
}

// MemManage and UsageFault go to the state the fault happened in. The rest of the faults go to
// Secure state, unless AIRCR.BFHFNMINS sends BusFault to Non-secure state.
unsigned Cpu::fault_instance(unsigned number) const {
  if (!security_) return number;
  return exception::instance(number, secure_ || !exception::banked(number) ||
                                         number == exception::kHardFault);
}

std::uint32_t Cpu::exc_return(bool fp_frame, bool from_secure, bool to_secure, bool dcrs) const {
  // Without the Security extension, ES and S are clear.
  if (!security_) from_secure = to_secure = false;
  return 0xFFFF'FF80U | (from_secure ? 0x40U : 0U) | (dcrs ? 0x20U : 0U) |
         (fp_frame ? 0U : 0x10U) | (handler_mode() ? 0U : 8U) | (process_stack_ ? 4U : 0U) |
         (to_secure ? 1U : 0U);
}

// BLXNS to Non-secure code: the return address and part of the program status go on the
// Secure stack, where FNC_RETURN finds them. In Handler mode, IPSR shows 1 meanwhile.
void Cpu::non_secure_call(std::uint32_t target) {
  const std::uint32_t sp = regs_[kSp] - 8;
  if (below_stack_limit(sp)) return;
  begin(After::NonSecureCall, sp, 2, true);
  transfer_.data[0] = pc_ | 1;
  transfer_.data[1] = ipsr_visible() | (sfpa_ ? kRetpsrSfpa : 0);
  transfer_.registers = target;
}

// A Non-secure branch to FNC_RETURN: back to Secure state, with those two words.
void Cpu::function_return() {
  switch_state(true);
  begin(After::FunctionReturn, regs_[kSp], 2, false);
}

// Before a tail-chain to `number`. Changes EXC_RETURN for the new handler's state, and moves to
// that state. From a Secure frame to a Non-secure handler, the additional state context must be
// stacked first if it is not already: returns true if that has begun.
bool Cpu::tail_chain_state(unsigned number, std::uint32_t& value) {
  if (!security_) return false;
  const bool to_secure = targets_secure(number);
  const bool secure_frame = (value & 0x40) != 0;
  const bool stacked = secure_frame && ((value & 1) == 0 || (value & 0x20) == 0);
  value = (value & ~0x21U) | (to_secure ? 1U : 0U) | (to_secure && stacked ? 0U : 0x20U);
  if (!to_secure && secure_frame && !stacked && secure_) {
    const bool process = (value & 0xC) == 0xC;
    const Addr frame = (process ? other_sp_ : regs_[kSp]) - 0x28;
    begin(After::StackExtra, frame, 10, true);
    transfer_.data[0] = (value & 0x10) != 0 ? 0xFEFA'125BU : 0xFEFA'125AU;
    std::copy_n(regs_.begin() + 4, 8, transfer_.data.begin() + 2);
    transfer_.skip = 2;  // The word after the signature.
    transfer_.registers = process ? 1 : 0;
    return true;
  }
  switch_state(to_secure);
  return false;
}

// --- Special registers ---

// MRS of MSP_NS, PSP_NS, MSPLIM_NS, PSPLIM_NS, PRIMASK_NS, BASEPRI_NS, FAULTMASK_NS,
// CONTROL_NS and SP_NS: only Secure privileged code sees them.
std::uint32_t Cpu::read_banked_special(std::uint32_t number) const {
  if (!security_ || !secure_ || !privileged()) return 0;
  const Banked& b = other_;
  switch (number & 0x7F) {
    case 8:
      return b.msp;
    case 9:
      return b.psp;
    case 10:
      return b.msplim;
    case 11:
      return b.psplim;
    case 16:
      return b.primask ? 1 : 0;
    case 17:
      return b.basepri;
    case 19:
      return b.faultmask ? 1 : 0;
    case 20:  // FPCA is not banked.
      return (b.unprivileged_thread ? 1U : 0U) | (b.spsel ? 2U : 0U) | (fpca_ ? 4U : 0U);
    case 24:
      return b.spsel ? b.psp : b.msp;
    default:
      return 0;
  }
}

void Cpu::write_banked_special(std::uint32_t number, std::uint32_t value) {
  if (!security_ || !secure_ || !privileged()) return;
  Banked& b = other_;
  switch (number & 0x7F) {
    case 8:
      b.msp = value & ~3U;
      break;
    case 9:
      b.psp = value & ~3U;
      break;
    case 10:
      b.msplim = value & ~7U;
      break;
    case 11:
      b.psplim = value & ~7U;
      break;
    case 16:
      b.primask = (value & 1) != 0;
      break;
    case 17:
      b.basepri = static_cast<std::uint8_t>(value & nvic_.priority_mask());
      break;
    case 19:
      b.faultmask = (value & 1) != 0;
      break;
    case 20:
      b.unprivileged_thread = (value & 1) != 0;
      b.spsel = (value & 2) != 0;
      fpca_ = config_.fpu && (value & 4) != 0;
      break;
    case 24:
      (b.spsel ? b.psp : b.msp) = value & ~3U;
      break;
    default:
      break;
  }
  attention_ = true;
}

// --- Registers ---

// The SAU, SFSR, SFAR, NSACR and ITNS, which Non-secure code reads as zero.
bool Cpu::security_read(Addr addr, std::uint32_t& value) {
  const bool itns = addr >= kItns && addr < kItnsEnd;
  if (!itns && (addr < kSauCtrl || addr > kSfar) && addr != kNsacr) return false;
  value = 0;
  if (!secure_) return true;
  if (itns) {
    value = nvic_.irqs_non_secure((addr - kItns) / 4);
    return true;
  }
  switch (addr) {
    case kSauCtrl:
      value = sau_ctrl_;
      break;
    case kSauType:
      value = kSauRegions;
      break;
    case kSauRnr:
      value = sau_rnr_;
      break;
    case kSauRbar:
      value = sau_rbar_[sau_rnr_];
      break;
    case kSauRlar:
      value = sau_rlar_[sau_rnr_];
      break;
    case kSfsr:
      value = sfsr_;
      break;
    case kSfar:
      value = sfar_;
      break;
    case kNsacr:
      value = nsacr_;
      break;
    default:
      break;
  }
  return true;
}

bool Cpu::security_write(Addr addr, std::uint32_t data, std::uint32_t lanes) {
  const bool itns = addr >= kItns && addr < kItnsEnd;
  if (!itns && (addr < kSauCtrl || addr > kSfar) && addr != kNsacr) return false;
  if (!secure_) return true;
  if (itns) {
    const unsigned first = exception::kFirstIrq + (addr - kItns) / 4 * 32;
    const std::uint32_t old = nvic_.irqs_non_secure((addr - kItns) / 4);
    const std::uint32_t value = (old & ~lanes) | (data & lanes);
    for (unsigned i = 0; i < 32 && first + i < exception::kNonSecure; ++i) {
      if (((old ^ value) >> i & 1) != 0) nvic_.set_non_secure(first + i, (value >> i & 1) != 0);
    }
    return true;
  }
  const auto merge = [&](std::uint32_t old) { return (old & ~lanes) | (data & lanes); };
  switch (addr) {
    case kSauCtrl:
      sau_ctrl_ = merge(sau_ctrl_) & 3;
      break;
    case kSauRnr:
      sau_rnr_ = merge(sau_rnr_) & (kSauRegions - 1);
      break;
    case kSauRbar:
      sau_rbar_[sau_rnr_] = merge(sau_rbar_[sau_rnr_]) & ~0x1FU;
      break;
    case kSauRlar:
      sau_rlar_[sau_rnr_] = merge(sau_rlar_[sau_rnr_]) & ~0x1CU;
      break;
    case kSfsr:  // Write one to clear.
      sfsr_ &= ~(data & lanes);
      break;
    case kSfar:
      sfar_ = merge(sfar_);
      break;
    case kNsacr:  // CP10 and CP11, and coprocessors 0 to 7 if there is an interface for them.
      nsacr_ = merge(nsacr_) & (0xC00U | config_.coprocessors);
      break;
    default:
      break;
  }
  forget_attribution();
  if (secure_) {
    set_data_range(0, 0xFFFF'FFFF);
  }
  return true;
}

}  // namespace fluffy
