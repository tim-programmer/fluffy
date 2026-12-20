// SPDX-License-Identifier: Apache-2.0
#include "core/dbt.hpp"

#include <algorithm>
#include <utility>

#include <optional>
#ifdef FLUFFY_DBT_PROFILE
#include <cstdio>
#endif

#include "core/m33_timing.hpp"
#include "core/m4_timing.hpp"

namespace fluffy::dbt {
namespace {

// A single load or store, with what the translator adds around it.
struct Single {
  Access access;
  bool sign = false;
  bool writeback = false;
  std::uint32_t delta = 0;  // Added to the base register by writeback.
};

// Loads and stores of one core register without PC, SP or a privilege
// override. All other forms stay in access_v7.
std::optional<Single> single(const Op& op) {
  using K = OpKind;
  const auto general = [](unsigned r) { return r < 13 || r == 14; };
  Single s;
  auto& access = s.access;
  access.size = op.c & 7;
  // SP is as good a base as any for an offset: no operation `lower` gives writes it.
  const bool stack = op.b == 13 && (op.kind == K::StoreImm || op.kind == K::LoadImm);
  if ((access.size != 1 && access.size != 2 && access.size != 4) || !general(op.a) ||
      !(general(op.b) || stack))
    return {};
  access.word.base = op.b;
  access.loaded = op.a;
  switch (op.kind) {
    case K::StoreImm:
    case K::LoadImm:
      access.store = op.kind == K::StoreImm;
      access.word.offset = op.imm;
      break;
    case K::StoreW:
    case K::LoadW: {
      access.store = op.kind == K::StoreW;
      if (op.c & kUser) return {};
      const std::uint32_t offset = (op.c & kAdd) ? op.imm : 0U - op.imm;
      if (op.c & kIndex) {
        access.word.offset = offset;
      } else if (!(op.c & kWriteback)) {
        return {};
      }
      if (op.c & kWriteback) {
        if (op.a == op.b) return {};
        s.writeback = true;
        s.delta = offset;
      }
      s.sign = (op.c & kSigned) != 0;
      break;
    }
    case K::StoreReg:
    case K::StoreRegW:
    case K::LoadReg:
    case K::LoadSignedReg:
    case K::LoadRegW:
      access.store = op.kind == K::StoreReg || op.kind == K::StoreRegW;
      if ((op.c & ~(7 | kSigned)) || (op.imm >> 8) > 3 || !general(op.imm & 15)) return {};
      access.word.index = static_cast<std::uint8_t>(op.imm & 15);
      access.word.shift = static_cast<std::uint8_t>(op.imm >> 8);
      s.sign = op.kind == K::LoadSignedReg || (op.c & kSigned) != 0;
      break;
    default:
      return {};
  }
  return s;
}

// Only register operations with a fixed one-cycle cost. SP and PC have
// special read/write semantics and never become native register offsets.
std::optional<Operation> lower(const Op& op) {
  using K = OpKind;
  const auto a = op.a, b = op.b, c = op.c;
  const auto imm = op.imm;
  switch (op.kind) {
    case K::MovImm:
      return Operation{Kind::Move, Flags::NZ, a, kNone, kNone, imm};
    case K::MovHigh:
      return Operation{Kind::Move, Flags::Keep, a, kNone, c, 0};
    case K::AddReg:
      return Operation{Kind::Add, Flags::NZCV, a, b, c, 0};
    case K::AddHigh:
      return Operation{Kind::Add, Flags::Keep, a, b, c, 0};
    case K::SubReg:
      return Operation{Kind::Sub, Flags::NZCV, a, b, c, 0};
    case K::CmpReg:
      return Operation{Kind::Sub, Flags::NZCV, kNone, b, c, 0};
    case K::Rsb:  // From zero, which no `lhs` means.
      return Operation{Kind::Sub, Flags::NZCV, a, kNone, c, 0};
    case K::Mul:
      return Operation{Kind::Multiply, Flags::NZ, a, b, c, 0};
    case K::CmpImm:
    case K::CmpImmW:
      return Operation{Kind::Sub, Flags::NZCV, kNone, b, kNone, imm};
    case K::AddImm:
    case K::AddImmW:
    case K::SubImm:
    case K::SubImmW: {
      const bool add = op.kind == K::AddImm || op.kind == K::AddImmW;
      const bool flags = !is_wide_kind(op) || (c & kS) != 0;
      return Operation{
          add ? Kind::Add : Kind::Sub, flags ? Flags::NZCV : Flags::Keep, a, b, kNone, imm};
    }
    case K::And:
      return Operation{Kind::And, Flags::NZ, a, b, c, 0};
    case K::Orr:
      return Operation{Kind::Or, Flags::NZ, a, b, c, 0};
    case K::Eor:
      return Operation{Kind::Xor, Flags::NZ, a, b, c, 0};
    case K::EorShift:
      if ((c & kS) || (imm >> 8 & 255) > 3 || (imm >> 16) >= 32) return {};
      return Operation{Kind::XorShift, Flags::Keep, a, b, static_cast<std::uint8_t>(imm & 15),
                       imm >> 8};
    case K::LslImm:
    case K::LsrImm:
    case K::AsrImm:
      // LSL #0 is a move that keeps C. LSR and ASR #32 shift everything out.
      if (imm == 0 && op.kind == K::LslImm) return Operation{Kind::Move, Flags::NZ, a, kNone, b, 0};
      if (imm == 0 || imm >= 32) return {};
      return Operation{Kind::Shift, Flags::NZC, a, kNone, b,
                       (op.kind == K::LslImm ? 0U : op.kind == K::LsrImm ? 1U : 2U) | imm << 8};
    case K::TstImm:
      if (c & kCarry) return {};
      return Operation{Kind::And, Flags::NZ, kNone, b, kNone, imm};
    case K::AndImm:
    case K::BicImm:
    case K::OrrImm:
    case K::EorImm:
    case K::MovImmW: {
      // A modified immediate can set C, which stays in the interpreter.
      if ((c & kS) && (c & kCarry)) return {};
      const auto flags = (c & kS) ? Flags::NZ : Flags::Keep;
      if (op.kind == K::MovImmW) return Operation{Kind::Move, flags, a, kNone, kNone, imm};
      return Operation{op.kind == K::OrrImm ? Kind::Or : op.kind == K::EorImm ? Kind::Xor : Kind::And,
                       flags, a, b, kNone, op.kind == K::BicImm ? ~imm : imm};
    }
    case K::AddShift:
    case K::MovShift:
      if ((c & kS) || (imm >> 8 & 255) > 3 || (imm >> 16) >= 32) return {};
      return Operation{op.kind == K::AddShift ? Kind::AddShift : Kind::Shift, Flags::Keep, a,
                       op.kind == K::AddShift ? b : kNone, static_cast<std::uint8_t>(imm & 15),
                       imm >> 8};
    case K::MulW:
      return Operation{Kind::Multiply, Flags::Keep, a, b, c, 0};
    case K::Mla:
      return Operation{Kind::Multiply, Flags::Keep, a, b, c, 0, static_cast<std::uint8_t>(imm)};
    case K::DspMul: {
      const auto kind = static_cast<DspKind>(imm >> 8 & 255);
      const bool adds = (imm & 255) != 15;
      if (kind == DspKind::Smuad || kind == DspKind::Smusd) {
        return Operation{Kind::Multiply, Flags::Keep, a, b, c,
                         kMultiplyDual | (kind == DspKind::Smusd ? kMultiplySubtracts : 0) |
                             ((imm >> 16 & 1) ? kMultiplyExchange : 0),
                         adds ? static_cast<std::uint8_t>(imm & 255) : kNone};
      }
      // SMULxy and SMLAxy. The other forms stay in the interpreter.
      if (kind != DspKind::SmulXY) return {};
      return Operation{Kind::Multiply, Flags::Keep, a, b, c,
                       kMultiplyHalves | (imm >> 16 & 3) | (adds ? kMultiplySaturates : 0),
                       adds ? static_cast<std::uint8_t>(imm & 255) : kNone};
    }
    case K::Sbfx:
    case K::Ubfx:
      return Operation{
          op.kind == K::Sbfx ? Kind::ExtractSigned : Kind::Extract, Flags::Keep, a, b, kNone, imm};
    case K::BCond:
      if (a >= 14) return {};
      return Operation{Kind::Branch, Flags::Keep, kNone, kNone, kNone, a};
    case K::B:
      return Operation{Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
    default:
      return {};
  }
}

// What can run under a condition in an IT block: operations that leave the
// host's ECX alone, which holds the condition.
bool conditional(Kind kind) {
  switch (kind) {
    case Kind::Move:
    case Kind::Add:
    case Kind::Sub:
    case Kind::And:
    case Kind::Or:
    case Kind::Xor:
    case Kind::XorShift:
    case Kind::AddShift:
    case Kind::Shift:
    case Kind::Extract:
    case Kind::ExtractSigned:
      return true;
    default:
      return false;
  }
}

}  // namespace

#ifdef FLUFFY_DBT_PROFILE
Profile profile;
Profile::~Profile() {
  const auto line = [](const char* name, std::uint64_t value) {
    std::fprintf(stderr, "dbt %s %llu\n", name, static_cast<unsigned long long>(value));
  };
  const auto table = [](const char* name, const std::uint64_t* values, unsigned size) {
    for (unsigned i = 0; i < size; ++i) {
      if (values[i])
        std::fprintf(stderr, "dbt %s %u %llu\n", name, i,
                     static_cast<unsigned long long>(values[i]));
    }
  };
  table("length", lengths, 17);
  table("finished", finished, 256);
  table("stopped", stopped, 256);
  table("interpreted", interpreted, 256);
  table("condition", conditions, 16);
  line("full", full);
  line("taken", taken);
  line("pending_after", pending_after);
  line("follows", follows);
  line("follows_same_page", follows_same_page);
  line("rejected_deadline", rejected_deadline);
  line("rejected_memory", rejected_memory);
  line("failed", failed);
  line("warming", warming);
  line("gate_it", gate_it);
  line("gate_mpu", gate_mpu);
  line("gate_hooked", gate_hooked);
  line("gate_page", gate_page);
  line("no_budget", no_budget);
  line("translations", translations);
  line("bytes", bytes);
}
#endif

Page::~Page() {
  for (const auto& block : blocks_) {
    release(block.code);
    ++budget_;
  }
}

const Block* Page::compile(const Ops& ops, unsigned index) {
  if (!budget_ || blocks_.size() >= 256 - kFirstBlock) {
    FLUFFY_DBT_COUNT(no_budget);
    return nullptr;
  }
  constexpr unsigned kLimit = 16;
  std::array<Operation, kLimit + Block::kAccesses> ir;  // A writeback adds an operation.
  unsigned size = 0;
  Block block;
  block.index = static_cast<std::uint16_t>(index);
  unsigned written = 0;
  // What the instruction before allows this one, as m4_before decides it.
  enum class Before { Other, Load, Store } before = Before::Other;
  unsigned loaded = kNone;
  const auto valid = [](unsigned r) { return r < 13 || r == 14 || r == kNone; };
  while (block.count < kLimit && index + block.bytes / 2 < ops.size()) {
    const auto& op = ops[index + block.bytes / 2];
    const unsigned start = block.cycles;
    const bool m4 = core_ == Core::M4, m33 = core_ == Core::M33;
    if (core_ == Core::M0Plus && is_wide_kind(op)) break;  // Armv6-M translates 16-bit ones.
    const std::uint8_t traits = m33::kTraits[static_cast<unsigned>(op.kind)];
    // Not yet with the Cortex-M33's timing: NOP, IT and MULS, floating point, loads and stores.
    if (m33 && ((traits & m33::kSpecial) != 0 || op.kind == OpKind::VArith || single(op))) break;
    if (op.kind == OpKind::VArith) {
      // Single-precision VMUL, VADD and VSUB. A block with these has no
      // store, so that it can be undone.
      const auto kind = static_cast<FpOp>(op.imm);
      if ((op.a & kDouble) || block.stores ||
          (kind != FpOp::Vmul && kind != FpOp::Vadd && kind != FpOp::Vsub))
        break;
      ir[size++] = {Kind::Float, Flags::Keep, kNone, kNone, kNone,
                    (kind == FpOp::Vmul ? kFloatMultiply : kind == FpOp::Vadd ? kFloatAdd : kFloatSubtract) |
                        std::uint32_t{op.a} << 8 | std::uint32_t{op.b} << 16 |
                        std::uint32_t{op.c} << 24};
      // The FPU starts it a cycle before the core's cycle for it ends, or
      // when it is free and both sources are ready, if that is later. It is
      // busy for a cycle and the result takes two.
      ++block.cycles;
      const unsigned issue = std::max({block.cycles - 1, unsigned{block.fp_free},
                                       unsigned{block.fp_ready[op.b]}, unsigned{block.fp_ready[op.c]}});
      block.cycles = issue + 1;
      block.fp = true;
      block.fp_free = static_cast<std::uint8_t>(issue + 1);
      block.fp_ready[op.a] = static_cast<std::uint8_t>(issue + 2);
      block.fp_written |= 1U << op.a;
      before = Before::Other;
      block.last_accesses = false;
    } else if (op.kind == OpKind::It) {
      // All of an IT block joins, or none of it. Whether IT folds into the
      // instruction before depends on that one's cycles, which are only
      // fixed here if it is not the block's first.
      std::array<Operation, 4> body;
      std::array<std::uint8_t, 4> sizes{};
      std::uint8_t last_it = 0;
      unsigned length = 0;
      unsigned bytes = 2;
      bool ok = block.count >= 2;
      for (std::uint32_t state = op.imm; ok && state != 0;
           state = (state & 7) == 0 ? 0 : (state & 0xE0) | (state << 1 & 0x1F)) {
        const unsigned at = index + (block.bytes + bytes) / 2;
        const unsigned cond = state >> 4;
        auto item = at < ops.size() ? lower(ops[at]) : std::nullopt;
        // Narrow instructions leave the flags alone in an IT block. The rest
        // must do so anyway, and must write a register.
        ok = item && cond != 15 && conditional(item->kind) && item->dst != kNone &&
             valid(item->dst) && valid(item->lhs) && valid(item->rhs) &&
             (item->flags == Flags::Keep || !is_wide_kind(ops[at]));
        if (!ok) break;
        item->flags = Flags::Keep;
        if (cond != 14) {
          item->cond = static_cast<std::uint8_t>(cond);
          item->acc = item->dst;
        }
        last_it = static_cast<std::uint8_t>(state);
        sizes[length] = is_wide_kind(ops[at]) ? 4 : 2;
        bytes += sizes[length];
        body[length++] = *item;
      }
      if (!ok || block.count + 1 + length > kLimit) break;
      // IT runs in the data phase of a store before it. Otherwise it takes
      // no time after a 16-bit instruction that took one cycle of its own.
      if (before != Before::Store &&
          !(block.last_cycles == 1 && m4::kFoldsIt[static_cast<unsigned>(block.last)]))
        ++block.cycles;
      for (unsigned i = 0; i < length; ++i) {
        ir[size++] = body[i];
        written |= 1U << body[i].dst;
      }
      block.cycles += length;  // One each, run or skipped.
      block.last_cycles = 1;
      block.count += 1 + length;
      block.last_offset = block.bytes + bytes - sizes[length - 1];
      block.bytes += bytes;
      block.last = OpKind::It;  // As the instruction loop records it.
      block.last_it = last_it;
      before = Before::Other;
      block.last_accesses = false;
      continue;
    } else if (const auto item = lower(op)) {
      if (!valid(item->dst) || !valid(item->lhs) || !valid(item->rhs) || !valid(item->acc)) break;
      ir[size++] = *item;
      if (item->dst != kNone) written |= 1U << item->dst;
      // It runs in the data phase of a store before it.
      if (m4 && before == Before::Store) --block.cycles;
      // The Cortex-M33 waits a cycle for a late result of the instruction before.
      if (m33 && (block.m33_late & m33::reads(op)) != 0) ++block.cycles;
      ++block.cycles;
      before = Before::Other;
      block.last_accesses = false;
    } else {
      const auto s = single(op);
      if (!s || block.words == Block::kAccesses || (block.fp && s->access.store)) break;
      // The address must come from the registers as they are at entry.
      const auto& word = s->access.word;
      if ((written & (1U << word.base)) || (word.index != kNone && (written & (1U << word.index))))
        break;
      auto& access = block.accesses[block.words];
      access = s->access;
      if (access.store) block.stores = true;
      const std::uint32_t slot = block.words | std::uint32_t{access.size} << 8 |
                                 (s->sign ? kSignedLoad : 0);
      const Operation adjust{Kind::Add, Flags::Keep, word.base, word.base, kNone, s->delta};
      if (access.store) {
        ir[size++] = {Kind::Store, Flags::Keep, kNone, access.loaded, kNone, slot};
        if (s->writeback) ir[size++] = adjust;
      } else {
        if (s->writeback) ir[size++] = adjust;
        ir[size++] = {Kind::Load, Flags::Keep, access.loaded, kNone, kNone, slot};
        written |= 1U << access.loaded;
      }
      if (s->writeback) written |= 1U << word.base;
      // Its address phase is in the data phase of a load or store before it,
      // unless the address uses what that loaded.
      if (m4 &&
          (before == Before::Store || (before == Before::Load && !m4::addresses_with(op, loaded))))
        --block.cycles;
      access.phase = static_cast<std::uint8_t>(++block.cycles);
      ++block.cycles;
      before = access.store ? Before::Store : Before::Load;
      loaded = access.loaded;
      block.last_accesses = true;
      ++block.words;
    }
    ++block.count;
    block.earlier_cycles = block.last_cycles;
    block.last_cycles = static_cast<std::uint8_t>(block.cycles - start);
    block.last_offset = block.bytes;
    block.bytes += is_wide_kind(op) ? 4U : 2U;
    block.last = op.kind;
    block.last_it = 0;
    if (m33) {
      // As Cpu::m33_after. `block.count` is at least 2 at a branch, and a block of 2 is not
      // entered at an odd branch target, so the instruction before has set the state.
      const bool alone = (block.m33_state & kM33Alone) != 0;
      if (op.kind == OpKind::B) {
        // Decoded early after a 16-bit instruction issued alone.
        block.taken_extra = alone ? 0 : 1;
      } else if (op.kind == OpKind::BCond && alone) {
        // Not taken, it issues with the instruction before and leaves that one's late
        // result waiting. Taken, it is decoded early unless that one set the flags.
        --block.cycles;
        block.taken_extra = (block.m33_state & kM33Flags) != 0 ? 2 : 1;
        block.m33_state &= static_cast<std::uint8_t>(~kM33Alone);
      } else if (op.kind == OpKind::BCond) {
        block.m33_state = kM33Alone;
        block.m33_late = 0;
      } else {
        const bool flags = (traits & (m33::kFlags | m33::kCompare)) != 0;
        block.m33_state = (traits & m33::kWide) != 0
                              ? std::uint8_t{0}
                              : static_cast<std::uint8_t>(kM33Alone | (flags ? kM33Flags : 0));
        block.m33_late = m33::late(op);
      }
    }
    if (op.kind == OpKind::BCond || op.kind == OpKind::B) {
      block.displacement = 2 + op.imm;
      break;
    }
  }
  if (block.count < 2) return nullptr;
  for (unsigned i = 0; i < block.words; ++i) {
    auto& access = block.accesses[i];
    (access.store ? block.stores : block.loads) = true;
    // Only a block's last instruction may change the code being run.
    access.guarded = access.store && !(block.last_accesses && i + 1 == block.words);
  }
#ifdef FLUFFY_DBT_PROFILE
  block.natural = block.last == OpKind::BCond || block.last == OpKind::B;
  if (!block.natural && block.count < kLimit && index + block.bytes / 2 < ops.size())
    block.stop = ops[index + block.bytes / 2].kind;
#endif
  blocks_.push_back(block);
  auto& result = blocks_.back();
  if (!emit(std::span(ir).first(size), result)) {
    blocks_.pop_back();
    return nullptr;
  }
  --budget_;
  entries_[index] = static_cast<std::uint8_t>(kFirstBlock + blocks_.size() - 1);
  return &result;
}

// The cycles between the two blocks follow m4_before for the second one's
// first instruction, given what the first block leaves pending.
void Page::connect(const Ops& ops, unsigned from, bool taken, const Block& to) {
  Block& block = blocks_[from];
  const unsigned exit = std::exchange(block.exits[taken], std::uint16_t{0});
  const Op& first = ops[to.index];
  int delta = 0;
  // The CPU applies what a Cortex-M33 block leaves to the next one.
  if (core_ == Core::M33) return;
  if (core_ == Core::M0Plus) {
    // Nothing carries over from one instruction to the next.
  } else if (taken) {
    // A wide instruction at a target that is not word aligned waits for its
    // second half, if the target was not fetched early.
    if ((to.index & 1) != 0 && is_wide_kind(first)) {
      // That depends on how a two-instruction block was entered.
      if (block.count == 2) return;
      if (block.earlier_cycles <= 1) delta = 1;
    }
  } else if (block.last_accesses) {
    switch (m4::kind_of(first)) {
      case m4::Kind::Single:  // Pipelined, which the interpreter handles.
      case m4::Kind::Memory:
        return;
      case m4::Kind::Nop:
        delta = -1;
        break;
      case m4::Kind::Other:
        if (block.accesses[block.words - 1].store) delta = -1;
        break;
    }
  }
  // Every link must use up some of the budget.
  if (static_cast<int>(block.cycles) + (taken ? 1 : 0) + delta < 1) return;
  // The CPU must see how a block with floating point ended before more run.
  if (to.fp) return;
  dbt::link(block, exit, taken, to, number(to), delta);
}
}  // namespace fluffy::dbt
