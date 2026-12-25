// SPDX-License-Identifier: Apache-2.0
#include "core/riscv/translate.hpp"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <span>
#include <utility>

#include "core/riscv/config.hpp"

namespace fluffy::riscv {
namespace {

using dbt::Flags;
using dbt::Kind;
using dbt::kNone;

constexpr unsigned kLimit = 16;  // Instructions in a block.
constexpr unsigned kSp = 2;

// What a register holds, as far as a block's addresses need to know: a sum of values that other
// registers had when the block began. Nothing if it is more than that.
using Value = std::optional<dbt::Word>;

Value sum(const Value& a, const Value& b) {
  if (!a || !b) return {};
  dbt::Word result = *a;
  result.offset += b->offset;
  for (const auto& [reg, shift] :
       {std::pair{b->base, std::uint8_t{0}}, std::pair{b->index, b->shift}}) {
    if (reg == kNone) continue;
    if (shift == 0 && result.base == kNone) {
      result.base = reg;
    } else if (result.index == kNone) {
      result.index = reg;
      result.shift = shift;
    } else {
      return {};
    }
  }
  return result;
}

Value shifted(const Value& a, std::uint32_t by) {
  if (!a || a->index != kNone || by > 31) return {};
  return dbt::Word{.base = kNone,
                   .index = a->base,
                   .shift = static_cast<std::uint8_t>(by),
                   .offset = a->offset << by};
}

bool is_flow(OpKind kind) { return kind >= OpKind::Jal && kind <= OpKind::Bgeu; }

}  // namespace

Cycle NativePage::time(const Translated& block, Pipeline& pipeline, Cycle now) const {
  const Timing& timing = code_.timing;
  const Cycle start = now;
  Addr pc = block.address;
  for (const Op& op : block.ops) {
    now += op.fetches * (timing.pipeline ? code_.cost - 1 : code_.cost);
    if (timing.pipeline) now += pipeline.stall(timing, op, pc, now).cycles() + 1 + op.extra;
    // Blocks use no memory that waits.
    if (!timing.pipeline && op.kind >= OpKind::Lb && op.kind <= OpKind::Sw) ++now;
    if (op.kind >= OpKind::Lb && op.kind <= OpKind::Lhu) {
      pipeline.produce(op.rd, now, timing.load_to_data, timing.load_to_address);
    } else if (op.kind == OpKind::Mul) {
      pipeline.produce(op.rd, now, 0, timing.late_to_address);
    }
    pipeline.followed(Pipeline::kStraight);
    pc += op.length;
  }
  return now - start;
}

const Translated* NativePage::compile(unsigned index) {
  Translated block;
  block.index = static_cast<std::uint16_t>(index);
  block.address = code_.base + 2 * index;
  block.for_rv32 = true;
  std::array<dbt::Operation, 2 * kLimit> ir{};
  unsigned size = 0;
  const auto emit = [&](Kind kind, unsigned dst, unsigned lhs, unsigned rhs, std::uint32_t imm) {
    ir[size++] = {kind,
                  Flags::Keep,
                  static_cast<std::uint8_t>(dst),
                  static_cast<std::uint8_t>(lhs),
                  static_cast<std::uint8_t>(rhs),
                  imm};
  };
  std::array<Value, 32> values;
  for (unsigned r = 1; r < 32; ++r) values[r] = dbt::Word{.base = static_cast<std::uint8_t>(r)};
  values[0] = dbt::Word{};
  const auto constant = [](std::uint32_t value) { return Value{dbt::Word{.offset = value}}; };

  const auto left = [&](unsigned at) -> std::uint32_t {
    std::uint32_t bits = 0;
    for (unsigned i = 0; i < 4 && at + i < code_.bytes; ++i)
      bits |= std::uint32_t{code_.data[at + i]} << 8 * i;
    return bits;
  };
  std::array<unsigned, kLimit> offsets{};
  while (block.count < kLimit && !block.ends_in_flow) {
    const unsigned at = 2 * index + block.bytes;
    if (at + 2 > code_.bytes || (block.count != 0 && splits_[at / 2])) break;
    Op op = decode(left(at), code_.extensions);
    if (op.kind <= OpKind::Slow || op.kind >= OpKind::Fence || at + op.length > code_.bytes) break;
    op.extra = code_.timing.pipeline ? extra_cycles(code_.timing, op) : 0;
    const Addr pc = code_.base + at;
    const auto a = op.rs1, b = op.rs2;
    const unsigned rd = op.rd;
    Value value;  // Of rd afterwards.
    const unsigned before = size;
    const auto alu = [&](Kind kind) {
      if (rd != 0) emit(kind, rd, a, b, 0);
    };
    const auto alu_imm = [&](Kind kind) {
      if (rd != 0) emit(kind, rd, a, kNone, op.imm);
    };
    const auto access = [&](unsigned bytes, bool store, bool sign) {
      const Value word = sum(values[a], constant(op.imm));
      if (!word || block.words == dbt::Block::kAccesses) return false;
      auto& made = block.accesses[block.words];
      made = {};
      made.word = *word;
      made.size = static_cast<std::uint8_t>(bytes);
      made.loaded = static_cast<std::uint8_t>(rd);
      made.store = store;
      made.guarded = store;
      made.at = static_cast<std::uint8_t>(block.bytes / 2);
      const std::uint32_t imm = block.words | bytes << 8 | (sign ? dbt::kSignedLoad : 0U);
      if (store) {
        emit(Kind::Store, kNone, b, kNone, imm);
      } else {
        emit(Kind::Load, rd == 0 ? kNone : rd, kNone, kNone, imm);
      }
      (store ? block.stores : block.loads) = true;
      ++block.words;
      return true;
    };
    const auto branch = [&](std::uint32_t how) { emit(Kind::BranchCompare, kNone, a, b, how); };
    // A jump or branch to there traps, if it is taken.
    if (is_flow(op.kind) && op.kind != OpKind::Jalr && (op.imm & 2) != 0 &&
        (code_.extensions & kC) == 0) {
      break;
    }
    // A block says how far it moves sp, for its bounds, so it moves it only by constants.
    if (writes(op, kSp) && (is_flow(op.kind) || (op.kind >= OpKind::Lb && op.kind <= OpKind::Lhu)))
      break;
    bool ok = true;
    switch (op.kind) {
      case OpKind::Lui:
      case OpKind::Auipc: {
        const std::uint32_t result = op.kind == OpKind::Lui ? op.imm : pc + op.imm;
        if (rd != 0) emit(Kind::Move, rd, kNone, kNone, result);
        value = constant(result);
        break;
      }
      case OpKind::Jal:
        if (rd != 0) emit(Kind::Move, rd, kNone, kNone, pc + op.length);
        emit(Kind::Jump, kNone, kNone, kNone, 0);
        break;
      case OpKind::Jalr:
        // Its target may be misaligned without compressed instructions, and trap.
        if ((code_.extensions & kC) == 0) {
          ok = false;
          break;
        }
        emit(Kind::TargetAdd, kNone, a, kNone, op.imm);
        if (rd != 0) emit(Kind::Move, rd, kNone, kNone, pc + op.length);
        emit(Kind::Jump, kNone, kNone, kNone, 0);
        block.indirect = true;
        break;
      case OpKind::Beq:
        branch(dbt::kCompareEqual);
        break;
      case OpKind::Bne:
        branch(dbt::kCompareNotEqual);
        break;
      case OpKind::Blt:
        branch(dbt::kCompareLess);
        break;
      case OpKind::Bge:
        branch(dbt::kCompareNotLess);
        break;
      case OpKind::Bltu:
        branch(dbt::kCompareBelow);
        break;
      case OpKind::Bgeu:
        branch(dbt::kCompareNotBelow);
        break;
      case OpKind::Lb:
        ok = access(1, false, true);
        break;
      case OpKind::Lh:
        ok = access(2, false, true);
        break;
      case OpKind::Lw:
        ok = access(4, false, false);
        break;
      case OpKind::Lbu:
        ok = access(1, false, false);
        break;
      case OpKind::Lhu:
        ok = access(2, false, false);
        break;
      case OpKind::Sb:
        ok = access(1, true, false);
        break;
      case OpKind::Sh:
        ok = access(2, true, false);
        break;
      case OpKind::Sw:
        ok = access(4, true, false);
        break;
      case OpKind::Addi:
        value = sum(values[a], constant(op.imm));
        if (rd == 0) break;
        if (a == 0) {
          emit(Kind::Move, rd, kNone, kNone, op.imm);
        } else if (op.imm == 0) {
          emit(Kind::Move, rd, kNone, a, 0);
        } else {
          alu_imm(Kind::Add);
        }
        break;
      case OpKind::Slti:
        alu_imm(Kind::SetLess);
        break;
      case OpKind::Sltiu:
        alu_imm(Kind::SetBelow);
        break;
      case OpKind::Xori:
        alu_imm(Kind::Xor);
        break;
      case OpKind::Ori:
        alu_imm(Kind::Or);
        break;
      case OpKind::Andi:
        alu_imm(Kind::And);
        break;
      case OpKind::Slli:
        value = shifted(values[a], op.imm);
        [[fallthrough]];
      case OpKind::Srli:
      case OpKind::Srai:
        if (rd != 0) {
          emit(Kind::Shift, rd, kNone, a,
               (static_cast<std::uint32_t>(op.kind) - static_cast<std::uint32_t>(OpKind::Slli)) |
                   op.imm << 8);
        }
        break;
      case OpKind::Add:
        value = sum(values[a], values[b]);
        alu(Kind::Add);
        break;
      case OpKind::Sub:
        alu(Kind::Sub);
        break;
      case OpKind::Slt:
        alu(Kind::SetLess);
        break;
      case OpKind::Sltu:
        alu(Kind::SetBelow);
        break;
      case OpKind::Xor:
        alu(Kind::Xor);
        break;
      case OpKind::Or:
        alu(Kind::Or);
        break;
      case OpKind::And:
        alu(Kind::And);
        break;
      case OpKind::Mul:
        alu(Kind::Multiply);
        break;
      case OpKind::Sll:
        if (rd != 0) emit(Kind::ShiftBy, rd, a, b, 0);
        break;
      case OpKind::Srl:
        if (rd != 0) emit(Kind::ShiftBy, rd, a, b, 1);
        break;
      case OpKind::Sra:
        if (rd != 0) emit(Kind::ShiftBy, rd, a, b, 2);
        break;
      case OpKind::Mulh:
      case OpKind::Mulhsu:
      case OpKind::Mulhu:
        if (rd != 0) {
          emit(Kind::MultiplyHigh, rd, a, b,
               static_cast<std::uint32_t>(op.kind) - static_cast<std::uint32_t>(OpKind::Mulh));
        }
        break;
      case OpKind::Div:
      case OpKind::Divu:
      case OpKind::Rem:
      case OpKind::Remu:
        if (rd != 0) {
          emit(Kind::Divide, rd, a, b,
               (op.kind == OpKind::Divu || op.kind == OpKind::Remu ? dbt::kDivideUnsigned : 0) |
                   (op.kind >= OpKind::Rem ? dbt::kDivideRemainder : 0));
        }
        break;
      case OpKind::NotDecoded:
      case OpKind::Slow:
      case OpKind::Fence:
      case OpKind::ReadCsr:
        ok = false;
        break;
    }
    if (!ok) break;
    if (writes(op, kSp)) {
      if (!value || value->base != kSp || value->index != kNone) {
        size = before;
        break;
      }
      const auto by = static_cast<std::int32_t>(value->offset);
      block.sp_lowest = std::min(block.sp_lowest, by);
      block.sp_highest = std::max(block.sp_highest, by);
      block.moves_sp = true;
    }
    if (is_flow(op.kind)) {
      block.ends_in_flow = true;
      block.displacement = op.imm - op.length;  // From the instruction after it.
    } else if (rd != 0 && !(op.kind >= OpKind::Sb && op.kind <= OpKind::Sw)) {
      values[rd] = value;
    }
    offsets[block.count] = block.bytes;
    block.ops.push_back(op);
    block.last_offset = block.bytes;
    block.bytes += op.length;
    ++block.count;
  }
  if (block.count == 0) return nullptr;
  if (size == 0) emit(Kind::Move, kNone, kNone, kNone, 0);

  const Timing& timing = code_.timing;
  Pipeline neutral;
  block.cycles = static_cast<unsigned>(time(block, neutral, 0));
  block.pending = neutral.pending(block.cycles);
  block.taken_extra = 0;
  const Op& last = block.ops.back();
  if (timing.pipeline && block.ends_in_flow &&
      (last.kind == OpKind::Jalr ||
       (last.kind != OpKind::Jal && static_cast<std::int32_t>(last.imm) >= 0))) {
    block.taken_extra = timing.redirect;
  }
  block.lone_jump =
      timing.pipeline && block.count == 1 && block.ends_in_flow && block.taken_extra == 0;
  if (timing.pipeline && (block.address & 2) != 0 && block.ops.front().length == 4)
    block.entry_extra = timing.split_target;

  blocks_.push_back(std::make_unique<Translated>(std::move(block)));
  Translated& result = *blocks_.back();
  if (!dbt::emit(std::span(ir).first(size), result, memory_)) {
    blocks_.pop_back();
    if (!memory_.sealed()) {
      // The host would not make the code executable. Blocks made before could not run again.
      if (!blocks_.empty()) std::abort();
      memory_.clear();
    }
    return nullptr;
  }
  dbt::enter(result, origin_, memory_);
  for (unsigned i = 0; i < result.bytes / 2; ++i) covered_[index + i] = true;
  entries_[index] = static_cast<std::uint16_t>(kFirstBlock + blocks_.size() - 1);
  return &result;
}

void NativePage::connect(Translated& from, bool taken, const Translated& to) {
  const Timing& timing = code_.timing;
  const unsigned exit = std::exchange(from.exits[taken], std::uint16_t{0});
  const Op& last = from.ops.back();
  const Addr pc = from.address + from.last_offset;
  const bool near = to.address / DirectWindow::kPageSize == from.address / DirectWindow::kPageSize;
  int delta = 0;
  dbt::Jump jump;
  bool jumps = false;
  if (timing.pipeline) {
    // As the hart would be after `from`.
    Pipeline pipeline;
    constexpr Cycle kStart = 100;
    for (const auto& late : from.pending)
      pipeline.produce(late.reg, kStart, late.data, late.address);
    Cycle now = kStart;
    if (from.ends_in_flow) {
      const bool back = static_cast<std::int32_t>(last.imm) < 0;
      if (last.kind == OpKind::Jal || (taken && back)) {
        if (near && to.lone_jump) return;
        jump.address = pc;
        jumps = true;
        pipeline.followed(Pipeline::kLanded);
      } else if (taken || back) {
        delta = timing.redirect - (taken ? from.taken_extra : 0);
        now += timing.redirect;
        pipeline.followed(Pipeline::kLanded);
      }
    }
    if (!near && pipeline.late_until() > now) return;  // The other page may come to hold anything.
    Pipeline again = pipeline;
    const Cycle cycles = time(to, pipeline, now);
    // A wait can leave a result of `to` closer to its end than it is on its own.
    if (near && pipeline.pending(now + cycles) != to.pending) return;
    if (near) delta += static_cast<int>(cycles) - static_cast<int>(to.cycles);
    if (jumps) {
      // Only if the block does not wait for anything late, as it might not a cycle later.
      if (!near || time(to, again, now + timing.new_target) == cycles)
        jump.extra = timing.new_target;
    }
  }
  // Every link must use up some of the budget.
  if (static_cast<int>(from.cycles) + delta < 1) return;
  if (near) {
    dbt::link(from, exit, taken, to, delta, memory_, jumps ? &jump : nullptr);
  } else if (taken) {
    dbt::link_far(from, exit, taken, to.address, delta, memory_, jumps ? &jump : nullptr);
  }
}

bool NativePage::changed(std::uint32_t begin, std::uint32_t end) {
  for (std::uint32_t i = begin / 2; i <= (end - 1) / 2 && i < kHalves; ++i) {
    if (covered_[i]) {
      clear();
      return true;
    }
  }
  return false;
}

void NativePage::clear() {
  if (origin_.dispatch != nullptr) {
    for (const auto& block : blocks_) origin_.dispatch->forget(block->address);
  }
  const bool any = !blocks_.empty();
  blocks_.clear();
  memory_.clear();
  covered_.reset();
  splits_.reset();
  if (any) ++clears_;
  entries_.fill(clears_ >= kClears ? kCold : std::uint16_t{0});
}

}  // namespace fluffy::riscv
