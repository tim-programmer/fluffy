// SPDX-License-Identifier: Apache-2.0
#include "core/dbt.hpp"

#include <optional>

namespace fluffy::dbt {
namespace {

// Word transfers without PC, SP, writeback, sign extension or a
// privilege override. All other addressing modes stay in access_v7.
std::optional<Word> word_address(const Op& op) {
  using K = OpKind;
  if ((op.c & 7) != 4 || op.a >= 15 || op.a == 13 || op.b >= 15 || op.b == 13) return {};
  Word word{op.b};
  switch (op.kind) {
    case K::LoadImm:
    case K::StoreImm:
      word.offset = op.imm;
      break;
    case K::LoadW:
    case K::StoreW:
      if ((op.c & (kIndex | kSigned | kUser | kWriteback)) != kIndex) return {};
      word.offset = (op.c & kAdd) ? op.imm : 0U - op.imm;
      break;
    case K::LoadReg:
    case K::StoreReg:
    case K::LoadRegW:
    case K::StoreRegW:
      if (op.c != 4 || (op.imm >> 8) > 3) return {};
      word.index = static_cast<std::uint8_t>(op.imm & 15);
      if (word.index == 13 || word.index == 15) return {};
      word.shift = static_cast<std::uint8_t>(op.imm >> 8);
      break;
    default:
      return {};
  }
  return word;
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
    case K::Sbfx:
    case K::Ubfx:
      return Operation{
          op.kind == K::Sbfx ? Kind::ExtractSigned : Kind::Extract, Flags::Keep, a, b, kNone, imm};
    case K::BCond:
      if (a > 1) return {};
      return Operation{a == 0 ? Kind::Equal : Kind::NotEqual, Flags::Keep, kNone, kNone, kNone, 0};
    case K::B:
      return Operation{Kind::Jump, Flags::Keep, kNone, kNone, kNone, 0};
    default:
      return {};
  }
}

}  // namespace

Page::~Page() {
  for (const auto& block : blocks_) {
    release(block.code);
    ++budget_;
  }
}

const Block* Page::compile(const Ops& ops, unsigned index) {
  if (!budget_ || blocks_.size() >= 256 - kFirstBlock) return nullptr;
  std::array<Operation, 16> ir;
  Block block;
  unsigned written = 0;
  const auto valid = [](unsigned r) { return r < 13 || r == 14 || r == kNone; };
  while (block.count < ir.size() && index + block.bytes / 2 < ops.size()) {
    const auto& op = ops[index + block.bytes / 2];
    auto item = lower(op);
    if (!item) {
      const auto word = word_address(op);
      if (!word) break;
      using K = OpKind;
      const bool load = op.kind == K::LoadReg || op.kind == K::LoadImm || op.kind == K::LoadRegW ||
                        op.kind == K::LoadW;
      if (load) {
        if (block.count != 0) break;
        block.load = true;
        item = Operation{Kind::LoadWord, Flags::Keep, op.a, kNone, kNone, 0};
      } else {
        // Never place a write before another instruction. A store can
        // change this page. A load/store pair needs an intervening ALU
        // operation so the two accesses cannot pipeline.
        if (!block.count || (block.load && (block.count == 1 || block.word != *word))) break;
        if ((written & (1U << word->base)) ||
            (word->index != kNone && (written & (1U << word->index))))
          break;
        block.store = true;
        item = Operation{Kind::StoreWord, Flags::Keep, kNone, op.a, kNone, 0};
      }
      block.word = *word;
    }
    if (!valid(item->dst) || !valid(item->lhs) || !valid(item->rhs)) break;
    const bool branch = op.kind == OpKind::BCond || op.kind == OpKind::B;
    if (op.kind == OpKind::BCond && !block.nz) break;
    ir[block.count++] = *item;
    if (item->dst != kNone) written |= 1U << item->dst;
    block.nz |= item->flags != Flags::Keep;
    block.cv |= item->flags == Flags::NZCV;
    block.last_offset = block.bytes;
    block.bytes += is_wide_kind(op) ? 4U : 2U;
    block.last = op.kind;
    if (block.store) break;
    if (branch) {
      block.displacement = 2 + op.imm;
      break;
    }
  }
  if (block.count < 2) return nullptr;
  blocks_.push_back(block);
  auto& result = blocks_.back();
  result.code = emit(std::span(ir).first(block.count));
  if (!result.code) {
    blocks_.pop_back();
    return nullptr;
  }
  --budget_;
  entries_[index] = static_cast<std::uint8_t>(kFirstBlock + blocks_.size() - 1);
  return &result;
}
}  // namespace fluffy::dbt
