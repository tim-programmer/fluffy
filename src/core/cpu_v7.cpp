// SPDX-License-Identifier: Apache-2.0
//
// What only Armv7-M has, following the Armv7-M Architecture Reference Manual (DDI 0403):
// the 32-bit instructions of chapter A7, including the DSP extension; unaligned, exclusive,
// unprivileged and bit-banded accesses; configurable faults (B1.5); and the system
// registers of B3 that the Cortex-M0+ lacks, with the DWT cycle counter (C1.8).
//
// Timing is the Cortex-M0+'s, except that multiplies with accumulate and divides take longer,
// as the Cortex-M4 Technical Reference Manual says. Milestone 7 makes it exact.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <utility>

#include "core/cpu.hpp"

namespace fluffy {
namespace {

constexpr unsigned kSp = 13;

constexpr Cycle kBranchExtra = 1;
constexpr std::uint8_t kLoadPcExtra = 2;
// A branch to an address from a register, or one not decoded early, such as CBZ: 3 cycles.
constexpr Cycle kRefillExtra = 2;
constexpr Cycle kTableExtra = 4;  // TBB and TBH, after the load: 6 cycles in all.
// From a store to the system registers to the core acting on it, as measured on an nRF52840.
constexpr Cycle kWriteRecognitionDelay = 1;
constexpr Cycle kUnmaskDelay = 1;

constexpr Addr kIctr = 0xE000'E004;
constexpr Addr kSystControl = 0xE000'E010;
constexpr Addr kSystReload = 0xE000'E014;
constexpr Addr kSystCurrent = 0xE000'E018;
constexpr Addr kIser = 0xE000'E100;
constexpr Addr kIcer = 0xE000'E180;
constexpr Addr kIspr = 0xE000'E200;
constexpr Addr kIcpr = 0xE000'E280;
constexpr Addr kIabr = 0xE000'E300;
constexpr Addr kIpr = 0xE000'E400;
constexpr Addr kIprEnd = 0xE000'E4F0;
constexpr Addr kCpuid = 0xE000'ED00;
constexpr Addr kIcsr = 0xE000'ED04;
constexpr Addr kVtor = 0xE000'ED08;
constexpr Addr kAircr = 0xE000'ED0C;
constexpr Addr kScr = 0xE000'ED10;
constexpr Addr kCcr = 0xE000'ED14;
constexpr Addr kShpr1 = 0xE000'ED18;
constexpr Addr kShpr3 = 0xE000'ED20;
constexpr Addr kShcsr = 0xE000'ED24;
constexpr Addr kCfsr = 0xE000'ED28;
constexpr Addr kHfsr = 0xE000'ED2C;
constexpr Addr kDfsr = 0xE000'ED30;
constexpr Addr kMmfar = 0xE000'ED34;
constexpr Addr kBfar = 0xE000'ED38;
constexpr Addr kMpu = 0xE000'ED90;
constexpr Addr kDemcr = 0xE000'EDFC;
constexpr Addr kStir = 0xE000'EF00;
constexpr Addr kDwtControl = 0xE000'1000;
constexpr Addr kDwtCycles = 0xE000'1004;
constexpr Addr kCpacr = 0xE000'ED88;
constexpr Addr kFpccr = 0xE000'EF34;
constexpr Addr kFpcar = 0xE000'EF38;
constexpr Addr kFpdscr = 0xE000'EF3C;
constexpr Addr kMvfr0 = 0xE000'EF40;
constexpr Addr kMvfr1 = 0xE000'EF44;

constexpr std::uint32_t kAircrKey = 0x05FA;
constexpr std::uint32_t kCcrWritable = 0x31B;
constexpr std::uint32_t kCcrUserPend = 1U << 1;
constexpr std::uint32_t kCcrUnalignTrap = 1U << 3;
constexpr std::uint32_t kCcrDivideTrap = 1U << 4;
constexpr std::uint32_t kHfsrForced = 1U << 30;

constexpr bool is_private(Addr addr) { return (addr >> 20) == 0xE00; }

constexpr bool is_bit_band(Addr addr) {
  return addr - 0x2200'0000U < 0x0200'0000U || addr - 0x4200'0000U < 0x0200'0000U;
}

constexpr std::uint32_t sign_extend(std::uint32_t value, unsigned bits) {
  const std::uint32_t sign = 1U << (bits - 1);
  return ((value & ((sign << 1) - 1)) ^ sign) - sign;
}

constexpr std::int32_t low_half(std::uint32_t value) {
  return static_cast<std::int16_t>(value & 0xFFFF);
}
constexpr std::int32_t high_half(std::uint32_t value) {
  return static_cast<std::int16_t>(value >> 16);
}

struct Shifted {
  std::uint32_t value;
  bool carry;
};

// Shift_C, for an amount from 0 to 255. Type 4 is RRX.
Shifted shift_c(std::uint32_t value, unsigned type, std::uint32_t amount, bool carry) {
  if (amount == 0 && type != 4) return {value, carry};
  switch (type) {
    case 0:
      if (amount < 32) return {value << amount, (value >> (32 - amount) & 1) != 0};
      return {0, amount == 32 && (value & 1) != 0};
    case 1:
      if (amount < 32) return {value >> amount, (value >> (amount - 1) & 1) != 0};
      return {0, amount == 32 && (value >> 31) != 0};
    case 2: {
      const auto s = static_cast<std::int32_t>(value);
      if (amount < 32) {
        return {static_cast<std::uint32_t>(s >> amount), (value >> (amount - 1) & 1) != 0};
      }
      return {static_cast<std::uint32_t>(s >> 31), (value >> 31) != 0};
    }
    case 3: {
      const std::uint32_t rotated = std::rotr(value, static_cast<int>(amount % 32));
      return {rotated, (rotated >> 31) != 0};
    }
    default:
      return {(carry ? 0x8000'0000U : 0U) | value >> 1, (value & 1) != 0};
  }
}

// Signed saturation to a width from 1 to 32 bits.
std::int64_t signed_saturate(std::int64_t value, unsigned bits, bool& saturated) {
  const std::int64_t max = (std::int64_t{1} << (bits - 1)) - 1;
  const std::int64_t min = -(std::int64_t{1} << (bits - 1));
  if (value > max) {
    saturated = true;
    return max;
  }
  if (value < min) {
    saturated = true;
    return min;
  }
  return value;
}

// Unsigned saturation to a width from 0 to 31 bits.
std::int64_t unsigned_saturate(std::int64_t value, unsigned bits, bool& saturated) {
  const std::int64_t max = (std::int64_t{1} << bits) - 1;
  if (value > max) {
    saturated = true;
    return max;
  }
  if (value < 0) {
    saturated = true;
    return 0;
  }
  return value;
}

// Parallel addition and subtraction (A5.3.13 to A5.3.15). Operations: 0 ADD8, 1 ADD16,
// 2 ASX, 4 SUB8, 5 SUB16, 6 SAX. Prefixes: 0 S, 1 Q, 2 SH, 3 U, 4 UQ, 5 UH. Only S and U
// set the GE bits.
std::uint32_t parallel(unsigned operation, unsigned prefix, std::uint32_t n, std::uint32_t m,
                       std::uint8_t& ge) {
  const bool sign = prefix < 3;
  const unsigned variant = prefix % 3;
  const bool bytes = operation == 0 || operation == 4;
  const unsigned width = bytes ? 8 : 16;
  const unsigned lanes = bytes ? 4 : 2;
  const std::uint32_t mask = (1U << width) - 1;
  const auto lane = [&](std::uint32_t x, unsigned i) -> std::int64_t {
    const std::uint32_t v = x >> (i * width) & mask;
    return sign ? static_cast<std::int32_t>(sign_extend(v, width)) : std::int64_t{v};
  };
  std::uint32_t result = 0;
  unsigned flags = 0;
  for (unsigned i = 0; i < lanes; ++i) {
    bool add = operation < 3 ? true : false;
    unsigned j = i;
    if (operation == 2) {  // ASX: subtract the top half from the bottom, add the other way.
      add = i == 1;
      j = 1 - i;
    } else if (operation == 6) {  // SAX
      add = i == 0;
      j = 1 - i;
    }
    std::int64_t r = add ? lane(n, i) + lane(m, j) : lane(n, i) - lane(m, j);
    const bool greater = sign || !add ? r >= 0 : r >= (std::int64_t{1} << width);
    bool ignored = false;
    if (variant == 1) {
      r = sign ? signed_saturate(r, width, ignored) : unsigned_saturate(r, width, ignored);
    } else if (variant == 2) {
      r >>= 1;
    }
    result |= (static_cast<std::uint32_t>(r) & mask) << (i * width);
    if (greater) flags |= (bytes ? 1U : 3U) << (i * (bytes ? 1 : 2));
  }
  if (variant == 0) ge = static_cast<std::uint8_t>(flags);
  return result;
}

}  // namespace

// --- Faults ---

unsigned Cpu::record(Fault cause, Addr addr) {
  switch (cause) {
    case Fault::Undefined:
      cfsr_ |= 1U << 16;
      return exception::kUsageFault;
    case Fault::InvalidState:
      cfsr_ |= 1U << 17;
      return exception::kUsageFault;
    case Fault::InvalidPc:
      cfsr_ |= 1U << 18;
      return exception::kUsageFault;
    case Fault::NoCoprocessor:
      cfsr_ |= 1U << 19;
      return exception::kUsageFault;
    case Fault::Unaligned:
      cfsr_ |= 1U << 24;
      return exception::kUsageFault;
    case Fault::DivideByZero:
      cfsr_ |= 1U << 25;
      return exception::kUsageFault;
    case Fault::InstructionAccess:
      cfsr_ |= 1U << 0;
      return exception::kMemManage;
    case Fault::DataAccess:
      cfsr_ |= 1U << 1 | 1U << 7;  // With MMFAR valid.
      mmfar_ = addr;
      return exception::kMemManage;
    case Fault::UnstackAccess:
      cfsr_ |= 1U << 3;
      return exception::kMemManage;
    case Fault::StackAccess:
      cfsr_ |= 1U << 4;
      return exception::kMemManage;
    case Fault::InstructionBus:
      cfsr_ |= 1U << 8;
      return exception::kBusFault;
    case Fault::DataBus:
      cfsr_ |= 1U << 9 | 1U << 15;  // Precise, with BFAR valid.
      bfar_ = addr;
      return exception::kBusFault;
    case Fault::UnstackBus:
      cfsr_ |= 1U << 11;
      return exception::kBusFault;
    case Fault::StackBus:
      cfsr_ |= 1U << 12;
      return exception::kBusFault;
    case Fault::LazyAccess:
      cfsr_ |= 1U << 5;  // MLSPERR
      return exception::kMemManage;
    case Fault::LazyBus:
      cfsr_ |= 1U << 13;  // LSPERR
      return exception::kBusFault;
    case Fault::Breakpoint:
      hfsr_ |= 1U << 31;  // DEBUGEVT
      dfsr_ |= 1U << 1;   // BKPT
      return exception::kHardFault;
  }
  return exception::kHardFault;
}

// A fault that is disabled, or that cannot preempt what is running, becomes a HardFault.
void Cpu::take_fault(unsigned number) {
  if (number != exception::kHardFault &&
      (!nvic_.enabled(number) || nvic_.group(nvic_.priority(number)) >= execution_priority())) {
    hfsr_ |= kHfsrForced;
    number = exception::kHardFault;
  }
  if (number == exception::kHardFault) {
    escalate();
    return;
  }
  nvic_.pend(number, t_);
  attention_ = true;
}

void Cpu::raise(Fault cause, Addr addr) {
  if (!v7_) {
    fault();
    return;
  }
  const unsigned number = record(cause, addr);
  pc_ = instruction_;
  itstate_ = instruction_it_;
  take_fault(number);
}

Cpu::Fault Cpu::transfer_fault() const {
  const Transfer& x = transfer_;
  const bool mpu = x.failure == Failure::Mpu;
  switch (x.after) {
    case After::Fetch:
      return mpu ? Fault::InstructionAccess : Fault::InstructionBus;
    case After::Unstack:
      return mpu ? Fault::UnstackAccess : Fault::UnstackBus;
    case After::LazyStack:
      return mpu ? Fault::LazyAccess : Fault::LazyBus;
    default:
      if (x.failure == Failure::Unaligned) return Fault::Unaligned;
      return mpu ? Fault::DataAccess : Fault::DataBus;
  }
}

// --- Memory ---

void Cpu::loaded(unsigned reg, std::uint32_t data, std::uint32_t size, bool sign, unsigned flags) {
  if (sign && size < 4) data = sign_extend(data, size * 8);
  if ((flags & kTable) != 0) {
    pc_ = instruction_ + 4 + data * 2;
    refill(kTableExtra);
    m4_pending_ |= kM4CheckTarget;
    return;
  }
  if (reg != 15) {
    regs_[reg] = data;
    return;
  }
  if (returns_from_exception(data)) {
    t_ += kBranchExtra;
  } else {
    refill(kLoadPcExtra);
    m4_pending_ |= kM4CheckTarget;
  }
  branch_exchange(data);
}

void Cpu::access_v7(Addr addr, std::uint32_t size, unsigned flags, unsigned reg, unsigned writeback,
                    std::uint32_t written) {
  const bool write = (flags & kWrite) != 0;
  const bool sign = (flags & kSignExtend) != 0;
  const bool aligned = (addr & (size - 1)) == 0;
  if (!aligned && ((flags & kAligned) != 0 || (ccr_ & kCcrUnalignTrap) != 0)) {
    ++t_;
    raise(Fault::Unaligned);
    return;
  }
  // Its address phase is in the data phase of the load or store before it.
  if (m4_pipelines(addr)) --t_;
  // Whether the next load or store may overlap this one.
  const bool overlappable = write || (reg != 15 && (flags & kTable) == 0);
  const unsigned loaded_reg = write ? kNoRegister : reg;
  const bool privileged_access = privileged() && (flags & kUnprivileged) == 0;
  std::uint32_t data = 0;
  if (write) data = size == 4 ? regs_[reg] : regs_[reg] & ((1U << (size * 8)) - 1);

  if (is_private(addr)) {
    // This may reset the whole system, which must be at this exact cycle first.
    if (write && (addr & ~3U) == kAircr && t_ - 1 != advance_start_) {
      --t_;
      again();
      yield_ = true;
      return;
    }
    const bool done = aligned && system_access_v7(addr, size, write, privileged_access, data);
    ++t_;
    if (!done) {
      raise(Fault::DataBus, addr);
      return;
    }
    if (writeback != kNoRegister) regs_[writeback] = written;
    if (overlappable) m4_accessed(write, addr, loaded_reg);
    if (!write) loaded(reg, data, size, sign, flags);
    return;
  }
  if (watching_) watch(addr, size, write);
  if (mpu_.enabled() &&
      !permitted(addr, write ? MpuV6::Access::Write : MpuV6::Access::Read, privileged_access)) {
    ++t_;
    raise(Fault::DataAccess, addr);
    return;
  }
  if (config_.bitband && is_bit_band(addr)) {
    if (!aligned) {
      ++t_;
      raise(Fault::DataBus, addr);
      return;
    }
    bit_band(addr, size, write, reg);
    if (phase_ == Phase::Transferring) {
      transfer_.writeback = static_cast<std::uint8_t>(writeback);
      transfer_.written = written;
    } else if (writeback != kNoRegister) {
      regs_[writeback] = written;
    }
    return;
  }
  if (direct(addr, size, write, data)) {
    // Made as aligned pieces: two halfwords, or a byte, a halfword and a byte, for a word;
    // two bytes for a halfword.
    if (!aligned) t_ += size == 4 && (addr & 1) != 0 ? 2 : 1;
    if (writeback != kNoRegister) regs_[writeback] = written;
    if (overlappable) m4_accessed(write, addr, loaded_reg);
    if (!write) loaded(reg, data, size, sign, flags);
    return;
  }
  const After after = write ? After::Store : (flags & kTable) != 0 ? After::Table : After::Load;
  begin(after, addr, aligned ? 1 : size, write);
  transfer_.user = (flags & kUnprivileged) != 0;
  transfer_.sign = sign;
  transfer_.registers = reg;
  transfer_.writeback = static_cast<std::uint8_t>(writeback);
  transfer_.written = written;
  if (aligned) {
    transfer_.size = static_cast<AccessSize>(size);
    transfer_.data[0] = data;
  } else {  // One byte at a time.
    transfer_.size = AccessSize::Byte;
    for (unsigned i = 0; i < size; ++i) transfer_.data[i] = data >> (8 * i) & 0xFF;
  }
}

// An access to a bit-band alias: each word there stands for one bit of the region below.
// The bit is read, or read, changed and written back, with an access of the same size.
void Cpu::bit_band(Addr addr, std::uint32_t size, bool write, unsigned reg) {
  const Addr byte = (addr & 0xF000'0000U) + ((addr & 0x01FF'FFFFU) >> 5);
  const Addr target = byte & ~(size - 1);
  const auto bit = static_cast<std::uint8_t>((byte - target) * 8 + (addr >> 2 & 7));
  const std::uint32_t value = regs_[reg] & 1;
  std::uint32_t data = 0;
  if (direct(target, size, false, data)) {
    if (!write) {
      loaded(reg, data >> bit & 1, 4, false, 0);
      return;
    }
    data = (data & ~(1U << bit)) | value << bit;
    std::uint32_t copy = data;
    if (direct(target, size, true, copy)) return;
    begin(After::Store, target, 1, true);
    transfer_.size = static_cast<AccessSize>(size);
    transfer_.data[0] = data;
    return;
  }
  begin(write ? After::BitBandStore : After::BitBandLoad, target, 1, false);
  transfer_.size = static_cast<AccessSize>(size);
  transfer_.bit = bit;
  transfer_.registers = write ? value : reg;
}

// --- Instructions ---

void Cpu::execute_v7(const Op& op) {
  const std::uint32_t pc = instruction_ + 4;  // As seen by the instruction.
  if (is_wide_kind(op)) pc_ = instruction_ + 4;
  if (op.kind >= OpKind::VUdf && op.kind <= OpKind::VStm) {
    execute_fp(op);
    return;
  }
  const auto read = [&](unsigned n) { return n == 15 ? pc : regs_[n]; };
  const auto write = [&](unsigned n, std::uint32_t value) {
    regs_[n] = n == kSp ? value & ~3U : value;
  };
  const auto branch = [&](std::uint32_t target) {  // B.W and B<c>.W, decoded early.
    pc_ = target;
    refill(kBranchExtra);
    m4_check_early_target();
  };
  const bool s = (op.c & kS) != 0;
  const auto logical = [&](std::uint32_t value, bool carry) {
    if (s) {
      set_nz(value);
      flag_c_ = carry;
    }
    return value;
  };
  const auto arithmetic = [&](std::uint32_t a, std::uint32_t b, std::uint32_t carry) {
    return s ? add(a, b, carry) : a + b + carry;
  };
  // The 16 data processing operations, in OpKind order from AND to CMP. Comparisons and
  // tests write no register.
  const auto data_processing = [&](unsigned index, std::uint32_t n, std::uint32_t m, bool carry) {
    std::uint32_t result = 0;
    switch (index) {
      case 0:
        result = logical(n & m, carry);
        break;
      case 1:
        result = logical(n & ~m, carry);
        break;
      case 2:
        result = logical(n | m, carry);
        break;
      case 3:
        result = logical(n | ~m, carry);
        break;
      case 4:
        result = logical(n ^ m, carry);
        break;
      case 5:
        result = arithmetic(n, m, 0);
        break;
      case 6:
        result = arithmetic(n, m, flag_c_ ? 1 : 0);
        break;
      case 7:
        result = arithmetic(n, ~m, flag_c_ ? 1 : 0);
        break;
      case 8:
        result = arithmetic(n, ~m, 1);
        break;
      case 9:
        result = arithmetic(~n, m, 1);
        break;
      case 10:
        result = logical(m, carry);
        break;
      case 11:
        result = logical(~m, carry);
        break;
      case 12:
        set_nz(n & m);
        flag_c_ = carry;
        return;
      case 13:
        set_nz(n ^ m);
        flag_c_ = carry;
        return;
      case 14:
        add(n, m, 0);
        return;
      default:
        add(n, ~m, 1);
        return;
    }
    write(op.a, result);
  };

  switch (op.kind) {
    case OpKind::Cbz:  // Unlike B, it is not decoded early, so it refills: 3 cycles taken.
      if ((regs_[op.a] == 0) == (op.c == 0)) {
        pc_ = pc + op.imm;
        refill(kRefillExtra);
        m4_pending_ |= kM4CheckTarget;
      }
      break;
    case OpKind::It:
      if (t_ - 1 == m4_fold_it_at_) --t_;  // Folded into the instruction before.
      itstate_ = static_cast<std::uint8_t>(op.imm);
      break;
    case OpKind::CpsV7:
      if (privileged()) {
        const bool disable = (op.imm & 1) != 0;
        if ((op.imm & 2) != 0) {
          primask_ = disable;
          if (!disable) unmasked_at_ = t_ + kUnmaskDelay;
        }
        if ((op.imm & 4) != 0) {
          // FAULTMASK cannot be set by NMI or HardFault handlers.
          faultmask_ = disable && (faultmask_ || execution_priority() > -1);
        }
        attention_ = true;
      }
      break;
    case OpKind::Udf:
      raise(Fault::Undefined);
      break;
    case OpKind::NoCoprocessor:
      raise(Fault::NoCoprocessor);
      break;
    case OpKind::Clrex:
      exclusive_ = false;
      break;
    case OpKind::Hint:
      break;

    case OpKind::AndImm:
    case OpKind::BicImm:
    case OpKind::OrrImm:
    case OpKind::OrnImm:
    case OpKind::EorImm:
    case OpKind::AddImmW:
    case OpKind::AdcImm:
    case OpKind::SbcImm:
    case OpKind::SubImmW:
    case OpKind::RsbImm:
    case OpKind::MovImmW:
    case OpKind::MvnImm:
    case OpKind::TstImm:
    case OpKind::TeqImm:
    case OpKind::CmnImmW:
    case OpKind::CmpImmW: {
      const bool carry = (op.c & kCarry) != 0 ? (op.imm >> 31) != 0 : flag_c_;
      data_processing(static_cast<unsigned>(op.kind) - static_cast<unsigned>(OpKind::AndImm),
                      read(op.b), op.imm, carry);
      break;
    }
    case OpKind::AndShift:
    case OpKind::BicShift:
    case OpKind::OrrShift:
    case OpKind::OrnShift:
    case OpKind::EorShift:
    case OpKind::AddShift:
    case OpKind::AdcShift:
    case OpKind::SbcShift:
    case OpKind::SubShift:
    case OpKind::RsbShift:
    case OpKind::MovShift:
    case OpKind::MvnShift:
    case OpKind::TstShift:
    case OpKind::TeqShift:
    case OpKind::CmnShift:
    case OpKind::CmpShift: {
      const Shifted m = shift_c(regs_[op.imm & 0xF], op.imm >> 8 & 0xFF, op.imm >> 16, flag_c_);
      data_processing(static_cast<unsigned>(op.kind) - static_cast<unsigned>(OpKind::AndShift),
                      read(op.b), m.value, m.carry);
      break;
    }
    case OpKind::ShiftRegW: {
      const Shifted r = shift_c(regs_[op.b], op.imm >> 8, regs_[op.imm & 0xF] & 0xFF, flag_c_);
      logical(r.value, r.carry);
      regs_[op.a] = r.value;
      break;
    }
    case OpKind::AddWide:
      write(op.a, (op.b == 15 ? pc & ~3U : regs_[op.b]) + op.imm);
      break;
    case OpKind::SubWide:
      write(op.a, (op.b == 15 ? pc & ~3U : regs_[op.b]) - op.imm);
      break;
    case OpKind::Movw:
      regs_[op.a] = op.imm;
      break;
    case OpKind::Movt:
      regs_[op.a] = (regs_[op.a] & 0xFFFF) | op.imm << 16;
      break;

    case OpKind::Ssat:
    case OpKind::Usat: {
      const std::uint32_t bits = op.imm & 0xFF;
      const std::uint32_t operand =
          shift_c(regs_[op.b], op.imm >> 8 & 0xFF, op.imm >> 16, false).value;
      bool saturated = false;
      const std::int64_t value = static_cast<std::int32_t>(operand);
      const std::int64_t result = op.kind == OpKind::Ssat
                                      ? signed_saturate(value, bits, saturated)
                                      : unsigned_saturate(value, bits, saturated);
      regs_[op.a] = static_cast<std::uint32_t>(result);
      if (saturated) flag_q_ = true;
      break;
    }
    case OpKind::Ssat16:
    case OpKind::Usat16: {
      bool saturated = false;
      std::uint32_t result = 0;
      for (unsigned i = 0; i < 2; ++i) {
        const std::int64_t half = i == 0 ? low_half(regs_[op.b]) : high_half(regs_[op.b]);
        const std::int64_t r = op.kind == OpKind::Ssat16
                                   ? signed_saturate(half, op.imm, saturated)
                                   : unsigned_saturate(half, op.imm, saturated);
        result |= (static_cast<std::uint32_t>(r) & 0xFFFF) << (16 * i);
      }
      regs_[op.a] = result;
      if (saturated) flag_q_ = true;
      break;
    }
    case OpKind::Sbfx:
    case OpKind::Ubfx: {
      const std::uint32_t lsb = op.imm & 0xFF;
      const std::uint32_t width = op.imm >> 8;
      const std::uint32_t field =
          width == 32 ? regs_[op.b] : regs_[op.b] >> lsb & ((1U << width) - 1);
      regs_[op.a] = op.kind == OpKind::Sbfx ? sign_extend(field, width) : field;
      break;
    }
    case OpKind::Bfi: {
      const std::uint32_t lsb = op.imm & 0xFF;
      const std::uint32_t width = (op.imm >> 8) - lsb + 1;
      const std::uint32_t mask = (width == 32 ? ~0U : (1U << width) - 1) << lsb;
      const std::uint32_t source = op.b == 15 ? 0 : regs_[op.b];  // BFC
      regs_[op.a] = (regs_[op.a] & ~mask) | (source << lsb & mask);
      break;
    }
    case OpKind::Pkh: {
      const std::uint32_t amount = op.imm & 0xFF;
      if ((op.imm >> 8) == 0) {  // PKHBT
        regs_[op.a] =
            (regs_[op.b] & 0xFFFF) | (shift_c(regs_[op.c], 0, amount, false).value & 0xFFFF'0000);
      } else {  // PKHTB
        regs_[op.a] =
            (regs_[op.b] & 0xFFFF'0000) | (shift_c(regs_[op.c], 2, amount, false).value & 0xFFFF);
      }
      break;
    }
    case OpKind::Extend: {
      const std::uint32_t value = std::rotr(regs_[op.c], static_cast<int>((op.imm >> 8) * 8));
      const std::uint32_t base = op.b == 15 ? 0 : regs_[op.b];
      std::uint32_t result = 0;
      switch (static_cast<ExtendKind>(op.imm & 0xFF)) {
        case ExtendKind::Sxth:
          result = base + sign_extend(value, 16);
          break;
        case ExtendKind::Uxth:
          result = base + (value & 0xFFFF);
          break;
        case ExtendKind::Sxtb:
          result = base + sign_extend(value, 8);
          break;
        case ExtendKind::Uxtb:
          result = base + (value & 0xFF);
          break;
        case ExtendKind::Sxtb16:
        case ExtendKind::Uxtb16: {
          const bool sign = static_cast<ExtendKind>(op.imm & 0xFF) == ExtendKind::Sxtb16;
          const std::uint32_t low = sign ? sign_extend(value, 8) : value & 0xFF;
          const std::uint32_t high = sign ? sign_extend(value >> 16, 8) : value >> 16 & 0xFF;
          result = ((base + low) & 0xFFFF) | (((base >> 16) + high) << 16);
          break;
        }
      }
      regs_[op.a] = result;
      break;
    }

    case OpKind::MulW:
      regs_[op.a] = regs_[op.b] * regs_[op.c];
      break;
    case OpKind::Mla:  // One cycle, as measured on an nRF52840, though the TRM gives two.
      regs_[op.a] = regs_[op.b] * regs_[op.c] + regs_[op.imm];
      break;
    case OpKind::Mls:
      regs_[op.a] = regs_[op.imm] - regs_[op.b] * regs_[op.c];
      break;
    case OpKind::LongMul: {
      const unsigned high = op.imm & 0xFF;
      const auto kind = static_cast<LongKind>(op.imm >> 8 & 0xFF);
      const std::uint32_t options = op.imm >> 16;
      const std::uint32_t n = regs_[op.b];
      std::uint32_t m = regs_[op.c];
      const std::uint64_t accumulator = std::uint64_t{regs_[high]} << 32 | regs_[op.a];
      std::uint64_t result = 0;
      switch (kind) {
        case LongKind::Smull:
          result = static_cast<std::uint64_t>(std::int64_t{static_cast<std::int32_t>(n)} *
                                              static_cast<std::int32_t>(m));
          break;
        case LongKind::Umull:
          result = std::uint64_t{n} * m;
          break;
        case LongKind::Smlal:
          result =
              accumulator + static_cast<std::uint64_t>(std::int64_t{static_cast<std::int32_t>(n)} *
                                                       static_cast<std::int32_t>(m));
          break;
        case LongKind::Umlal:
          result = accumulator + std::uint64_t{n} * m;
          break;
        case LongKind::Umaal:
          result = std::uint64_t{n} * m + regs_[op.a] + regs_[high];
          break;
        case LongKind::SmlalXY: {
          const std::int64_t a = (options & 1) != 0 ? high_half(n) : low_half(n);
          const std::int64_t b = (options & 2) != 0 ? high_half(m) : low_half(m);
          result = accumulator + static_cast<std::uint64_t>(a * b);
          break;
        }
        case LongKind::Smlald:
        case LongKind::Smlsld: {
          if ((options & 1) != 0) m = std::rotr(m, 16);
          const std::int64_t low = std::int64_t{low_half(n)} * low_half(m);
          const std::int64_t top = std::int64_t{high_half(n)} * high_half(m);
          result = accumulator +
                   static_cast<std::uint64_t>(kind == LongKind::Smlald ? low + top : low - top);
          break;
        }
      }
      regs_[op.a] = static_cast<std::uint32_t>(result);
      regs_[high] = static_cast<std::uint32_t>(result >> 32);
      break;
    }
    case OpKind::Sdiv:
    case OpKind::Udiv: {
      const std::uint32_t n = regs_[op.b];
      const std::uint32_t m = regs_[op.c];
      if (m == 0) {
        if ((ccr_ & kCcrDivideTrap) != 0) {
          raise(Fault::DivideByZero);
          break;
        }
        regs_[op.a] = 0;
        ++t_;
        break;
      }
      std::uint32_t result = 0;
      if (op.kind == OpKind::Udiv) {
        result = n / m;
      } else if (n == 0x8000'0000U && m == 0xFFFF'FFFFU) {
        result = n;  // The only overflow.
      } else {
        result =
            static_cast<std::uint32_t>(static_cast<std::int32_t>(n) / static_cast<std::int32_t>(m));
      }
      regs_[op.a] = result;
      // From 2 to 12 cycles, as measured on an nRF52840: 2 if the dividend is zero, 3 if
      // the divisor is the longer, and otherwise 5 and one for every 4 bits the dividend is
      // longer. Signed division goes by the magnitudes.
      const bool sign = op.kind == OpKind::Sdiv;
      const auto magnitude = [&](std::uint32_t v) {
        return sign && static_cast<std::int32_t>(v) < 0 ? 0 - v : v;
      };
      const int longer = std::countl_zero(magnitude(m)) - std::countl_zero(magnitude(n));
      t_ += n == 0 ? 1 : longer < 0 ? 2 : 4 + static_cast<Cycle>(longer) / 4;
      break;
    }
    case OpKind::Clz:
      regs_[op.a] = static_cast<std::uint32_t>(std::countl_zero(regs_[op.c]));
      break;
    case OpKind::Rbit: {
      std::uint32_t value = regs_[op.c];
      value = (value >> 1 & 0x5555'5555U) | (value & 0x5555'5555U) << 1;
      value = (value >> 2 & 0x3333'3333U) | (value & 0x3333'3333U) << 2;
      value = (value >> 4 & 0x0F0F'0F0FU) | (value & 0x0F0F'0F0FU) << 4;
      regs_[op.a] = __builtin_bswap32(value);
      break;
    }
    case OpKind::RevW:
      regs_[op.a] = __builtin_bswap32(regs_[op.c]);
      break;
    case OpKind::Rev16W:
      regs_[op.a] = std::rotl(__builtin_bswap32(regs_[op.c]), 16);
      break;
    case OpKind::RevshW:
      regs_[op.a] = static_cast<std::uint32_t>(
          static_cast<std::int16_t>(__builtin_bswap32(regs_[op.c]) >> 16));
      break;
    case OpKind::Sel: {
      std::uint32_t result = 0;
      for (unsigned i = 0; i < 4; ++i) {
        const std::uint32_t lane = 0xFFU << (8 * i);
        result |= ((flag_ge_ >> i & 1) != 0 ? regs_[op.b] : regs_[op.c]) & lane;
      }
      regs_[op.a] = result;
      break;
    }
    case OpKind::Saturating: {
      // QADD, QDADD, QSUB and QDSUB, of Rm and (doubled) Rn.
      bool saturated = false;
      std::int64_t n = static_cast<std::int32_t>(regs_[op.b]);
      if ((op.imm & 1) != 0) n = signed_saturate(2 * n, 32, saturated);
      const std::int64_t m = static_cast<std::int32_t>(regs_[op.c]);
      const std::int64_t result = signed_saturate((op.imm & 2) != 0 ? m - n : m + n, 32, saturated);
      regs_[op.a] = static_cast<std::uint32_t>(result);
      if (saturated) flag_q_ = true;
      break;
    }
    case OpKind::Parallel:
      regs_[op.a] = parallel(op.imm & 0xF, op.imm >> 4, regs_[op.b], regs_[op.c], flag_ge_);
      break;
    case OpKind::DspMul: {
      const unsigned accumulate = op.imm & 0xFF;
      const auto kind = static_cast<DspKind>(op.imm >> 8 & 0xFF);
      const std::uint32_t options = op.imm >> 16;
      const std::uint32_t n = regs_[op.b];
      std::uint32_t m = regs_[op.c];
      const std::int64_t a = accumulate == 15 ? 0 : static_cast<std::int32_t>(regs_[accumulate]);
      std::int64_t result = 0;
      bool check = accumulate != 15;  // Whether overflow sets Q.
      switch (kind) {
        case DspKind::SmulXY: {
          const std::int64_t x = (options & 1) != 0 ? high_half(n) : low_half(n);
          const std::int64_t y = (options & 2) != 0 ? high_half(m) : low_half(m);
          result = x * y + a;
          break;
        }
        case DspKind::SmulwY: {
          const std::int64_t y = (options & 2) != 0 ? high_half(m) : low_half(m);
          result = ((std::int64_t{static_cast<std::int32_t>(n)} * y) >> 16) + a;
          break;
        }
        case DspKind::Smuad:
        case DspKind::Smusd: {
          if ((options & 1) != 0) m = std::rotr(m, 16);
          const std::int64_t low = std::int64_t{low_half(n)} * low_half(m);
          const std::int64_t top = std::int64_t{high_half(n)} * high_half(m);
          result = (kind == DspKind::Smuad ? low + top : low - top) + a;
          check = true;
          break;
        }
        case DspKind::Smmul:
        case DspKind::Smmls: {
          // Only the top half is kept, so this wraps.
          const auto product = static_cast<std::uint64_t>(
              std::int64_t{static_cast<std::int32_t>(n)} * static_cast<std::int32_t>(m));
          const auto high = static_cast<std::uint64_t>(a) << 32;
          std::uint64_t value = kind == DspKind::Smmul ? high + product : high - product;
          if ((options & 1) != 0) value += 0x8000'0000;
          result = static_cast<std::int64_t>(value) >> 32;
          check = false;
          break;
        }
      }
      if (check && (result > INT32_MAX || result < INT32_MIN)) flag_q_ = true;
      regs_[op.a] = static_cast<std::uint32_t>(result);
      break;
    }
    case OpKind::Usad8: {
      std::uint32_t sum = op.imm == 15 ? 0 : regs_[op.imm];
      for (unsigned i = 0; i < 4; ++i) {
        const auto x = static_cast<std::int32_t>(regs_[op.b] >> (8 * i) & 0xFF);
        const auto y = static_cast<std::int32_t>(regs_[op.c] >> (8 * i) & 0xFF);
        sum += static_cast<std::uint32_t>(x > y ? x - y : y - x);
      }
      regs_[op.a] = sum;
      break;
    }

    case OpKind::Tbb: {
      const std::uint32_t index = regs_[op.c];
      access_v7(read(op.b) + (op.imm != 0 ? index * 2 : index), op.imm != 0 ? 2 : 1, kTable, 15);
      break;
    }
    case OpKind::LoadW:
    case OpKind::StoreW:
    case OpKind::LoadRegW:
    case OpKind::StoreRegW: {
      const bool store = op.kind == OpKind::StoreW || op.kind == OpKind::StoreRegW;
      unsigned flags = store ? kWrite : 0;
      if ((op.c & kSigned) != 0) flags |= kSignExtend;
      if ((op.c & kUser) != 0) flags |= kUnprivileged;
      const std::uint32_t size = op.c & 7;
      if (op.kind == OpKind::LoadRegW || op.kind == OpKind::StoreRegW) {
        access_v7(regs_[op.b] + (regs_[op.imm & 0xF] << (op.imm >> 8)), size, flags, op.a);
        break;
      }
      const std::uint32_t base = op.b == 15 ? pc & ~3U : regs_[op.b];
      const std::uint32_t offset = (op.c & kAdd) != 0 ? base + op.imm : base - op.imm;
      access_v7((op.c & kIndex) != 0 ? offset : base, size, flags, op.a,
                (op.c & kWriteback) != 0 ? op.b : kNoRegister, offset);
      break;
    }
    case OpKind::LoadDual:
    case OpKind::StoreDual: {
      const bool store = op.kind == OpKind::StoreDual;
      const std::uint32_t base = op.b == 15 ? pc & ~3U : regs_[op.b];
      const std::uint32_t distance = op.imm & 0xFFFF;
      const std::uint32_t offset = (op.c & kAdd) != 0 ? base + distance : base - distance;
      const Addr addr = (op.c & kIndex) != 0 ? offset : base;
      const unsigned second = op.imm >> 16;
      if ((addr & 3) != 0) {
        ++t_;
        raise(Fault::Unaligned);
        break;
      }
      begin(store ? After::Store : After::LoadDual, addr, 2, store);
      if (watching_) watch(addr, 8, store);
      transfer_.registers = op.a | second << 4;
      transfer_.data[0] = regs_[op.a];
      transfer_.data[1] = regs_[second];
      if ((op.c & kWriteback) != 0) {
        transfer_.writeback = op.b;
        transfer_.written = offset;
      }
      break;
    }
    case OpKind::Ldrex: {
      const Addr addr = regs_[op.b] + op.imm;
      exclusive_ = true;
      exclusive_addr_ = addr;
      access_v7(addr, op.c, kAligned, op.a);
      break;
    }
    case OpKind::Strex: {
      const Addr addr = regs_[op.b] + op.imm;
      const std::uint32_t size = op.c & 7;
      if ((addr & (size - 1)) != 0) {
        ++t_;
        raise(Fault::Unaligned);
        break;
      }
      // The Cortex-M4's local monitor does not check the address: a STREX passes after any
      // LDREX. Measured on an nRF52840. QEMU checks.
      const bool pass = exclusive_;
      exclusive_ = false;
      if (!pass) {
        regs_[op.a] = 1;
        break;
      }
      access_v7(addr, size, kWrite | kAligned, op.c >> 4, op.a, 0);
      break;
    }
    case OpKind::LdmW:
    case OpKind::StmW: {
      const auto count = static_cast<unsigned>(std::popcount(op.imm));
      const std::uint32_t base = regs_[op.b];
      const bool down = (op.c & kDecrement) != 0;
      const Addr start = down ? base - count * 4 : base;
      if (op.kind == OpKind::StmW) {
        begin(After::StoreMultiple, start, count, true);
        unsigned i = 0;
        for (std::uint32_t list = op.imm; list != 0; list &= list - 1) {
          transfer_.data[i++] = regs_[static_cast<std::size_t>(std::countr_zero(list))];
        }
      } else {
        const bool to_pc = (op.imm >> 15) != 0;
        begin(to_pc ? After::Pop : After::LoadMultiple, start, count, false);
        transfer_.registers = op.imm;
        if (to_pc) transfer_.extra = kLoadPcExtra + 1;  // As POP {PC}.
      }
      transfer_.base = op.b;
      if ((op.c & kWriteback) != 0) {
        transfer_.writeback = op.b;
        transfer_.written = down ? start : base + count * 4;
      }
      break;
    }

    case OpKind::BW:
      branch(pc + op.imm);
      break;
    case OpKind::BCondW:
      if (condition(op.a)) branch(pc + op.imm);
      break;
    case OpKind::WfeW:
      if (has_event()) {
        ++t_;
        event_ = false;
      } else if (!wait_for_pending(execution_priority())) {
        phase_ = Phase::WaitingEvent;
      }
      break;
    case OpKind::WfiW:
      if (!wait_for_pending(nvic_.active_priority())) phase_ = Phase::Sleeping;
      break;
    case OpKind::SevW:
      // Other cores must be at this exact cycle first.
      yield_ = true;
      if (t_ - 1 != advance_start_) {
        --t_;
        again();
        break;
      }
      event_ = true;
      if (hooks_.send_event) hooks_.send_event();
      break;

    default:
      raise(Fault::Undefined);
      break;
  }
}

// --- Private peripherals ---

bool Cpu::system_access_v7(Addr addr, std::uint32_t size, bool write, bool privileged_access,
                           std::uint32_t& data) {
  // Unprivileged code may only write STIR, and only if CCR.USERSETMPEND allows it.
  if (!privileged_access && !(write && (addr & ~3U) == kStir && (ccr_ & kCcrUserPend) != 0)) {
    return false;
  }
  sync_systick();
  const std::uint32_t shift = (addr & 3) * 8;
  const std::uint32_t lanes = size == 4 ? ~0U : ((1U << (size * 8)) - 1) << shift;
  if (write) {
    system_write_v7(addr & ~3U, data << shift, lanes);
  } else {
    data = (system_read_v7(addr & ~3U) & lanes) >> shift;
  }
  return true;
}

// Registers that are not implemented read as zero.
std::uint32_t Cpu::system_read_v7(Addr addr) {
  if (config_.mpu && addr - kMpu < mpu_.register_bytes()) return mpu_.read(addr - kMpu);
  if (addr >= kIpr && addr < kIprEnd) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
      const int priority = nvic_.priority(exception::kFirstIrq + addr - kIpr + i);
      value |= static_cast<std::uint32_t>(priority) << (8 * i);
    }
    return value;
  }
  if (addr >= kIser && addr < kIabr + 0x20) {
    const unsigned n = (addr & 0x1F) / 4;
    switch (addr & ~0x1FU) {
      case kIser:
      case kIcer:
        return nvic_.irqs_enabled(n);
      case kIspr:
      case kIcpr:
        return nvic_.irqs_pending(n);
      case kIabr:
        return nvic_.irqs_active(n);
      default:
        return 0;
    }
  }
  if (addr >= kShpr1 && addr <= kShpr3) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
      const unsigned number = 4 + (addr - kShpr1) + i;
      value |= static_cast<std::uint32_t>(nvic_.priority(number)) << (8 * i);
    }
    return value;
  }
  switch (addr) {
    case kIctr:
      return config_.irq_count == 0 ? 0 : (config_.irq_count - 1) / 32;
    case kSystControl:
      return systick_.read_control();
    case kSystReload:
      return systick_.reload();
    case kSystCurrent:
      return systick_.current(t_);
    case kCpuid:
      return 0x410F'C241;  // Cortex-M4 r0p1.
    case kIcsr: {
      const unsigned next = nvic_.next(Nvic::kThreadPriority);
      const bool to_base = handler_mode() && nvic_.active_count() <= 1;
      return ipsr_ | (to_base ? 1U << 11 : 0U) | (next << 12) |
             (nvic_.any_irq_pending() ? 1U << 22 : 0U) |
             (nvic_.pending(exception::kSysTick) ? 1U << 26 : 0U) |
             (nvic_.pending(exception::kPendSv) ? 1U << 28 : 0U) |
             (nvic_.pending(exception::kNmi) ? 1U << 31 : 0U);
    }
    case kVtor:
      return vtor_;
    case kAircr:
      return 0xFA05'0000U | nvic_.priority_group() << 8;
    case kScr:
      return (sleep_on_exit_ ? 2U : 0U) | (deep_sleep_ ? 4U : 0U) |
             (send_event_on_pend_ ? 16U : 0U);
    case kCcr:
      return ccr_;
    case kShcsr: {
      const auto bit = [](bool on, unsigned n) { return on ? 1U << n : 0U; };
      using namespace exception;
      return bit(nvic_.active(kMemManage), 0) | bit(nvic_.active(kBusFault), 1) |
             bit(nvic_.active(kUsageFault), 3) | bit(nvic_.active(kSvCall), 7) |
             bit(nvic_.active(kDebugMonitor), 8) | bit(nvic_.active(kPendSv), 10) |
             bit(nvic_.active(kSysTick), 11) | bit(nvic_.pending(kUsageFault), 12) |
             bit(nvic_.pending(kMemManage), 13) | bit(nvic_.pending(kBusFault), 14) |
             bit(nvic_.pending(kSvCall), 15) | bit(nvic_.enabled(kMemManage), 16) |
             bit(nvic_.enabled(kBusFault), 17) | bit(nvic_.enabled(kUsageFault), 18);
    }
    case kCfsr:
      return cfsr_;
    case kHfsr:
      return hfsr_;
    case kDfsr:
      return dfsr_;
    case kMmfar:
      return mmfar_;
    case kBfar:
      return bfar_;
    case kDemcr:
      return demcr_;
    case kDwtControl:
      return 0x4000'0000U | dwt_control_;  // Four comparators.
    case kDwtCycles:
      return cycle_count();
    default:
      break;
  }
  if (config_.fpu) {
    switch (addr) {
      case kCpacr:
        return cpacr_;
      case kFpccr:
        return fpccr_;
      case kFpcar:
        return fpcar_;
      case kFpdscr:
        return fpdscr_;
      case kMvfr0:
        return 0x1011'0021;  // Single precision, with division and square root.
      case kMvfr1:
        return 0x1100'0011;  // Fused multiply-add, half precision, denormals and NaNs.
      default:
        break;
    }
  }
  return 0;
}

