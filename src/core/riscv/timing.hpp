// SPDX-License-Identifier: Apache-2.0
// How long a hart's instructions take beyond what the bus does.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "core/bus.hpp"
#include "core/riscv/decode.hpp"

namespace fluffy::riscv {

// A hart without a pipeline takes a cycle for each access that it makes, fetches included, and
// nothing else costs time. One with a pipeline has fetched ahead, so an instruction takes one
// cycle, and these are the cycles on top.
struct Timing {
  bool pipeline = false;
  std::uint8_t redirect = 0;         // A mispredicted branch or an indirect jump.
  std::uint8_t new_target = 0;       // A jump whose target is not remembered.
  std::uint8_t jump_after_jump = 0;  // One straight after another, both remembered.
  std::uint8_t split_target = 0;     // Landing on a 32-bit instruction that crosses a word.
  std::uint8_t load_to_data = 0;     // Using a load's result in the next instruction,
  std::uint8_t load_to_address = 0;  // or as an address, which the one after that also can.
  std::uint8_t late_to_address = 0;  // Using the result of a multiplication or CSR as an address.
  std::uint8_t multiply_high = 0;
  std::uint8_t divide = 0;
  std::uint8_t fence = 0;
  std::uint8_t trap = 0;  // An interrupt too.
  std::uint8_t trap_return = 0;
  std::uint8_t load_reserved = 0;
  std::uint8_t store_conditional = 0;  // One that fails takes a cycle more.
  std::uint8_t atomic = 0;
  std::uint8_t slow_csr = 0;  // The CSRs that change how what follows runs.
};

// The ESP32-C6's high-performance CPU, as hw/esp32c6/timing.py measures revision v0.1.
inline constexpr Timing kEsp32C6Timing{
    .pipeline = true,
    .redirect = 2,
    .new_target = 1,
    .jump_after_jump = 1,
    .split_target = 1,
    .load_to_data = 1,
    .load_to_address = 2,
    .late_to_address = 1,
    .multiply_high = 1,
    .divide = 9,
    .fence = 4,
    .trap = 4,
    .trap_return = 5,
    .load_reserved = 2,
    .store_conditional = 2,
    .atomic = 5,
    .slow_csr = 3,
};

// mstatus and mideleg, user mode's ustatus and uepc, and those of the PMP, PMA and triggers, as
// measured on the ESP32-C6.
[[nodiscard]] constexpr bool is_slow_csr(unsigned number) {
  return number == 0x300 || number == 0x303 || number == 0x000 || number == 0x041 ||
         (number >= 0x3A0 && number < 0x3C0) || (number >= 0x7A1 && number <= 0x7A5) ||
         (number >= 0xBC0 && number < 0xBE0);
}

// What an instruction always adds to its one cycle.
[[nodiscard]] constexpr std::uint8_t extra_cycles(const Timing& timing, const Op& op) {
  switch (op.kind) {
    case OpKind::Mulh:
    case OpKind::Mulhsu:
    case OpKind::Mulhu:
      return timing.multiply_high;
    case OpKind::Div:
    case OpKind::Divu:
    case OpKind::Rem:
    case OpKind::Remu:
      return timing.divide;
    case OpKind::Fence:
      return timing.fence;
    case OpKind::ReadCsr:
      return is_slow_csr(op.imm) ? timing.slow_csr : 0;
    default:
      return 0;
  }
}

// What earlier instructions leave behind that delays later ones.
//
// Branches back are predicted taken, and others not. The targets of the last four jumps and
// branches taken as predicted are remembered, and the oldest is replaced.
class Pipeline {
 public:
  // A result that will come late: how much later than now it can be used.
  struct Pending {
    std::uint8_t reg = 0;
    std::uint8_t data = 0;
    std::uint8_t address = 0;
    bool operator==(const Pending&) const = default;
  };
  // Those still to come at `now`, the older first. produce() with one as it is, ending now, has
  // the same effect as what made it.
  [[nodiscard]] std::array<Pending, 2> pending(Cycle now) const {
    std::array<Pending, 2> result;
    for (unsigned i = 0; i < 2; ++i) {
      const Late& late = late_[newest_ ^ 1U ^ i];
      if (late.address <= now) continue;
      result[i] = {late.reg, static_cast<std::uint8_t>(late.data > now ? late.data - now : 0),
                   static_cast<std::uint8_t>(late.address - now)};
    }
    return result;
  }
  [[nodiscard]] Cycle late_until() const { return late_until_; }
  // The addresses of the jumps whose targets are remembered.
  [[nodiscard]] const std::array<Addr, 4>& remembered() const { return targets_; }
  // How many have been replaced: the next is the oldest of them.
  [[nodiscard]] unsigned replaced() const { return oldest_; }
  void remember(const std::array<Addr, 4>& jumps, unsigned replaced) {
    targets_ = jumps;
    oldest_ = replaced;
  }

