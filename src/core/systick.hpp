// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "core/bus.hpp"

namespace fluffy {

// The system timer. It is never ticked: its value is worked out when needed, and it
// reports the cycle in which it will next reach zero.
//
// Only the processor clock is supported, so CLKSOURCE always reads as one.
class SysTick {
 public:
  void reset(Cycle now) {
    *this = SysTick{};
    base_ = now;
  }

  // The next cycle in which the count reaches zero.
  [[nodiscard]] Cycle next_zero() const {
    if (!enabled_) return kNever;
    if (start_ != 0) return base_ + start_;
    return reload_ == 0 ? kNever : base_ + 1 + reload_;
  }

  // The next cycle in which the exception should become pending.
  [[nodiscard]] Cycle next_interrupt() const { return interrupt_ ? next_zero() : kNever; }

  // Processes every zero up to and including cycle `now`. Returns true if the
  // exception should become pending.
  bool update(Cycle now) {
    const Cycle first = next_zero();
    if (first == kNever || first > now) return false;
    const Cycle period = static_cast<Cycle>(reload_) + 1;
    const Cycle steps = (now - first) / period;
    base_ = first + steps * period;
    start_ = 0;
    reached_zero_ = true;
    return interrupt_;
  }

  // Side-effect-free inspection at cycle `now` (does not clear COUNTFLAG).
  [[nodiscard]] std::uint32_t peek_control(Cycle now) const {
    const Cycle first = next_zero();
    const bool zero = reached_zero_ || (first != kNever && first <= now);
    return (enabled_ ? 1U : 0U) | (interrupt_ ? 2U : 0U) | 4U | (zero ? 1U << 16 : 0U);
  }
  [[nodiscard]] std::uint32_t peek_current(Cycle now) const {
    if (!enabled_ || now <= base_) return start_;
    const Cycle first = next_zero();
    if (first == kNever || now < first) return current(now);
    const Cycle period = static_cast<Cycle>(reload_) + 1;
    const Cycle offset = (now - first) % period;
    return offset == 0 ? 0 : static_cast<std::uint32_t>(period - offset);
  }
  // Each of these needs update(now) to have been called first.
  [[nodiscard]] std::uint32_t read_control() {
    const std::uint32_t value =
        (enabled_ ? 1U : 0U) | (interrupt_ ? 2U : 0U) | 4U | (reached_zero_ ? 1U << 16 : 0U);
    reached_zero_ = false;
    return value;
  }
  void write_control(Cycle now, std::uint32_t value) {
    rebase(now);
    enabled_ = (value & 1) != 0;
    interrupt_ = (value & 2) != 0;
  }
  [[nodiscard]] std::uint32_t reload() const { return reload_; }
  void write_reload(Cycle now, std::uint32_t value) {
    rebase(now);
    reload_ = value & 0xFF'FFFF;
  }
  [[nodiscard]] std::uint32_t current(Cycle now) const {
    if (!enabled_ || now == base_) return start_;
    if (start_ != 0) return start_ - static_cast<std::uint32_t>(now - base_);
    return reload_ == 0 ? 0 : reload_ - static_cast<std::uint32_t>(now - base_ - 1);
  }
  // Any write clears the count. It reloads on the next cycle.
  void clear_current(Cycle now) {
    base_ = now;
    start_ = 0;
    reached_zero_ = false;
  }

 private:
  void rebase(Cycle now) {
    start_ = current(now);
    base_ = now;
  }

  bool enabled_ = false;
  bool interrupt_ = false;
  bool reached_zero_ = false;
  std::uint32_t reload_ = 0;
  std::uint32_t start_ = 0;  // The count in cycle `base_`.
  Cycle base_ = 0;
};

}  // namespace fluffy
