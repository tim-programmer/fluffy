// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "core/bus.hpp"

namespace fluffy {

namespace exception {
inline constexpr unsigned kReset = 1;
inline constexpr unsigned kNmi = 2;
inline constexpr unsigned kHardFault = 3;
inline constexpr unsigned kMemManage = 4;  // Armv7-M and later, as are the next three.
inline constexpr unsigned kBusFault = 5;
inline constexpr unsigned kUsageFault = 6;
inline constexpr unsigned kDebugMonitor = 12;
inline constexpr unsigned kSvCall = 11;
inline constexpr unsigned kPendSv = 14;
inline constexpr unsigned kSysTick = 15;
inline constexpr unsigned kFirstIrq = 16;
}  // namespace exception

// Exception state: pending, active, enabled and priority. Exceptions are identified by
// number, with interrupt n at 16 + n. The core cannot act on one the moment it becomes
// pending, so each also has the cycle from which it is ready.
//
// Priorities are kept as written, with unimplemented bits cleared. Whether one exception can
// preempt another goes by group priority, which leaves out the subpriority bits that
// AIRCR.PRIGROUP chooses. Among those that can, the lowest priority value, then the lowest
// number, goes first.
class Nvic {
 public:
  static constexpr unsigned kMaxExceptions = 512;
  // Lower runs first. Thread code with nothing masked has the lowest urgency.
  static constexpr int kThreadPriority = 256;

  Nvic(unsigned irq_count, unsigned priority_bits)
      : words_((exception::kFirstIrq + irq_count + 63) / 64),
        priority_mask_((0xFF00U >> priority_bits) & 0xFF),
        group_mask_(0xFE) {
    for (unsigned i = 0; i < irq_count; ++i) set_bit(irqs_, exception::kFirstIrq + i);
    reset();
  }

  void reset() {
    pending_ = lines_;
    active_ = {};
    enabled_ = {};
    for (const unsigned number : {exception::kNmi, exception::kHardFault, exception::kSvCall,
                                  exception::kPendSv, exception::kSysTick}) {
      set_bit(enabled_, number);
    }
    ready_.fill(0);
    priority_.fill(0);
    priority_[exception::kNmi] = -2;
    priority_[exception::kHardFault] = -1;
    group_mask_ = 0xFE;  // PRIGROUP 0: bit 0 is subpriority.
  }

  void pend(unsigned number, Cycle ready) {
    if (!test(pending_, number)) ready_[number] = ready;
    set_bit(pending_, number);
  }
  void unpend(unsigned number) { clear_bit(pending_, number); }
  [[nodiscard]] bool pending(unsigned number) const { return test(pending_, number); }
  [[nodiscard]] bool active(unsigned number) const { return test(active_, number); }
  [[nodiscard]] bool enabled(unsigned number) const { return test(enabled_, number); }
  // For MemManage, BusFault, UsageFault and DebugMonitor, which SHCSR enables.
  void set_enabled(unsigned number, bool on) {
    if (on) {
      set_bit(enabled_, number);
    } else {
      clear_bit(enabled_, number);
    }
  }
  [[nodiscard]] unsigned active_count() const {
    unsigned count = 0;
    for (unsigned w = 0; w < words_; ++w) count += static_cast<unsigned>(std::popcount(active_[w]));
    return count;
  }

  // Interrupt inputs are level-sensitive: an interrupt still asserted when its handler
  // returns becomes pending again. Returns true if it became pending now.
  bool set_line(unsigned irq, bool level, Cycle ready) {
    const unsigned number = exception::kFirstIrq + irq;
    if (number >= kMaxExceptions || !test(irqs_, number)) return false;
    const bool rising = level && !test(lines_, number);
    if (level) {
      set_bit(lines_, number);
    } else {
      clear_bit(lines_, number);
    }
    if (rising) pend(number, ready);
    return rising;
  }

  void activate(unsigned number) {
    clear_bit(pending_, number);
    set_bit(active_, number);
  }
  void deactivate(unsigned number) {
    clear_bit(active_, number);
    if (test(lines_, number)) pend(number, 0);
  }

  // The group priority of the most urgent active exception.
  [[nodiscard]] int active_priority() const {
    int lowest = kThreadPriority;
    for (unsigned w = 0; w < words_; ++w) {
      for (std::uint64_t set = active_[w]; set != 0; set &= set - 1) {
        lowest = std::min(lowest, group(priority_[w * 64 + index(set)]));
      }
    }
    return lowest;
  }

  // The most urgent enabled pending exception that can preempt `priority`, or zero.
  [[nodiscard]] unsigned next(int priority) const { return next(priority, kNever); }
  // The same, counting only those ready by the given cycle.
  [[nodiscard]] unsigned next(int priority, Cycle by) const {
    unsigned best = 0;
    int best_priority = kThreadPriority + 1;
    for (unsigned w = 0; w < words_; ++w) {
      for (std::uint64_t set = pending_[w] & enabled_[w]; set != 0; set &= set - 1) {
        const unsigned number = w * 64 + index(set);
        const int p = priority_[number];
        if (group(p) < priority && p < best_priority && ready_[number] <= by) {
          best_priority = p;
          best = number;
        }
      }
    }
    return best;
  }