  struct Stall {
    unsigned hazard = 0;  // For a register.
    unsigned split = 0;
    [[nodiscard]] unsigned cycles() const { return hazard + split; }
  };
  // What the next instruction follows.
  enum Came : std::uint8_t { kStraight = 0, kLanded = 1, kRemembered = 2 };

  // How long `op`, at `pc`, waits if it could begin at `now`.
  [[nodiscard]] Stall stall(const Timing& timing, const Op& op, Addr pc, Cycle now) const {
    Stall result;
    if (came_ != kStraight) [[unlikely]] {
      if ((pc & 2) != 0 && op.length == 4) result.split = timing.split_target;
    }
    if (now < late_until_) [[unlikely]] {
      Cycle ready = now + result.split;
      const Cycle begins = ready;
      for (const Late& late : late_) {
        if (late.reg == 0) continue;
        if (late.reg == op.data1 || late.reg == op.data2) ready = std::max(ready, late.data);
        if (late.reg == op.address) ready = std::max(ready, late.address);
      }
      result.hazard = static_cast<unsigned>(ready - begins);
    }
    return result;
  }

  // `reg` is written by an instruction that ends at `end`, and can be used this much later.
  void produce(unsigned reg, Cycle end, unsigned data, unsigned address) {
    if (address == 0) return;
    late_[newest_ ^= 1U] = {static_cast<std::uint8_t>(reg), end + data, end + address};
    late_until_ = std::max(late_until_, end + address);
  }

  // The extra cycles of a jump or branch at `pc`, or 0 for one that goes straight on. Call
  // followed() with `came` afterwards, as for every instruction.
  unsigned flow(const Timing& timing, const Op& op, Addr pc, Addr next, std::uint8_t& came) {
    const bool taken = next != pc + op.length;
    bool predicted = op.kind == OpKind::Jal;
    if (!predicted && op.kind != OpKind::Jalr) {
      const bool back = static_cast<std::int32_t>(op.imm) < 0;
      if (!back && !taken) return 0;
      predicted = back && taken;
    }
    came = kLanded;
    if (!predicted) {
      if (op.kind != OpKind::Jalr) ++mispredictions;
      ++idle;
      return timing.redirect;
    }
    for (const Addr target : targets_) {
      if (target != pc) continue;
      came = kLanded | kRemembered;
      return (came_ & kRemembered) != 0 ? timing.jump_after_jump : 0;
    }
    targets_[oldest_++ % targets_.size()] = pc;
    return timing.new_target;
  }
  void followed(std::uint8_t came) { came_ = came; }
  // Whether the next instruction follows a jump whose target was remembered.
  [[nodiscard]] bool after_remembered() const { return (came_ & kRemembered) != 0; }

  // Counted for mpccr.
  std::uint32_t mispredictions = 0;
  std::uint32_t idle = 0;

 private:
  struct Late {
    std::uint8_t reg = 0;
    Cycle data = 0;
    Cycle address = 0;
  };
  std::array<Late, 2> late_{};
  unsigned newest_ = 0;
  Cycle late_until_ = 0;
  std::uint8_t came_ = kStraight;
  std::array<Addr, 4> targets_{1, 1, 1, 1};  // The jumps' own addresses. 1 for none.
  unsigned oldest_ = 0;
};

}  // namespace fluffy::riscv
