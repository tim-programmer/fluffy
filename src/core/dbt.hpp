// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/bus.hpp"
#include "core/thumb.hpp"

namespace fluffy::dbt {

// Host-independent operations on 32-bit registers and a checked word.
// A block can end with a branch. Its target is always a guest address.
enum class Kind {
  LoadWord,
  StoreWord,
  Move,
  Add,
  Sub,
  And,
  Or,
  Xor,
  ExtractSigned,
  Extract,
  XorShift,
  Equal,
  NotEqual,
  Jump
};
enum class Flags { Keep, NZ, NZCV };
constexpr std::uint8_t kNone = 0xff;
struct Operation {
  Kind kind;
  Flags flags;
  std::uint8_t dst, lhs, rhs;  // kNone discards a result or selects an immediate.
  std::uint32_t imm;
};

struct Results {
  std::uint32_t nz;
  std::uint8_t carry, overflow;
};

// A block can load its first word and/or store its final word at one
// address computed from the entry register values. Never cache a host pointer.
struct Word {
  std::uint8_t base = kNone;
  std::uint8_t index = kNone;
  std::uint8_t shift = 0;
  std::uint32_t offset = 0;

  bool operator==(const Word&) const = default;
  Addr address(const std::uint32_t* regs) const {
    return regs[base] + (index == kNone ? offset : regs[index] << shift);
  }
};

struct Block {
  // Returns 1 for a taken branch. Only written flag groups are consumed.
  using Code = unsigned (*)(std::uint32_t*, Results*, std::uint8_t*);
  // JIT entry points have no Clang UBSan function-type prefix.
#ifdef __clang__
  __attribute__((no_sanitize("function")))
#endif
  bool run(std::uint32_t* regs, Results& results, std::uint8_t* host) const {
    return code(regs, &results, host) != 0;
  }

  Code code = nullptr;
  unsigned count = 0;
  unsigned bytes = 0;
  unsigned last_offset = 0;
  OpKind last = OpKind::NotDecoded;
  std::uint32_t displacement = 0;
  Word word;
  bool load = false;
  bool store = false;
  bool nz = false;
  bool cv = false;
};

Block::Code emit(std::span<const Operation> operations);
void release(Block::Code code);

class Page {
 public:
  explicit Page(unsigned& budget) : budget_(budget) {}
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;
  ~Page();

  using Ops = std::array<Op, DirectWindow::kPageSize / 2>;
  const Block* lookup(const Ops& ops, unsigned index) {
    const auto state = entries_[index];
    if (state >= kFirstBlock) return &blocks_[state - kFirstBlock];
    if (state < kCold && ++entries_[index] == kCold) return compile(ops, index);
    return nullptr;
  }

 private:
  // Count visits, then remember either a failed translation or a block index.
  static constexpr unsigned kCold = 8;
  static constexpr unsigned kFirstBlock = kCold + 1;
  const Block* compile(const Ops& ops, unsigned index);
  std::array<std::uint8_t, DirectWindow::kPageSize / 2> entries_{};
  std::vector<Block> blocks_;
  unsigned& budget_;
};

}  // namespace fluffy::dbt
