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

// How many cycles longer things take if a cycle of the AXI bus is two of the core's, than the
// constants of the same names say. Fitted to what an STM32H723 took at 64 and 32 MHz, together, so
// one alone is not always a thing that could be measured. Those of its own have no such constant.
namespace slow_bus {
// A line of code: from the last bytes of the one before, and more if it goes to the cache too.
constexpr int kLine = 3;
constexpr int kMissed = -1;
// More if it was not branched to.
constexpr int kMissedOn = 2;
// To a branch's target, if that is not there.
constexpr int kRedirected = 1;
// What the queues of the front end hide.
constexpr int kSame = -2;
constexpr int kSecond = -5;
constexpr int kRoom = 6;
constexpr int kTwo = 5;
constexpr int kTwoMissed = 11;
// A line of data that misses while one of code is on its way,
constexpr int kBoth = -2;
// which it cannot come sooner than this before the end of,
constexpr Cycle kBeforeLine = 3;
// and after one that has come.
constexpr int kAfterCode = 2;
// Loads from AXI SRAM: alone, behind a write, beside another, and not aligned.
constexpr int kShared = 3;
constexpr int kBehindWrite = 1;
constexpr int kBeside = 3;
constexpr int kUnaligned = 4;
constexpr int kUnaligned8 = 3;
// A load goes before the next line of code if it is this long before that would be there, which
// then comes so long after.
constexpr Cycle kAsks = 12;
constexpr Cycle kFollows = 18;
// Writes, and what is read after one.
constexpr int kWrite = 2;
constexpr int kTurned = 4;
constexpr int kLineReads = 3;
constexpr int kAsk = 3;
constexpr int kThere = 8;
// What a DSB waits for: for each line stored to, and for each doubleword of it. Then the last.
constexpr int kWrittenLine = 4;
constexpr int kWrittenBeat = 2;
constexpr int kLastLine = 4;
constexpr int kLastBeat = 2;
// An exception's reads.
constexpr int kFetches = 4;
constexpr int kUnstacks = 3;
// How much longer what was fetched can matter. See Model::slower().
constexpr unsigned kMatters = 30;
}  // namespace slow_bus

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
  bool preload : 1 = false;  // PLD
  bool both : 1 = false;     // VLDR and VSTR of a D register, which need both halves of a memory.
  std::uint8_t unused : 1 = 0;  // No padding, as the model's state is compared as bytes.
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
        i.preload = true;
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
    case K::VLdr:
    case K::VStr:
      i.kind = op.kind == K::VLdr ? Class::Load : Class::Store;
      i.memory = true;
      i.both = op.c == 2;
      i.read(op.b, 0);
      break;
    case K::VLdm:
    case K::VStm:
      i.kind = Class::Dual;
      i.memory = true;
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
// The STM32H7's flash, which is read in lines too. It is only looked at if the board has given its
// wait states.
constexpr bool in_flash(Addr addr) { return addr - 0x0800'0000 < 0x20'0000; }
// The memories whose timing with code in them was measured, besides flash: ITCM and AXI SRAM.
constexpr bool measured(Addr addr) { return addr < 0x10000 || in_lines(addr); }

