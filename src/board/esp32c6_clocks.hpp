// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "system/event_queue.hpp"
#include "system/peripheral.hpp"

namespace fluffy {
class System;
}

namespace fluffy::esp32c6 {

// Time on a chip whose CPU clock can change, while the system counts CPU cycles. It is in periods
// of the 480 MHz PLL, which every other clock's period is a whole number of.
class Clock {
 public:
  static constexpr std::uint64_t kMhz = 480;
  static constexpr std::uint64_t kAtReset = kMhz / 80;  // For each CPU cycle.

  explicit Clock(System& system) : system_(system) {}

  [[nodiscard]] std::uint64_t now() const;
  // Changes how long a CPU cycle takes, from now on.
  void set_cpu_period(std::uint64_t period);
  [[nodiscard]] std::uint64_t cpu_period() const { return period_; }
  // Called when it has changed, for masters on another clock. May be null.
  std::function<void()> on_cpu_period;
  // Has the event come in the first CPU cycle at or after `time`, whatever becomes of the CPU's
  // clock until then. As with System::schedule, that is never before the next cycle.
  void schedule(Event& event, std::uint64_t time);

  // The clocks of the devices, which follow the PCR registers. UART0's period is a fraction, and
  // 0 when it is stopped.
  struct Period {
    std::uint64_t numerator = kMhz / 40;
    std::uint64_t denominator = 1;
    bool operator==(const Period&) const = default;
  };
  Period uart0{};
  // The LP domain's fast clock, which the LP core has, and the LP UART's. They start on half the
  // crystal's.
  Period lp_fast{.numerator = kMhz / 20};
  Period lp_uart{.numerator = kMhz / 20};
  // How long a cycle of one of the CPUs is, by its port.
  [[nodiscard]] Period cycle_of(std::uint32_t master) const {
    return master == 0 ? Period{.numerator = period_} : lp_fast;
  }
  bool timer_runs = true;

 private:
  struct Deadline {
    Event* event;
    std::uint64_t time;
  };
  void place(const Deadline& deadline);

  System& system_;
  std::uint64_t period_ = kAtReset;
  std::uint64_t base_ = 0;  // The time in cycle `since_`.
  Cycle since_ = 0;
  std::vector<Deadline> deadlines_;  // Some may have passed.
};

// The clock and reset registers, PCR at 0x60096000, as a revision v0.1 chip behaves:
// hw/esp32c6/clock.c measures it.
//
// Modelled: the CPU's clock, UART0's and the system timer's, and the bus clocks and resets of
// those two and the interrupt matrix. The internal 17.5 MHz oscillator counts as 20 MHz, and the
// speed of the buses makes no difference. The registers of the other devices hold what is written.
class Pcr final : public Peripheral {
 public:
  // What the registers for one device do to it.
  struct Module {
    Peripheral* device = nullptr;
    std::function<void()> reset = {};
    std::function<void()> clock_changed = {};
  };

  explicit Pcr(Clock& clock, std::uint32_t wait_states = 0);

  Module uart0;
  Module timer;
  Module matrix;

 private:
  void on_reset() override;
  void add_module(const std::string& name, std::uint32_t offset, Module& module);
  void update_cpu();
  void update_devices();

  Clock& clock_;
  Register* uart_clock_ = nullptr;
  Register* timer_clock_ = nullptr;
  Register* source_ = nullptr;
  Register* cpu_ = nullptr;
  Register* bus_ = nullptr;
};

}  // namespace fluffy::esp32c6
