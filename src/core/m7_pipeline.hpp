// SPDX-License-Identifier: Apache-2.0
// The Cortex-M7's pipeline for code in ITCM and AXI SRAM, as measured on an STM32H723 with random
// programs: see hw/stm32h723/lab. It gives the cycle in which each instruction issues.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

#include "core/m33_timing.hpp"
#include "core/thumb.hpp"

namespace fluffy::m7 {

enum class Class : std::uint8_t {
  Other,    // Issues alone, once every result is ready, and takes what executing it takes.
  Nop,      // Also IT, hints and branches: needs a slot only.
  Alu,      // Gives its result late, after two cycles.
  Early,    // ADD, SUB and moves of a constant: after one, if it issues first and is ready.
  Shift,    // A move of a shifted register: after one, if the shifter is free.
  Shifted,  // Data processing with a shifted register.
  Field,    // Bit fields, which use the shifter too.
  Media,    // Extends, CLZ, SEL and parallel instructions.
  Reverse,
  Multiply,
  Load,
  Store,
  Dual,  // LDRD and STRD, and LDM, STM, PUSH and POP: issue alone.
};

// What the pipeline needs to know of an instruction, decoded once.
struct alignas(8) Info {
  Class kind = Class::Other;
  std::uint8_t dest = kNone;
  // Up to four sources, and how many cycles after issue each is read.
  std::array<std::uint8_t, 4> source{kNone, kNone, kNone, kNone};
  std::array<std::uint8_t, 4> need{};
  std::uint8_t latency = 2;
  bool wide : 1 = false;
  bool sets_flags : 1 = false;
  bool branch : 1 = false;
  bool conditional : 1 = false;  // A branch that reads the flags.
  bool in_it : 1 = false;
  bool late_target : 1 = false;  // MOV PC.
  bool memory : 1 = false;       // Its address is needed: a load or store of any size.
  bool barrier : 1 = false;      // DSB and DMB, which wait for stores too.
  bool special : 1 = false;      // MRS, MSR and CPS, which wait for what is before them.

  static constexpr std::uint8_t kNone = 16;  // Always ready.

  // In an IT block. The flags decide what the result is, so it is later.
  constexpr void make_conditional() {
    if (kind == Class::Early || kind == Class::Shift) kind = Class::Alu;
    if (kind == Class::Alu) latency = 3;
    in_it = true;
  }

