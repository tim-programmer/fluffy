// SPDX-License-Identifier: Apache-2.0
#include "core/dbt.hpp"

#include <optional>
#ifdef FLUFFY_DBT_PROFILE
#include <cstdio>
#endif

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
  if ((access.size != 1 && access.size != 2 && access.size != 4) || !general(op.a) ||
      !general(op.b))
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
      // SMULxy and SMLAxy. The other forms stay in the interpreter.
      if (static_cast<DspKind>(imm >> 8 & 255) != DspKind::SmulXY) return {};
      const bool adds = (imm & 255) != 15;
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
  unsigned written = 0;
  // What the instruction before allows this one, as m4_before decides it.
  enum class Before { Other, Load, Store } before = Before::Other;
  unsigned loaded = kNone;
  const auto valid = [](unsigned r) { return r < 13 || r == 14 || r == kNone; };
  while (block.count < kLimit && index + block.bytes / 2 < ops.size()) {
    const auto& op = ops[index + block.bytes / 2];
    const unsigned start = block.cycles;
    if (const auto item = lower(op)) {
      if (!valid(item->dst) || !valid(item->lhs) || !valid(item->rhs) || !valid(item->acc)) break;
      ir[size++] = *item;
      if (item->dst != kNone) written |= 1U << item->dst;
      // It runs in the data phase of a store before it.
      if (before == Before::Store) --block.cycles;
      ++block.cycles;
      before = Before::Other;
      block.last_accesses = false;
    } else {
      const auto s = single(op);
      if (!s || block.words == Block::kAccesses) break;
      // The address must come from the registers as they are at entry.
      const auto& word = s->access.word;
      if ((written & (1U << word.base)) || (word.index != kNone && (written & (1U << word.index))))
        break;
      auto& access = block.accesses[block.words];
      access = s->access;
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
      if (before == Before::Store || (before == Before::Load && !m4::addresses_with(op, loaded)))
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
    if (op.kind == OpKind::BCond || op.kind == OpKind::B) {
      block.displacement = 2 + op.imm;
      break;
    }
  }
  if (block.count < 2) return nullptr;
#ifdef FLUFFY_DBT_PROFILE
  block.natural = block.last == OpKind::BCond || block.last == OpKind::B;
  if (!block.natural && block.count < kLimit && index + block.bytes / 2 < ops.size())
    block.stop = ops[index + block.bytes / 2].kind;
#endif
  blocks_.push_back(block);
  auto& result = blocks_.back();
  result.code = emit(std::span(ir).first(size));
  if (!result.code) {
    blocks_.pop_back();
    return nullptr;
  }
  --budget_;
  entries_[index] = static_cast<std::uint8_t>(kFirstBlock + blocks_.size() - 1);
  return &result;
}
}  // namespace fluffy::dbt
