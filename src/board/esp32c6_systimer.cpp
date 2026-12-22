// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_systimer.hpp"

#include <string>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

constexpr std::uint64_t kCountMask = (std::uint64_t{1} << 52) - 1;
constexpr std::uint32_t kPeriodMask = 0x03FF'FFFF;
constexpr std::uint32_t kPeriodMode = 1U << 30;
constexpr std::uint32_t kSecondUnit = 1U << 31;
constexpr std::uint32_t kUpdate = 1U << 30;
constexpr std::uint32_t kValid = 1U << 29;

std::uint64_t join(const Register& high, const Register& low) {
  return std::uint64_t{high.value()} << 32 | low.value();
}

}  // namespace

SystemTimer::SystemTimer(std::uint32_t wait_states)
    : Peripheral(wait_states),
      alarms_{Alarm([this] { tick(0); }), Alarm([this] { tick(1); }), Alarm([this] { tick(2); })} {
  const std::vector<Field> read_only = {{.width = 32, .access = FieldAccess::ReadOnly}};
  const std::vector<Field> write_only = {{.width = 32, .access = FieldAccess::WriteOnly}};
  conf_ = &add_register(
      {.name = "CONF", .offset = 0x00, .reset = 0x4600'0000, .fields = {{0, 2}, {22, 10}}});
  conf_->on_write([this](std::uint32_t, std::uint32_t) { configure(); });
  for (unsigned n = 0; n < units_.size(); ++n) {
    Unit& unit = units_[n];
    const std::string name = "UNIT" + std::to_string(n);
    Register& op =
        add_register({.name = name + "_OP", .offset = 0x04 + 4 * n, .fields = read_only});
    op.on_write([this, &unit, &op](std::uint32_t written, std::uint32_t) {
      // The chip takes a moment. Here the value is ready at once.
      if ((written & kUpdate) == 0) return;
      unit.latched = count(unit);
      op.set(kValid);
    });
    unit.load_high = &add_register(
        {.name = name + "_LOAD_HI", .offset = 0x0C + 8 * n, .fields = {{.width = 20}}});
    unit.load_low = &add_register({.name = name + "_LOAD_LO", .offset = 0x10 + 8 * n});
    add_register({.name = name + "_VALUE_HI", .offset = 0x40 + 8 * n, .fields = read_only})
        .on_read([&unit](std::uint32_t) { return static_cast<std::uint32_t>(unit.latched >> 32); });
    add_register({.name = name + "_VALUE_LO", .offset = 0x44 + 8 * n, .fields = read_only})
        .on_read([&unit](std::uint32_t) { return static_cast<std::uint32_t>(unit.latched); });
    add_register({.name = name + "_LOAD", .offset = 0x5C + 4 * n, .fields = write_only})
        .on_write([this, &unit](std::uint32_t written, std::uint32_t) {
          if ((written & 1) != 0) load(unit, join(*unit.load_high, *unit.load_low));
        });
  }
  for (unsigned n = 0; n < alarms_.size(); ++n) {
    Alarm& alarm = alarms_[n];
    const std::string name = "TARGET" + std::to_string(n);
    alarm.target_high =
        &add_register({.name = name + "_HI", .offset = 0x1C + 8 * n, .fields = {{.width = 20}}});
    alarm.target_low = &add_register({.name = name + "_LO", .offset = 0x20 + 8 * n});
    alarm.config = &add_register(
        {.name = name + "_CONF", .offset = 0x34 + 4 * n, .fields = {{0, 26}, {30, 2}}});
    alarm.config->on_write([this, &alarm](std::uint32_t, std::uint32_t) { look_after(alarm, 1); });
    add_register({.name = "COMP" + std::to_string(n) + "_LOAD",
                  .offset = 0x50 + 4 * n,
                  .fields = write_only})
        .on_write([this, &alarm](std::uint32_t written, std::uint32_t) {
          if ((written & 1) == 0) return;
          alarm.target = join(*alarm.target_high, *alarm.target_low);
          alarm.period = alarm.config->value() & kPeriodMask;
          look_after(alarm, 1);
        });
    add_register({.name = "REAL_" + name + "_LO", .offset = 0x74 + 8 * n, .fields = read_only})
        .on_read([this, n](std::uint32_t) { return static_cast<std::uint32_t>(real_target(n)); });
    add_register({.name = "REAL_" + name + "_HI", .offset = 0x78 + 8 * n, .fields = read_only})
        .on_read(
            [this, n](std::uint32_t) { return static_cast<std::uint32_t>(real_target(n) >> 32); });
  }
  enable_ = &add_register({.name = "INT_ENA", .offset = 0x64, .fields = {{.width = 3}}});
  enable_->on_write([this](std::uint32_t, std::uint32_t) { update_interrupts(); });
  raw_ = &add_register({.name = "INT_RAW", .offset = 0x68, .fields = read_only});
  add_register({.name = "INT_CLR", .offset = 0x6C, .fields = write_only})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        raw_->set(raw_->value() & ~written);
        update_interrupts();
      });
  add_register({.name = "INT_ST", .offset = 0x70, .fields = read_only})
      .on_read([this](std::uint32_t) { return raw_->value() & enable_->value(); });
  add_register({.name = "DATE", .offset = 0xFC, .reset = 0x0220'1073});
}

void SystemTimer::on_reset() {
  for (Unit& unit : units_) {
    unit.base = unit.latched = 0;
    unit.running = false;
  }
  for (Alarm& alarm : alarms_) {
    if (alarm.event.pending()) system().cancel(alarm.event);
    alarm.target = alarm.next = 0;
    alarm.period = 0;
    alarm.periodic = alarm.past = false;
  }
  update_interrupts();
  configure();
}

void SystemTimer::configure() {
  for (unsigned n = 0; n < units_.size(); ++n) {
    Unit& unit = units_[n];
    const bool run = (conf_->value() >> (30 - n) & 1) != 0;
    if (run == unit.running) continue;
    load(unit, count(unit));
    unit.running = run;
  }
  for (unsigned n = 0; n < alarms_.size(); ++n) {
    if (!on(n)) alarms_[n].past = false;
    look_after(alarms_[n], 1);
  }
}

std::uint64_t SystemTimer::count(const Unit& unit) const {
  if (!unit.running) return unit.base;
  return (unit.base + system().now() / kCyclesPerTick - unit.since) & kCountMask;
}

void SystemTimer::load(Unit& unit, std::uint64_t value) {
  unit.base = value;
  unit.since = system().now() / kCyclesPerTick;
  for (Alarm& alarm : alarms_) {
    if (&watched(alarm) == &unit) look_after(alarm, 1);
  }
}

SystemTimer::Unit& SystemTimer::watched(const Alarm& alarm) {
  return units_[(alarm.config->value() & kSecondUnit) != 0 ? 1 : 0];
}

bool SystemTimer::on(unsigned index) const { return (conf_->value() >> (24 - index) & 1) != 0; }

std::uint64_t SystemTimer::real_target(unsigned index) const {
  const Alarm& alarm = alarms_[index];
  if (!on(index)) return 0;
  return alarm.periodic ? alarm.next : alarm.target;
}

void SystemTimer::look_after(Alarm& alarm, std::uint64_t ticks) {
  if (!watched(alarm).running) {
    if (alarm.event.pending()) system().cancel(alarm.event);
    return;
  }
  const Cycle now = system().now();
  system().schedule(alarm.event, (now / kCyclesPerTick + ticks) * kCyclesPerTick - now);
}

void SystemTimer::tick(unsigned index) {
  Alarm& alarm = alarms_[index];
  const std::uint64_t at = count(watched(alarm));
  // The comparison sees the mode and target from before this tick.
  const std::uint64_t target = alarm.periodic ? alarm.next : alarm.target;
  const bool was_past = alarm.past;
  alarm.past = on(index) && at >= target;
  const bool fires = alarm.past && !was_past;
  if (fires) {
    raw_->set(raw_->value() | 1U << index);
    if (alarm.periodic) alarm.next = (alarm.next + alarm.period) & kCountMask;
  }
  const bool periodic = (alarm.config->value() & kPeriodMode) != 0;
  const bool changed = periodic != alarm.periodic;
  if (periodic && changed) alarm.next = (at + alarm.period) & kCountMask;
  alarm.periodic = periodic;

  if (fires || changed) {
    look_after(alarm, 1);
  } else if (on(index)) {
    // Until it reaches the target, or wraps to below it.
    look_after(alarm, (alarm.past ? kCountMask + 1 : target) - at);
  }
  update_interrupts();
}

void SystemTimer::update_interrupts() {
  const std::uint32_t status = raw_->value() & enable_->value();
  for (unsigned n = 0; n < interrupts.size(); ++n) interrupts[n].set((status >> n & 1) != 0);
}

}  // namespace fluffy::esp32c6