  constexpr void read(unsigned reg, unsigned when) {
    if (reg >= 15) return;
    for (unsigned i = 0; i < source.size(); ++i) {
      if (source[i] == reg && need[i] <= when) return;
      if (source[i] == kNone) {
        source[i] = static_cast<std::uint8_t>(reg);
        need[i] = static_cast<std::uint8_t>(when);
        return;
      }
    }
  }
};

static_assert(sizeof(Info) == 16);  // Copied for each instruction.

constexpr bool shifter(Class c) {
  return c == Class::Shifted || c == Class::Field || c == Class::Reverse;
}

constexpr Info info(const Op& op) {
  using K = OpKind;
  Info i;
  i.wide = is_wide_kind(op);
  const auto to = [&](unsigned reg) { i.dest = static_cast<std::uint8_t>(reg); };
  const auto data = [&](Class c, unsigned need = 1) {
    i.kind = c;
    to(op.a);
    for (auto mask = m33::reads(op); mask != 0; mask &= static_cast<std::uint16_t>(mask - 1)) {
      i.read(static_cast<unsigned>(std::countr_zero(mask)), need);
    }
  };
  const auto shifted = [&](bool writes, bool first) {
    const unsigned amount = op.imm >> 16;
    const unsigned type = (op.imm >> 8) & 0xFF;
    i.kind = amount == 0 && type == 0 ? Class::Alu : Class::Shifted;
    if (writes) to(op.a);
    i.read(op.imm & 15, i.kind == Class::Shifted ? 0 : 1);
    if (first) i.read(op.b, 1);
    i.sets_flags = !writes || (op.c & kS) != 0;
  };
  const auto access = [&](Class c, unsigned size) {
    i.kind = c;
    i.memory = true;
    if (c == Class::Load) {
      to(op.a);
      i.latency = size == 4 ? 2 : 3;
    } else {
      i.read(op.a, 3);
    }
  };
  switch (op.kind) {
    case K::Barrier:
      i.special = op.imm != kIsb;
      i.barrier = i.special;
      break;
    case K::Mrs:
    case K::Msr:
    case K::Cps:
    case K::CpsV7:
      i.special = true;
      break;
    case K::Nop:
      if (op.imm != 0) break;
      [[fallthrough]];
    case K::Hint:
      if (op.a != 0) {  // PLD takes a load's place.
        access(Class::Load, 4);
        i.dest = Info::kNone;
        i.read(op.b, 0);
        if (op.a == kPreloadReg) i.read(op.imm & 15, 0);
        break;
      }
      [[fallthrough]];
    case K::It:
      i.kind = Class::Nop;
      break;
    case K::B:
    case K::BCond:
    case K::BW:
    case K::BCondW:
    case K::Bl:
      i.kind = Class::Nop;
      i.branch = true;
      i.conditional = op.kind == K::BCond || op.kind == K::BCondW;
      break;
    case K::Cbz:
      i.kind = Class::Nop;
      i.branch = true;
      i.read(op.a, 1);
      break;
    case K::Bx:
    case K::Blx:
    case K::MovToPc:
      i.kind = Class::Nop;
      i.branch = true;
      i.late_target = op.kind == K::MovToPc;
      i.read(op.c, 1);
      break;
    case K::LslImm:
    case K::LsrImm:
    case K::AsrImm:
      data(op.imm == 0 && op.kind == K::LslImm ? Class::Alu : Class::Shift);
      i.sets_flags = true;
      break;
    case K::LslReg:
    case K::LsrReg:
    case K::AsrReg:
    case K::RorReg:
      data(Class::Shift);
      i.sets_flags = true;
      break;
    case K::ShiftRegW:
      i.kind = Class::Shift;
      to(op.a);
      i.read(op.b, 1);
      i.read(op.imm & 15, 1);
      i.sets_flags = (op.c & kS) != 0;
      break;
    case K::MovShift:
      shifted(true, false);
      if (i.kind == Class::Shifted) {
        i.kind = Class::Shift;
        i.need[0] = 1;
      } else {
        i.kind = Class::Early;
      }
      break;
    case K::AddImm:
    case K::SubImm:
    case K::AddReg:
    case K::SubReg:
    case K::MovImm:
      data(Class::Early);
      i.sets_flags = true;
      break;
    case K::AddHigh:
    case K::AddSpImm:
    case K::AddWide:
    case K::SubWide:
    case K::Movw:
      data(Class::Early);
      break;
    case K::Adr:
      i.kind = Class::Early;
      to(op.a);
      break;
    case K::AdjustSp:
      i.kind = Class::Early;
      to(13);
      i.read(13, 1);
      break;
    case K::AddImmW:
    case K::SubImmW:
    case K::MovImmW:
      data(Class::Early);
      i.sets_flags = (op.c & kS) != 0;
      break;
    case K::And:
    case K::Eor:
    case K::Orr:
    case K::Bic:
    case K::Mvn:
    case K::Adc:
    case K::Sbc:
    case K::Rsb:
      data(Class::Alu);
      i.sets_flags = true;
      break;
    case K::MovHigh:
      data(Class::Early);
      break;
    case K::Movt:
      data(Class::Alu);
      i.read(op.a, 1);
      break;
    case K::AndImm:
    case K::BicImm:
    case K::OrrImm:
    case K::OrnImm:
    case K::EorImm:
    case K::AdcImm:
    case K::SbcImm:
    case K::RsbImm:
    case K::MvnImm:
      data(op.imm > 255 ? Class::Shifted : Class::Alu);  // The shifter makes the constant.
      i.sets_flags = (op.c & kS) != 0;
      break;
    case K::Tst:
    case K::CmpReg:
    case K::CmpImm:
    case K::Cmn:
      data(Class::Alu);
      i.dest = Info::kNone;
      i.sets_flags = true;
      break;
    case K::TstImm:
    case K::TeqImm:
    case K::CmnImmW:
    case K::CmpImmW:
      data(op.imm > 255 ? Class::Shifted : Class::Alu);
      i.dest = Info::kNone;
      i.sets_flags = true;
      break;
    case K::AddShift:
    case K::SubShift:
      shifted(true, true);
      if (i.kind == Class::Alu) i.kind = Class::Early;
      break;
    case K::AndShift:
    case K::BicShift:
    case K::OrrShift:
    case K::OrnShift:
    case K::EorShift:
    case K::AdcShift:
    case K::SbcShift:
    case K::RsbShift:
      shifted(true, true);
      break;
    case K::MvnShift:
      shifted(true, false);
      break;
    case K::TstShift:
    case K::TeqShift:
    case K::CmnShift:
    case K::CmpShift:
      shifted(false, true);
      break;
    case K::Sbfx:
    case K::Ubfx:
      data(Class::Field, 0);
      break;
    case K::Bfi:
      i.kind = Class::Field;
      to(op.a);
      i.read(op.b, 0);
      i.read(op.a, 1);
      break;
    case K::Extend:
      i.kind = Class::Media;
      to(op.a);
      i.read(op.b, 1);
      i.read(op.c, 1);
      break;
    case K::Sxth:
    case K::Sxtb:
    case K::Uxth:
    case K::Uxtb:
    case K::Clz:
    case K::Rbit:
    case K::Sel:
    case K::Saturating:
    case K::Parallel:
    case K::Ssat:
    case K::Usat:
    case K::Ssat16:
    case K::Usat16:
    case K::Pkh:
      data(Class::Media);
      break;
    case K::Rev:
    case K::Rev16:
    case K::Revsh:
    case K::RevW:
    case K::Rev16W:
    case K::RevshW:
      data(Class::Reverse, 0);
      break;
    case K::Mul:
    case K::MulW:
      data(Class::Multiply);
      i.latency = 3;
      i.sets_flags = op.kind == K::Mul;
      break;
    case K::Mla:
    case K::Mls:
    case K::DspMul:
      data(Class::Multiply);
      i.latency = 3;
      i.read(op.imm & 15, 2);
      break;
    case K::LdrLiteral:
      access(Class::Load, 4);
      break;
    case K::LoadImm:
    case K::LoadReg:
    case K::LoadSignedReg:
    case K::LoadW:
    case K::LoadRegW:
      access(Class::Load, op.c & 7);
      i.read(op.b, 0);
      if (op.kind == K::LoadReg || op.kind == K::LoadSignedReg || op.kind == K::LoadRegW) {
        i.read(op.imm & 15, 0);
      }
      break;
    case K::StoreImm:
    case K::StoreReg:
    case K::StoreW:
    case K::StoreRegW:
      access(Class::Store, op.c & 7);
      i.read(op.b, 0);
      if (op.kind == K::StoreReg || op.kind == K::StoreRegW) i.read(op.imm & 15, 0);
      break;
    case K::LoadDual:
      i.kind = Class::Dual;
      i.memory = true;
      to(op.a);
      i.read(op.b, 0);
      break;
    case K::StoreDual:
      i.kind = Class::Dual;
      i.memory = true;
      i.read(op.b, 0);
      i.read(op.a, 3);
      i.read((op.imm >> 16) & 15, 3);
      break;
    case K::Push:
    case K::Pop:
    case K::PopPc:
      i.kind = Class::Dual;
      i.memory = true;
      i.branch = op.kind == K::PopPc;
      i.read(13, 0);
      break;
    case K::Stm:
    case K::Ldm:
    case K::StmW:
    case K::LdmW:
      i.kind = Class::Dual;
      i.memory = true;
      i.branch = op.kind == K::LdmW && (op.imm >> 15) != 0;
      i.read(op.b, 0);
      break;
    default:
      break;
  }
  // Loads of PC and SP, and other writes to them, are not measured.
  if (i.dest == 15 || (i.dest == 13 && i.kind != Class::Early)) {
    i = {};
    i.wide = is_wide_kind(op);
  }
  return i;
}

// Which memory an access is to go to is taken from its base register.
enum class Place : std::uint8_t { Itcm, Dtcm, Private, Shared };
constexpr Place place_of(Addr addr) {
  if (addr < 0x10000) return Place::Itcm;
  if (addr - 0x2000'0000 < 0x20000) return Place::Dtcm;
  return (addr >> 20) == 0xE00 ? Place::Private : Place::Shared;
}

// AXI SRAM, which is read and written in lines of 32 bytes.
constexpr bool in_lines(Addr addr) { return addr - 0x2400'0000 < 0x5'0000; }
// The memories whose timing with code in them was measured: ITCM and AXI SRAM.
constexpr bool measured(Addr addr) { return addr < 0x10000 || in_lines(addr); }

// A load, store or transfer of several registers.
struct Access {
  // How many cycles it takes. A store writes an aligned doubleword in each, and a load reads
  // any two words of DTCM.
  [[nodiscard]] constexpr Cycle cycles() const {
    if (size < 8) return !write && (addr & (size - 1)) != 0 ? 2 : 1;
    return ((write || place_of(addr) == Place::Itcm ? addr & 7 : 0) + size + 7) / 8;
  }
  // The private peripheral bus, which holds the system registers.
  [[nodiscard]] constexpr bool is_private() const { return (addr >> 20) == 0xE00; }
  // An odd number of loads ends with one word, but asks for the next as well.
  [[nodiscard]] constexpr bool overruns() const {
    return !write && size > 8 && size % 8 != 0 && place_of(addr) != place_of(addr + size);
  }

  Addr addr = 0;
  std::uint32_t size = 0;    // In bytes.
  std::uint16_t loaded = 0;  // Registers a dual or multiple load writes.
  std::uint8_t writeback = Info::kNone;
  bool write = false;
  bool multiple = false;   // PUSH, POP, LDM or STM.
  std::uint8_t rest = 0;   // Instructions after it in 32 bytes of AXI SRAM, if it reads that.
  bool elsewhere = false;  // Not in the memory the base register is in.
};

// What gave a register its value, as far as reading it goes.
enum class From : std::uint8_t { Plain, Word, Narrow, Conditional, Reverse };

// How long before it is there a result can be asked for, by the instruction's class, when it
// reads its operand, and what the operand is from.
using Needs = std::array<std::array<std::int8_t, 5>, 4>;
constexpr Needs needs(bool multiplies, bool shifts, bool in_it) {
  Needs table{};
  for (std::int8_t need = 0; need < 4; ++need) {
    auto& row = table[static_cast<std::size_t>(need)];
    row.fill(need);
    // Loads do not forward to the multiplier's or the shifter's early inputs.
    const auto less = static_cast<std::int8_t>(need - (multiplies && need != 0 ? 1 : 0));
    row[static_cast<std::size_t>(From::Word)] = shifts ? std::int8_t{0} : less;
    // Within the block it is no later than others.
    const std::int8_t late = shifts ? std::int8_t{0} : std::min<std::int8_t>(need, 2);
    row[static_cast<std::size_t>(From::Conditional)] =
        static_cast<std::int8_t>(late + (in_it ? 1 : 0));
    if (need == 0) row[static_cast<std::size_t>(From::Reverse)] = -1;
  }
  return table;
}
inline constexpr std::array<Needs, 6> kNeeds{needs(false, false, false), needs(true, false, false),
                                             needs(false, true, false),  needs(false, false, true),
                                             needs(true, false, true),   needs(false, true, true)};

class Pipeline {
 public:
  // Starts again at `now`, as after an exception.
  void restart(Cycle now, Addr pc) {
    if (now < cycle_) {
      readable_ = 0;  // Time was set back.
      halves_ = {};
      wrote_ = 0;
      port_ = 0;
      land(kNever);
      for (Entry& entry : entries_) entry.again = kNever;
    }
    cycle_ = now;
    slots_ = 0;
    refetch(now, pc);
  }

  [[nodiscard]] Cycle cycle() const { return cycle_; }

  // The cycle in which the instruction at `pc` issues.
  Cycle issue(const Info& i, Addr pc, const Access& access, Cycle earliest) {
    if (redirect_ != kNever) {
      redirected(redirect_, pc);
      redirect_ = kNever;
    }
    Cycle available = supply(pc);
    if (i.wide && (pc & 7) == 6) available = supply(pc + 2);
    if (slots_ == 1 && i.kind == Class::Shifted && first_.kind == Class::Shift && first_early_) {
      // A shift in the first slot gives up its early result to the shifted operand after it.
      first_early_ = false;
      ready_[first_.dest] = cycle_ + 2;
    }
    Cycle latest = 0;
    Cycle t = std::max({cycle_, available, earliest, operands(i, latest)});
    if (i.kind == Class::Load && t == replayed_) ++t;
    if (i.in_it) t = std::max(t, late_flags_);
    if (i.kind == Class::Other) [[unlikely]] {
      t = std::max(t, drain_ == 0 ? 0 : drain_ - 1);
      if (i.special) t = std::max(t, issued_ + 2);
      if (i.barrier && wrote_ != 0) t = written(t);
    }
    bool alone = false;
    if (slots_ != 0 && t == cycle_ && !pairs(i, access, t)) {
      ++t;
      if (first_slow_shift_ && slots_ == 1 && (i.kind == Class::Shift || i.kind == Class::Field))
        ++t;
      // The load was already on its way, and has to start again.
      if (slots_ == 1 && i.kind == Class::Load && access.is_private() &&
          first_.kind == Class::Store) {
        ++t;
      }
      if (slots_ == 1 && i.kind == Class::Load && itcm_clash(access)) {
        // ITCM gives one doubleword a cycle, so it has to read again, and then issues alone. A
        // fetch goes first unless the queue is well ahead.
        if (t - available_ < kAhead) ++t;
        alone = true;
      }
    }
    if (t != cycle_) slots_ = 0;
    if (i.memory) {
      // If it waits for the store buffer, so does what issued with it.
      const bool shared = in_lines(access.addr);
      Cycle ready = shared ? after_shared(i, access, t) : after_stores(access, t);
      if (i.kind == Class::Load && i.dest == Info::kNone) ready = std::min(ready, t + 2);  // PLD
      if (shared) {
        if (ready != t) cycle_ = t = ready;
      } else if (ready != t) {
        cycle_ = t = ready;
        if (i.kind != Class::Dual) replayed_ = t + 1;
      } else if (access.elsewhere) [[unlikely]] {
        cycle_ = ++t;  // It starts again.
      }
      if (access.overruns()) [[unlikely]]
        cycle_ = ++t;
    }
    record(i, access, t, latest <= t);
    if (alone) slots_ = 2;
    leave(t + (i.kind == Class::Load && access.is_private() ? 1 : 0));
    issued_ = t;
    return t;
  }

  // After a load on the private bus, with the instruction at `pc` that follows it. A store that
  // would issue with it makes it start again.
  Cycle followed(const Info& i, Addr pc) {
    if (slots_ != 1 || i.kind != Class::Store || operands(i) > cycle_) return cycle_;
    const Cycle available =
        (pc + (i.wide ? 2 : 0)) >> 3 == word_ ? available_ : arrival(pc + (i.wide ? 2 : 0));
    if (available > cycle_) return cycle_;
    ++cycle_;
    if (first_.dest != Info::kNone) ++ready_[first_.dest];
    return cycle_;
  }

  // After an instruction that took `cycles` beyond its issue and let nothing issue with it.
  void busy(Cycle until) {
    cycle_ = until;
    slots_ = 0;
  }

  // After a branch at `pc`, which went to `next`. It may be taken to the next instruction.
  void branched(const Info& i, Addr pc, Addr next, Addr target_if_direct, bool taken) {
    const bool indirect = target_if_direct == kIndirect;
    Cycle resolved = cycle_ + kMissEarly;
    if (i.conditional && cycle_ < flags_ + kFlagsEarly) resolved = cycle_ + kMissLate;
    const bool tests = !i.conditional && !indirect && i.source[0] != Info::kNone;  // CBZ
    if (tests) resolved = cycle_ + kMissLate;
    // A register that BX goes to is read early too. What is loaded comes later.
    if (indirect && (i.memory || i.late_target || from_load(i.source[0]))) {
      resolved = cycle_ + kMissLate;
    }
    wrong_ = pc + (i.wide ? 4 : 2);
    loops_ = false;
    if (pending_ != 0) [[unlikely]]
      land(available_);
    const Addr last = pc + (i.wide ? 2 : 0);  // A branch is known by its last halfword.
    Entry* entry = find(last);
    if (entry == nullptr) {
      // By the sign of the offset, which counts from the second halfword after it.
      const bool back = i.conditional && target_if_direct < pc + 4;
      if (taken) {
        redirect_ =
            !indirect && (back || (!i.conditional && !tests)) ? cycle_ + kMissEarly : resolved;
      } else if (back && resolved != cycle_ + kMissEarly) {
        redirect_ = resolved;
        wrong_ = kNowhere;  // Not fetched in time.
      }
      allocate(last, taken ? next : target_if_direct, taken);
    } else {
      if (entry->again != kNever) [[unlikely]] {
        if (available_ >= entry->settled) {
          entry->again = kNever;
        } else if (available_ >= entry->again) {
          entry->state = 1;
          entry->again = kNever;
        } else if (entry->settled == kNever) {
          entry->settled = cycle_ + kUpdate;
        }
      }
      const std::uint8_t state = entry->state;
      const bool predicted = state >= 2;
      if (predicted != taken || (taken && entry->target != next)) {
        redirect_ = resolved;
        if (predicted) wrong_ = entry->target;
        loops_ = predicted;
      }
      entry->state = kNext[state][taken ? 1 : 0];
      if (taken) entry->target = next;
    }
    if (taken && redirect_ == kNever) {
      word_ = kNowhere;  // The target is in the next fetch.
      // With a branch taken in each cycle, fetching falls behind once.
      run_ = cycle_ == last_taken_ + 1 ? run_ + 1 : 1;
      last_taken_ = cycle_;
      if (run_ == 4) available_ = std::max(available_, cycle_);
    }
  }

  // After a branch that went another way than expected, a load may have issued with it that
  // should not have. If it has to wait for the store buffer, going the right way waits too.
  [[nodiscard]] bool misled() const {
    return redirect_ != kNever && slots_ == 1 && readable_ > cycle_ + 1;
  }
  [[nodiscard]] Addr wrong_way() const { return wrong_; }
  void misled(const Info& i, const Access& access) {
    if (supply(wrong_) > cycle_ || (i.wide && (wrong_ & 7) == 6 && supply(wrong_ + 2) > cycle_))
      return;
    if (operands(i) > cycle_ || !pairs(i, access, cycle_)) return;
    const Cycle ready = after_stores(access, cycle_);
    if (ready != cycle_) redirect_ = std::max(redirect_, ready + kMissLate);
  }

  static constexpr Addr kIndirect = ~Addr{0};

 private:
  static constexpr Addr kNowhere = ~Addr{0};
  static constexpr Cycle kFlagsEarly = 3;
  static constexpr Cycle kMissEarly = 4;
  static constexpr Cycle kMissLate = 6;
  // The second miss in a row goes to the strong state of the other direction.
  static constexpr std::array<std::array<std::uint8_t, 2>, 4> kNext{
      {{0, 1}, {0, 3}, {0, 3}, {2, 3}}};
  // From an instruction leaving the queue to the first cycle that what is then read can issue.
  static constexpr Cycle kFetch = 4;
  // The queue holds instructions of either size: how far back the one is that has to have left.
  static constexpr std::uint32_t kQueue = 12;
  static constexpr Cycle kLine = 5;  // From the last of one line's bytes to the first of the next.
  // How far past a branch lines are asked for before it is known to have gone another way.
  static constexpr Addr kAheadBytes = 36;
  // A doubleword of a line follows the one before it, once the last instruction of the one
  // `kBuffer` before it is among the `kDecoded` next to issue, and `kSame` cycles have passed.
  static constexpr std::uint32_t kDecoded = 7;
  static constexpr std::uint32_t kBuffer = 3;
  static constexpr Cycle kSame = 5;
  // A new line has two such limits: from the issue of the instruction `kLeft` before the last
  // one, and of the one `kDepth` back. Fitted to streams of many kinds.
  static constexpr std::uint32_t kLeft = 2;
  static constexpr Cycle kRoom = 2;
  static constexpr std::uint32_t kDepth = 17;
  static constexpr Cycle kTwo = 10;
  static constexpr Cycle kData = 3;    // From a load's read to the fetch whose place it takes.
  static constexpr Cycle kAhead = 4;   // How long before it issues an instruction is there.
  static constexpr Cycle kShared = 5;  // What a load takes longer from AXI SRAM than from DTCM.
  static constexpr Cycle kTurn = 2;    // From a line's last bytes to a load.
  // The next line goes before a load with at most `kSeen` instructions after it in its line, if
  // its first bytes come within `kAsked` cycles.
  static constexpr unsigned kSeen = 0;
  static constexpr Cycle kAsked = 2;
  static constexpr Cycle kUpdate = 7;  // From a branch to a fetch that knows of it.
  static constexpr std::size_t kSets = 4;
  static constexpr std::size_t kWays = 16;

  struct Entry {
    Addr pc = kNowhere;
    Addr target = 0;
    Cycle again = kNever;  // From when on fetching finds the twin instead,
    Cycle settled = 0;     // and until when.
    std::uint8_t state = 0;
    bool twin = false;  // Of a branch that ran again before its entry was there.
  };
  // An entry on its way.
  struct Pending {
    Cycle when = 0;
    Entry entry;
  };
  // What is still to be written to one half of the memory, the words whose address has bit 2
  // clear or set. Each half has a buffer of its own.
  struct Stored {
    Addr addr = 0;  // Of all the instruction stores,
    std::uint32_t size = 0;
    Cycle done = 0;      // when this part of it has been written,
    Cycle readable = 0;  // and when a load may read any of it.
    Cycle room = 0;      // When the fourth store after it may issue.
    Cycle next = 0;      // When the instruction after it could issue.
    bool narrow = false;
    bool multiple = false;
  };
  // Up to 32 aligned bytes to be written to AXI SRAM.
  struct Written {
    [[nodiscard]] unsigned beats() const {
      unsigned n = 0;
      for (unsigned at = 0; at < 32; at += 8) n += (mask >> at & 0xFF) != 0 ? 1U : 0U;
      return n;
    }
    Addr line = 0;
    std::uint32_t mask = 0;
    Cycle last = 0;  // When the last store to it issued.
    Cycle done = 0;
  };
  struct Half {
    std::array<Stored, 16> stores{};
    std::size_t next = 0;
    Cycle done = 0;

    // The one that was `back` before the next.
    [[nodiscard]] const Stored& last(std::size_t back) const {
      return stores[(next - back) % stores.size()];
    }
  };

  void refetch(Cycle now, Addr pc, Cycle last = 0) {
    word_ = pc >> 3;
    available_ = now;
    last_ = std::max(last, now + 3 - (pc >> 3 & 3));
    held_ = pc >> 5;
    ahead_ = kNever;
    left_.fill(0);
  }
  // After a branch that went another way than expected. A read of a line cannot be stopped, and
  // the next line's may have started too.
  void redirected(Cycle now, Addr pc) {
    if (in_lines(pc)) {
      const Cycle known = now - kMissEarly;
      // What it went on to read: the way the branch did not go, and the lines after that.
      Addr next = wrong_ != kNowhere && (wrong_ >> 5) != held_ ? wrong_ : (held_ + 1) << 5;
      // A loop within the line reads nothing.
      const Addr end = loops_ && (wrong_ >> 5) == held_ ? 0 : next + kAheadBytes;
      while (known + 1 >= last_ && next < end) {
        last_ += kLine + 3 - (next >> 3 & 3);
        held_ = next >> 5;
        next = (held_ + 1) << 5;
      }
      if ((pc >> 5) == held_) {
        refetch(std::max(now, last_ + (pc >> 3 & 3) - 3), pc, last_);
        return;
      }
      now = known + 3 <= last_ ? last_ + kLine : known + kMissEarly + kLine;
    }
    refetch(now, pc);
  }

  // ITCM is read eight aligned bytes at a time, one read a cycle, when the queue has room. A
  // load from ITCM takes the place of a fetch.
  Cycle supply(Addr pc) {
    if (word_ != pc >> 3) {
      available_ = arrival(pc);
      if ((pc >> 5) != held_) {
        held_ = pc >> 5;
        last_ = std::max(ahead_ == kNever ? 0 : last_, available_ + 3 - (pc >> 3 & 3));
        ahead_ = kNever;
      }
      word_ = pc >> 3;
      begun_[++entry_ % begun_.size()] = count_;
    }
    return available_;
  }
  // Whether the next line was asked for by `now`, although nothing in it is needed yet. `rest`
  // instructions of this one follow the current one.
  void read_ahead(Cycle now, unsigned rest) {
    if (rest > kSeen || ahead_ != kNever) return;
    const Cycle room = rest == kLeft ? now : left_[(count_ + rest - kLeft) % left_.size()];
    const Cycle at = std::max({last_ + kLine, port_, room + kRoom});
    if (at > now + kAsked) return;
    ahead_ = at;
    last_ = at + 3;
  }
  // When the next eight bytes can be used.
  [[nodiscard]] Cycle arrival(Addr pc) const {
    if (in_lines(pc)) {
      // AXI SRAM is read to the end of an aligned 32 bytes, eight bytes a cycle, and the next
      // read follows that.
      // Seven instructions wait to issue, and three doublewords before them.
      const Cycle room =
          left_[(begun_[(entry_ + 2 - kBuffer) % begun_.size()] - 1 - kDecoded) % left_.size()];
      if ((pc >> 5) == held_) return std::max(available_ + 1, room + kSame);
      if (ahead_ != kNever && pc >> 5 == held_ + 1 && (pc & 31) < 8) return ahead_;
      return std::max({last_ + kLine, port_, left_[(count_ - 1 - kLeft) % left_.size()] + kRoom,
                       left_[(count_ - kDepth) % left_.size()] + kTwo});
    }
    Cycle read = std::max(available_ + 1, left_[(count_ - kQueue) % left_.size()] + kFetch);
    if (read <= data_until_ + kData) [[unlikely]] {
      for (std::size_t n = data_.size(); n != 0; --n) {
        if (data_[(next_data_ - n) % data_.size()] + kData == read) ++read;
      }
    }
    return read;
  }
  // An instruction leaves the queue.
  void leave(Cycle t) { left_[count_++ % left_.size()] = t; }
  void read_itcm(const Access& access, Cycle t) {
    data_until_ = std::max(data_until_, t);
    for (Cycle n = access.cycles(); n != 0; --n) {
      data_[next_data_++ % data_.size()] = data_until_++;
    }
  }

  // When its operands are there. `latest` is when the last is written.
  [[nodiscard]] Cycle operands(const Info& i, Cycle& latest) const {
    const std::size_t group = i.kind == Class::Shifted                              ? 2
                              : i.kind == Class::Multiply || i.kind == Class::Field ? 1
                                                                                    : 0;
    const Needs& table = kNeeds[group + (i.in_it ? 3 : 0)];
    std::int64_t t = 0;
    Cycle last = 0;
    for (unsigned n = 0; n < i.source.size() && i.source[n] != Info::kNone; ++n) {
      const unsigned reg = i.source[n];
      const Cycle ready = ready_[reg];
      last = std::max(last, ready);
      t = std::max(t, static_cast<std::int64_t>(ready) -
                          table[i.need[n]][static_cast<std::size_t>(from_[reg])]);
    }
    latest = last;
    return static_cast<Cycle>(t);
  }
  [[nodiscard]] Cycle operands(const Info& i) const {
    Cycle latest = 0;
    return operands(i, latest);
  }

  [[nodiscard]] bool pairs(const Info& i, const Access& access, Cycle t) const {
    if (slots_ >= 2) return false;
    const Info& f = first_;
    const Class a = f.kind;
    const Class b = i.kind;
    if (a == Class::Other || b == Class::Other || a == Class::Dual || b == Class::Dual)
      return false;
    if (b == Class::Field || b == Class::Media || b == Class::Reverse) return false;
    if (b == Class::Shifted && (shifter(a) || a == Class::Shift)) return false;
    if (b == Class::Shift && a == Class::Shift && !first_early_) return false;
    if (f.branch && i.branch) return false;
    if (a == Class::Multiply && (b == Class::Multiply || b == Class::Store)) return false;
    if (a == Class::Store && (b == Class::Multiply || b == Class::Store)) return false;
    if ((a == Class::Store && b == Class::Load && access.is_private()) ||
        (a == Class::Load && b == Class::Store && first_private_)) {
      return false;
    }
    if (a == Class::Load && b == Class::Load) {
      if (access.is_private() || first_private_ || ((access.addr ^ first_addr_) & 4) == 0 ||
          itcm_clash(access)) {
        return false;
      }
      if (fresh_base(i, t) || fresh_base(f, t)) return false;
    }
    if (first_rewrites_) {
      for (const auto reg : i.source) {
        if (reg == f.dest && reg != Info::kNone) return false;
      }
    }
    return true;
  }

  // ITCM is one memory, which reads an aligned doubleword at a time, in order.
  [[nodiscard]] bool itcm_clash(const Access& access) const {
    return first_.kind == Class::Load && access.addr < 0x10000 && first_addr_ < 0x10000 &&
           ((access.addr ^ first_addr_) & 4) != 0 &&
           ((first_addr_ & 4) != 0 || access.addr != first_addr_ + 4);
  }

  [[nodiscard]] bool from_load(unsigned reg) const {
    return from_[reg] == From::Word || from_[reg] == From::Narrow;
  }

  // Whether an address uses a register loaded just in time.
  [[nodiscard]] bool fresh_base(const Info& i, Cycle t) const {
    for (unsigned n = 0; n < i.source.size() && i.source[n] != Info::kNone; ++n) {
      const unsigned reg = i.source[n];
      if (i.need[n] == 0 && from_load(reg) && ready_[reg] == t) return true;
    }
    return false;
  }

  void record(const Info& i, const Access& access, Cycle t, bool operands_ready) {
    const bool second = slots_ == 1;
    const bool shifter_busy = second && (shifter(first_.kind) || first_.kind == Class::Shift);
    const bool early =
        operands_ready && ((i.kind == Class::Shift && !shifter_busy) ||
                           (i.kind == Class::Early && !second) || i.kind == Class::Reverse);
    // With what a load has only just read, a shift keeps another from issuing after it.
    bool slow_shift = false;
    if (i.kind == Class::Shift && !operands_ready) {
      for (const auto reg : i.source) {
        if (from_[reg] == From::Word && ready_[reg] == t + 1) {
          slow_shift = true;
        }
      }
    }
    const bool rewrites = i.dest != Info::kNone && i.kind != Class::Load && ready_[i.dest] > t + 1;
    if (i.dest != Info::kNone) {
      // The private bus answers a cycle later than the memories.
      const bool slow = i.kind == Class::Load && access.is_private();
      set_ready(i.dest, t + (early ? 1U : i.latency), i);
      if (slow) ++ready_[i.dest];
      if (i.in_it && i.kind == Class::Alu) from_[i.dest] = From::Conditional;
    }
    if (i.memory) {
      for (unsigned mask = access.loaded; mask != 0; mask &= mask - 1) {
        set_ready(static_cast<unsigned>(std::countr_zero(mask)), t + access.cycles() + 1, i);
      }
      if (access.writeback != Info::kNone) {
        ready_[access.writeback] = t + (access.multiple ? access.cycles() : 1);
        if (from_[access.writeback] != From::Conditional) from_[access.writeback] = From::Plain;
      }
      if (access.write) {
        if (in_lines(access.addr)) {
          write_shared(access, t);
        } else {
          store(access, t);
        }
      }
      if (!access.write && access.addr < 0x10000) [[unlikely]]
        read_itcm(access, t);
    }
    if (i.sets_flags) {
      flags_ = t;
      if (i.kind == Class::Multiply) late_flags_ = t + 2;
    }
    if (!second) {
      first_ = i;
      first_early_ = early;
      first_rewrites_ = rewrites;
      first_slow_shift_ = slow_shift;
      first_addr_ = access.addr;
      first_private_ = access.is_private();
    }
    cycle_ = t;
    ++slots_;
    if (i.kind == Class::Load && access.cycles() > 1) {
      cycle_ += access.cycles() - 1;
      slots_ = 2;
    }
  }

  void set_ready(unsigned reg, Cycle when, const Info& i) {
    ready_[reg] = when;
    const bool loads = i.kind == Class::Load || i.kind == Class::Dual;
    from_[reg] = loads                      ? i.latency == 3 ? From::Narrow : From::Word
                 : i.kind == Class::Reverse ? From::Reverse
                                            : From::Plain;
    drain_ = std::max(drain_, when);
  }

  // A byte or halfword has to be read, changed and written back.
  void store(const Access& access, Cycle t) {
    const bool narrow = access.size < 4;
    const Cycle next = t + access.cycles();
    std::array<Stored*, 16> parts{};
    std::size_t count = 0;
    Cycle done = 0;
    for (Addr word = access.addr & ~Addr{3}; word < access.addr + access.size; word += 4) {
      Half& half = halves_[word >> 2 & 1];
      const Cycle start = std::max(t + 3 + ((word >> 3) - (access.addr >> 3)), half.done);
      half.done = start + (narrow ? 4 : 1);
      done = std::max(done, half.done);
      Stored& s = half.stores[half.next++ % half.stores.size()];
      s = {access.addr, access.size, half.done,      0, narrow ? start + 1 : start - 1,
           next,        narrow,      access.multiple};
      if (count < parts.size()) parts[count++] = &s;
    }
    for (std::size_t n = 0; n < count; ++n) parts[n]->readable = done + 1;
    readable_ = std::max(readable_, done + 1);
  }

  // A load of what is still to be written starts again once it has been, and a store waits
  // for room.
  [[nodiscard]] Cycle after_stores(const Access& access, Cycle t) const {
    if (t >= readable_ || access.is_private()) return t;
    const bool both = access.size > 4 || (access.addr & 7) + access.size > 8 ||
                      (access.addr & 3) + access.size > 4;
    const std::size_t from = access.addr >> 2 & 1;
    Cycle until = t;
    for (std::size_t n = 0; n < (both ? 2U : 1U); ++n) {
      const Half& half = halves_[from ^ n];
      if (access.write) {
        until = std::max(until, half.last(4).room);
        continue;
      }
      if (half.done < t) continue;
      std::size_t back = 1;
      while (back < half.stores.size() && half.last(back + 1).done >= t) ++back;
      for (; back != 0; --back) {
        const Stored& s = half.last(back);
        if (s.readable > until + 1 && access.addr < s.addr + s.size &&
            s.addr < access.addr + access.size) {
          until = s.readable;
          if (s.multiple && access.multiple) {
            // Longer by how many more words it reads from the lower half, unless it came late.
            const Cycle lower = (1 - access.addr / 4 % 2 + access.size / 4) / 2;
            if (lower > 1 && until > t + 2) until += std::min<Cycle>(lower - 1, until - t - 2);
          }
        } else if (s.narrow && s.done == until + 1) {
          ++until;  // The changed word is being written.
        }
      }
    }
    return until;
  }

  // AXI SRAM takes a load `kShared` cycles longer than DTCM, and nothing issues meanwhile. Two
  // words of one doubleword that issue together are read at once.
  [[nodiscard]] Cycle after_shared(const Info& i, const Access& access, Cycle t) {
    if (access.write) return room_shared(access, t);
    if (i.kind == Class::Load && i.dest == Info::kNone) return t;  // PLD
    if (wrote_ != 0) {
      const Written& open = writes_[(wrote_ - 1) % writes_.size()];
      const std::uint64_t bytes = ((std::uint64_t{1} << access.size) - 1) << (access.addr & 31);
      if (access.size <= 8 && open.line == access.addr >> 5 &&
          (bytes & ~std::uint64_t{open.mask}) == 0)
        return std::max(t, open.last + 2);
    }
    // A read of a line of code that has begun goes first.
    Cycle free = std::max(t, port_ == 0 ? 0 : port_ + 1);
    if (in_lines(held_ << 5) && held_ == word_ >> 2) {
      read_ahead(free, access.rest);
      if (free > last_ - kLine - kTurn) free = std::max(free, last_ + kTurn);
    }
    Cycle end = free + kShared;
    if (slots_ == 1 && first_.kind == Class::Load && in_lines(first_addr_) && t == cycle_) {
      if ((first_addr_ ^ access.addr) >> 3 == 0) return t;
      end = t + 3;
    } else if (access.size <= 4 && (access.addr & (access.size - 1)) != 0) {
      end += kShared;
    } else if (access.size == 8 && (access.addr & 7) != 0) {
      end += 3;
    }
    port_ = end;
    return end;
  }
  // A store waits when too much is still to be written.
  [[nodiscard]] Cycle room_shared(const Access& access, Cycle t) const {
    unsigned beats = 0;
    for (std::size_t back = 1; back <= writes_.size() && back <= wrote_; ++back) {
      const Written& w = writes_[(wrote_ - back) % writes_.size()];
      if (back == 1) {
        if (w.line == access.addr >> 5) return t;
      } else if (w.done <= t) {
        break;
      }
      beats += w.beats();
      if (beats > 8 || back == 6) return std::max(t, w.done);
    }
    return t;
  }
  // Stores to the same 32 bytes are written together, once one to others follows.
  void write_shared(const Access& access, Cycle t) {
    for (Addr at = access.addr; at < access.addr + access.size; ++at) {
      if (wrote_ == 0 || writes_[(wrote_ - 1) % writes_.size()].line != at >> 5) {
        if (wrote_ != 0) {
          Written& w = writes_[(wrote_ - 1) % writes_.size()];
          const Cycle before = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
          w.done = std::max(before, t) + 3 + 2 * w.beats();
        }
        writes_[wrote_++ % writes_.size()] = {at >> 5, 0, t, kNever};
      }
      Written& w = writes_[(wrote_ - 1) % writes_.size()];
      w.mask |= 1U << (at & 31);
      w.last = t;
    }
  }
  // When everything has been.
  [[nodiscard]] Cycle written(Cycle t) {
    const Written& w = writes_[(wrote_ - 1) % writes_.size()];
    const Cycle before = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
    const Cycle done = std::max(before, t) + 4 + 3 * w.beats();
    wrote_ = 0;
    return done;
  }

  static constexpr std::size_t set_of(Addr pc) { return (pc >> 1) % kSets * kWays; }

  Entry* find(Addr pc) {
    std::uint8_t& hint = hints_[(pc >> 1) % hints_.size()];
    if (entries_[hint].pc == pc) return &entries_[hint];
    const std::size_t set = set_of(pc);
    Entry* found = nullptr;
    for (std::size_t n = set; n < set + kWays; ++n) {
      if (entries_[n].pc != pc) continue;
      found = &entries_[n];
      if (found->twin) continue;
      hint = static_cast<std::uint8_t>(n);
      break;
    }
    return found;
  }

  // Any branch without an entry gets one, taken or not.
  void allocate(Addr pc, Addr target, bool taken) {
    bool twin = false;
    for (std::size_t n = 0; n < pending_; ++n) {
      Entry& first = arriving_[n].entry;
      if (first.pc != pc) continue;
      twin = true;
      if (taken) first.state = 3;
      first.again = cycle_ + kUpdate;
      first.settled = kNever;
    }
    if (pending_ == arriving_.size()) land(arriving_[0].when);
    const auto state = static_cast<std::uint8_t>(taken && !twin ? 2 : 1);
    arriving_[pending_++] = {cycle_ + kUpdate, {pc, target, kNever, 0, state, twin}};
  }

  // Entries that are there by `now` replace the oldest of their sets, however often used.
  void land(Cycle now) {
    std::size_t n = 0;
    for (; n < pending_ && arriving_[n].when <= now; ++n) {
      const Entry& entry = arriving_[n].entry;
      const std::size_t set = set_of(entry.pc);
      std::uint8_t& oldest = oldest_[set / kWays];
      entries_[set + oldest] = entry;
      if (!entry.twin) {
        hints_[(entry.pc >> 1) % hints_.size()] = static_cast<std::uint8_t>(set + oldest);
      }
      oldest = (oldest + 1) % kWays;
    }
    std::copy(arriving_.begin() + n, arriving_.begin() + pending_, arriving_.begin());
    pending_ -= n;
  }

  Cycle cycle_ = 0;  // Of the last issue.
  unsigned slots_ = 0;
  Info first_{};  // What issued first in it.
  bool first_early_ = false;
  bool first_rewrites_ = false;
  bool first_slow_shift_ = false;
  Addr first_addr_ = 0;
  bool first_private_ = false;
  std::array<Cycle, 17> ready_{};
  std::array<From, 17> from_{};
  Cycle issued_ = 0;  // The instruction before.
  std::array<Written, 8> writes_{};
  std::size_t wrote_ = 0;
  Cycle ahead_ = kNever;  // When the next line's first bytes are there, if it was asked for.
  Cycle port_ = 0;        // When the data side of AXI SRAM is free.
  Cycle drain_ = 0;
  Cycle flags_ = 0;
  Cycle late_flags_ = 0;  // When an IT block may read what a multiplication set.
  Cycle replayed_ = 0;    // Straight after a load that waited for the store buffer.

  Addr word_ = kNowhere;
  Cycle available_ = 0;
  Cycle redirect_ = kNever;
  Addr wrong_ = 0;                        // Where it seemed to go before.
  std::array<Cycle, 32> left_{};          // When each instruction left the queue.
  std::uint32_t count_ = 0;               // Instructions.
  std::array<std::uint32_t, 4> begun_{};  // Which instruction was the first of each doubleword.
  std::uint32_t entry_ = 0;
  Cycle last_taken_ = 0;
  Cycle last_ = 0;      // When the line's last bytes are there.
  bool loops_ = false;  // Whether the branch was expected to be taken.
  Addr held_ = 0;       // The line, by its number.
  unsigned run_ = 0;
  std::array<Cycle, 8> data_{};  // When ITCM was read as data instead.
  std::size_t next_data_ = 0;
  Cycle data_until_ = 0;

  std::array<Entry, kSets * kWays> entries_{};
  std::array<std::uint8_t, 256> hints_{};
  std::array<std::uint8_t, kSets> oldest_{};
  std::array<Pending, 4> arriving_{};
  std::size_t pending_ = 0;

  std::array<Half, 2> halves_{};
  Cycle readable_ = 0;  // When all may be read.
};

}  // namespace fluffy::m7