void Cpu::system_write_v7(Addr addr, std::uint32_t data, std::uint32_t lanes) {
  if (config_.mpu && addr - kMpu < mpu_.register_bytes()) {
    if (lanes == ~0U) mpu_.write(addr - kMpu, data);
    return;
  }
  attention_ = true;
  const Cycle written = t_ + 1;  // Writes take effect at the end of the access.
  const Cycle ready = t_ + kWriteRecognitionDelay;
  const auto byte_written = [&](unsigned i) { return (lanes >> (8 * i) & 0xFF) != 0; };
  if (addr >= kIpr && addr < kIprEnd) {
    for (unsigned i = 0; i < 4; ++i) {
      if (byte_written(i)) {
        nvic_.set_priority(exception::kFirstIrq + addr - kIpr + i, data >> (8 * i) & 0xFF, ready);
      }
    }
    return;
  }
  if (addr >= kIser && addr < kIabr) {
    const unsigned n = (addr & 0x1F) / 4;
    switch (addr & ~0x1FU) {
      case kIser:
        nvic_.enable_irqs(data, ready, n);
        break;
      case kIcer:
        nvic_.disable_irqs(data, n);
        break;
      case kIspr:
        nvic_.pend_irqs(data, ready, n);
        break;
      case kIcpr:
        nvic_.unpend_irqs(data, n);
        break;
      default:
        break;
    }
    return;
  }
  if (addr >= kShpr1 && addr <= kShpr3) {
    for (unsigned i = 0; i < 4; ++i) {
      const unsigned number = 4 + (addr - kShpr1) + i;
      const bool exists = number <= 6 || number == 11 || number == 12 || number >= 14;
      if (exists && byte_written(i)) nvic_.set_priority(number, data >> (8 * i) & 0xFF, ready);
    }
    return;
  }
  // Snapshots the cycle counter before something that may start or stop it.
  const auto hold_count = [&]() {
    cycle_count_ = cycle_count();
    counted_from_ = t_;
  };
  const auto merge = [&](std::uint32_t old, std::uint32_t writable) {
    return (old & ~(lanes & writable)) | (data & lanes & writable);
  };
  switch (addr) {
    case kSystControl:
      sync_systick(written);
      systick_.write_control(written, data);
      break;
    case kSystReload:
      sync_systick(written);
      systick_.write_reload(written, data);
      break;
    case kSystCurrent:
      sync_systick(written);
      systick_.clear_current(written);
      break;
    case kIcsr:
      if ((data >> 31 & 1) != 0) nvic_.pend(exception::kNmi, ready);
      if ((data >> 28 & 1) != 0) nvic_.pend(exception::kPendSv, ready);
      if ((data >> 27 & 1) != 0) nvic_.unpend(exception::kPendSv);
      if ((data >> 26 & 1) != 0) nvic_.pend(exception::kSysTick, ready);
      if ((data >> 25 & 1) != 0) nvic_.unpend(exception::kSysTick);
      break;
    case kVtor:
      vtor_ = merge(vtor_, ~0x7FU);
      break;
    case kAircr:
      if (lanes != ~0U || (data >> 16) != kAircrKey) break;
      nvic_.set_priority_group(data >> 8 & 7);
      if ((data & 4) != 0) {  // SYSRESETREQ
        phase_ = Phase::AwaitingReset;
        if (hooks_.system_reset) hooks_.system_reset();
      }
      break;
    case kScr: {
      const std::uint32_t value = merge(
          (sleep_on_exit_ ? 2U : 0U) | (deep_sleep_ ? 4U : 0U) | (send_event_on_pend_ ? 16U : 0U),
          0x16);
      sleep_on_exit_ = (value & 2) != 0;
      deep_sleep_ = (value & 4) != 0;
      send_event_on_pend_ = (value & 16) != 0;
      break;
    }
    case kCcr:
      ccr_ = merge(ccr_, kCcrWritable);
      break;
    case kShcsr: {
      using namespace exception;
      if (byte_written(2)) {
        nvic_.set_enabled(kMemManage, (data >> 16 & 1) != 0);
        nvic_.set_enabled(kBusFault, (data >> 17 & 1) != 0);
        nvic_.set_enabled(kUsageFault, (data >> 18 & 1) != 0);
      }
      if (byte_written(1)) {
        const unsigned numbers[] = {kUsageFault, kMemManage, kBusFault, kSvCall};
        for (unsigned i = 0; i < 4; ++i) {
          if ((data >> (12 + i) & 1) != 0) {
            nvic_.pend(numbers[i], ready);
          } else {
            nvic_.unpend(numbers[i]);
          }
        }
      }
      break;
    }
    case kCfsr:
      cfsr_ &= ~(data & lanes);
      break;
    case kHfsr:
      hfsr_ &= ~(data & lanes);
      break;
    case kDfsr:
      dfsr_ &= ~(data & lanes);
      break;
    case kMmfar:
      mmfar_ = merge(mmfar_, ~0U);
      break;
    case kBfar:
      bfar_ = merge(bfar_, ~0U);
      break;
    case kDemcr:
      hold_count();
      demcr_ = merge(demcr_, 0x010F'07F1);
      break;
    case kDwtControl:
      hold_count();
      dwt_control_ = merge(dwt_control_, 0x007F'FFFF);
      break;
    case kDwtCycles:
      cycle_count_ = merge(cycle_count(), ~0U);
      counted_from_ = written;
      break;
    case kStir:
      if ((data & 0x1FF) < config_.irq_count)
        nvic_.pend(exception::kFirstIrq + (data & 0x1FF), ready);
      break;
    default:
      break;
  }
  if (config_.fpu) {
    switch (addr) {
      case kCpacr:
        cpacr_ = merge(cpacr_, 0x00F0'0000);  // Coprocessors 10 and 11.
        break;
      case kFpccr:
        fpccr_ = merge(fpccr_, kFpccrWritable);
        break;
      case kFpcar:
        fpcar_ = merge(fpcar_, ~7U);
        break;
      case kFpdscr:
        fpdscr_ = merge(fpdscr_, kFpscrModes);
        break;
      default:
        break;
    }
  }
}

}  // namespace fluffy
