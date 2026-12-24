// SPDX-License-Identifier: Apache-2.0
// The Cortex-M7's pipeline for code in ITCM and AXI SRAM, as measured on an STM32H723 with random
// programs: see hw/stm32h723/lab. It gives the cycle in which each instruction issues.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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
  bool plain : 1 = false;        // Does nothing but issue and give a result.
  bool divide : 1 = false;       // UDIV and SDIV.
  bool carries : 1 = false;      // Reads C: ADC, SBC and RRX.
  bool sets_carry : 1 = false;
  std::uint8_t unused : 3 = 0;  // No padding, as the model's state is compared as bytes.
  std::array<std::uint8_t, 3> unused_too{};

  static constexpr std::uint8_t kNone = 16;  // Always ready.

  // In an IT block. The flags decide what the result is, so it is later.
  constexpr void make_conditional() {
    if (kind == Class::Early || kind == Class::Shift) kind = Class::Alu;
    if (kind == Class::Alu) latency = 3;
    // There the 16-bit ones that give a result leave the flags alone.
    if (!wide && dest != kNone) sets_flags = sets_carry = false;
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

// Whether an instruction that sets flags leaves C as it was.
constexpr bool keeps_carry(const Op& op) {
  using K = OpKind;
  switch (op.kind) {
    case K::MovImm:
    case K::And:
    case K::Eor:
    case K::Orr:
    case K::Bic:
    case K::Mvn:
    case K::Tst:
    case K::Mul:
      return true;
    case K::LslImm:
      return op.imm == 0;
    case K::MovImmW:
    case K::AndImm:
    case K::BicImm:
    case K::OrrImm:
    case K::OrnImm:
    case K::EorImm:
    case K::MvnImm:
    case K::TstImm:
    case K::TeqImm:
      return (op.c & kCarry) == 0;
    case K::MovShift:
    case K::AndShift:
    case K::BicShift:
    case K::OrrShift:
    case K::OrnShift:
    case K::EorShift:
    case K::MvnShift:
    case K::TstShift:
    case K::TeqShift:
      return op.imm >> 8 == 0;  // Not shifted.
    default:
      return false;
  }
}

// What a divide takes, as measured on an STM32H723: two bits of the quotient in a cycle. Zero is
// divided as if it had eight.
constexpr unsigned divide_cycles(std::uint32_t n, std::uint32_t m, bool sign) {
  if (m == 0) return sign ? 3 : 2;
  const auto width = [&](std::uint32_t v) {
    return static_cast<int>(std::bit_width(sign && static_cast<std::int32_t>(v) < 0 ? 0 - v : v));
  };
  const int bits = width(m) - (n == 0 ? 8 : width(n));
  return (bits > 0 ? 2U : 3U + static_cast<unsigned>(-bits) / 2) + (sign ? 1U : 0U);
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
    i.carries = type == 4;  // RRX.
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
      data(op.imm == 0 && op.kind == K::LslImm ? Class::Early : Class::Shift);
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
  i.carries = i.carries || op.kind == K::Adc || op.kind == K::Sbc || op.kind == K::AdcImm ||
              op.kind == K::SbcImm || op.kind == K::AdcShift || op.kind == K::SbcShift;
  i.sets_carry = i.sets_flags && !keeps_carry(op);
  i.divide = op.kind == OpKind::Udiv || op.kind == OpKind::Sdiv;
  i.plain = i.kind != Class::Other && !i.memory && !i.branch;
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

inline constexpr Addr kNowhere = ~Addr{0};
inline constexpr Cycle kFlagsEarly = 3;
inline constexpr Cycle kMissEarly = 4;
inline constexpr Cycle kMissLate = 6;

// How many cycles ago something fetched can still matter. A branch that went another way than
// expected looks up to 18 back for when a line was there, and that can go by an instruction that
// left 13 before it. What left the queue with a divide can have done so long before, and two lines
// may have been read since, which have to be there for Model::kThere even so. While the branch
// target cache changes it is kLong, as that goes by when a branch was fetched.
inline constexpr unsigned kShort = 48;
inline constexpr unsigned kLong = 60;
// How long before a branch issued it can have been fetched, as far as that cache knows. What is
// left out of a state makes fetching seem later by less than the difference to kLong.
inline constexpr unsigned kFetched = 40;

// How a branch went, as far as the instructions after it go.
struct Way {
  Cycle miss = 0;      // After how many cycles fetching goes the right way, if it did not before,
  Addr wrong = 0;      // where it went until then,
  bool loops = false;  // and whether it expected the branch to be taken.
  bool taken = false;
};

// The branch target cache. Its times are the CPU's.
class Branches {
 public:
  static constexpr Addr kIndirect = ~Addr{0};

  // A branch at `pc`, issued at `now`, went to `next`. It may be taken to the next instruction.
  // What is fetched is `available`. `late` is whether what decides the branch comes late.
  Way branched(const Info& i, Addr pc, Addr next, Addr target_if_direct, bool taken, Cycle now,
               Cycle available, bool late) {
    const bool indirect = target_if_direct == kIndirect;
    const bool tests = !i.conditional && !indirect && i.source[0] != Info::kNone;  // CBZ
    const Cycle resolved = late || tests ? kMissLate : kMissEarly;
    Way way{.wrong = pc + (i.wide ? 4 : 2), .taken = taken};
    if (pending_ != 0) [[unlikely]]
      land(available);
    const Addr last = pc + (i.wide ? 2 : 0);  // A branch is known by its last halfword.
    Entry* entry = find(last);
    if (entry == nullptr) {
      // By the sign of the offset, which counts from the second halfword after it.
      const bool back = i.conditional && target_if_direct < pc + 4;
      if (taken) {
        way.miss = !indirect && (back || (!i.conditional && !tests)) ? kMissEarly : resolved;
      } else if (back && resolved != kMissEarly) {
        way.miss = resolved;
        way.wrong = kNowhere;  // Not fetched in time.
      }
      allocate(last, taken ? next : target_if_direct, taken, now);
      return way;
    }
    if (entry->again != kNever) [[unlikely]] {
      if (available >= entry->settled) {
        entry->again = kNever;
      } else if (available >= entry->again) {
        entry->state = 1;
        entry->again = kNever;
      } else if (entry->settled == kNever) {
        entry->settled = now + kUpdate;
        until_ = now + kUpdate + kLong;
      }
    }
    const std::uint8_t state = entry->state;
    const bool predicted = state >= 2;
    if (predicted != taken || (taken && entry->target != next)) {
      way.miss = resolved;
      if (predicted) way.wrong = entry->target;
      way.loops = predicted;
    }
    entry->state = kNext[state][taken ? 1 : 0];
    if (taken) entry->target = next;
    return way;
  }

  // Whether a branch whose last halfword is at `pc` went as expected, which is noted. If this
  // is not sure, or there is more to note, it is false and nothing has changed.
  [[nodiscard]] bool expected(Addr pc, Addr next, bool taken) {
    Entry& entry = entries_[hints_[(pc >> 1) % hints_.size()]];
    if (entry.pc != pc || pending_ != 0 || entry.again != kNever) return false;
    if (taken ? entry.state < 2 || entry.target != next : entry.state >= 2) return false;
    entry.state = kNext[entry.state][taken ? 1 : 0];
    return true;
  }

  // Whether what was fetched some time before `now` may still have to be known.
  [[nodiscard]] bool changing(Cycle now) const { return now < until_; }

  // Time was set back.
  void settle() {
    until_ = 0;
    land(kNever);
    for (Entry& entry : entries_) entry.again = kNever;
  }

 private:
  // The second miss in a row goes to the strong state of the other direction.
  static constexpr std::array<std::array<std::uint8_t, 2>, 4> kNext{
      {{0, 1}, {0, 3}, {0, 3}, {2, 3}}};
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
  void allocate(Addr pc, Addr target, bool taken, Cycle now) {
    until_ = now + kUpdate + kLong;
    bool twin = false;
    for (std::size_t n = 0; n < pending_; ++n) {
      Entry& first = arriving_[n].entry;
      if (first.pc != pc) continue;
      twin = true;
      if (taken) first.state = 3;
      first.again = now + kUpdate;
      first.settled = kNever;
    }
    if (pending_ == arriving_.size()) land(arriving_[0].when);
    const auto state = static_cast<std::uint8_t>(taken && !twin ? 2 : 1);
    arriving_[pending_++] = {now + kUpdate, {pc, target, kNever, 0, state, twin}};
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

  std::array<Entry, kSets * kWays> entries_{};
  std::array<std::uint8_t, 256> hints_{};
  std::array<std::uint8_t, kSets> oldest_{};
  std::array<Pending, 4> arriving_{};
  std::size_t pending_ = 0;
  Cycle until_ = 0;  // Until when that matters.
};

// What was done with one instruction may depend on the ones before it, by the times that are
// kept here. All are relative to each other, so the cycle that they count from is arbitrary.
class Model {
 public:
  // The cycle of the last issue in an unpacked state.
  static constexpr Cycle kNow = 256;
  // How many stores to AXI SRAM back one may be for its line to take more.
  static constexpr std::uint32_t kShares = 63;

  struct Bytes {
    Addr addr = 0;
    std::uint32_t size = 0;
  };

  // All that what comes next depends on, but for the addresses that unpack() asks for. A time
  // long gone is as good as any other, so states that differ by one are the same.
  using Packed = std::array<char, 1024>;
  [[nodiscard]] std::string_view pack(Packed& out, unsigned back) const {
    Writer writer{out.data(), cycle_, back};
    const_cast<Model*>(this)->visit(writer);
    return {out.data(), static_cast<std::size_t>(writer.out - out.data())};
  }
  // `last` is what was accessed last, `line` the line of AXI SRAM that was stored to last, and
  // `store` gives the bytes stored so many stores ago.
  // `share` gives those of stores to AXI SRAM.
  template <class Store, class Share>
  void unpack(const std::string& in, Addr last, Addr line, const Store& store, const Share& share) {
    Reader reader{in.data()};
    visit(reader);
    if (slots_ == 1 && first_.memory) first_addr_ = last;
    if (wrote_ != 0) writes_[wrote_ - 1].line = line;
    for (std::size_t n = 0; n < waiting_; ++n) {
      Write& w = waits_[n];
      w.line = w.mask == 0 ? kNowhere : (share(shared_ - w.nth + 1).addr >> 5) + w.part;
    }
    for (Half& half : halves_) {
      for (std::size_t n = 0; n < half.next; ++n) {
        Stored& s = half.stores[n];
        if (s.nth > stored_) continue;  // It has been written.
        const Bytes bytes = store(stored_ - s.nth + 1);
        s.addr = bytes.addr;
        s.size = bytes.size;
      }
    }
  }
  // Starts again at `now`, as after an exception.
  void restart(Cycle now, Addr pc) {
    cycle_ = now;
    slots_ = 0;
    refetch(now, pc);
  }

  [[nodiscard]] Cycle cycle() const { return cycle_; }

  // What a step has to know of the state. See Pipeline::Node.
  [[nodiscard]] std::uint32_t loaded() const {
    std::uint32_t mask = 0;
    for (unsigned reg = 0; reg < 16; ++reg) mask |= from_load(reg) ? 1U << reg : 0U;
    return mask;
  }
  // When the last of what was fetched was there, counted from kNow, and not long before it.
  [[nodiscard]] Cycle available() const {
    return std::clamp<Cycle>(available_ + kNow, cycle_ + kNow - kFetched, cycle_ + 255) - cycle_;
  }
  [[nodiscard]] std::uint8_t stores() const {
    std::uint32_t most = 0;
    for (const Half& half : halves_) {
      for (const Stored& s : half.stores) {
        if (s.readable > cycle_) most = std::max(most, stored_ - s.nth + 1);
      }
    }
    return static_cast<std::uint8_t>(most);
  }
  // How many stores to AXI SRAM back an older line may have been stored to that takes more.
  [[nodiscard]] std::uint8_t shares() const {
    std::uint32_t most = 0;
    for (std::size_t n = 0; n < waiting_; ++n) {
      if (takes(waits_[n], cycle_)) most = std::max(most, shared_ - waits_[n].nth + 1);
    }
    return static_cast<std::uint8_t>(most);
  }
  // The newest line of AXI SRAM.
  [[nodiscard]] Addr newest() const {
    return wrote_ == 0 ? kNowhere : writes_[(wrote_ - 1) % writes_.size()].line;
  }
  [[nodiscard]] bool flags_just_set() const { return cycle_ < flags_ + kFlagsEarly; }
  [[nodiscard]] bool beside() const { return slots_ == 1 && first_.memory; }
  // Whether it matters that something goes to the line that was stored to last.
  [[nodiscard]] bool last_line_counts() const {
    return open() ||
           (wrote_ != 0 && writes_[(wrote_ - 1) % writes_.size()].ready + kForwards > cycle_);
  }
  [[nodiscard]] bool open() const {
    return wrote_ != 0 && !writes_[(wrote_ - 1) % writes_.size()].gone;
  }

  // The cycle in which the instruction at `pc` issues.
  Cycle issue(const Info& i, Addr pc, const Access& access, Cycle earliest) {
    if (wrote_ != 0 || waiting_ != 0) start_writes(std::max(cycle_, kSettled) - kSettled);
    if (redirect_ != kNever) {
      redirected(redirect_, pc);
      redirect_ = kNever;
    }
    Cycle available = supply(pc);
    if (i.wide && (pc & 7) == 6) available = supply(pc + 2, true);
    if (slots_ == 1 && i.kind == Class::Shifted && first_.kind == Class::Shift && first_early_) {
      // A shift in the first slot gives up its early result to the shifted operand after it.
      first_early_ = false;
      ready_[first_.dest] = cycle_ + 2;
    }
    Cycle latest = 0;
    Cycle t = std::max({cycle_, available, earliest, operands(i, latest)});
    if (i.in_it || i.conditional) t = std::max(t, late_flags_);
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
      bool again = false;
      Cycle ready = shared ? after_shared(i, access, t) : after_stores(access, t, &again);
      if (i.kind == Class::Load && i.dest == Info::kNone) ready = std::min(ready, t + 2);  // PLD
      if (shared) {
        if (ready != t) cycle_ = t = ready;
      } else if (ready != t) {
        // Unless that is the very store it waits for. Then it comes back by itself.
        if (again) {
          slots_ = 0;
        } else if (slots_ == 1 && first_.dest != Info::kNone) {
          ready_[first_.dest] += ready - t;
        }
        cycle_ = t = ready;
      } else if (access.elsewhere) [[unlikely]] {
        cycle_ = ++t;  // It starts again.
      }
      if (access.overruns()) [[unlikely]]
        cycle_ = ++t;
    }
    record(i, access, t, latest <= t);
    if (alone) slots_ = 2;
    const bool held = behind_ != 0;  // By another divide.
    leave(t, i.wide);
    if (i.divide) {
      behind_ = held ? 0 : kBehind;
      behind_at_ = t;
    }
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

  // After a branch.
  void branched(const Way& way) {
    if (way.miss != 0) {
      redirect_ = cycle_ + way.miss;
      wrong_ = way.wrong;
      loops_ = way.loops;
    } else if (way.taken) {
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

 private:
  // From an instruction leaving the queue to the first cycle that what is then read can issue.
  static constexpr Cycle kFetch = 4;
  // The queue holds instructions of either size: how far back the one is that has to have left.
  static constexpr std::uint32_t kQueue = 12;
  static constexpr Cycle kNarrow = 4;  // How long the word that a narrow store changes takes.
  static constexpr Cycle kLine = 5;  // From the last of one line's bytes to the first of the next.
  // How far past a branch lines are asked for before it is known to have gone another way.
  static constexpr Addr kAheadBytes = 36;
  // A doubleword of a line follows the one before it, once the last instruction of the one
  // `kBuffer` before it is among the `kDecoded` next to issue, and `kSame` cycles have passed.
  static constexpr std::uint32_t kDecoded = 7;
  static constexpr std::uint32_t kBuffer = 3;
  static constexpr Cycle kSame = 5;
  // The second doubleword of a line comes `kSecond` cycles after the last instruction that begins
  // in the second of the line before is among the next `kDecoded` to issue.
  static constexpr Cycle kSecond = 10;
  static constexpr unsigned kRow = 3;  // Only if it was run through from there.
  // A new line comes `kRoom` cycles after all but the last `kLeft` halfwords before it, a
  // doubleword, have issued, and `kTwo` cycles after the instruction `kDepth` back. It is asked for
  // when there is room for it, once the last instruction that begins in the first doubleword of the
  // line before is among the next `kWaiting` to issue, and comes `kTwo` cycles after that. If that
  // line was not run through from its start, it is after everything before it instead, unless a
  // branch led there. Fitted to streams of many kinds.
  static constexpr std::uint32_t kLeft = 4;
  static constexpr Cycle kRoom = 2;
  static constexpr std::uint32_t kDepth = 17;
  static constexpr Cycle kTwo = 10;
  static constexpr std::uint32_t kWaiting = 4;
  // This many instructions after a divide leave the queue with it, and wait for it elsewhere. After
  // one that waited for another divide none do.
  static constexpr std::uint32_t kBehind = 2;
  static constexpr Cycle kData = 3;   // From a load's read to the fetch whose place it takes.
  static constexpr Cycle kAhead = 4;  // How long before it issues an instruction is there.
  // Lines to be written to AXI SRAM wait for the second tick of a timer, which starts with the
  // first store when none wait. The memory is busy with them `kDrain` later. There is room for
  // four doublewords, and a store that finds none makes the oldest line go, `kFull` later.
  static constexpr Cycle kTick = 64;
  static constexpr Cycle kDrain = 4;
  static constexpr Cycle kFull = 4;
  static constexpr Cycle kMerges = 2;     // How long a store has a place of its own.
  static constexpr Cycle kCloses = 1;     // It takes no more stores from this long before.
  static constexpr Cycle kFollows = 16;   // How long after it stores to that line go at once.
  static constexpr Cycle kForwards = 16;  // How long a load can still take what was made to go.
  static constexpr Cycle kLoad = 2;       // From the issue of a load to its read,
  static constexpr Cycle kAsk = 8;        // and from the read of a line of code to its arrival.
  static constexpr Cycle kThere = 20;     // How long after that it no longer matters when.
  static constexpr Cycle kOverdue = 50;   // Less than how far back the state goes.
  static constexpr Cycle kLineReads = 5;  // How long a read keeps the memory.
  static constexpr Cycle kTurned = 8;     // How long after a write a line of code is late.
  static constexpr Cycle kSettled = 40;   // No read is asked for that long before an issue.
  static constexpr Cycle kShared = 5;     // What a load takes longer from AXI SRAM than from DTCM.
  static constexpr Cycle kTurn = 2;       // From a line's last bytes to a load.
  // The next line goes before a load with at most `kSeen` instructions after it in its line, if
  // its first bytes come within `kAsked` cycles.
  static constexpr unsigned kSeen = 0;
  static constexpr Cycle kAsked = 2;

  // What is still to be written to one half of the memory, the words whose address has bit 2
  // clear or set. Each half has a buffer of its own.
  struct Stored {
    std::uint32_t nth = 0;  // Which store it is part of.
    Addr addr = 0;          // Of all the instruction stores,
    std::uint32_t size = 0;
    Cycle done = 0;      // when this part of it has been written,
    Cycle readable = 0;  // and when a load may read any of it.
    Cycle room = 0;      // When the fourth store after it may issue.
    Cycle at = 0;        // When it issued.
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
    Cycle ready = 0;  // When it can be written,
    Cycle last = 0;   // and when the last store to it issued.
    Cycle done = 0;
    std::uint32_t nth = 0;  // Which store to AXI SRAM was the last to it,
    std::uint8_t part = 0;  // and which of the lines of that store it is.
    bool due = false;       // It is written before its time, as the room is needed.
    bool gone = false;      // It is being written, and takes no more stores.
  };
  // Such a write, to come: from when on it can be, and for how long it keeps the memory. A
  // doubleword takes a cycle, or two if only some of it is new, as the memory corrects errors.
  struct Write {
    Cycle ready = 0;
    std::uint8_t cycles = 0;
    std::uint8_t beats = 0;
    bool partly = false;    // The last doubleword.
    bool due = false;       // It goes before its time, as the room is needed.
    std::uint8_t part = 0;  // As in Written.
    std::uint32_t nth = 0;
    std::uint32_t mask = 0;
    Addr line = 0;

    // Finds the times that writing it takes.
    void measure() {
      cycles = 1;
      beats = 0;
      for (unsigned at = 0; at < 32; at += 8) {
        const unsigned bytes = mask >> at & 0xFF;
        if (bytes == 0) continue;
        partly = bytes != 0xFF;
        ++beats;
        cycles = static_cast<std::uint8_t>(cycles + (partly ? 2 : 1));
      }
    }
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
    row_ = 0;
    word_ = pc >> 3;
    available_ = now;
    last_ = std::max(last, now + 3 - (pc >> 3 & 3));
    walked_ = 0;
    kept_ = false;
    held_ = pc >> 5;
    ahead_ = kNever;
    left_.fill(0);
    behind_ = 0;
    parts_.fill(0);
    entered_ = 0;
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
        // What is there already is not read again.
        const Cycle last = last_;
        refetch(std::max(now, last_ + (pc >> 3 & 3) - 3), pc, last_);
        walked_ = last_;
        kept_ = true;
        last_ = last;
        return;
      }
      now = reads_line(known + 3 <= last_ ? last_ + kLine : known + kMissEarly + kLine);
    }
    refetch(now, pc);
  }

  // ITCM is read eight aligned bytes at a time, one read a cycle, when the queue has room. A
  // load from ITCM takes the place of a fetch.
  Cycle supply(Addr pc, bool across = false) {
    if (word_ != pc >> 3) {
      available_ = arrival(pc);
      if ((pc >> 5) != held_) {
        if (in_lines(pc) && ahead_ == kNever) available_ = reads_line(available_);
        held_ = pc >> 5;
        last_ = std::max(ahead_ == kNever ? 0 : last_, available_ + 3 - (pc >> 3 & 3));
        walked_ = 0;
        kept_ = false;
        // A branch taken to it left nothing before it. A whole 32-bit instruction makes room a
        // cycle sooner than one that this line has the second half of.
        entered_ = word_ == kNowhere ? 0 : left_[(count_ - 1) % left_.size()];
        whole_ = wide_ && !across && entered_ != 0;
        if (whole_) --entered_;
        ahead_ = kNever;
      }
      // The rest of the line follows.
      if (in_lines(pc) && waits_for_second(pc)) last_ = std::max(last_, available_ + 2);
      row_ = word_ + 1 == pc >> 3 ? std::min(row_ + 1, kRow) : 0;
      word_ = pc >> 3;
      begun_[++entry_ % begun_.size()] = count_;
      across_[entry_ % across_.size()] = across;
    }
    return available_;
  }
  // Whether the next line was asked for by `now`, although nothing in it is needed yet. `rest`
  // instructions of this one follow the current one.
  void read_ahead(Cycle now, unsigned rest) {
    if (rest > kSeen || ahead_ != kNever) return;
    const Cycle room = parts_[(parts_out_ - 1 - kLeft) % parts_.size()];
    const Cycle at = std::max({std::max(last_, walked_) + kLine, port_, room + kRoom});
    if (at > now + kAsked) return;
    ahead_ = reads_line(at);
    last_ = ahead_ + 3;
  }
  // How many instructions ago one was the last, as far as left_ goes back.
  [[nodiscard]] std::uint32_t since(std::uint32_t begun) const {
    return std::min<std::uint32_t>(count_ - begun, 31 - kDecoded);
  }
  // Whether this is the second doubleword of a line, and the line before was run through from its
  // second to its end.
  [[nodiscard]] bool waits_for_second(Addr pc) const { return (pc >> 3 & 3) == 1 && row_ == kRow; }
  // How many instructions ago the last one began in the doubleword three before this one. One that
  // is only partly in it counts.
  [[nodiscard]] std::uint32_t since_third() const {
    return since(begun_[(entry_ - 2) % begun_.size()]) +
           (across_[(entry_ - 2) % across_.size()] ? 0U : 1U);
  }
  // When the next eight bytes can be used.
  [[nodiscard]] Cycle arrival(Addr pc) const {
    if (in_lines(pc)) {
      // AXI SRAM is read to the end of an aligned 32 bytes, eight bytes a cycle, and the next
      // read follows that.
      // Seven instructions wait to issue, and three doublewords before them.
      const std::uint32_t begun = begun_[(entry_ + 2 - kBuffer) % begun_.size()];
      const Cycle room = left_[(count_ - 1 - kDecoded - since(begun)) % left_.size()];
      if ((pc >> 5) == held_) {
        Cycle ready = std::max(available_ + 1, room + kSame);
        if (waits_for_second(pc)) {
          const std::uint32_t back = since_third();
          ready = std::max(ready, left_[(count_ - back - (kDecoded - 1)) % left_.size()] + kSecond);
        }
        return ready;
      }
      if (ahead_ != kNever && pc >> 5 == held_ + 1 && (pc & 31) < 8) return ahead_;
      // A line that was there already is gone through before the next is read, but a branch from
      // it does not wait for that.
      const Cycle walked = pc >> 5 == held_ + 1 ? walked_ : kept_ ? available_ : 0;
      Cycle passed = word_ == kNowhere ? 0 : entered_ + kTwo;
      if (row_ >= kRow && pc >> 5 == held_ + 1) {
        const std::uint32_t back = std::min(since_third() + kWaiting, 31U);
        passed = left_[(count_ - back) % left_.size()] + kTwo - (whole_ ? 1 : 0);
      }
      return std::max({std::max(last_, walked) + kLine, port_,
                       parts_[(parts_out_ - 1 - kLeft) % parts_.size()] + kRoom,
                       left_[(count_ - kDepth) % left_.size()] + kTwo, passed});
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
  void leave(Cycle t, bool wide) {
    if (behind_ != 0) {
      --behind_;
      t = std::min(t, behind_at_);
    }
    wide_ = wide;
    left_[count_++ % left_.size()] = t;
    for (unsigned n = wide ? 2 : 1; n != 0; --n) parts_[parts_out_++ % parts_.size()] = t;
  }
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
    if (f.sets_carry && i.carries) return false;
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
          // Even this needs a place among those that wait for AXI SRAM.
          if (any_waits(t) && room_left(t) == 0) push_out(t);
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
    ++stored_;
    std::array<Stored*, 16> parts{};
    std::size_t count = 0;
    Cycle done = 0;
    for (Addr word = access.addr & ~Addr{3}; word < access.addr + access.size; word += 4) {
      Half& half = halves_[word >> 2 & 1];
      const Cycle start = std::max(t + 3 + ((word >> 3) - (access.addr >> 3)), half.done);
      half.done = start + (narrow ? kNarrow : 1);
      done = std::max(done, half.done);
      Stored& s = half.stores[half.next++ % half.stores.size()];
      s = {stored_, access.addr, access.size,    half.done, 0, narrow ? start + 1 : start - 1,
           t,       narrow,      access.multiple};
      if (count < parts.size()) parts[count++] = &s;
    }
    for (std::size_t n = 0; n < count; ++n) parts[n]->readable = done + 1;
    readable_ = std::max(readable_, done + 1);
  }

  // A load of what is still to be written starts again once it has been, and a store waits
  // for room.
  [[nodiscard]] Cycle after_stores(const Access& access, Cycle t, bool* alone = nullptr) const {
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
      std::size_t live = 1;
      while (live < half.stores.size() - 1 && half.last(live + 1).done >= t) ++live;
      // The last store that it overlaps, and how many are written before it or with it.
      std::size_t back = 1;
      while (back <= live && (access.addr >= half.last(back).addr + half.last(back).size ||
                              half.last(back).addr >= access.addr + access.size)) {
        ++back;
      }
      if (back <= live && half.last(back).done > t) {
        const Stored& s = half.last(back);
        std::size_t first = live;
        while (half.last(first).done <= t) --first;
        // The words of one store count once.
        std::size_t count = 1;
        for (std::size_t n2 = back + 1; n2 <= first; ++n2) count += half.last(n2).nth != s.nth;
        Cycle ready = s.readable + count - 1;
        // The load was on its way with the store, and has to start again.
        if (s.at == t) {
          if (count < 3) ++ready;
          if (alone != nullptr) *alone = true;
        }
        if (s.narrow && t + kNarrow > half.last(first).done) {
          // While a word is being changed it tries again every other cycle.
          ready = s.done + (s.done - t + 1) % 2;
        }
        if (s.multiple && access.multiple) {
          // Longer by how many more words it reads from the lower half, unless it came late.
          const Cycle lower = (1 - access.addr / 4 % 2 + access.size / 4) / 2;
          if (lower > 1 && ready > t + 2) ready += std::min<Cycle>(lower - 1, ready - t - 2);
        }
        until = std::max(until, ready);
      }
      for (std::size_t n2 = live; n2 != 0; --n2) {
        const Stored& s = half.last(n2);
        if (s.narrow && n2 != back && s.done == until + 1) ++until;  // It is being written.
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
          t < open.ready + (open.due ? kForwards : 0) && (bytes & ~std::uint64_t{open.mask}) == 0)
        return std::max(t, open.last + 2);
    }
    // A read of a line of code that has begun goes first.
    Cycle free = std::max(t, port_ == 0 ? 0 : port_ + 1);
    if (in_lines(held_ << 5) && held_ == word_ >> 2) {
      read_ahead(free, access.rest);
      const Cycle last = std::max(last_, walked_);
      if (free > last - kLine - kTurn) free = std::max(free, last + kTurn);
    }
    const bool beside =
        slots_ == 1 && first_.kind == Class::Load && in_lines(first_addr_) && t == cycle_;
    if (!beside) free = reads(free + kLoad, true) - kLoad;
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
        if (!w.gone && w.line == access.addr >> 5) return t;
      } else if (w.done <= t) {
        break;
      }
      beats += w.beats();
      if (beats > 8 || back == 6) return std::max(t, w.done);
    }
    return t;
  }
  // Stores to the same 32 bytes are written together, some time after the first of them.
  // An older line that can still take what is stored to it.
  [[nodiscard]] Write* waits_for(Addr line, Cycle t) {
    for (std::size_t n = 0; n < waiting_; ++n) {
      if (waits_[n].line == line && takes(waits_[n], t)) return &waits_[n];
    }
    return nullptr;
  }
  [[nodiscard]] bool takes(const Write& w, Cycle t) const {
    return !w.due && w.ready > t && shared_ - w.nth < kShares;
  }
  // A store to a doubleword with these bytes needs room for a while, even if it was there already.
  void takes_place(std::uint32_t mask, Addr at, Cycle t) {
    if (room_left(t) == 0) push_out(t);
    if ((mask >> (at & 24) & 0xFF) == 0) return;
    merged_[1] = merged_[0];
    merged_[0] = t;
  }
  void write_shared(const Access& access, Cycle t) {
    ++shared_;
    Write* older = nullptr;
    if (wrote_ != 0) {
      const Written& w = writes_[(wrote_ - 1) % writes_.size()];
      if (w.line == access.addr >> 5 && w.line == (access.addr + access.size - 1) >> 5 &&
          t >= w.ready && t < written_by(to_write(w)) && !w.due)
        return;
    }
    for (Addr at = access.addr; at < access.addr + access.size; ++at) {
      const auto part = static_cast<std::uint8_t>((at >> 5) - (access.addr >> 5));
      const Written* const open = wrote_ == 0 ? nullptr : &writes_[(wrote_ - 1) % writes_.size()];
      if (open == nullptr || open->line != at >> 5 || open->gone ||
          t + (open->due ? kCloses : 0) >= open->ready) {
        if (older == nullptr || older->line != at >> 5) older = waits_for(at >> 5, t);
        if (older != nullptr) {
          if (at == access.addr) takes_place(older->mask, at, t);
          older->mask |= 1U << (at & 31);
          older->nth = shared_;
          older->part = part;
          older->measure();
          continue;
        }
        if (wrote_ != 0) {
          Written& w = writes_[(wrote_ - 1) % writes_.size()];
          const Cycle before = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
          w.done = std::max(before, t) + 3 + 2 * w.beats();
          write(w);
        }
        // What is stored to a line soon after it was made to go follows it at once.
        const bool follows =
            open != nullptr && open->line == at >> 5 && open->due && t < open->ready + kFollows;
        writes_[wrote_++ % writes_.size()] = {at >> 5, 0, second_tick(t), t, kNever};
        if (follows) {
          Written& next = writes_[(wrote_ - 1) % writes_.size()];
          next.ready = t + kFull;
          next.due = true;
        }
      }
      Written& w = writes_[(wrote_ - 1) % writes_.size()];
      if (at == access.addr) takes_place(w.mask, at, t);
      w.mask |= 1U << (at & 31);
      w.last = t;
      w.nth = shared_;
      w.part = part;
    }
  }
  // How many doublewords more can wait. A store that has just issued has a place of its own, even
  // if it goes to one that is there.
  [[nodiscard]] unsigned room_left(Cycle t) const {
    unsigned beats = 0;
    for (const Cycle at : merged_) beats += at + kMerges >= t ? 1U : 0U;
    if (open() && !writes_[(wrote_ - 1) % writes_.size()].due) {
      beats += writes_[(wrote_ - 1) % writes_.size()].beats();
    }
    for (std::size_t n = 0; n < waiting_; ++n)
      beats += waits_[n].due || waits_[n].ready <= t ? 0U : waits_[n].beats;
    return beats < 4 ? 4 - beats : 0;
  }
  // Makes the oldest line go now.
  void push_out(Cycle t) {
    for (std::size_t n = 0; n < waiting_; ++n) {
      if (!waits_[n].due && waits_[n].ready > t) {
        waits_[n].due = true;
        waits_[n].ready = t + kFull;
        return;
      }
    }
    Written& w = writes_[(wrote_ - 1) % writes_.size()];
    if (w.due) return;
    w.due = true;
    w.ready = t + kFull;
  }
  // When a line that is first stored to at `t` can be written.
  Cycle second_tick(Cycle t) {
    if (!any_waits(t)) tick_ = t;
    return tick_ + ((t - tick_) / kTick + 2) * kTick + kDrain;
  }
  [[nodiscard]] bool any_waits(Cycle t) const {
    if (open() && writes_[(wrote_ - 1) % writes_.size()].ready > t) return true;
    for (std::size_t n = 0; n < waiting_; ++n) {
      if (waits_[n].ready > t) return true;
    }
    return false;
  }
  // It will be written, and takes no more stores.
  void write(Written& w) {
    if (w.gone) return;
    w.gone = true;
    if (waiting_ == waits_.size()) start(0);
    waits_[waiting_++] = to_write(w);
  }
  [[nodiscard]] static Write to_write(const Written& w) {
    Write x{w.ready, 0, 0, false, w.due, w.part, w.nth, w.mask, w.line};
    x.measure();
    return x;
  }
  // When a write is over if nothing is in its way. Until then it takes in what is stored there.
  [[nodiscard]] static Cycle written_by(const Write& w) {
    return w.ready + (w.due ? 0 : w.beats - 1) + w.cycles + 2;
  }
  // When a write that waits can start: not while the memory is busy.
  [[nodiscard]] Cycle starts(const Write& w) const {
    return std::max(w.ready + (w.due ? 0 : w.beats - 1), busy_ + (turned_ ? 2 : 0));
  }
  void start(std::size_t n) {
    const Write w = waits_[n];
    const Cycle at = starts(w);
    busy_ = at + w.cycles;
    turned_ = true;
    partly_ = w.partly;
    std::copy(waits_.begin() + static_cast<std::ptrdiff_t>(n) + 1,
              waits_.begin() + static_cast<std::ptrdiff_t>(waiting_),
              waits_.begin() + static_cast<std::ptrdiff_t>(n));
    --waiting_;
  }
  // The writes that start by `now`.
  void start_writes(Cycle now) {
    if (wrote_ != 0) {
      Written& open = writes_[(wrote_ - 1) % writes_.size()];
      if (!open.gone && to_write(open).ready <= now) write(open);
    }
    while (waiting_ != 0) {
      // The fullest first of those that are due together. Long ago is all the same.
      const auto due = [&](const Write& w) { return std::max(w.ready + kOverdue, cycle_); };
      std::size_t next = 0;
      for (std::size_t n = 1; n < waiting_; ++n) {
        const Cycle a = due(waits_[n]), b = due(waits_[next]);
        if (a < b || (a == b && waits_[n].beats > waits_[next].beats)) next = n;
      }
      if (starts(waits_[next]) > now) return;
      start(next);
    }
  }
  // When a read of AXI SRAM at `at` really is: it waits for a write that has started. The first
  // line of code after one is a cycle late even then.
  [[nodiscard]] Cycle reads(Cycle at, bool load = false) {
    if (wrote_ == 0 && waiting_ == 0 && !turned_) return at;
    start_writes(at);
    if (turned_) {
      if (load ? at < busy_ : at + 1 < busy_) {
        at = busy_;
      } else if (load) {
        at += partly_ && at == busy_ ? 1 : 0;
      } else if (at < busy_ + kTurned) {
        at += partly_ && at + 1 == busy_ ? 2 : 1;
      }
      turned_ = false;
    }
    busy_ = at + kLineReads;
    return at;
  }
  // The same for a line of code, which was asked for well before it is there.
  [[nodiscard]] Cycle reads_line(Cycle at) {
    // Nothing waits for one that has been there for long, and when that was is not kept exactly.
    if (at < kAsk || at + kThere < cycle_) return at;
    return reads(at - kAsk) + kAsk;
  }
  // When everything has been.
  [[nodiscard]] Cycle written(Cycle t) {
    const Written& w = writes_[(wrote_ - 1) % writes_.size()];
    const Cycle before = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
    const Cycle done = std::max(before, t) + 4 + 3 * w.beats();
    wrote_ = 0;
    waiting_ = 0;
    turned_ = false;
    return done;
  }

  // Times are relative to kNow. Those more than `back` before it no longer matter.
  struct Writer {
    static constexpr bool kReads = false;
    void time(Cycle t, unsigned back) {
      const auto since = static_cast<std::int64_t>(t - now);
      const std::int64_t kept = std::clamp<std::int64_t>(since, -std::int64_t{back}, 0xFF00);
      raw(static_cast<std::uint16_t>(t == kNever ? 0xFFFF
                                                 : static_cast<std::int64_t>(kNow) + kept));
    }
    template <class T>
    void raw(const T& v) {
      std::memcpy(out, &v, sizeof v);
      out += sizeof v;
    }
    char* out;
    Cycle now;
    unsigned fetched;
  };
  struct Reader {
    static constexpr bool kReads = true;
    void time(Cycle& t, unsigned) {
      std::uint16_t v = 0;
      raw(v);
      t = v == 0xFFFF ? kNever : v;
    }
    template <class T>
    void raw(T& v) {
      std::memcpy(&v, in, sizeof v);
      in += sizeof v;
    }
    const char* in;
    unsigned fetched = 0;  // Not used.
  };

  // Reads or writes the state. What it leaves out has no effect any more.
  template <class S>
  void visit(S& s) {
    const auto small = [&](auto& v) {
      auto byte = static_cast<std::uint8_t>(v);
      s.raw(byte);
      if constexpr (S::kReads) v = static_cast<std::remove_reference_t<decltype(v)>>(byte);
    };
    if constexpr (S::kReads) cycle_ = kNow;
    small(slots_);
    if (slots_ == 1) {
      s.raw(first_);
      small(first_early_);
      small(first_rewrites_);
      small(first_slow_shift_);
      small(first_private_);
      unsigned where = (first_addr_ < 0x10000   ? 0U
                        : in_lines(first_addr_) ? 8U
                                                : 16U) |
                       (first_addr_ & 7);
      small(where);
    }
    for (std::size_t reg = 0; reg < 16; ++reg) {
      From from = from_[reg];
      if constexpr (!S::kReads) {
        // Whether it was loaded always matters to a branch, and whether it was conditional to a
        // transfer that writes its base back.
        if (ready_[reg] < cycle_ && from != From::Conditional) {
          from = from_load(static_cast<unsigned>(reg)) ? From::Word : From::Plain;
        }
      }
      small(from);
      from_[reg] = from;
      s.time(ready_[reg], 1);
    }
    s.time(issued_, 2);
    s.time(drain_, 0);
    s.time(flags_, kFlagsEarly);
    s.time(late_flags_, 0);

    s.raw(word_);
    s.raw(held_);
    s.time(available_, s.fetched);
    s.time(redirect_, 8);
    if (redirect_ != kNever) {
      s.raw(wrong_);
      small(loops_);
    }
    const bool lines = in_lines(held_ << 5);
    const std::uint32_t queue = lines ? 32 : kQueue;
    if constexpr (S::kReads) {
      count_ = 32;
      entry_ = 3;
      left_.fill(kNow - kLong);
      parts_.fill(kNow - kLong);
      parts_out_ = 8;
    }
    for (std::uint32_t n = 1; n <= queue; ++n) {
      s.time(left_[(count_ - n) % left_.size()], s.fetched);
    }
    if (lines) {
      for (std::uint32_t n = 1; n <= kLeft + 1; ++n) {
        s.time(parts_[(parts_out_ - n) % parts_.size()], s.fetched);
      }
    }
    for (std::uint32_t n = 0; n < (lines ? 3U : 2U); ++n) {
      std::uint32_t& begun = begun_[(entry_ - n) % begun_.size()];
      std::uint32_t back = since(begun);
      small(back);
      if constexpr (S::kReads) begun = count_ - back;
      if (lines) small(across_[(entry_ - n) % across_.size()]);
    }
    if (lines) small(row_);
    // How many branches were taken in a row.
    unsigned run = last_taken_ + 1 >= cycle_ ? std::min(run_, 5U) : 0;
    small(run);
    if constexpr (S::kReads) run_ = run;
    s.time(last_taken_, 2);
    s.time(walked_, kLong);
    s.time(entered_, s.fetched);
    small(wide_);
    small(whole_);
    small(behind_);
    if (behind_ != 0) s.time(behind_at_, s.fetched);
    small(kept_);
    s.time(last_, kLong);  // Up to two lines are read before a branch is known to go elsewhere.
    s.time(port_, s.fetched);
    s.time(ahead_, s.fetched);
    if constexpr (S::kReads) next_data_ = 0;
    s.time(data_until_, s.fetched);
    bool reads = data_until_ + kLong > cycle_;
    small(reads);
    if (reads) {
      for (std::size_t n = 1; n <= data_.size(); ++n) {
        s.time(data_[(next_data_ - n) % data_.size()], s.fetched);
      }
    }

    if constexpr (S::kReads) stored_ = 256;
    s.time(readable_, 0);
    for (Half& half : halves_) {
      std::size_t live = 0;
      if constexpr (!S::kReads) {
        for (std::size_t back = 1; back < half.stores.size(); ++back) {
          const Stored& x = half.last(back);
          if (x.done >= cycle_ || x.readable > cycle_ || x.room > cycle_) live = back;
        }
      }
      small(live);
      if constexpr (S::kReads) half.next = live;
      s.time(half.done, 1);
      for (std::size_t back = live; back != 0; --back) {
        Stored& x = half.stores[(half.next - back) % half.stores.size()];
        // Which store it was, if its address matters.
        std::uint32_t since = x.readable > cycle_ ? stored_ - x.nth + 1 : 0;
        small(since);
        if constexpr (S::kReads) x.nth = stored_ + 1 - since;
        s.time(x.done, 1);
        s.time(x.readable, 0);
        s.time(x.room, 0);
        s.time(x.at, 1);
        small(x.narrow);
        small(x.multiple);
      }
    }

    // After a step of many cycles, writes that are over would seem to be still to come.
    if constexpr (!S::kReads) {
      if (wrote_ != 0 || waiting_ != 0) start_writes(std::max(cycle_, kSettled) - kSettled);
    }
    // The lines still to be written, the newest last. Of the others only how much matters.
    std::size_t lines_left = 0;
    if constexpr (!S::kReads) {
      while (
          lines_left < std::min(wrote_, writes_.size()) &&
          (lines_left == 0 || writes_[(wrote_ - 1 - lines_left) % writes_.size()].done > cycle_)) {
        ++lines_left;
      }
    }
    small(lines_left);
    if constexpr (S::kReads) wrote_ = lines_left;
    if constexpr (S::kReads) shared_ = 256;
    for (std::size_t back = lines_left; back != 0; --back) {
      Written& w = writes_[(wrote_ - back) % writes_.size()];
      std::uint32_t mask = w.mask;
      if (back != 1) {
        mask = 0;
        for (unsigned at = 0; at < 32; at += 8) mask |= (w.mask >> at & 0xFF) != 0 ? 1U << at : 0U;
      }
      s.raw(mask);
      if constexpr (S::kReads) w.mask = mask;
      if (back == 1) {
        std::uint32_t since = std::min(shared_ - w.nth, kShares);
        small(since);
        if constexpr (S::kReads) w.nth = shared_ - since;
        small(w.part);
        small(w.gone);
        s.time(w.ready, 60);
        small(w.due);
      }
      s.time(w.last, back == 1 ? 2 : 0);
      s.time(w.done, 0);
    }
    // Only where in its period the timer is, if it runs.
    if constexpr (!S::kReads) {
      if (!any_waits(cycle_)) tick_ = cycle_;
      if (tick_ < cycle_) tick_ += (cycle_ - tick_) / kTick * kTick;
    }
    s.time(tick_, kTick);
    for (Cycle& at : merged_) s.time(at, kMerges + 1);
    small(waiting_);
    for (std::size_t n = 0; n < waiting_; ++n) {
      s.time(waits_[n].ready, 60);
      small(waits_[n].cycles);
      small(waits_[n].beats);
      small(waits_[n].partly);
      small(waits_[n].due);
      // What is in it, if there can be more.
      bool more = false;
      if constexpr (!S::kReads) more = takes(waits_[n], cycle_);
      small(more);
      if (!more) continue;
      std::uint32_t since = shared_ - waits_[n].nth;
      small(since);
      if constexpr (S::kReads) waits_[n].nth = shared_ - since;
      small(waits_[n].part);
      s.raw(waits_[n].mask);
    }
    s.time(busy_, 60);
    small(turned_);
    small(partly_);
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
  std::array<Write, 8> waits_{};
  std::size_t waiting_ = 0;
  std::uint32_t shared_ = 0;       // Stores to AXI SRAM.
  std::array<Cycle, 2> merged_{};  // The last stores to a doubleword that was there already.
  Cycle tick_ = 0;                 // One of the timer's.
  Cycle busy_ = 0;                 // Until when AXI SRAM is.
  bool turned_ = false;            // It was written to since it was read,
  bool partly_ = false;            // and the last doubleword only in part.
  bool whole_ = false;             // Whether a 32-bit instruction ended where this line begins.
  std::uint32_t behind_ = 0;       // How many of the next instructions have left the queue already,
  Cycle behind_at_ = 0;            // and when.
  Cycle ahead_ = kNever;  // When the next line's first bytes are there, if it was asked for.
  Cycle port_ = 0;        // When the data side of AXI SRAM is free.
  Cycle drain_ = 0;
  Cycle flags_ = 0;
  Cycle late_flags_ = 0;  // When an IT block or a branch may issue after a multiplication set some.

  Addr word_ = kNowhere;
  Cycle available_ = 0;
  Cycle redirect_ = kNever;
  Addr wrong_ = 0;                // Where it seemed to go before.
  std::array<Cycle, 32> left_{};  // When each instruction left the queue,
  bool wide_ = false;             // Whether the last one was of 32 bits.
  std::array<Cycle, 8> parts_{};  // and each halfword.
  std::uint32_t parts_out_ = 0;
  std::uint32_t count_ = 0;               // Instructions.
  std::array<std::uint32_t, 4> begun_{};  // Which instruction was the first of each doubleword.
  std::array<bool, 4> across_{};          // Whether that began in the one before.
  unsigned row_ = 0;  // How many doublewords before the current one were run through.
  std::uint32_t entry_ = 0;
  Cycle last_taken_ = 0;
  Cycle last_ = 0;      // When the line's last bytes are there.
  Cycle entered_ = 0;   // When the last instruction before the line issued.
  Cycle walked_ = 0;    // When they are taken, of a line that was there already,
  bool kept_ = false;   // as this one was.
  bool loops_ = false;  // Whether the branch was expected to be taken.
  Addr held_ = 0;       // The line, by its number.
  unsigned run_ = 0;
  std::array<Cycle, 8> data_{};  // When ITCM was read as data instead.
  std::size_t next_data_ = 0;
  Cycle data_until_ = 0;

  std::array<Half, 2> halves_{};
  Cycle readable_ = 0;        // When all may be read.
  std::uint32_t stored_ = 0;  // Stores.
};

// The model, but remembering what it did. Programs repeat the same few thousand steps, so nearly
// every instruction is a step from one known state to another, which takes no more than finding
// it. A step depends only on the state and on what `Edge` holds. What changes from one time
// round a loop to the next is not in the state: addresses, and the branch target cache.
class Pipeline {
 public:
  static constexpr Addr kIndirect = Branches::kIndirect;

  // With `remember` false, each step is the model's. The cycles are the same.
  explicit Pipeline(bool remember = true) : remember_(remember) {
    model_.busy(kNow);
    model_at_ = kNow;
    settle();
  }
  Pipeline(const Pipeline&) = delete;
  Pipeline& operator=(const Pipeline&) = delete;

  // Starts again at `now`, as after an exception.
  void restart(Cycle now, Addr pc) {
    if (now < cycle_) {
      branches_.settle();  // Time was set back.
      model_ = {};
      model_.busy(kNow);
      cycle_ = now;
      model_at_ = kNow;
      node_ = &lone_;
      alone_ = 1;
    } else {
      load();
    }
    model_.restart(relative(now), pc);
    settle();
  }

  [[nodiscard]] Cycle cycle() const { return cycle_; }

  // The cycle in which `op`, at `pc`, issues, not before `earliest`.
  [[gnu::always_inline]] Cycle issue(const Op& op, const Info& i, Addr pc, Cycle earliest) {
    const std::uint32_t kind = kIssue | changing() | std::uint32_t{i.in_it} << 3;
    return issue({std::bit_cast<std::uint64_t>(op), pc, kind}, i, nullptr, earliest);
  }
  // A load, store or transfer.
  [[gnu::always_inline]] Cycle issue(const Op& op, const Info& i, Addr pc, const Access& access,
                                     Cycle earliest) {
    std::uint32_t kind = kIssue | changing() | std::uint32_t{i.in_it} << 3 | kind_of(access);
    if (!access.write && node_->seen.stores != 0 && overlaps(access)) [[unlikely]]
      kind = kUnknown;
    const bool older = access.write && (node_->seen.shares != 0 || node_->seen.open) &&
                       in_lines(access.addr) && goes_back(access);
    if (older) [[unlikely]]
      kind = kUnknown;
    const bool lone = node_ == &lone_;
    const Cycle t = issue({std::bit_cast<std::uint64_t>(op), pc, kind}, i, &access, earliest);
    note(access);
    // The line that was stored to last is then not the newest.
    if ((older || lone) && access.write && in_lines(access.addr)) line_ = model_.newest();
    return t;
  }

  // After a load on the private bus, with the instruction at `pc` that follows it.
  Cycle followed(const Info& i, Addr pc) {
    load();
    model_.followed(i, pc);
    settle();
    return cycle_;
  }

  // After an instruction that took until `until` and let nothing issue with it.
  void busy(Cycle until) {
    const Cycle cycles = until - cycle_;
    const Step step{cycles, 0, cycles < 0x100 ? kBusy | changing() : kUnknown};
    if (const Edge* edge = find(step)) {
      follow(*edge);
      return;
    }
    load();
    model_.busy(relative(until));
    settle(step);
  }

  // After a branch at `pc`, which went to `next`. It may be taken to the next instruction. If
  // this is false, branched() has to be called instead, which needs to know more.
  [[nodiscard]] bool went(const Info& i, Addr pc, Addr next, bool taken) {
    if (!branches_.expected(pc + (i.wide ? 2 : 0), next, taken)) return false;
    after({.taken = taken});
    return true;
  }
  void branched(const Info& i, Addr pc, Addr next, Addr target_if_direct, bool taken) {
    const Seen& seen = node_->seen;
    // A register that BX goes to is read early. What is loaded comes later.
    const bool late =
        i.conditional ? seen.flags
                      : target_if_direct == kIndirect &&
                            (i.memory || i.late_target || (seen.loaded >> i.source[0] & 1) != 0);
    after(branches_.branched(i, pc, next, target_if_direct, taken, cycle_,
                             cycle_ + seen.available - kNow, late));
  }

  // Whether a load may have issued with a branch that went another way than expected, and have
  // to wait. If so, wrong_way() is where it would be.
  [[nodiscard]] bool misled() const { return node_->seen.misled; }
  [[nodiscard]] Addr wrong_way() const { return node_->seen.wrong; }
  void misled(const Info& i, const Access& access) {
    load();
    model_.misled(i, access);
    settle();
  }

 private:
  static constexpr Cycle kNow = Model::kNow;

  // What a step has to know of the state it starts from.
  struct Seen {
    Seen() = default;
    explicit Seen(const Model& m)
        : wrong(m.wrong_way()),
          loaded(static_cast<std::uint16_t>(m.loaded())),
          available(static_cast<std::uint8_t>(m.available())),
          stores(m.stores()),
          shares(m.shares()),
          flags(m.flags_just_set()),
          misled(m.misled()),
          beside(m.beside()),
          open(m.last_line_counts()) {}

    Addr wrong = 0;
    std::uint16_t loaded = 0;  // Registers with something loaded.
    std::uint8_t available = 0;
    std::uint8_t stores = 0;  // How many stores back one may still have to be written,
    std::uint8_t shares = 0;  // and one to a line of AXI SRAM that takes more.
    bool flags : 1 = false;   // They were set just now.
    bool misled : 1 = false;  // See misled().
    bool beside : 1 = false;  // An access can issue with the one before,
    bool open : 1 = false;    // or go to the same line of AXI SRAM as the last store.
  };
  // What a step depends on besides the state: an instruction, or how long or which way one took.
  struct Step {
    std::uint64_t op = 0;
    Addr pc = 0;
    std::uint32_t kind = 0;  // Zero is none, and no step has kUnknown.

    bool operator==(const Step&) const = default;
  };
  struct Edge {
    Step step;
    std::uint8_t issued = 0;  // How many cycles after the state's the instruction issues,
    std::uint8_t cycles = 0;  // and how many the state is moved on by.
    std::uint16_t next = 0;   // In nodes_.
    std::uint16_t more = 0;   // Another from the same state, in edges_.
  };
  // A state. Programs go through thousands of them, so what most steps need is kept in one
  // line of the host's cache.
  struct alignas(64) Node {
    // By bit 2 of an address, or whether a branch was taken.
    static std::size_t slot(const Step& step) { return step.kind >> 4 & 1; }

    std::array<Edge, 2> edges{};
    Seen seen;
    std::uint16_t number = 0;
  };
  static_assert(sizeof(Node) == 64);

  [[nodiscard]] const Edge* find(const Step& step) const {
    const Edge* edge = &node_->edges[Node::slot(step)];
    while (edge->step != step) {
      if (edge->more == 0) return nullptr;
      edge = &edges_[edge->more];
    }
    return edge;
  }

  static constexpr std::uint32_t kUnknown = ~0U;
  static constexpr std::uint32_t kIssue = 1;
  static constexpr std::uint32_t kBusy = 2;
  static constexpr std::uint32_t kBranched = 3;
  static constexpr std::uint32_t kChanging = 4;
  static constexpr std::size_t kNodes = 1 << 15;
  static constexpr std::size_t kEdges = 1 << 15;
  // A step that is not known takes about as long as `kCost` that are. Where too many are not,
  // the model runs by itself, for kAlone steps at first and longer each time that did not help.
  static constexpr int kCost = 40;
  static constexpr int kCredit = 20'000;
  static constexpr std::uint32_t kAlone = 1 << 12;
  static constexpr std::uint32_t kLongest = 1 << 18;

  // What the model can tell of an access besides the instruction, other than whether it
  // overlaps a store. Bits 0 to 3 are the kind of step.
  [[nodiscard]] std::uint32_t kind_of(const Access& x) const {
    // Bits 2 to 4 of the address, with its lowest two after them.
    std::uint32_t kind = (x.addr >> 2 & 1) << 4 | (x.addr & 3) << 7 |
                         std::uint32_t{x.elsewhere} << 11 | std::uint32_t{x.overruns()} << 12;
    if (node_->seen.beside && (x.addr ^ last_) >> 3 == 0) kind |= 1U << 13;
    if (x.addr - 0x2000'0000 < 0x20000) return kind;
    if (in_lines(x.addr)) {
      kind |= (x.addr >> 2 & 7) << 4 | 1U << 9 | std::uint32_t{x.rest} << 15;
      if (node_->seen.open && x.addr >> 5 == line_) kind |= 1U << 14;
      return kind;
    }
    return kind | (x.addr < 0x10000 ? 2U : x.is_private() ? 3U : 0U) << 9;
  }
  [[nodiscard]] bool overlaps(const Access& x) const {
    for (std::uint32_t back = 1; back <= node_->seen.stores; ++back) {
      const Model::Bytes& s = stores_[(stored_ - back) % stores_.size()];
      if (x.addr < s.addr + s.size && s.addr < x.addr + x.size) return true;
    }
    return false;
  }
  // Whether it may go to a line of AXI SRAM that waits, but is not the newest.
  [[nodiscard]] bool goes_back(const Access& x) const {
    // From another line into the newest, which then no longer is.
    if (x.addr >> 5 != line_ && (x.addr + x.size - 1) >> 5 == line_) return true;
    for (std::uint32_t back = 1; back <= node_->seen.shares; ++back) {
      const Model::Bytes& s = shares_[(shared_ - back) % shares_.size()];
      for (Addr line = x.addr >> 5; line <= (x.addr + x.size - 1) >> 5; ++line) {
        if (line != line_ && line >= s.addr >> 5 && line <= (s.addr + s.size - 1) >> 5) return true;
      }
    }
    return false;
  }
  // The addresses that the next steps may need.
  void note(const Access& x) {
    last_ = x.addr;
    if (!x.write) return;
    if (in_lines(x.addr)) {
      line_ = (x.addr + x.size - 1) >> 5;
      shares_[shared_++ % shares_.size()] = {x.addr, x.size};
    } else {
      stores_[stored_++ % stores_.size()] = {x.addr, x.size};
    }
  }
  // Part of each step, as it decides how much of the state is kept.
  // It is up to date after each branch, which is often enough.
  [[nodiscard]] std::uint32_t changing() const { return changing_; }
  void follow(const Edge& edge) {
    cycle_ += edge.cycles;
    node_ = &nodes_[edge.next];
  }

  void after(const Way& way) {
    changing_ = branches_.changing(cycle_) ? kChanging : 0;
    Step step{0, 0, kBranched | changing() | std::uint32_t{way.taken} << 4};
    if (way.miss != 0) {
      step.op = way.miss << 1 | std::uint64_t{way.loops};
      step.pc = way.wrong;
    }
    if (const Edge* edge = find(step)) [[likely]] {
      follow(*edge);
      return;
    }
    load();
    model_.branched(way);
    settle(step);
  }
  [[gnu::always_inline]] Cycle issue(Step step, const Info& i, const Access* access,
                                     Cycle earliest) {
    if (earliest > cycle_) [[unlikely]] {
      const Cycle wait = earliest - cycle_;
      step.kind = step.kind == kUnknown || wait >= 64
                      ? kUnknown
                      : step.kind | static_cast<std::uint32_t>(wait) << 26;
    }
    if (const Edge* edge = find(step)) [[likely]] {
      const Cycle t = cycle_ + edge->issued;
      follow(*edge);
      return t;
    }
    return issue_slowly(step, i, access, earliest);
  }
  [[gnu::noinline]] Cycle issue_slowly(Step step, const Info& i, const Access* access,
                                       Cycle earliest) {
    load();
    const Cycle issued = model_.issue(i, step.pc, access != nullptr ? *access : Access{},
                                      earliest > cycle_ ? relative(earliest) : 0) -
                         model_at_;
    const Cycle t = cycle_ + issued;
    if (issued >= 0x100) step.kind = kUnknown;
    settle(step, static_cast<std::uint8_t>(issued));
    return t;
  }

  // A time as the model has it.
  [[nodiscard]] Cycle relative(Cycle t) const { return t - cycle_ + model_at_; }

  // Has the model go on from the state.
  void load() {
    if (node_ == &lone_) return;
    model_ = {};
    model_.unpack(
        states_[node_->number], last_, line_,
        [this](std::uint32_t back) { return stores_[(stored_ - back) % stores_.size()]; },
        [this](std::uint32_t back) { return shares_[(shared_ - back) % shares_.size()]; });
    model_at_ = kNow;
  }
  // The model was moved on, by a step that gets remembered if it can be.
  void settle() { settle({.kind = kUnknown}); }
  [[gnu::noinline]] void settle(const Step& step, std::uint8_t issued = 0) {
    const unsigned back = changing() != 0 ? kLong : kShort;
    const Cycle cycles = model_.cycle() - model_at_;  // Below zero, if time was set back.
    cycle_ += cycles;
    model_at_ = model_.cycle();
    if (node_ == &lone_ && (!remember_ || --alone_ != 0)) {
      lone_.seen = Seen(model_);
      return;
    }
    remember({.step = step, .issued = issued}, cycles, back);
  }
  void remember(Edge edge, Cycle cycles, unsigned back) {
    // Steps since the last that was not known have paid for some of this one.
    const bool alone = node_ == &lone_;
    if (alone) {
      credit_ = kCredit;
      since_ = cycle_;
    } else {
      credit_ = static_cast<int>(
          std::min<std::int64_t>(credit_ + static_cast<std::int64_t>(cycle_ - since_), kCredit));
      since_ = cycle_;
      credit_ -= kCost;
      if (credit_ < 0) {
        alone_ = again_;
        again_ = std::min(again_ * 2, kLongest);
        node_ = &lone_;
        lone_.seen = Seen(model_);
        return;
      }
      if (credit_ == kCredit - kCost) again_ = kAlone;
    }
    const std::size_t from = alone ? 0 : node_->number;
    const std::string_view state = model_.pack(packed_, back);
    auto found = known_.find(state);
    if (found == known_.end()) {
      if (nodes_.size() >= kNodes || edges_.size() >= kEdges) {
        known_.clear();
        nodes_.clear();
        states_.clear();
        edges_.resize(1);
        edge.step.kind = kUnknown;  // What it would start from is gone.
      }
      Node& node = nodes_.emplace_back();
      node.seen = Seen(model_);
      node.number = static_cast<std::uint16_t>(nodes_.size() - 1);
      found = known_.emplace(states_.emplace_back(state), node.number).first;
    }
    node_ = &nodes_[found->second];
    if (edge.step.kind == kUnknown || alone || cycles >= 0x100) return;
    edge.cycles = static_cast<std::uint8_t>(cycles);
    edge.next = node_->number;
    Edge& first = nodes_[from].edges[Node::slot(edge.step)];
    if (first.step.kind != 0) {
      edge.more = static_cast<std::uint16_t>(edges_.size());
      edges_.push_back(first);
    }
    first = edge;
  }

  Node lone_;  // Without steps. Where to be while the model runs by itself.
  const Node* node_ = &lone_;
  Cycle cycle_ = 0;  // Of the last issue.
  Addr last_ = 0;    // What was accessed last,
  Addr line_ = 0;    // and the line of AXI SRAM that was stored to last.
  std::uint32_t stored_ = 0;
  std::array<Model::Bytes, 64> stores_{};
  std::uint32_t shared_ = 0;
  std::array<Model::Bytes, 64> shares_{};
  Branches branches_;
  std::uint32_t changing_ = 0;

  Model model_;
  Cycle model_at_ = 0;  // The model's cycle().
  std::uint32_t alone_ = 1;
  std::uint32_t again_ = kAlone;
  int credit_ = kCredit;
  Cycle since_ = 0;

  bool remember_;
  std::vector<Node> nodes_;
  std::vector<Edge> edges_ = std::vector<Edge>(1);  // The first is none.
  std::deque<std::string> states_;                  // The nodes', packed. They do not move.
  std::unordered_map<std::string_view, std::uint16_t> known_;
  Model::Packed packed_{};
};

}  // namespace fluffy::m7