  // When the first exception that can preempt `priority` will be ready.
  [[nodiscard]] Cycle next_ready(int priority) const {
    Cycle first = kNever;
    for (unsigned w = 0; w < words_; ++w) {
      for (std::uint64_t set = pending_[w] & enabled_[w]; set != 0; set &= set - 1) {
        const unsigned number = w * 64 + index(set);
        if (group(priority_[number]) < priority) first = std::min(first, ready_[number]);
      }
    }
    return first;
  }

  // The implemented bits of a priority.
  [[nodiscard]] std::uint32_t priority_mask() const { return priority_mask_; }
  // The priority as written, without unimplemented bits.
  [[nodiscard]] int priority(unsigned number) const { return priority_[number]; }
  // The part of a priority that decides preemption.
  [[nodiscard]] int group(int priority) const {
    return priority < 0 ? priority : priority & static_cast<int>(group_mask_);
  }
  // Reset, NMI and HardFault cannot be changed.
  void set_priority(unsigned number, std::uint32_t value, Cycle ready) {
    if (number <= exception::kHardFault || number >= kMaxExceptions) return;
    if (number >= exception::kFirstIrq && !test(irqs_, number)) return;
    const int p = static_cast<int>(value & priority_mask_);
    if (p != priority_[number] && test(pending_, number)) {
      ready_[number] = std::max(ready_[number], ready);
    }
    priority_[number] = p;
  }
  // AIRCR.PRIGROUP: the low `group + 1` bits of each priority are subpriority.
  void set_priority_group(unsigned value) { group_mask_ = (0xFF00U >> (7 - value)) & 0xFF; }
  [[nodiscard]] unsigned priority_group() const {
    return 7 - static_cast<unsigned>(std::popcount(group_mask_));
  }

  // Register views of 32 interrupts each: word n holds interrupts 32n to 32n + 31.
  [[nodiscard]] std::uint32_t irqs_enabled(unsigned n = 0) const { return view(enabled_, n); }
  [[nodiscard]] std::uint32_t irqs_pending(unsigned n = 0) const { return view(pending_, n); }
  [[nodiscard]] std::uint32_t irqs_active(unsigned n = 0) const { return view(active_, n); }
  void enable_irqs(std::uint32_t mask, Cycle ready, unsigned n = 0) {
    for_each(mask, n, [&](unsigned number) {
      if (!test(enabled_, number) && test(pending_, number)) {
        ready_[number] = std::max(ready_[number], ready);
      }
      set_bit(enabled_, number);
    });
  }
  void disable_irqs(std::uint32_t mask, unsigned n = 0) {
    for_each(mask, n, [&](unsigned number) { clear_bit(enabled_, number); });
  }
  void pend_irqs(std::uint32_t mask, Cycle ready, unsigned n = 0) {
    for_each(mask, n, [&](unsigned number) { pend(number, ready); });
  }
  void unpend_irqs(std::uint32_t mask, unsigned n = 0) {
    // An interrupt still asserted, and not being handled, stays pending.
    for_each(mask, n, [&](unsigned number) {
      if (!test(lines_, number) || test(active_, number)) clear_bit(pending_, number);
    });
  }
  // Whether any interrupt, as opposed to a system exception, is pending.
  [[nodiscard]] bool any_irq_pending() const {
    for (unsigned w = 0; w < words_; ++w) {
      if ((pending_[w] & irqs_[w]) != 0) return true;
    }
    return false;
  }

 private:
  using Set = std::array<std::uint64_t, kMaxExceptions / 64>;

  static unsigned index(std::uint64_t set) { return static_cast<unsigned>(std::countr_zero(set)); }
  static bool test(const Set& set, unsigned number) {
    return (set[number / 64] >> (number % 64) & 1) != 0;
  }
  static void set_bit(Set& set, unsigned number) {
    set[number / 64] |= std::uint64_t{1} << (number % 64);
  }
  static void clear_bit(Set& set, unsigned number) {
    set[number / 64] &= ~(std::uint64_t{1} << (number % 64));
  }
  [[nodiscard]] std::uint32_t view(const Set& set, unsigned n) const {
    std::uint32_t out = 0;
    for (unsigned i = 0; i < 32; ++i) {
      const unsigned number = exception::kFirstIrq + n * 32 + i;
      if (number < kMaxExceptions && test(irqs_, number) && test(set, number)) out |= 1U << i;
    }
    return out;
  }
  template <typename F>
  void for_each(std::uint32_t mask, unsigned n, F f) {
    for (; mask != 0; mask &= mask - 1) {
      const unsigned number =
          exception::kFirstIrq + n * 32 + static_cast<unsigned>(std::countr_zero(mask));
      if (number < kMaxExceptions && test(irqs_, number)) f(number);
    }
  }

  unsigned words_;
  std::uint32_t priority_mask_;
  std::uint32_t group_mask_;
  Set irqs_{};
  Set pending_{};
  Set active_{};
  Set enabled_{};
  Set lines_{};
  std::array<int, kMaxExceptions> priority_{};
  std::array<Cycle, kMaxExceptions> ready_{};
};

}  // namespace fluffy
