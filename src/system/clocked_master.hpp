// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include "core/bus.hpp"
#include "system/system.hpp"

namespace fluffy {

// Runs a master whose clock is not the system's. The master counts cycles of its own, and never
// knows the system's. Each of its cycles begins in the first cycle of the system's at or after
// the time for it.
//
// The time an access takes, with its wait states, is a number of the master's own cycles. The
// device is busy for as many of the system's as its own wait states, so two masters that compete
// for one are only timed roughly. So is a master with a faster clock than the system's, which still
// has at most one access in each of the system's cycles.
//
// The master may not use the system's DirectMemory, whose times are the system's.
class ClockedMaster final : public Master {
 public:
  // The periods are how long a cycle takes, both in one unit of any size. They must not be 0.
  ClockedMaster(Master& master, std::uint64_t system_period, std::uint64_t period);

  // The port that the system gave this master, for set_periods().
  void attach(System& system, PortId port);

  // Changes either clock from the system's current cycle on. The master's cycle under way ends
  // when it would have.
  void set_periods(std::uint64_t system_period, std::uint64_t period);

  // Stops the master's clock, and starts it again. What it has asked the bus for still arrives.
  void pause();
  void resume();

  // The master's cycle under way in one of the system's.
  [[nodiscard]] Cycle own_cycle(Cycle system) const;
  // The cycle of the system's in which one of the master's begins.
  [[nodiscard]] Cycle system_cycle(Cycle own) const;

  void reset(Cycle at) override;
  Action advance(Cycle now, Cycle horizon) override;
  void complete(const BusResult& result) override;
  void map_changed() override { master_.map_changed(); }

 private:
  // Cycles are counted from one that began, or will, at a known time.
  struct Clock {
    Cycle cycle = 0;
    std::uint64_t time = 0;
    std::uint64_t period = 1;
    std::uint64_t past = 1;  // The period before that cycle. Right for the last change only.

    [[nodiscard]] std::uint64_t start(Cycle of) const;         // kNever if that is too far off.
    [[nodiscard]] Cycle first_from(std::uint64_t time) const;  // The first to begin then or later.
  };

  // The first of the master's cycles to begin in the system's cycle or later.
  [[nodiscard]] Cycle first_own(Cycle system) const;

  Master& master_;
  System* bus_ = nullptr;
  PortId port_{};
  Clock system_;
  Clock own_;
  Cycle next_ = 0;  // The master's cycle in which it goes on, or made its request.
  bool asleep_ = false;
  std::optional<Cycle> paused_;  // While its clock is stopped, the first cycle to come.
};

}  // namespace fluffy
