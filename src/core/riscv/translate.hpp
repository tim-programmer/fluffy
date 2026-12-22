// SPDX-License-Identifier: Apache-2.0
// Translates RV32 instructions to host code, with the emitter that the Arm cores use. See
// "RV32 translation" in docs/AS-BUILT.md.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/dbt.hpp"
#include "core/riscv/decode.hpp"
#include "core/riscv/timing.hpp"

namespace fluffy::riscv {

// A block, with what the hart needs to go on after it. Its cycles are those of an entry with no
// result of an earlier instruction still to come, and without what its last jump or branch adds.
struct Translated : dbt::Block {
  std::vector<Op> ops;
  std::array<Pipeline::Pending, 2> pending{};  // At its end, before its last jump or branch acts.
  bool ends_in_flow = false;                   // In a jump or a branch.
};

// The blocks of one page of code.
class NativePage {
 public:
  struct Code {
    const std::uint8_t* data = nullptr;
    std::uint32_t bytes = 0;
    Addr base = 0;
    std::uint32_t extensions = 0;
    Cycle cost = 1;  // Of a fetch.
    Timing timing;
  };
  NativePage(const Code& code, const dbt::Origin& origin) : code_(code), origin_(origin) {}
  NativePage(const NativePage&) = delete;
  NativePage& operator=(const NativePage&) = delete;
  ~NativePage() { clear(); }

  // The block at a halfword of the page, which is made on the eighth call for it, or null.
  [[gnu::always_inline]] const Translated* lookup(unsigned index) {
    const std::uint16_t state = entries_[index];
    if (state >= kFirstBlock) return blocks_[state - kFirstBlock].get();
    if (state < kCold && ++entries_[index] == kCold) return compile(index);
    return nullptr;
  }
  // Once `to` has followed `from`, one of this page's, leaving that way, lets generated code go
  // from one to the other. Each way out is tried once.
  void link(const Translated& from, bool taken, const Translated& to) {
    if (from.exits[taken] != 0) connect(const_cast<Translated&>(from), taken, to);
  }
  // Bytes of the page have changed. Forgets every block if one had them, and returns whether.
  // Not while one of its blocks runs.
  bool changed(std::uint32_t begin, std::uint32_t end);
  // Forgets every block. A page whose code keeps changing is left to the interpreter.
  void clear();
  // An access of the block is not to memory that blocks may use: no block made from now on has it.
  void split(const Translated& block, unsigned access) {
    const unsigned at = block.accesses[access].at;
    splits_[block.index + at] = true;
    entries_[block.index] = at == 0 ? kCold : kCold - 1;
  }

 private:
  static constexpr std::uint16_t kCold = 8;
  static constexpr std::uint16_t kFirstBlock = kCold + 1;
  static constexpr unsigned kHalves = DirectWindow::kPageSize / 2;
  static constexpr unsigned kClears = 32;

  const Translated* compile(unsigned index);
  void connect(Translated& from, bool taken, const Translated& to);
  // The cycles of the block when `pipeline` is as an earlier one left it, ending at `now`.
  // Leaves what the block does to it.
  [[nodiscard]] Cycle time(const Translated& block, Pipeline& pipeline, Cycle now) const;

  Code code_;
  dbt::Origin origin_;
  std::array<std::uint16_t, kHalves> entries_{};
  std::bitset<kHalves> splits_;
  std::bitset<kHalves> covered_;                     // By a block.
  std::vector<std::unique_ptr<Translated>> blocks_;  // Generated code has their addresses.
  dbt::CodeMemory memory_;
  unsigned clears_ = 0;
};

}  // namespace fluffy::riscv
