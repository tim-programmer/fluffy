// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>

#include "board/esp32c6_clocks.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy::esp32c6 {

// The ESP32-C6's system timer, at 0x6000A000: two 52-bit counters and three alarms, as a
// revision v0.1 chip behaves. hw/esp32c6/systimer.c measures it.
//
// The counters run at 16 MHz, whatever the CPU's clock.
//
// An alarm acts on the ticks of the counter it watches, so it does nothing while that is
// stopped. It fires at the first tick where it is on and the count is at or past its target. It
// fires again only after being turned off, or after the count has been below the target. In
// period mode the target is the count when the mode was turned on, plus the period, and each
// time the alarm fires adds the period to it. Periods and targets take effect through
// COMP_LOAD.
class SystemTimer final : public Peripheral {
 public:
  explicit SystemTimer(Clock& clock, std::uint32_t wait_states = 0);

  // Its clock has started or stopped.
  void clock_changed() { configure(); }

  // One for each alarm, high while it has fired, is not cleared and is enabled.
  std::array<Signal, 3> interrupts;

 private:
  static constexpr std::uint64_t kTick = Clock::kMhz / 16;

  struct Unit {
    Register* load_high = nullptr;
    Register* load_low = nullptr;
    std::uint64_t base = 0;  // The count at `since`, a number of ticks from cycle 0.
    std::uint64_t since = 0;
    bool running = false;
    std::uint64_t latched = 0;  // What VALUE_HI and VALUE_LO show.
  };
  struct Alarm {
    explicit Alarm(std::function<void()> callback) : event(std::move(callback)) {}
    Register* target_high = nullptr;
    Register* target_low = nullptr;
    Register* config = nullptr;
    std::uint64_t target = 0;  // As loaded, for target mode.
    std::uint32_t period = 0;  // As loaded.
    std::uint64_t next = 0;    // The target in period mode.
    bool periodic = false;     // The mode at the last tick.
    bool past = false;         // The count had reached the target at the last tick.
    Event event;
  };

  void on_reset() override;
  void configure();
  [[nodiscard]] std::uint64_t ticks_now() const { return clock_.now() / kTick; }
  [[nodiscard]] std::uint64_t count(const Unit& unit) const;
  void load(Unit& unit, std::uint64_t value);
  [[nodiscard]] Unit& watched(const Alarm& alarm);
  [[nodiscard]] bool on(unsigned index) const;
  [[nodiscard]] std::uint64_t real_target(unsigned index) const;
  // Has the alarm look at the counter in `ticks` ticks, or not at all if it is stopped.
  void look_after(Alarm& alarm, std::uint64_t ticks);
  void tick(unsigned index);
  void update_interrupts();

  Clock& clock_;
  Register* conf_ = nullptr;
  Register* enable_ = nullptr;
  Register* raw_ = nullptr;
  std::array<Unit, 2> units_;
  std::array<Alarm, 3> alarms_;
};

}  // namespace fluffy::esp32c6