// Where the pipeline has what goes to the data cache: see DataCache. Nothing else is there.
inline constexpr Addr kInCache = 0x0400'0000;
constexpr bool in_cache(Addr addr) { return addr - kInCache < 0x100'0000; }
// What it has of flash is in the upper half.
inline constexpr Addr kFlashInCache = 0x80'0000;

// What the instruction cache has of the line that an instruction begins in, and in the next two
// bits of the one it ends in, if that is another.
struct Lines {
  static constexpr unsigned kNotCached = 0;
  static constexpr unsigned kHits = 1;  // It is as fast as ITCM.
  static constexpr unsigned kMisses = 2;
};

// A load, store or transfer of several registers.
struct Access {
  // How many cycles it takes. A store writes an aligned doubleword in each, and a load reads
  // any two words of DTCM.
  [[nodiscard]] constexpr Cycle cycles() const {
    if (size < 8) return !write && (addr & (size - 1)) != 0 ? 2 : 1;
    const Cycle n = ((write || place_of(addr) == Place::Itcm ? addr & 7 : 0) + size + 7) / 8;
    return size == 8 && floating ? std::max<Cycle>(n, 2) : n;
  }
  // How much longer than for the first doubleword alone it takes until several registers come from
  // AXI SRAM: that reads a line at a time, and pairs of words that are not a doubleword cost more.
  // It does not read `there` of the lines.
  [[nodiscard]] constexpr Cycle across(unsigned there = 0, Cycle bus = 1) const {
    const unsigned first = addr >> 2 & 7;
    const unsigned more = (first + size / 4 - 1) / 8;  // How many it goes on into.
    const unsigned lines = more - std::min(there, more);
    if (first % 2 == 0) return (4 * bus + 1) * lines;
    const Cycle line = 5 * bus + 1;
    return first == 7 && lines != 0 ? 2 * bus + 1 + line * (lines - 1) : bus + line * lines;
  }
  // The private peripheral bus, which holds the system registers.
  [[nodiscard]] constexpr bool is_private() const { return (addr >> 20) == 0xE00; }
  // Whether it is in the lower 512 MB, where ITCM is. That is read for it, wherever it is.
  [[nodiscard]] constexpr bool beside_itcm() const {
    return addr < 0x10000 || flash != 0 || (in_cache(addr) && (addr & kFlashInCache) != 0);
  }
  // Whether it goes on into the next 32 bytes.
  [[nodiscard]] constexpr bool crosses() const { return (addr ^ (addr + size - 1)) >> 5 != 0; }
  // An odd number of loads ends with one word, but asks for the next as well.
  [[nodiscard]] constexpr bool overruns() const {
    return !write && size > 8 && size % 8 != 0 && place_of(addr) != place_of(addr + size);
  }

  Addr addr = 0;
  std::uint32_t size = 0;    // In bytes.
  std::uint16_t loaded = 0;  // Registers a dual or multiple load writes.
  std::uint8_t writeback = Info::kNone;
  bool write = false;
  bool multiple = false;   // PUSH, POP, LDM or STM, or those of floating-point registers.
  bool floating = false;   // The latter.
  bool elsewhere = false;  // Not in the memory the base register is in.
  std::uint8_t later = 0;  // How much longer it takes, as it is not in the data cache.
  std::uint8_t flash = 0;  // One more than how much longer a line of flash takes than of AXI SRAM.
};

// The frame that an exception stores.
struct Frame {
  bool nearby = false;    // Not in AXI SRAM.
  bool at_end = false;    // The stack pointer was not in the frame's memory, but at the end of it.
  bool floating = false;  // There is room for floating-point registers.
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
// target cache changes it is kLong, as that goes by when a branch was fetched. So it is if a write
// made a line come more than kLittle later, as what comes with that line is as much later.
inline constexpr unsigned kShort = 48;
inline constexpr unsigned kLong = 60;
inline constexpr unsigned kLittle = 8;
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
      allocate(last, taken ? next : target_if_direct, taken, now, available);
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

  // Any branch without an entry gets one, taken or not. One that runs again before its entry is
  // there gets a second, which is found from then on. Unless it is not taken then, and was fetched
  // as soon as the first time was known to have gone another way: a loop within a doubleword that
  // runs twice.
  void allocate(Addr pc, Addr target, bool taken, Cycle now, Cycle available) {
    until_ = now + kUpdate + kLong;
    bool twin = false;
    for (std::size_t n = 0; n < pending_; ++n) {
      Entry& first = arriving_[n].entry;
      if (first.pc != pc) continue;
      twin = true;
      if (taken) first.state = 3;
      if (!taken && available <= arriving_[n].when - kUpdate + kMissEarly) continue;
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
    Writer writer{out.data(), cycle_, (late_ > kLittle ? kLong : back) + slower()};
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
      w.line = known(w.nth) ? (share(shared_ - w.nth + 1).addr >> 5) + w.part : kNowhere;
    }
    for (Sent& w : sent_) {
      const bool live = w.until > cycle_ && known(w.nth);
      w.line = live ? (share(shared_ - w.nth + 1).addr >> 5) + w.part : kNowhere;
    }
    if (stored_at_ + 2 > cycle_) {
      const Bytes bytes = share(1);
      last_stored_ = (bytes.addr + bytes.size - 1) >> 3;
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
  // How many wait states flash has, and one more. Zero is none that is timed.
  void flash(Cycle waits) { flash_ = waits; }
  // How many cycles one of the AXI bus takes, 1 or 2.
  void bus(Cycle divider) { bus_ = divider; }
  // Which cycles start one of the bus: those that are even with this added.
  void odd(unsigned phase) { odd_ = phase; }
  // Lines of flash come as much later as they have wait states more than AXI SRAM, so what was
  // fetched matters for longer, by that for each of three lines.
  [[nodiscard]] unsigned slower() const {
    return (bus_ == 1 ? 0 : slow_bus::kMatters) +
           (flash_ > 2 ? 3 * static_cast<unsigned>(bus_ * (flash_ - 2)) : 0);
  }

  // Starts again at `now`, as after an exception.
  void restart(Cycle now, Addr pc, unsigned code) {
    cycle_ = now;
    slots_ = 0;
    refetch(now, pc);
    direct_ = (code & 3) == Lines::kHits;
  }

  [[nodiscard]] Cycle cycle() const { return cycle_; }

  // What a step has to know of the state. See Pipeline::Node.
  [[nodiscard]] std::uint32_t loaded() const {
    std::uint32_t mask = 0;
    for (unsigned reg = 0; reg < 16; ++reg) mask |= from_load(reg) ? 1U << reg : 0U;
    return mask;
  }
  // How long before the last issue the last of what was fetched was there, if not long before.
  [[nodiscard]] Cycle fetched() const {
    return cycle_ - std::clamp<Cycle>(available_, cycle_ - std::min<Cycle>(cycle_, kFetched), cycle_);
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
      most = std::max(most, shared_ - waits_[n].nth + 1);
    }
    for (const Sent& w : sent_) {
      if (w.until > cycle_) most = std::max(most, shared_ - w.nth + 1);
    }
    most = std::min(most, 255U);
    return static_cast<std::uint8_t>(most);
  }
  // How many stores to AXI SRAM back one may be that a load has to know of.
  [[nodiscard]] std::uint8_t nearby() const {
    std::uint32_t most = stored_at_ + 2 > cycle_ && shared_ != 0 ? 1 : 0;
    const auto count = [&](std::uint32_t nth) { most = std::max(most, shared_ - nth + 1); };
    if (open()) count(writes_[(wrote_ - 1) % writes_.size()].nth);
    for (std::size_t n = 0; n < waiting_; ++n) count(waits_[n].nth);
    for (const Sent& w : sent_) {
      if (w.until > cycle_) count(w.nth);
    }
    return static_cast<std::uint8_t>(std::min(most, 255U));
  }
  // The newest line of AXI SRAM.
  [[nodiscard]] Addr newest() const {
    return wrote_ == 0 ? kNowhere : writes_[(wrote_ - 1) % writes_.size()].line;
  }
  [[nodiscard]] bool flags_just_set() const { return cycle_ < flags_ + kFlagsEarly; }
  [[nodiscard]] bool beside() const { return slots_ == 1 && first_.memory; }
  // Whether it matters that something goes to the line that was stored to last.
  [[nodiscard]] bool last_line_counts() const {
    if (wrote_ == 0) return false;
    const Written& last = writes_[(wrote_ - 1) % writes_.size()];
    if (!last.gone || last.ready + kForwards > cycle_) return true;
    const auto same = [&](const auto& w) { return w.line == last.line; };
    return std::any_of(waits_.begin(), waits_.begin() + static_cast<std::ptrdiff_t>(waiting_),
                       same) ||
           std::any_of(sent_.begin(), sent_.end(),
                       [&](const Sent& w) { return same(w) && w.until > cycle_; });
  }
  [[nodiscard]] bool open() const {
    return wrote_ != 0 && !writes_[(wrote_ - 1) % writes_.size()].gone;
  }

  // The cycle in which the instruction at `pc` issues.
  Cycle issue(const Info& i, Addr pc, const Access& access, Cycle earliest, unsigned code) {
    settle_writes();
    if (redirect_ != kNever) {
      // Longer ago is not kept. An exception can come between.
      redirected(std::max(redirect_ + kRedirected, cycle_) - kRedirected, pc, code & 3);
      redirect_ = kNever;
    }
    Cycle available = supply(pc, code & 3);
    if (i.wide && (pc & 7) == 6)
      available = supply(pc + 2, (pc & 31) == 30 ? code >> 2 : code & 3, true);
    if (slots_ == 1 && i.kind == Class::Shifted && first_.kind == Class::Shift && first_early_) {
      // A shift in the first slot gives up its early result to the shifted operand after it.
      first_early_ = false;
      ready_[first_.dest] = cycle_ + 2;
    }
    const Cycle was = cycle_;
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
          first_.kind == Class::Store && !first_.both) {
        ++t;
      }
      if (slots_ == 1 && i.kind == Class::Load && itcm_clash(access)) {
        // ITCM gives one doubleword a cycle, so it has to read again, and then issues alone. A
        // fetch goes first unless the queue is well ahead.
        if (t - available_ < kAhead) ++t;
        alone = true;
      }
    }
    const bool cached = in_cache(access.addr);
    if (access.write && (wrote_ != 0 || waiting_ != 0) && !in_lines(access.addr) && !cached)
      asks_ = std::min(t, std::max({asks(i, was), available, earliest}));
    if (t != cycle_) slots_ = 0;
    if (i.memory) {
      // If it waits for the store buffer, so does what issued with it.
      const bool shared = in_lines(access.addr) || access.flash != 0;
      bool again = false;
      Cycle ready = shared   ? after_shared(i, access, t)
                    : cached ? t  // See DataCache.
                             : after_stores(access, t, &again);
      if (i.preload) ready = std::min(ready, t + 2);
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
      if (access.later != 0) [[unlikely]] {
        // A line of code on its way to the other cache is in the way of one for this.
        if (!access.write && from_lines() && last_ > t) {
          t += kBoth + slow(slow_bus::kBoth);
          if (bus_ != 1) t = std::max(t, last_ - slow_bus::kBeforeLine);
        }
        if (!access.write && from_lines()) t += slow(slow_bus::kAfterCode);
        t += access.later;
        cycle_ = t = access.write ? t : edge(t);
      }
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

  // Starts the writes of long ago. Which goes first depends on when this is done, so it has to be
  // after each step, whether that is remembered or not.
  void settle_writes() {
    if (wrote_ != 0 || waiting_ != 0) start_writes(std::max(cycle_, kSettled) - kSettled);
  }

  // Exception entry stores a frame in AXI SRAM, and is done with that at `t`.
  void stacked(const Access& frame, Cycle t) {
    t = std::max(t, cycle_);
    start_writes(t);
    static_cast<void>(store_shared(frame, t));
    stores_first_ = false;
  }
  // An exception comes after the last instruction, and writes its frame at `t`.
  void entered(Cycle t, const Frame& frame) {
    // The line after the one that was running has been read by then.
    if (from_lines() && in_lines(held_ << 5) && held_ == word_ >> 2)
      static_cast<void>(reads_line(std::max(last_, walked_) + kLine + slow(slow_bus::kLine)));
    if (frame.nearby) crowded(t);
    if (frame.nearby && frame.at_end) crowded(t, 1, frame.floating);
  }
  // An exception stops reading ahead at `at`: up to `lines` lines after the one that is run from,
  // which follow each other. Returns until when a line that was started keeps others from being
  // read. `misses` is whether they go to the instruction cache.
  [[nodiscard]] Cycle reading(Cycle at, unsigned lines, bool misses) const {
    if (!lines_at(held_ << 5) || (direct_ && !misses)) return 0;
    Cycle end = std::max(last_, available_);
    for (; lines != 0 && end + kStops <= at; --lines) {
      end += kLine + slow(slow_bus::kLine) + waits(held_ << 5) + 3 * bus_ +
             (misses ? kMissed + slow(slow_bus::kMissed) + slow(slow_bus::kMissedOn) : 0);
      misses = false;
    }
    return end - 2;
  }
  // Exception entry reads a vector or the handler's first line from AXI SRAM at `at`, and a return
  // the line it goes to. Returns how much longer that takes: until a write that has started is
  // over, and a cycle more if something was stored since a line was last read. If a handler's line
  // follows its vector, that is only the case for the line. A write that would start with the read
  // goes first, unless `code` was running from there.
  Cycle fetches(Cycle at, bool last, bool code) {
    start_writes(at - (code ? 1 : 0));
    if (!turned_ && !unread_ && wrote_ == 0 && waiting_ == 0) return 0;
    Cycle then = at;
    if (turned_) {
      then = std::max(at, busy_) + (partly_ && at == busy_ ? 1 : 0);
      unread_ = true;
    }
    if (last && unread_) {
      ++then;
      unread_ = false;
    }
    turned_ = false;
    busy_ = then + kFetches + slow(slow_bus::kFetches);
    return then - at;
  }
  // An exception return at `t` reads it back. Returns how long that has to wait, and in `read`
  // whether it has to read AXI SRAM for the code to return to. A store buffer that is full, seen
  // from a handler in ITCM, is emptied for that.
  Cycle unstacks(const Access& frame, Cycle t, bool nearby, bool& read) {
    t = std::max(t, cycle_);
    start_writes(t);
    unsigned beats = open() ? writes_[(wrote_ - 1) % writes_.size()].beats() : 0;
    for (std::size_t n = 0; n < waiting_; ++n) beats += waits_[n].beats;
    const bool full = nearby && beats >= 4 && waiting(t) != 0;
    if (full) push_out(t, true);
    t += kUnstacks + slow(slow_bus::kUnstacks);
    start_writes(t);
    read = full || !forwards({.addr = frame.addr + 24, .size = 8}, t);
    const Cycle ready = read ? reads(after_writing(frame, t) + kLoad, true) - kLoad : t;
    return ready - t;
  }

  // After a load on the private bus, with the instruction at `pc` that follows it. A store that
  // would issue with it makes it start again.
  Cycle followed(const Info& i, Addr pc) {
    if (slots_ != 1 || i.kind != Class::Store || operands(i) > cycle_) return cycle_;
    const Cycle available =
        (pc + (i.wide ? 2 : 0)) >> 3 == word_
            ? available_
            : arrival(pc + (i.wide ? 2 : 0), direct_ ? Lines::kHits : Lines::kNotCached);
    if (available > cycle_) return cycle_;
    crowded(cycle_);  // It had asked for a place in the store buffer by then.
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
    const unsigned code = direct_ ? Lines::kHits : Lines::kNotCached;
    if (supply(wrong_, code) > cycle_ ||
        (i.wide && (wrong_ & 7) == 6 && supply(wrong_ + 2, code) > cycle_))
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
  static constexpr Cycle kLine = 5;  // From the last of one line's bytes to the first of the next,
  static constexpr Cycle kBoth = 5;  // How much longer a line of data takes beside one of code.
  static constexpr Cycle kStops = 2;   // How long before an exception stops it a line can start.
  static constexpr Cycle kMissed = 3;  // How much more if both go to the instruction cache.
  // How far past a branch lines are asked for before it is known to have gone another way.
  static constexpr Addr kAheadBytes = 36;
  static constexpr Addr kAheadCached = 4;  // The same for the instruction cache: one line.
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
  static constexpr unsigned kRedirected =
      8;                              // How long after a branch it matters when it was known.
  static constexpr Cycle kAhead = 4;  // How long before it issues an instruction is there.
  // Lines to be written to AXI SRAM wait for the second tick of a timer, which starts with the
  // first store when none wait. The memory is busy with them `kDrain` later. There is room for
  // four doublewords, and a store that finds none makes the oldest line go, a cycle later for each
  // doubleword it has. If more is stored to that line, it is `kFull` after the last of it.
  static constexpr Cycle kTick = 64;
  static constexpr Cycle kDrain = 4;
  static constexpr Cycle kFull = 4;
  static constexpr Cycle kMerges = 2;     // How long a store has a place of its own.
  static constexpr Cycle kCloses = 1;     // It takes no more stores from this long before.
  static constexpr Cycle kForwards = 16;  // How long the line that was made to go can still matter.
  static constexpr Cycle kUnstacks = 6;  // From where an exception return starts to its first read.
  static constexpr Cycle kWritten = 2;   // From a write to a load of what it wrote.
  static constexpr unsigned kBehindBy = 1;  // See Leaving.
  static constexpr unsigned kPartly = 4;
  static constexpr Cycle kLoad = 2;       // From the issue of a load to its read,
  static constexpr Cycle kAsk = 8;        // and from the read of a line of code to its arrival.
  static constexpr Cycle kThere = 20;     // How long after that it no longer matters when.
  static constexpr Cycle kOverdue = 50;   // Less than how far back the state goes.
  static constexpr Cycle kLineReads = 5;  // How long a read keeps the memory.
  static constexpr Cycle kTurned = 8;     // How long after a write a line of code is late.
  static constexpr Cycle kSettled = 40;   // No read is asked for that long before an issue.
  static constexpr Cycle kShared = 5;     // What a load takes longer from AXI SRAM than from DTCM.
  static constexpr Cycle kTurn = 2;       // From a line's last bytes to a load.
  // A load waits for a line whose last bytes come less than `kSoon` cycles later, or `kSoonDry` if
  // the line came at least `kDry` after the last instruction but `kDecoded` before it had issued:
  // there was nothing left to issue. A line that a load held up is not waited for.
  static constexpr Cycle kSoon = 3;
  static constexpr Cycle kSoonDry = 4;
  static constexpr Cycle kDry = 7;
  // One that issues up to `kTakes` after a line's last bytes is read before the next line, whose
  // first bytes then come `kTaken` after them.
  static constexpr Cycle kTakes = 4;
  static constexpr Cycle kTaken = 10;
  static constexpr Cycle kFetches = 3;  // How long an exception's read keeps the memory.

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
  // In which order a line's doublewords were stored.
  struct Order {
    std::uint8_t last = 0;
    std::uint8_t runs = 0;   // Of doublewords that follow each other.
    bool lower = false;      // Whether the line is below the one before.
    std::uint8_t ranks = 0;  // How many were there before each, in 2 bits.

    // One that comes after `before` others.
    void add(unsigned doubleword, unsigned before) {
      ranks = static_cast<std::uint8_t>(ranks | before << (2 * doubleword));
      if (runs == 0 || doubleword != last + 1U) runs = static_cast<std::uint8_t>(runs + 1);
      last = static_cast<std::uint8_t>(doubleword);
    }
    // All that a line's four can be: up to four runs.
    [[nodiscard]] std::uint8_t packed() const {
      return static_cast<std::uint8_t>(last | runs << 2 | (lower ? 0x20 : 0));
    }
    void unpack(std::uint8_t v) {
      last = v & 3;
      runs = v >> 2 & 7;
      lower = (v & 0x20) != 0;
    }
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
    Order order{};
    Cycle leaves = 0;  // If it is due, when its first doubleword gives up its place.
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
    Order order{};
    Cycle leaves = 0;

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
  // A line that was written, until a load may read it.
  struct Sent {
    Cycle until = 0;
    std::uint32_t nth = 0;
    std::uint8_t part = 0;
    std::uint8_t held = 0;  // Which of its doublewords.
    bool due = false;       // It was made to go, and what is stored to it until then follows it.
    Addr line = 0;
  };
  // What gives up its place in the store buffer. Two lines overlap, but not many.
  struct Leaving {
    Cycle next = 0;           // When the next line can start.
    std::uint8_t behind = 0;  // By how much the memory is behind,
    std::uint8_t partly = 0;  // and by how much more for doublewords that were stored in part.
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

  // How much longer something takes if a cycle of the bus is two of the core's. See slow_bus.
  [[nodiscard]] Cycle slow(int more) const { return bus_ == 1 ? 0 : static_cast<Cycle>(more); }
  // The bus begins what it does with a cycle of its own.
  [[nodiscard]] Cycle edge(Cycle t) const { return bus_ == 1 ? t : t + ((t + odd_) & 1); }
  // Whether the line that is held is read as AXI SRAM is, and not from the instruction cache.
  [[nodiscard]] bool from_lines() const { return lines_at(held_ << 5) && !direct_; }
  [[nodiscard]] bool timed_flash(Addr addr) const { return flash_ != 0 && in_flash(addr); }
  [[nodiscard]] bool lines_at(Addr addr) const { return in_lines(addr) || timed_flash(addr); }
  // How much longer a line of code at `pc` takes than from AXI SRAM. With no wait states it is
  // less.
  [[nodiscard]] Cycle waits(Addr pc) const { return timed_flash(pc) ? bus_ * (flash_ - 2) : 0; }
  // From the line that is held to the next.
  [[nodiscard]] Cycle gap(unsigned code, Addr pc, bool on = false) const {
    return kLine + slow(slow_bus::kLine) + waits(pc) +
           (code == Lines::kMisses && !direct_
                ? kMissed + slow(slow_bus::kMissed) + (on ? slow(slow_bus::kMissedOn) : 0)
                : 0);
  }

  void refetch(Cycle now, Addr pc, Cycle last = 0) {
    row_ = 0;
    word_ = pc >> 3;
    available_ = now;
    last_ = std::max(last, now + (lines_at(pc) ? bus_ : 1) * (3 - (pc >> 3 & 3)));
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
  void redirected(Cycle now, Addr pc, unsigned code) {
    const bool lines = lines_at(pc) && code != Lines::kHits;
    if (lines) {
      const Cycle known = now - kMissEarly;
      // What it went on to read: the way the branch did not go, and the lines after that.
      Addr next = wrong_ != kNowhere && (wrong_ >> 5) != held_ ? wrong_ : (held_ + 1) << 5;
      // A loop within the line reads nothing.
      const Addr end = loops_ && (wrong_ >> 5) == held_
                           ? 0
                           : next + (code == Lines::kMisses ? kAheadCached : kAheadBytes);
      while (known + 1 >= last_ && next < end) {
        last_ += kLine + slow(slow_bus::kLine) + waits(next) + bus_ * (3 - (next >> 3 & 3));
        held_ = next >> 5;
        next = (held_ + 1) << 5;
      }
      if ((pc >> 5) == held_) {
        // What is there already is not read again.
        const Cycle last = last_;
        refetch(std::max(now, last_ - bus_ * (3 - (pc >> 3 & 3))), pc, last_);
        walked_ = last_;
        kept_ = true;
        last_ = last;
        return;
      }
      now = known + 3 <= last_
                ? last_ + gap(code, pc)
                : known + kMissEarly + kLine + slow(slow_bus::kRedirected) + waits(pc);
      if (!timed_flash(pc)) now = reads_line(now);
    }
    refetch(now, pc);
    direct_ = lines_at(pc) && !lines;
  }

  // ITCM is read eight aligned bytes at a time, one read a cycle, when the queue has room. A
  // load from ITCM takes the place of a fetch.
  Cycle supply(Addr pc, unsigned code, bool across = false) {
    missing_ = code == Lines::kMisses;
    if (word_ != pc >> 3) {
      Cycle read = 0;
      available_ = arrival(pc, code, &read);
      if ((pc >> 5) != held_) {
        const bool lines = lines_at(pc) && code != Lines::kHits;
        direct_ = lines_at(pc) && !lines;
        // It is read when the memory is free, and waits for room.
        late_ = 0;
        if (lines && ahead_ == kNever && !timed_flash(pc)) {
          const Cycle got = std::max(available_, reads_line(std::min(read, available_)));
          if (row_ == kRow)
            late_ = static_cast<std::uint8_t>(
                std::min<Cycle>(got - available_, kThere + slow(slow_bus::kThere)));
          available_ = got;
        }
        held_ = pc >> 5;
        last_ = std::max(ahead_ == kNever ? 0 : last_,
                         available_ + (lines ? bus_ : 1) * (3 - (pc >> 3 & 3)));
        walked_ = 0;
        kept_ = false;
        // When a line came long ago is not kept exactly.
        const bool lately = lines && available_ + kThere + slow(slow_bus::kThere) >= cycle_;
        held_up_ = (held_up_ && ahead_ != kNever) || (lately && available_ == turn_);
        dry_ = lately && available_ >= left_[(count_ - kDecoded) % left_.size()] + kDry;
        // A branch taken to it left nothing before it. A whole 32-bit instruction makes room a
        // cycle sooner than one that this line has the second half of.
        entered_ = word_ == kNowhere ? 0 : left_[(count_ - 1) % left_.size()];
        whole_ = wide_ && !across && entered_ != 0;
        if (whole_) --entered_;
        ahead_ = kNever;
      }
      // The rest of the line follows.
      if (from_lines() && waits_for_second(pc)) last_ = std::max(last_, available_ + 2 * bus_);
      row_ = word_ + 1 == pc >> 3 ? std::min(row_ + 1, kRow) : 0;
      word_ = pc >> 3;
      begun_[++entry_ % begun_.size()] = count_;
      across_[entry_ % across_.size()] = across;
    }
    return available_;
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
  // When the next eight bytes can be used. For a new line, `read` is when they would be there if
  // there were room for them.
  [[nodiscard]] Cycle arrival(Addr pc, unsigned code, Cycle* read_by = nullptr) const {
    if (lines_at(pc) && (pc >> 5 == held_ ? !direct_ : code != Lines::kHits)) {
      // AXI SRAM is read to the end of an aligned 32 bytes, eight bytes a cycle, and the next
      // read follows that.
      // Seven instructions wait to issue, and three doublewords before them.
      const std::uint32_t begun = begun_[(entry_ + 2 - kBuffer) % begun_.size()];
      const Cycle room = left_[(count_ - 1 - kDecoded - since(begun)) % left_.size()];
      if ((pc >> 5) == held_) {
        Cycle ready = std::max(available_ + 1, room + kSame + slow(slow_bus::kSame));
        if (bus_ != 1) ready = std::max(ready, last_ - bus_ * (3 - (pc >> 3 & 3)));
        if (waits_for_second(pc)) {
          const std::uint32_t back = since_third();
          ready = std::max(ready, left_[(count_ - back - (kDecoded - 1)) % left_.size()] + kSecond +
                                      slow(slow_bus::kSecond) + late_);
        }
        return ready;
      }
      if (ahead_ != kNever && pc >> 5 == held_ + 1 && (pc & 31) < 8) return ahead_;
      // A line that was there already is gone through before the next is read, but a branch from
      // it does not wait for that.
      const Cycle walked = pc >> 5 == held_ + 1 ? walked_ : kept_ ? available_ : 0;
      const Cycle more = code == Lines::kMisses ? slow(slow_bus::kTwoMissed) : 0;
      Cycle passed = word_ == kNowhere ? 0 : entered_ + kTwo + slow(slow_bus::kTwo) + more;
      if (row_ >= kRow && pc >> 5 == held_ + 1) {
        const std::uint32_t back = std::min(since_third() + kWaiting, 31U);
        passed = left_[(count_ - back) % left_.size()] + kTwo + slow(slow_bus::kTwo) + more -
                 (whole_ ? 1 : 0);
      }
      const Cycle read = std::max({std::max(last_, walked) + gap(code, pc, word_ != kNowhere),
                                   port_flash_ == timed_flash(pc) ? port_ : 0, turn_});
      if (read_by != nullptr) *read_by = read;
      return std::max(
          {read, parts_[(parts_out_ - 1 - kLeft) % parts_.size()] + kRoom + slow(slow_bus::kRoom),
           left_[(count_ - kDepth) % left_.size()] + kTwo + slow(slow_bus::kTwo) + more, passed});
    }
    Cycle read = std::max(available_ + 1, left_[(count_ - kQueue) % left_.size()] + kFetch);
    if (read <= data_until_ + kData) [[unlikely]] {
      // After a cycle it goes before the next load, if those are not from ITCM.
      for (std::size_t n = data_.size(); n != 0; --n) {
        if (data_[(next_data_ - n) % data_.size()] + kData == read) {
          ++read;
          if (data_flash_) break;
        }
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
    data_flash_ = access.addr >= 0x10000;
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
      if (f.both || i.both) return false;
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

  // When a store after the instruction that issued at `last` asks for a place in the store buffer:
  // as soon as its address is there, even if its data is not or it cannot issue as the second.
  // Only one asks in a cycle.
  [[nodiscard]] Cycle asks(const Info& i, Cycle last) const {
    const bool next = slots_ >= 2 || (slots_ == 1 && first_.kind == Class::Store);
    Cycle t = last + (next ? 1 : 0);
    for (unsigned n = 0; n < i.source.size() && i.source[n] != Info::kNone; ++n) {
      if (i.need[n] == 0) t = std::max(t, ready_[i.source[n]]);
    }
    return t;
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
        if (!in_lines(access.addr) && !in_cache(access.addr)) {  // store_shared() has done those.
          store(access, t);
          if (wrote_ != 0 || waiting_ != 0) needs_place(access, t);
        }
      }
      // Two words of a doubleword that issue together are read at once.
      if (!access.write &&
          (access.addr < 0x10000 || (access.beside_itcm() && held_ << 5 < 0x10000)) &&
          !(second && access.addr >= 0x10000 && first_.kind == Class::Load &&
            (first_addr_ ^ access.addr) >> 3 == 0)) [[unlikely]]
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

  // Which bytes of its doubleword `at / 8` an access is to.
  [[nodiscard]] static std::uint32_t bytes_in(const Access& access, Addr doubleword) {
    const Addr from = std::max(access.addr, doubleword << 3);
    const Addr to = std::min(access.addr + access.size, (doubleword + 1) << 3);
    return ((1U << (to - from)) - 1) << (from & 7);
  }
  // Which of a line's doublewords have something in them.
  [[nodiscard]] static std::uint8_t held(std::uint32_t mask) {
    unsigned v = 0;
    for (unsigned n = 0; n < 4; ++n) v |= (mask >> (8 * n) & 0xFF) != 0 ? 1U << n : 0U;
    return static_cast<std::uint8_t>(v);
  }
  // Whether the store buffer still gives a load these bytes of a line's doubleword `n`.
  template <class Line>
  [[nodiscard]] static bool gives(const Line& w, unsigned n, std::uint32_t bytes, Cycle t) {
    if ((bytes & ~(w.mask >> (8 * n))) != 0) return false;
    if (!w.due) return t < w.ready;
    return t <= w.leaves + (w.order.ranks >> (2 * n) & 3U) ||
           (std::has_single_bit(held(w.mask)) && t + 2 < w.ready);
  }
  [[nodiscard]] bool forwards(const Access& access, Cycle t) const {
    if (((access.addr & 7) + access.size + 7) / 8 > 4) return false;  // It has no more places.
    for (Addr dw = access.addr >> 3; dw <= (access.addr + access.size - 1) >> 3; ++dw) {
      const std::uint32_t bytes = bytes_in(access, dw);
      bool found = false;
      if (wrote_ != 0) {
        const Written& open = writes_[(wrote_ - 1) % writes_.size()];
        found = !open.gone && open.line == dw >> 2 && gives(open, dw & 3, bytes, t);
      }
      for (std::size_t n = 0; n < waiting_ && !found; ++n) {
        found =
            waits_[n].line == dw >> 2 && known(waits_[n].nth) && gives(waits_[n], dw & 3, bytes, t);
      }
      if (!found) return false;
    }
    return true;
  }
  // Whether what a line is can still be told from the stores before: see unpack().
  [[nodiscard]] bool known(std::uint32_t nth) const { return shared_ - nth < kShares; }
  // The last store goes to this line, whatever has become of what was stored there before.
  void touch(Addr line, std::uint8_t part) {
    const auto mark = [&](auto& w) {
      if (w.line != line || !known(w.nth)) return;
      w.nth = shared_;
      w.part = part;
    };
    if (wrote_ != 0) mark(writes_[(wrote_ - 1) % writes_.size()]);
    for (std::size_t n = 0; n < waiting_; ++n) mark(waits_[n]);
    for (Sent& w : sent_) mark(w);
  }
  // When a load can read what is being written, if anything of it is.
  [[nodiscard]] Cycle after_writing(const Access& access, Cycle t) {
    if (wrote_ != 0) {
      Written& open = writes_[(wrote_ - 1) % writes_.size()];
      if (open.due && !open.gone && open.line >= access.addr >> 5 &&
          open.line <= (access.addr + access.size - 1) >> 5) {
        write(open);
      }
    }
    for (Addr dw = access.addr >> 3; dw <= (access.addr + access.size - 1) >> 3; ++dw) {
      const auto it = [&](std::uint32_t nth, Addr line, std::uint8_t has) {
        return line == dw >> 2 && known(nth) && (has >> (dw & 3) & 1) != 0;
      };
      // Others may be written first.
      for (std::size_t n = 0; n < waiting_;) {
        const Write& w = waits_[n];
        if (it(w.nth, w.line, held(w.mask)) && (w.due || w.ready <= t)) {
          const Cycle busy = busy_;
          start_writes(starts(w));
          if (busy_ == busy) start(n);  // None went before it.
          n = 0;
        } else {
          ++n;
        }
      }
      for (const Sent& s : sent_) {
        if (it(s.nth, s.line, s.held)) t = std::max(t, s.until);
      }
    }
    return t;
  }

  // AXI SRAM takes a load `kShared` cycles longer than DTCM, and nothing issues meanwhile. Two
  // words of one doubleword that issue together are read at once.
  [[nodiscard]] Cycle after_shared(const Info& i, const Access& access, Cycle t) {
    if (access.write) return store_shared(access, t);
    if (i.preload) return t;
    if (access.flash == 0 && forwards(access, t)) {
      // Each doubleword can be read two cycles after it was stored, and they come one by one.
      const Addr first = access.addr >> 3;
      const Addr second = (access.addr + std::min<std::uint32_t>(access.size, 8) - 1) >> 3;
      const bool last = last_stored_ == first || last_stored_ == second;
      return last ? std::max(t, stored_at_ + 2) : t;
    }
    Cycle free = std::max(t, port_ == 0 ? 0 : port_ + 1);
    // Flash and AXI SRAM are read side by side.
    if (from_lines() && held_ == word_ >> 2 && in_flash(held_ << 5) == (access.flash != 0)) {
      if (bus_ != 1) {
        free = takes_turns(free, access.flash != 0);
      } else if (ahead_ == kNever && turn_ > last_ && turn_ + 1 > free) {
        // The line that the load before it was read ahead of is on its way.
        ahead_ = turn_;
        last_ = ahead_ + 3;
        held_up_ = true;
        free = ahead_ + 1;
        turn_ = 0;
      } else {
        // The line that is being read goes first when it is nearly there.
        const Cycle last = std::max(last_, walked_);
        const Cycle soon = held_up_ ? 0 : dry_ ? kSoonDry : kSoon;
        const bool close = free + soon > last;
        if (close) free = std::max(free, last + kTurn);
        if (close && ahead_ == kNever && free <= last + kTakes)
          turn_ = last + kTaken + (access.flash == 0 ? 0 : waits(held_ << 5) + access.flash - 2);
      }
    }
    const bool beside =
        slots_ == 1 && first_.kind == Class::Load && t == cycle_ && lines_at(first_addr_);
    unsigned there = 0;  // Lines that come from the store buffer.
    if (access.multiple && !beside && access.flash == 0) {
      const Addr end = access.addr + access.size;
      for (Addr from = access.addr; from < end; from = (from | 31) + 1) {
        const Addr to = std::min(end, (from | 31) + 1);
        there += forwards({.addr = from, .size = to - from}, free) ? 1U : 0U;
      }
    }
    if (!beside && access.flash == 0) {
      const Cycle asked = after_writing(access, free);
      const bool behind = turned_ || wrote_ != 0 || waiting_ != 0;
      free = reads(asked + kLoad, true) - kLoad;
      if (bus_ != 1) free = edge(free + (behind ? slow(slow_bus::kBehindWrite) : 0));
      if (stores_first_) ++free;  // The first after a store.
      stores_first_ = false;
    }
    // Flash takes as many more for its wait states, or one less for the line that it read last.
    const Cycle longer = access.flash == 0 ? 0 : bus_ * (Cycle{access.flash} - 1);
    if (access.flash != 0) free = edge(free);
    Cycle end = free + kShared + slow(slow_bus::kShared) + (access.flash == 0 ? 0 : longer - bus_);
    if (beside) {
      if ((first_addr_ ^ access.addr) >> 3 == 0) return t;
      // Another line of flash takes its wait states too. One of AXI SRAM is read meanwhile.
      end = t + 3 + slow(slow_bus::kBeside);
      if (longer != 0) end += in_flash(first_addr_) ? longer : longer - bus_;
    } else if (access.multiple && access.size >= 8) {
      end += access.across(there, bus_) + across_flash(access);
    } else if (access.size <= 4 && (access.addr & (access.size - 1)) != 0) {
      end += kShared + slow(slow_bus::kUnaligned);
      if (access.flash != 0) end += access.crosses() ? bus_ * (flash_ - 2) : 0;
      if (access.flash != 0 && !access.crosses()) --end;
    } else if (access.size == 8 && (access.addr & 7) != 0) {
      end += 3 + slow(slow_bus::kUnaligned8);
    }
    port_ = end;
    port_flash_ = access.flash != 0;
    return end;
  }
  // When a load that could be read at `free` is, if a cycle of the bus is two of the core's.
  // Whichever was asked for first goes first, a load or the next line of code, and the other
  // starts with the first bytes of that.
  [[nodiscard]] Cycle takes_turns(Cycle free, bool flash) {
    const Cycle more = flash ? waits(held_ << 5) : 0;
    const Cycle rest = 3 * bus_;
    if (ahead_ == kNever && turn_ > last_ && turn_ + 1 > free) {
      ahead_ = turn_;
      last_ = ahead_ + rest;
      turn_ = 0;
      return std::max(free, ahead_);
    }
    const Cycle next =
        ahead_ != kNever ? ahead_
                         : arrival((held_ + 1) << 5, missing_ ? Lines::kMisses : Lines::kNotCached);
    if (free + slow_bus::kAsks + more <= next) {
      free = std::max(free, std::max(last_, walked_) - rest);
      if (ahead_ == kNever) turn_ = std::max(next, free + slow_bus::kFollows + more);
    } else if (next > free) {
      free = next;
      if (ahead_ == kNever) {
        ahead_ = next;
        last_ = next + rest;
      }
    }
    return free;
  }
  // How much longer than from AXI SRAM the lines after the first take of a transfer from flash.
  [[nodiscard]] Cycle across_flash(const Access& access) const {
    if (access.flash == 0) return 0;
    const unsigned first = access.addr >> 2 & 7;
    const unsigned lines = (first + access.size / 4 - 1) / 8;
    return bus_ * (lines * (flash_ - 2) + (first == 7 && lines != 0 ? 1 : 0));
  }
  // Stores to the same 32 bytes are written together, some time after the first of them. Each
  // doubleword of a longer one is stored in a cycle of its own, and may have to wait for a place.
  // This is when the instruction would have issued to store the last one when it does.
  [[nodiscard]] Cycle store_shared(const Access& access, Cycle t) {
    ++shared_;
    stores_first_ = unread_ = true;
    const Addr first = access.addr >> 3;
    const Addr last = (access.addr + access.size - 1) >> 3;
    for (Addr dw = first; dw <= last; ++dw) {
      const auto part = static_cast<std::uint8_t>((dw >> 2) - (first >> 2));
      if (dw != first && access.size > 4) ++t;
      t = store_part(dw, bytes_in(access, dw) << 8 * (dw & 3), access.size > 4, part, t);
    }
    last_stored_ = last;
    last_part_ = static_cast<std::uint8_t>((last >> 2) - (first >> 2));
    stored_at_ = t;
    return access.size > 4 ? t - (last - first) : t;
  }
  Cycle store_part(Addr doubleword, std::uint32_t mask, bool wide, std::uint8_t part, Cycle t) {
    const Addr line = doubleword >> 2;
    touch(line, part);
    const unsigned at = doubleword & 3;
    const auto newest = [&]() -> Written* {
      return wrote_ == 0 ? nullptr : &writes_[(wrote_ - 1) % writes_.size()];
    };
    if (const Written* w = newest();
        w != nullptr && w->line == line && t >= w->ready && t < written_by(to_write(*w)) && !w->due)
      return t;
    Written* open = nullptr;
    Write* older = nullptr;
    bool there = false;
    while (true) {
      open = newest();
      if (open != nullptr &&
          (open->line != line || open->gone || t + (open->due ? kCloses : 0) >= open->ready))
        open = nullptr;
      older = open == nullptr ? waits_for(line, t) : nullptr;
      const std::uint32_t has = open != nullptr ? open->mask : older != nullptr ? older->mask : 0;
      there = (has >> (8 * at) & 0xFF) != 0;
      if (there || (open != nullptr && open->due)) break;
      const Cycle free = place_free(t);
      if (free == t) break;
      t = free;
    }
    // One of two words needs more room, before the fourth place is taken.
    const unsigned going = open != nullptr && open->due ? open->beats() : 0;
    const bool full = room_left(t) <= going + (wide ? 1U : 0U);
    if (there) {
      merged_[1] = merged_[0];
      merged_[0] = t;
    }
    if (open != nullptr) {
      if (!there) open->order.add(at, open->beats());
      open->mask |= mask;
      open->last = t;
      open->nth = shared_;
      open->part = part;
      if (open->due) {
        open->ready = std::max(open->ready, t + kFull);
        leave_again(*open);
      }
    } else if (older != nullptr) {
      if (!there) older->order.add(at, older->beats);
      older->mask |= mask;
      older->nth = shared_;
      older->part = part;
      older->measure();
    } else {
      Written* before = newest();
      // What is stored to a line that was made to go follows it at once, until that is written.
      bool follows = before != nullptr && before->line == line && before->due && !before->gone &&
                     t < followed_until(to_write(*before));
      for (std::size_t n = 0; n < waiting_; ++n) {
        const Write& w = waits_[n];
        follows |= w.line == line && known(w.nth) && w.due && t < followed_until(w);
      }
      for (const Sent& w : sent_) follows |= w.line == line && known(w.nth) && w.due && t < w.until;
      Written next{line, mask, second_tick(t), t, kNever, shared_, part};
      next.order.lower = before != nullptr && line < before->line;
      next.order.add(at, 0);
      if (before != nullptr) {
        const Cycle earlier = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
        before->done = std::max(earlier, t) + 3 + slow(slow_bus::kWrittenLine) +
                       (2 + slow(slow_bus::kWrittenBeat)) * before->beats();
        write(*before);
      }
      if (follows) {
        next.due = true;
        next.ready = t + kFull;
        leave(next, t);
      }
      writes_[wrote_++ % writes_.size()] = next;
    }
    if (full) {
      push_out(t, wide);
      // The second doubleword of a line that goes as it is stored stays for longer.
      const auto stays = [&](auto& w, unsigned beats) {
        if (w.due && beats == 2 && !there)
          w.order.ranks |= static_cast<std::uint8_t>(3U << (2 * at));
      };
      if (open != nullptr && going == 0) stays(*open, open->beats());
      if (older != nullptr) stays(*older, older->beats);
    }
    return t;
  }
  // When there is a place for another doubleword.
  [[nodiscard]] Cycle place_free(Cycle t) {
    while (true) {
      unsigned taken = 0;
      Cycle next = kNever;
      for (const Cycle at : places_) {
        if (at <= t) continue;
        ++taken;
        next = std::min(next, at);
      }
      if (taken + waiting(t) < 4) return t;
      if (next == kNever) {
        push_out(t, false);
        if (waiting(t) >= 4) return t;
      } else {
        t = next;
      }
    }
  }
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
  // How many doublewords wait that nothing has made to go.
  [[nodiscard]] unsigned waiting(Cycle t) const {
    unsigned beats = 0;
    if (open()) {
      const Written& w = writes_[(wrote_ - 1) % writes_.size()];
      beats += w.due || w.ready <= t ? 0U : w.beats();
    }
    for (std::size_t n = 0; n < waiting_; ++n)
      beats += waits_[n].due || waits_[n].ready <= t ? 0U : waits_[n].beats;
    return beats;
  }
  // How many more can wait. A store that has just issued has a place of its own, even if it goes to
  // one that is there.
  [[nodiscard]] unsigned room_left(Cycle t) const {
    unsigned beats = waiting(t);
    for (const Cycle at : merged_) beats += at + kMerges >= t ? 1U : 0U;
    return beats < 4 ? 4 - beats : 0;
  }
  // Even a store to other memory needs a place among those that wait for AXI SRAM, at `t`, and
  // `more` that stay free.
  void crowded(Cycle t, unsigned more = 0, bool wide = false) {
    if (any_waits(t) && room_left(t) <= more) push_out(t, wide, true);
  }
  // What memory it goes to is first taken from its base register. If that is in another one, a
  // store of two words asks as one to AXI SRAM does until it starts again, a cycle before `t`.
  void needs_place(const Access& access, Cycle t) {
    crowded(asks_);
    if (access.elsewhere && access.size > 4) crowded(t - 1, 1, true);
  }
  // Makes the oldest line go now, unless it goes sooner by itself. One that a store of two words
  // needs room for is slower. A load that issues with a store to other memory that made it go
  // (`early`) comes too late to read it.
  void push_out(Cycle t, bool wide, bool early = false) {
    if (!any_waits(t)) tick_ = t;
    const auto due = [&](auto& w, unsigned beats) {
      const Cycle ready = t + beats + (wide ? 1 : 0);
      if (w.ready + beats - 1 <= ready) return;
      w.due = true;
      w.ready = ready;
      leave(w, early ? t - 1 : t);
    };
    for (std::size_t n = 0; n < waiting_; ++n) {
      if (!waits_[n].due && waits_[n].ready > t) {
        due(waits_[n], waits_[n].beats);
        return;
      }
    }
    if (wrote_ == 0) return;
    Written& w = writes_[(wrote_ - 1) % writes_.size()];
    if (!w.due) due(w, w.beats());
  }
  // The doublewords of a line that is made to go at `t` give up their places one by one. The next
  // line can start a little sooner than the memory has written this one, but only once. All this
  // was fitted to runs of up to 16 stores of all sizes.
  template <class Line>
  void leave(Line& w, Cycle t) {
    std::array<Cycle, 4> still{};  // Of the lines before.
    std::size_t n = 0;
    for (const Cycle at : places_) {
      if (at > t && n < still.size()) still[n++] = at;
    }
    std::copy(still.begin(), still.end(), places_.begin() + 4);
    before_ = leaving_;
    left_at_ = t;
    take_leave(w);
  }
  // The same line has got more since.
  void leave_again(Written& w) {
    leaving_ = before_;
    take_leave(w);
  }
  template <class Line>
  void take_leave(Line& w) {
    unsigned beats = 0;
    unsigned partly = 0;
    for (unsigned at = 0; at < 32; at += 8) {
      const unsigned bytes = w.mask >> at & 0xFF;
      beats += bytes != 0 ? 1U : 0U;
      partly += bytes != 0 && bytes != 0xFF ? 1U : 0U;
    }
    const Cycle idle = left_at_ > leaving_.next ? left_at_ - leaving_.next : 0;
    const auto less = [&](unsigned v) { return v > idle ? v - static_cast<unsigned>(idle) : 0U; };
    unsigned behind = less(leaving_.behind) + (beats == 4 ? 2 : 1);
    unsigned more = less(leaving_.partly) + partly;
    w.leaves = std::max(left_at_, leaving_.next);
    Cycle next = w.leaves + beats + ((w.mask & 0xFF) != 0 ? 1 : 0);
    if (beats == 4 && w.order.runs == 2) next += 2;
    if (beats != 4 && w.order.lower) ++next;
    if (more > kPartly) next += more - kPartly;
    if (behind > kBehindBy) next += behind - kBehindBy;
    leaving_ = {next, static_cast<std::uint8_t>(std::min(behind, kBehindBy)),
                static_cast<std::uint8_t>(std::min(more, kPartly))};
    for (unsigned n = 0; n < 4; ++n) {
      places_[n] = n < beats ? w.leaves + n + (n == 3 ? 1 : 0) : 0;
    }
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
    if (waiting_ == waits_.size()) start(goes_first());
    waits_[waiting_++] = to_write(w);
  }
  [[nodiscard]] static Write to_write(const Written& w) {
    Write x{w.ready, 0, 0, false, w.due, w.part, w.nth, w.mask, w.line, w.order, w.leaves};
    x.measure();
    return x;
  }
  // When a write is over if nothing is in its way. Until then it takes in what is stored there.
  [[nodiscard]] Cycle takes_to_write(const Write& w) const {
    return w.cycles * bus_ + slow(slow_bus::kWrite);
  }
  [[nodiscard]] Cycle written_by(const Write& w) {
    return w.ready + (w.due ? 0 : w.beats - 1) + w.cycles * bus_ + 2;
  }
  // When a write that waits can start: not while the memory is busy.
  [[nodiscard]] Cycle starts(const Write& w) const {
    return std::max(w.ready + (w.due ? 0 : w.beats - 1), busy_ + (turned_ ? 2 : 0));
  }
  // Until when a line that was made to go is followed by what is stored to it.
  [[nodiscard]] Cycle followed_until(const Write& w) const {
    return starts(w) + takes_to_write(w) + kWritten;
  }
  void start(std::size_t n) {
    const Write w = waits_[n];
    const Cycle at = starts(w);
    busy_ = at + takes_to_write(w);
    turned_ = true;
    partly_ = w.partly;
    std::copy_backward(sent_.begin(), sent_.end() - 1, sent_.end());
    sent_[0] = {busy_ + kWritten, w.nth, w.part, held(w.mask), w.due, w.line};
    std::copy(waits_.begin() + static_cast<std::ptrdiff_t>(n) + 1,
              waits_.begin() + static_cast<std::ptrdiff_t>(waiting_),
              waits_.begin() + static_cast<std::ptrdiff_t>(n));
    --waiting_;
  }
  // Which of the writes that wait is next: the fullest of those that are due together. Long ago is
  // all the same.
  [[nodiscard]] std::size_t goes_first() const {
    const auto due = [&](const Write& w) { return std::max(w.ready + kOverdue, cycle_); };
    std::size_t next = 0;
    for (std::size_t n = 1; n < waiting_; ++n) {
      const Cycle a = due(waits_[n]), b = due(waits_[next]);
      if (a < b || (a == b && waits_[n].beats > waits_[next].beats)) next = n;
    }
    return next;
  }
  // The writes that start by `now`.
  void start_writes(Cycle now) {
    if (wrote_ != 0) {
      Written& open = writes_[(wrote_ - 1) % writes_.size()];
      if (!open.gone && to_write(open).ready <= now) write(open);
    }
    while (waiting_ != 0) {
      const std::size_t next = goes_first();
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
      } else if (at < busy_ + kTurned + slow(slow_bus::kTurned)) {
        at += partly_ && at + 1 == busy_ ? 2 : 1;
      }
      turned_ = false;
    }
    busy_ = at + kLineReads + slow(slow_bus::kLineReads);
    return at;
  }
  // The same for a line of code, which was asked for well before it is there.
  [[nodiscard]] Cycle reads_line(Cycle at) {
    unread_ = false;
    // Nothing waits for one that has been there for long, and when that was is not kept exactly.
    if (at < kAsk + slow(slow_bus::kAsk) || at + kThere + slow(slow_bus::kThere) < cycle_)
      return at;
    return reads(at - kAsk - slow(slow_bus::kAsk)) + kAsk + slow(slow_bus::kAsk);
  }
  // When everything has been.
  [[nodiscard]] Cycle written(Cycle t) {
    const Written& w = writes_[(wrote_ - 1) % writes_.size()];
    const Cycle before = wrote_ < 2 ? 0 : writes_[(wrote_ - 2) % writes_.size()].done;
    const Cycle done = std::max(before, t) + 4 + slow(slow_bus::kLastLine) +
                       (3 + slow(slow_bus::kLastBeat)) * w.beats();
    wrote_ = 0;
    waiting_ = 0;
    turned_ = false;
    sent_ = {};
    places_ = {};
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
    const auto order = [&](Order& o) {
      std::uint8_t v = o.packed();
      small(v);
      if constexpr (S::kReads) o.unpack(v);
      small(o.ranks);
    };
    const auto leaving = [&](Leaving& x) {
      Leaving v = x;
      if constexpr (!S::kReads) {
        if (v.next + kPartly + 1 <= cycle_) v = {};  // It has caught up.
      }
      s.time(v.next, kPartly + 1);
      small(v.behind);
      small(v.partly);
      if constexpr (S::kReads) x = v;
    };
    if constexpr (S::kReads) cycle_ = kNow;
    if (bus_ != 1) {
      unsigned odd = (odd_ + static_cast<unsigned>(cycle_)) & 1;
      small(odd);
      if constexpr (S::kReads) odd_ = odd;
      small(missing_);
    }
    small(slots_);
    if (slots_ == 1) {
      s.raw(first_);
      small(first_early_);
      small(first_rewrites_);
      small(first_slow_shift_);
      small(first_private_);
      unsigned where = (first_addr_ < 0x10000   ? 0U
                        : in_lines(first_addr_) ? 8U
                        : in_flash(first_addr_) ? 24U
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
    small(direct_);
    s.time(available_, s.fetched);
    s.time(redirect_, kRedirected);
    if (redirect_ != kNever) {
      s.raw(wrong_);
      small(loops_);
    }
    const bool lines = lines_at(held_ << 5);
    const std::uint32_t queue = lines ? 32 : kQueue;
    if constexpr (S::kReads) {
      count_ = 32;
      entry_ = 3;
      left_.fill(kNow - kLong - slower());
      parts_.fill(kNow - kLong - slower());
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
    s.time(walked_, kLong + slower());
    s.time(entered_, s.fetched);
    small(wide_);
    small(whole_);
    small(behind_);
    if (behind_ != 0) s.time(behind_at_, s.fetched);
    small(kept_);
    // Up to two lines are read before a branch is known to go elsewhere.
    s.time(last_, kLong + slower());
    s.time(port_, s.fetched);
    small(port_flash_);
    s.time(turn_, s.fetched);
    small(held_up_);
    small(dry_);
    small(unread_);
    small(late_);
    s.time(ahead_, s.fetched);
    if constexpr (S::kReads) next_data_ = 0;
    s.time(data_until_, s.fetched);
    small(data_flash_);
    bool reads = data_until_ + kLong + slower() > cycle_;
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
    if constexpr (!S::kReads) settle_writes();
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
        order(w.order);
        if (w.due) s.time(w.leaves, 4);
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
      std::uint32_t since = std::min(shared_ - waits_[n].nth, kShares);
      small(since);
      if constexpr (S::kReads) waits_[n].nth = shared_ - since;
      small(waits_[n].part);
      s.raw(waits_[n].mask);
      if (waits_[n].due) s.time(waits_[n].leaves, 4);
      order(waits_[n].order);
    }
    for (Sent& w : sent_) {
      s.time(w.until, 0);
      if (w.until <= cycle_) continue;
      std::uint32_t since = std::min(shared_ - w.nth, kShares);
      small(since);
      if constexpr (S::kReads) w.nth = shared_ - since;
      small(w.part);
      small(w.held);
      small(w.due);
    }
    small(stores_first_);
    s.time(stored_at_, 2);
    if (stored_at_ + 2 > cycle_) {
      // Which doubleword it was, of which of the lines that were stored to.
      std::uint8_t where = 0;
      if constexpr (!S::kReads) {
        where = static_cast<std::uint8_t>((last_stored_ & 3U) | (last_part_ & 3U) << 2);
      }
      small(where);
      if constexpr (S::kReads) last_part_ = where >> 2;
    }
    leaving(leaving_);
    // The last line that was made to go may still get more.
    bool again = false;
    if constexpr (!S::kReads) again = open() && writes_[(wrote_ - 1) % writes_.size()].due;
    small(again);
    if (again) {
      leaving(before_);
      s.time(left_at_, 16);
    }
    bool places = false;  // The next line can be made to go a cycle before the last issue.
    if constexpr (!S::kReads) {
      places = std::any_of(places_.begin(), places_.end(), [&](Cycle at) { return at >= cycle_; });
    }
    small(places);
    if (places) {
      for (Cycle& at : places_) s.time(at, 1);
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
  bool stores_first_ = false;      // Whether a store to AXI SRAM has issued since the last load.
  Addr last_stored_ = 0;           // The doubleword stored there last,
  std::uint8_t last_part_ = 0;     // in which of that store's lines,
  Cycle stored_at_ = 0;            // and when.
  std::array<Sent, 4> sent_{};     // The last lines written, the newest first.
  Leaving leaving_{};
  Leaving before_{};               // Without the last line that was made to go,
  Cycle left_at_ = 0;              // which was then.
  std::array<Cycle, 8> places_{};  // When what is going gives up its place: that line's first.
  Cycle asks_ = 0;  // When the store that issues asked for a place. Not part of the state.
  bool whole_ = false;             // Whether a 32-bit instruction ended where this line begins.
  std::uint32_t behind_ = 0;       // How many of the next instructions have left the queue already,
  Cycle behind_at_ = 0;            // and when.
  Cycle ahead_ = kNever;  // When the next line's first bytes are there, if it was asked for.
  Cycle turn_ = 0;        // The same, if a load was read before it. It is not asked for yet.
  bool held_up_ = false;  // Whether the line that is held was, by a load.
  bool dry_ = false;      // Whether nothing was left to issue when it came.
  bool unread_ = false;   // Whether AXI SRAM was stored to since a line was last read.
  Cycle port_ = 0;        // When the data side of AXI SRAM is free,
  bool port_flash_ = false;  // or that of flash, if it was the last to be read.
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
  Cycle last_ = 0;         // When the line's last bytes are there.
  Cycle entered_ = 0;      // When the last instruction before the line issued.
  Cycle walked_ = 0;       // When they are taken, of a line that was there already,
  bool kept_ = false;      // as this one was.
  bool loops_ = false;     // Whether the branch was expected to be taken.
  std::uint8_t late_ = 0;  // How much later than it could a write let it be read.
  Addr held_ = 0;          // The line, by its number,
  bool direct_ = false;    // and whether it is in the instruction cache.
  unsigned run_ = 0;
  std::array<Cycle, 8> data_{};  // When ITCM was read as data instead.
  std::size_t next_data_ = 0;
  Cycle data_until_ = 0;
  bool data_flash_ = false;  // Whether that was last for a load from flash.

  std::array<Half, 2> halves_{};
  Cycle readable_ = 0;        // When all may be read.
  std::uint32_t stored_ = 0;  // Stores.
  Cycle flash_ = 0;           // See flash(). It does not change.
  Cycle bus_ = 1;             // See bus(). Nor does this. The next two only matter if it is 2:
  bool missing_ = false;      // the line that is held was not in the instruction cache,
  unsigned odd_ = 0;          // and which cycles start one of the bus.
};

// The model, but remembering what it did. Programs repeat the same few thousand steps, so nearly
// every instruction is a step from one known state to another, which takes no more than finding
// it. A step depends only on the state and on what `Edge` holds. What changes from one time
// round a loop to the next is not in the state: addresses, and the branch target cache.
class Pipeline {
 public:
  static constexpr Addr kIndirect = Branches::kIndirect;

  // With `remember` false, each step is the model's. The cycles are the same.
  // `flash_waits` are the wait states of flash, or below zero if it takes no time of its own.
  explicit Pipeline(bool remember = true, int flash_waits = -1, unsigned bus = 1)
      : flash_(flash_waits < 0 ? 0 : static_cast<Cycle>(flash_waits) + 1),
        remember_(remember),
        bus_(bus) {
    model_.flash(flash_);
    model_.bus(bus_);
    model_.busy(kNow);
    model_at_ = kNow;
    settle();
  }
  Pipeline(const Pipeline&) = delete;
  Pipeline& operator=(const Pipeline&) = delete;

  // Starts again at `now`, as after an exception.
  void restart(Cycle now, Addr pc, unsigned code = Lines::kNotCached) {
    if (now < cycle_) {
      branches_.settle();  // Time was set back.
      model_ = {};
      model_.flash(flash_);
      model_.bus(bus_);
      model_.busy(kNow);
      cycle_ = now;
      model_at_ = kNow;
      model_.odd(static_cast<unsigned>(now & 1));
      node_ = &lone_;
      alone_ = 1;
    } else {
      load();
    }
    model_.restart(relative(now), pc, code);
    settle();
  }

  [[nodiscard]] Cycle cycle() const { return cycle_; }

  // The cycle in which `op`, at `pc`, issues, not before `earliest`.
  [[gnu::always_inline]] Cycle issue(const Op& op, const Info& i, Addr pc, Cycle earliest,
                                     unsigned code = Lines::kNotCached) {
    const std::uint32_t kind = kIssue | changing() | std::uint32_t{i.in_it} << 3 | code << 15;
    return issue({std::bit_cast<std::uint64_t>(op), pc, kind}, i, nullptr, earliest, code);
  }
  // A load, store or transfer.
  [[gnu::always_inline]] Cycle issue(const Op& op, const Info& i, Addr pc, const Access& access,
                                     Cycle earliest, unsigned code = Lines::kNotCached) {
    std::uint32_t kind =
        kIssue | changing() | std::uint32_t{i.in_it} << 3 | code << 15 | kind_of(access);
    if (!access.write && node_->seen.stores != 0 && overlaps(access)) [[unlikely]]
      kind = kUnknown;
    const bool older = access.write && (node_->seen.shares != 0 || node_->seen.open) &&
                       in_lines(access.addr) && goes_back(access);
    if (older) [[unlikely]]
      kind = kUnknown;
    if (!access.write && node_->seen.nearby != 0 && in_lines(access.addr) && kind != kUnknown) {
      const std::uint32_t recent = recent_stores(access);
      kind = recent == kUnknown ? kUnknown : kind | recent << 20;
    }
    const bool lone = node_ == &lone_;
    const Cycle t = issue({std::bit_cast<std::uint64_t>(op), pc, kind}, i, &access, earliest, code);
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

  // See the model's.
  void stacked(const Access& frame, Cycle t) {
    load();
    model_.stacked(frame, relative(t));
    settle();
    note(frame);
    line_ = model_.newest();
  }
  void entered(Cycle t, const Frame& frame) {
    load();
    model_.entered(relative(t), frame);
    settle();
  }
  [[nodiscard]] Cycle reading(Cycle at, unsigned lines, bool misses) {
    load();
    return model_.reading(relative(at), lines, misses) + cycle_ - model_at_;
  }
  [[nodiscard]] Cycle fetches(Cycle at, bool last, bool code) {
    load();
    const Cycle wait = model_.fetches(relative(at), last, code);
    settle();
    return wait;
  }
  [[nodiscard]] Cycle unstacks(const Access& frame, Cycle t, bool nearby, bool& read) {
    load();
    const Cycle wait = model_.unstacks(frame, relative(t), nearby, read);
    settle();
    return wait;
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
                             cycle_ - seen.fetched, late));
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
          fetched(static_cast<std::uint8_t>(m.fetched())),
          stores(m.stores()),
          shares(m.shares()),
          nearby(m.nearby()),
          flags(m.flags_just_set()),
          misled(m.misled()),
          beside(m.beside()),
          open(m.last_line_counts()) {}

    Addr wrong = 0;
    std::uint16_t loaded = 0;  // Registers with something loaded.
    std::uint8_t fetched = 0;  // How many cycles ago.
    std::uint8_t stores = 0;  // How many stores back one may still have to be written,
    std::uint8_t shares = 0;  // and one to a line of AXI SRAM that takes more,
    std::uint8_t nearby = 0;  // or that a load has to know of.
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
  // overlaps a store. Bits 0 to 3 are the kind of step, and 15 to 18 what the instruction cache
  // has.
  [[nodiscard]] std::uint32_t kind_of(const Access& x) const {
    // Bits 2 to 4 of the address, with its lowest two after them.
    std::uint32_t kind = (x.addr >> 2 & 1) << 4 | (x.addr & 3) << 7 |
                         std::uint32_t{x.elsewhere} << 11 | std::uint32_t{x.overruns()} << 12;
    if (node_->seen.beside && (x.addr ^ last_) >> 3 == 0) kind |= 1U << 13;
    if (x.addr - 0x2000'0000 < 0x20000) return kind;
    if (in_lines(x.addr)) {
      kind |= (x.addr >> 2 & 7) << 4 | 1U << 9;
      if (node_->seen.open && x.addr >> 5 == line_) kind |= 1U << 14;
      if (x.write && x.addr >> 5 < line_) kind |= 1U << 19;
      return kind;
    }
    if (in_cache(x.addr)) {
      if (x.later > 63) return kUnknown;
      return kind | (x.beside_itcm() ? 3U : 0U) << 9 | 1U << 14 | std::uint32_t{x.later} << 20;
    }
    if (x.flash != 0)
      return kind | (x.addr >> 2 & 7) << 4 | 1U << 10 | 1U << 14 | std::uint32_t{x.flash} << 20;
    return kind | (x.addr < 0x10000 ? 2U : x.is_private() ? 3U : 0U) << 9;
  }
  [[nodiscard]] bool overlaps(const Access& x) const {
    for (std::uint32_t back = 1; back <= node_->seen.stores; ++back) {
      const Model::Bytes& s = stores_[(stored_ - back) % stores_.size()];
      if (x.addr < s.addr + s.size && s.addr < x.addr + x.size) return true;
    }
    return false;
  }
  // Which of the last stores to AXI SRAM went to the lines that a load reads, in 3 bits each.
  [[nodiscard]] std::uint32_t recent_stores(const Access& x) const {
    const std::uint32_t nearby = node_->seen.nearby;
    if (nearby >= shares_.size()) return kUnknown;
    std::uint32_t kind = 0;
    const Addr first = x.addr >> 5;
    for (Addr line = first; line <= (x.addr + x.size - 1) >> 5; ++line) {
      for (std::uint32_t back = 1; back <= nearby; ++back) {
        const Model::Bytes& s = shares_[(shared_ - back) % shares_.size()];
        if (line < s.addr >> 5 || line > (s.addr + s.size - 1) >> 5) continue;
        const std::uint32_t which = 2 * (back - 1) + (line - (s.addr >> 5)) + 1;
        if (which > 7 || line > first + 1 || line > (s.addr >> 5) + 1) return kUnknown;
        kind |= which << (line == first ? 0 : 3);
        break;
      }
    }
    return kind;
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
    if (in_cache(x.addr)) return;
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
  [[gnu::always_inline]] Cycle issue(Step step, const Info& i, const Access* access, Cycle earliest,
                                     unsigned code) {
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
    return issue_slowly(step, i, access, earliest, code);
  }
  [[gnu::noinline]] Cycle issue_slowly(Step step, const Info& i, const Access* access,
                                       Cycle earliest, unsigned code) {
    load();
    const Cycle issued = model_.issue(i, step.pc, access != nullptr ? *access : Access{},
                                      earliest > cycle_ ? relative(earliest) : 0, code) -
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
    model_.flash(flash_);
    model_.bus(bus_);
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
    model_.settle_writes();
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

  Cycle flash_;  // As the model has it.
  bool remember_;
  std::vector<Node> nodes_;
  std::vector<Edge> edges_ = std::vector<Edge>(1);  // The first is none.
  std::deque<std::string> states_;                  // The nodes', packed. They do not move.
  std::unordered_map<std::string_view, std::uint16_t> known_;
  Model::Packed packed_{};
  Cycle bus_;  // As the model has it.
};

}  // namespace fluffy::m7
