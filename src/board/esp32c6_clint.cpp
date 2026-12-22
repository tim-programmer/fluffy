// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_clint.hpp"

#include <algorithm>
#include <string>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

constexpr std::uint32_t kCount = 1U << 0;
constexpr std::uint32_t kEnable = 1U << 1;
constexpr std::uint32_t kPending = 1U << 2;
constexpr std::uint32_t kOverflow = 1U << 3;
// The longest wait for an event. The counter may need longer, and the event then comes again.
constexpr std::uint64_t kLongest = std::uint64_t{1} << 62;

// Cycles until the hart sees a line change, as hw/esp32c6/timing.py measures.
constexpr Cycle kDelay = 7;

}  // namespace

Clint::Clint(riscv::Hart& hart, std::uint32_t wait_states)
    : Peripheral(wait_states), delay_(hart, kDelay), event_([this] { update(); }) {
  const auto changed = [this](std::uint32_t, std::uint32_t) { update(); };
  for (unsigned n = 0; n < modes_.size(); ++n) {
    Mode& mode = modes_[n];
    const bool machine = n == 0;
    const std::string prefix = machine ? "M" : "U";
    const std::uint32_t offset = 0x400 * n;
    mode.software_line = machine ? 3 : 0;
    mode.timer_line = machine ? 7 : 4;

    mode.software =
        &add_register({.name = prefix + "SIP", .offset = offset, .fields = {{.width = 1}}});
    mode.software->on_write(changed);

    // Bits 4 and 5 hold what is written, and do nothing that shows.
    std::vector<Field> fields = {{1, 1}, {3, 3}};
    if (machine) fields.push_back({0, 1});
    mode.control = &add_register(
        {.name = prefix + "TIMECTL", .offset = offset + 0x04, .fields = std::move(fields)});
    mode.control->on_read([this, &mode](std::uint32_t stored) {
      return stored | (running_ ? kCount : 0) | (timer_pending(mode) ? kPending : 0);
    });
    mode.control->on_write([this, &mode, machine](std::uint32_t, std::uint32_t previous) {
      // Writing 1 to the overflow flag leaves it as it was.
      mode.control->set(mode.control->value() & (previous | ~kOverflow));
      if (machine) {
        set_time(time());
        running_ = (mode.control->value() & kCount) != 0;
      }
      update();
    });

    for (unsigned high = 0; high < 2; ++high) {
      const unsigned shift = 32 * high;
      const std::string suffix = high != 0 ? "H" : "";
      const FieldAccess access = machine ? FieldAccess::ReadWrite : FieldAccess::ReadOnly;
      Register& time_register = add_register({.name = prefix + "TIME" + suffix,
                                              .offset = offset + 0x08 + 4 * high,
                                              .fields = {{.width = 32, .access = access}}});
      time_register.on_read(
          [this, shift](std::uint32_t) { return static_cast<std::uint32_t>(time() >> shift); });
      if (machine) {
        // Whole words only: a narrower write would clear the bytes beside it.
        time_register.on_write([this, shift, &time_register](std::uint32_t, std::uint32_t) {
          const std::uint64_t kept = time() & ~(std::uint64_t{0xFFFF'FFFF} << shift);
          set_time(kept | std::uint64_t{time_register.value()} << shift);
          update();
        });
      }
      Register& compare = add_register({.name = prefix + "TIMECMP" + suffix,
                                        .offset = offset + 0x10 + 4 * high,
                                        .reset = 0xFFFF'FFFF});
      compare.on_write(changed);
      (high != 0 ? mode.compare_high : mode.compare_low) = &compare;
    }
  }
}

void Clint::on_reset() {
  running_ = false;
  set_time(0);
  update();
  delay_.reset(system());
}

std::uint64_t Clint::time() const { return running_ ? base_ + (system().now() - since_) : base_; }

void Clint::set_time(std::uint64_t value) {
  base_ = value;
  since_ = system().now();
}

bool Clint::timer_pending(const Mode& mode) const {
  const std::uint64_t compare =
      std::uint64_t{mode.compare_high->value()} << 32 | mode.compare_low->value();
  return running_ && (mode.control->value() & kEnable) != 0 && time() > compare;
}

void Clint::update() {
  const std::uint64_t at = time();
  if (at < base_) {
    for (Mode& mode : modes_) mode.control->set(mode.control->value() | kOverflow);
  }
  set_time(at);

  // The event comes no later than the overflow.
  std::uint64_t wait = std::min(kLongest, ~at);
  if (wait < kLongest) ++wait;
  for (const Mode& mode : modes_) {
    delay_.set(system(), mode.software_line, mode.software->value() != 0);
    delay_.set(system(), mode.timer_line, timer_pending(mode));
    const std::uint64_t compare =
        std::uint64_t{mode.compare_high->value()} << 32 | mode.compare_low->value();
    if (at <= compare && compare - at < wait) wait = compare - at + 1;
  }
  if (running_) {
    system().schedule(event_, wait);
  } else if (event_.pending()) {
    system().cancel(event_);
  }
}

}  // namespace fluffy::esp32c6
