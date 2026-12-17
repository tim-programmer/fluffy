// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace fluffy {

namespace exception {
inline constexpr unsigned kReset = 1;
inline constexpr unsigned kNmi = 2;
inline constexpr unsigned kHardFault = 3;
inline constexpr unsigned kSvCall = 11;
inline constexpr unsigned kPendSv = 14;
inline constexpr unsigned kSysTick = 15;
inline constexpr unsigned kFirstIrq = 16;
}  // namespace exception

// Exception state for Armv6-M: pending, active, enabled and priority. Exceptions are
// identified by number, with interrupt n at 16 + n.
class Nvic {
 public:
  // Lower runs first. Thread code with nothing masked has the lowest urgency.
  static constexpr int kThreadPriority = 256;

  explicit Nvic(unsigned irq_count)
      : irqs_(((std::uint64_t{1} << irq_count) - 1) << exception::kFirstIrq) {
    reset();
  }

  void reset() {
    pending_ = lines_;
    active_ = 0;
    enabled_ = bit(exception::kNmi) | bit(exception::kHardFault) | bit(exception::kSvCall) |
               bit(exception::kPendSv) | bit(exception::kSysTick);
    priority_.fill(0);
    priority_[exception::kNmi] = -2;
    priority_[exception::kHardFault] = -1;
  }

  void pend(unsigned number) { pending_ |= bit(number); }
  void unpend(unsigned number) { pending_ &= ~bit(number); }
  [[nodiscard]] bool pending(unsigned number) const { return (pending_ & bit(number)) != 0; }
  [[nodiscard]] bool active(unsigned number) const { return (active_ & bit(number)) != 0; }

  // Interrupt inputs are level-sensitive: an interrupt still asserted when its handler
  // returns becomes pending again. Returns true if it became pending now.
  bool set_line(unsigned irq, bool level) {
    const std::uint64_t mask = bit(exception::kFirstIrq + irq) & irqs_;
    const bool rising = level && (lines_ & mask) == 0 && mask != 0;
    lines_ = level ? lines_ | mask : lines_ & ~mask;
    if (rising) pending_ |= mask;
    return rising;
  }

  void activate(unsigned number) {
    pending_ &= ~bit(number);
    active_ |= bit(number);
  }
  void deactivate(unsigned number) {
    active_ &= ~bit(number);
    pending_ |= lines_ & bit(number);
  }

  // The priority of the most urgent active exception.
  [[nodiscard]] int active_priority() const {
    int lowest = kThreadPriority;
    for (std::uint64_t set = active_; set != 0; set &= set - 1) {
      lowest = std::min(lowest, priority_[static_cast<std::size_t>(std::countr_zero(set))]);
    }
    return lowest;
  }

  // The most urgent enabled pending exception that beats `priority`, or zero.
  [[nodiscard]] unsigned next(int priority) const {
    unsigned best = 0;
    for (std::uint64_t set = pending_ & enabled_; set != 0; set &= set - 1) {
      const auto number = static_cast<unsigned>(std::countr_zero(set));
      if (priority_[number] < priority) {
        priority = priority_[number];
        best = number;
      }
    }
    return best;
  }

  [[nodiscard]] int priority(unsigned number) const { return priority_[number]; }
  // Two bits are implemented. NMI and HardFault cannot be changed.
  void set_priority(unsigned number, std::uint32_t value) {
    if (number < exception::kFirstIrq || (irqs_ & bit(number)) != 0) {
      priority_[number] = static_cast<int>(value & 0xC0);
    }
  }

  // Register views, with interrupt 0 in bit 0.
  [[nodiscard]] std::uint32_t irqs_enabled() const { return irq_view(enabled_); }
  [[nodiscard]] std::uint32_t irqs_pending() const { return irq_view(pending_); }
  void enable_irqs(std::uint32_t mask) { enabled_ |= irq_mask(mask); }
  void disable_irqs(std::uint32_t mask) { enabled_ &= ~irq_mask(mask); }
  void pend_irqs(std::uint32_t mask) { pending_ |= irq_mask(mask); }
  void unpend_irqs(std::uint32_t mask) {
    // An interrupt still asserted, and not being handled, stays pending.
    pending_ &= ~(irq_mask(mask) & ~(lines_ & ~active_));
  }

 private:
  static constexpr std::uint64_t bit(unsigned number) { return std::uint64_t{1} << number; }
  [[nodiscard]] std::uint32_t irq_view(std::uint64_t set) const {
    return static_cast<std::uint32_t>((set & irqs_) >> exception::kFirstIrq);
  }
  [[nodiscard]] std::uint64_t irq_mask(std::uint32_t mask) const {
    return (std::uint64_t{mask} << exception::kFirstIrq) & irqs_;
  }

  std::uint64_t irqs_;
  std::uint64_t pending_ = 0;
  std::uint64_t active_ = 0;
  std::uint64_t enabled_ = 0;
  std::uint64_t lines_ = 0;
  std::array<int, 48> priority_{};
};

}  // namespace fluffy
