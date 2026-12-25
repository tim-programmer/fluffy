// SPDX-License-Identifier: Apache-2.0
#include "system/clocked_master.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace fluffy {

std::uint64_t ClockedMaster::Clock::start(Cycle of) const {
  if (of < cycle) return time - std::min(time, (cycle - of) * past);
  return of - cycle > (kNever - time) / period ? kNever : time + (of - cycle) * period;
}

Cycle ClockedMaster::Clock::first_from(std::uint64_t from) const {
  if (from == kNever) return kNever;
  if (from <= time) return cycle - std::min(cycle, (time - from) / past);
  const std::uint64_t left = from - time;
  return cycle + left / period + (left % period != 0 ? 1 : 0);
}

ClockedMaster::ClockedMaster(Master& master, std::uint64_t system_period, std::uint64_t period)
    : master_(master) {
  if (system_period == 0 || period == 0) throw std::invalid_argument("a clock's period is 0");
  system_.period = system_.past = system_period;
  own_.period = own_.past = period;
}

void ClockedMaster::attach(System& system, PortId port) {
  bus_ = &system;
  port_ = port;
}

void ClockedMaster::set_periods(std::uint64_t system_period, std::uint64_t period) {
  if (system_period == 0 || period == 0) throw std::invalid_argument("a clock's period is 0");
  if (system_period == system_.period && period == own_.period) return;
  const Cycle now = bus_ == nullptr ? 0 : bus_->now();
  const std::uint64_t time = system_.start(now);
  if (period != own_.period) {
    const Cycle next = own_.first_from(time);
    own_ = {.cycle = next, .time = own_.start(next), .period = period, .past = own_.period};
  }
  system_ = {.cycle = now, .time = time, .period = system_period, .past = system_.period};
  if (bus_ != nullptr) bus_->retime(port_, system_cycle(next_));
}

void ClockedMaster::pause() {
  if (!paused_) paused_ = own_.first_from(system_.start(bus_->now()));
}

void ClockedMaster::resume() {
  if (!paused_) return;
  own_ = {.cycle = *std::exchange(paused_, std::nullopt),
          .time = system_.start(bus_->now()),
          .period = own_.period,
          .past = own_.period};
  bus_->retime(port_, system_cycle(next_));
}

Cycle ClockedMaster::own_cycle(Cycle system) const {
  if (paused_) return *paused_;
  const std::uint64_t time = system_.start(system);
  const Cycle next = own_.first_from(time);
  return next != 0 && own_.start(next) > time ? next - 1 : next;
}

Cycle ClockedMaster::system_cycle(Cycle own) const { return system_.first_from(own_.start(own)); }

Cycle ClockedMaster::first_own(Cycle system) const {
  if (system == 0 || system == kNever) return system;
  return own_.first_from(system_.start(system - 1) + 1);
}

void ClockedMaster::reset(Cycle at) {
  resume();
  next_ = first_own(at);
  asleep_ = false;
  master_.reset(next_);
}

Action ClockedMaster::advance(Cycle now, Cycle horizon) {
  if (paused_) return Action::wait(kNever);
  if (asleep_) next_ = std::max(next_, first_own(now));
  asleep_ = false;
  const Cycle limit = first_own(horizon);
  for (;;) {
    const Cycle due = system_cycle(next_);
    if (due > now) return Action::wait(due);
    if (next_ >= limit) return Action::wait(now + 1);  // Just after its clock has changed.
    Action action = master_.advance(next_, limit);
    switch (action.kind) {
      case Action::Kind::Yield:
      case Action::Kind::Wait:
        next_ = action.at;
        break;
      case Action::Kind::Request:
        next_ = action.at;
        action.at = std::max(system_cycle(next_), now);
        return action;
      case Action::Kind::Sleep:
        next_ = action.at;
        asleep_ = true;
        action.at = std::max(system_cycle(next_), now);
        return action;
      case Action::Kind::Halt:
        action.at = now;
        return action;
    }
  }
}

void ClockedMaster::complete(const BusResult& result) {
  // A request granted late is as one made in the first cycle that begins after that.
  BusResult own = result;
  own.granted =
      result.granted == system_cycle(next_) ? next_ : std::max(next_, first_own(result.granted));
  own.done = own.granted + (result.done - result.granted);
  next_ = own.done;
  master_.complete(own);
}

}  // namespace fluffy
