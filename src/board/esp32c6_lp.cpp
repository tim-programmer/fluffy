// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_lp.hpp"

#include <string>
#include <utility>
#include <vector>

namespace fluffy::esp32c6 {
namespace {

constexpr unsigned kInterruptLine = 30;  // The LP core's only one.

// In cycles of the LP core.
constexpr std::uint64_t kStop = 7;    // From a request for sleep until it stops, with SLP_STALL_EN.
constexpr std::uint64_t kShown = 3;   // From a request for sleep until PWR0 shows it, likewise.
constexpr std::uint64_t kStart = 30;  // From a request to its first cycle.

// Periods on the board's Clock.
constexpr Clock::Period kHalfCrystal{.numerator = Clock::kMhz / 20};
constexpr Clock::Period kFastOscillator{.numerator = 30159, .denominator = 1000};  // 15.9 MHz.
constexpr std::uint64_t kSlowOscillator = 3072;  // 156 kHz, as a chip gave.
constexpr std::uint64_t kSlowCrystal = 14648;    // 32768 Hz.

constexpr std::uint32_t kStallEnable = 1U << 29;
constexpr std::uint32_t kResetEnable = 1U << 30;
constexpr std::uint32_t kSleepRequest = 1U << 31;

// Bits of the PMU's interrupt registers.
constexpr std::uint32_t kException = 1U << 27;
constexpr std::uint32_t kFromLp = 1U << 29;
constexpr std::uint32_t kWoken = 1U << 20;
constexpr std::uint32_t kFromHp = 1U << 31;

constexpr std::uint32_t kReached = 1U << 31;

// LPPERI's bits for the LP UART, in RESET_EN and MEM_CTRL.
constexpr std::uint32_t kUartReset = 1U << 26;
constexpr std::uint32_t kUartWoke = 1U << 1;
constexpr std::uint32_t kUartWakeEnable = 1U << 29;
constexpr std::uint64_t kCountMask = (std::uint64_t{1} << 48) - 1;

const std::vector<Field> kReadOnly = {{.width = 32, .access = FieldAccess::ReadOnly}};
const std::vector<Field> kWriteOnly = {{.width = 32, .access = FieldAccess::WriteOnly}};

}  // namespace

LpPower::LpPower(System& system, Clock& clock, riscv::Hart& hart, ClockedMaster& clocked,
                 PortId port)
    : system_(system),
      clock_(clock),
      hart_(hart),
      clocked_(clocked),
      port_(port),
      stop_([this] { stop(); }),
      start_([this] { start(); }) {}

void LpPower::reset() {
  system_.cancel(stop_);
  system_.cancel(start_);
  system_.hold(port_);
  state_ = State::Asleep;
  in_reset_ = true;
  sleep = {};
  sources_ = enabled_ = 0;
}

void LpPower::clocks_changed() {
  const Clock::Period& own = clock_.lp_fast;
  clocked_.set_periods(clock_.cpu_period() * own.denominator, own.numerator);
}

std::uint64_t LpPower::after(std::uint64_t cycles) const {
  return clock_.now() + cycles * clock_.lp_fast.numerator / clock_.lp_fast.denominator;
}

bool LpPower::idle() const {
  if (in_reset_) return state_ == State::Asleep;
  if (state_ == State::Stopping && sleep.stall && clock_.now() >= shown_) return true;
  return state_ != State::Asleep && hart_.waiting();
}

void LpPower::set_wake_source(std::uint32_t source, bool level) {
  sources_ = level ? sources_ | source : sources_ & ~source;
  check();
}

void LpPower::set_wake_enable(std::uint32_t sources) {
  enabled_ = sources;
  check();
}

void LpPower::check() {
  if (state_ != State::Asleep || (sources_ & enabled_) == 0) return;
  state_ = State::Waking;
  clock_.schedule(start_, after(kStart));
}

void LpPower::request_sleep() {
  if (state_ == State::Asleep) {
    // It may still be reset, if it was not when it went to sleep.
    if (sleep.reset && !in_reset_) {
      system_.hold(port_);
      in_reset_ = true;
    }
    return;
  }
  if (state_ != State::Awake) return;
  state_ = State::Stopping;
  shown_ = after(kShown);
  clock_.schedule(stop_, after(kStop + (sleep.stall ? 0 : sleep.wait)));
}

void LpPower::stop() {
  if (sleep.reset || in_reset_) {
    system_.hold(port_);
    in_reset_ = true;
  } else {
    clocked_.pause();
    system_.unlock(port_);
  }
  state_ = State::Asleep;
  check();
}

void LpPower::start() {
  state_ = State::Awake;
  if (on_wake) on_wake();
  if (!in_reset_) {
    clocked_.resume();
  } else if (!allowed || allowed()) {
    in_reset_ = false;
    system_.release(port_);
  }
}

Pmu::Pmu(LpPower& power, std::uint32_t wait_states) : Peripheral(wait_states), power_(power) {
  const auto interrupts = [&](const std::string& name, std::uint32_t offset, Register*& raw,
                              Register*& enable) {
    raw = &add_register({.name = name + "INT_RAW", .offset = offset, .fields = kReadOnly});
    Register& status =
        add_register({.name = name + "INT_ST", .offset = offset + 4, .fields = kReadOnly});
    enable = &add_register({.name = name + "INT_ENA", .offset = offset + 8});
    status.on_read([&raw, &enable](std::uint32_t) { return raw->value() & enable->value(); });
    enable->on_write([this](std::uint32_t, std::uint32_t) { update(); });
    add_register({.name = name + "INT_CLR", .offset = offset + 12, .fields = kWriteOnly})
        .on_write([this, &raw](std::uint32_t written, std::uint32_t) {
          raw->set(raw->value() & ~written);
          update();
        });
  };
  interrupts("", 0x15C, raw_, enable_);
  interrupts("LP_", 0x16C, lp_raw_, lp_enable_);
  pwr0_ = &add_register(
      {.name = "LP_CPU_PWR0", .offset = 0x17C, .reset = 0x1FF0'0000, .fields = {{18, 14}}});
  pwr0_->on_read([this](std::uint32_t stored) { return stored | (power_.idle() ? 1U : 0U); });
  pwr0_->on_write([this](std::uint32_t, std::uint32_t) { update(); });
  pwr1_ = &add_register({.name = "LP_CPU_PWR1",
                         .offset = 0x180,
                         .fields = {{0, 16}, {31, 1, FieldAccess::WriteOnly}}});
  pwr1_->on_write([this](std::uint32_t written, std::uint32_t) {
    if ((written & kSleepRequest) != 0) power_.request_sleep();
    update();
  });
  add_register({.name = "HP_LP_CPU_COMM", .offset = 0x184, .fields = kWriteOnly})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((written & 1U << 30) != 0) raw_->set(raw_->value() | kFromLp);
        if ((written & 1U << 31) != 0) lp_raw_->set(lp_raw_->value() | kFromHp);
        update();
      });
  power_.on_wake = [this] {
    lp_raw_->set(lp_raw_->value() | kWoken);
    update();
  };
}

void Pmu::on_reset() {
  power_.reset();
  update();
}

void Pmu::lp_exception() {
  raw_->set(raw_->value() | kException);
  update();
}

void Pmu::update() {
  const std::uint32_t pwr0 = pwr0_->value();
  power_.sleep = {.stall = (pwr0 & kStallEnable) != 0,
                  .reset = (pwr0 & kResetEnable) != 0,
                  .wait = pwr0 >> 21 & 0xFF};
  interrupt.set((raw_->value() & enable_->value()) != 0);
  lp_interrupt.set((lp_raw_->value() & lp_enable_->value()) != 0);
  power_.set_wake_enable(pwr1_->value() & 0xFFFF);
  power_.set_wake_source(LpPower::kByHp, (lp_raw_->value() & kFromHp) != 0);
}

LpClocks::LpClocks(Clock& clock, std::uint32_t wait_states)
    : Peripheral(wait_states), clock_(clock) {
  conf_ = &add_register({.name = "LP_CLK_CONF", .reset = 0x4, .fields = {{0, 11}}});
  conf_->on_write([this](std::uint32_t, std::uint32_t) { update(); });
  add_register({.name = "LP_CLK_PO_EN", .offset = 0x04, .reset = 0x7FF, .fields = {{0, 11}}});
  add_register({.name = "LP_CLK_EN", .offset = 0x08, .fields = {{31, 1}}});
  add_register({.name = "LP_RST_EN", .offset = 0x0C, .fields = {{28, 4}}});
  devices_ = &add_register({.name = "LPPERI", .offset = 0x28, .fields = {{30, 2}}});
  devices_->on_write([this](std::uint32_t, std::uint32_t) { update(); });
}

void LpClocks::update() {
  const std::uint32_t conf = conf_->value();
  const Clock::Period fast = (conf & 4) != 0 ? kHalfCrystal : kFastOscillator;
  const Clock::Period uart = (devices_->value() & 1U << 31) != 0 ? kHalfCrystal : fast;
  if (fast != clock_.lp_fast) {
    clock_.lp_fast = fast;
    if (on_fast) on_fast();
  }
  if (uart != clock_.lp_uart) {
    clock_.lp_uart = uart;
    if (on_uart) on_uart();
  }
  if (on_slow) on_slow((conf & 3) == 0 ? kSlowOscillator : kSlowCrystal);
}

LpTimer::LpTimer(Clock& clock, std::uint32_t wait_states)
    : Peripheral(wait_states),
      clock_(clock),
      period_(kSlowOscillator),
      targets_{Target([this] { reached(targets_[0]); }), Target([this] { reached(targets_[1]); })} {
  for (std::uint32_t n = 0; n < 2; ++n) {
    Target& target = targets_[n];
    const std::string name = "TAR" + std::to_string(n);
    target.low = &add_register({.name = name + "_LOW", .offset = 8 * n});
    target.high = &add_register({.name = name + "_HIGH",
                                 .offset = 8 * n + 4,
                                 .fields = {{0, 16}, {31, 1, FieldAccess::WriteOnly}}});
    target.high->on_write([this, &target](std::uint32_t written, std::uint32_t) {
      if ((written & 1U << 31) == 0) return;
      target.armed = true;
      arm(target);
    });
    const std::uint32_t at = 0x28 + 16 * n;
    const std::string kind = n == 0 ? "INT_" : "LP_INT_";
    target.raw = &add_register({.name = kind + "RAW", .offset = at, .fields = kReadOnly});
    Register& status = add_register({.name = kind + "ST", .offset = at + 4, .fields = kReadOnly});
    target.enable = &add_register({.name = kind + "ENA", .offset = at + 8, .fields = {{30, 2}}});
    status.on_read(
        [&target](std::uint32_t) { return target.raw->value() & target.enable->value(); });
    target.enable->on_write([this](std::uint32_t, std::uint32_t) { update(); });
    add_register({.name = kind + "CLR", .offset = at + 12, .fields = kWriteOnly})
        .on_write([this, &target](std::uint32_t written, std::uint32_t) {
          target.raw->set(target.raw->value() & ~written);
          update();
        });
  }
  add_register(
      {.name = "UPDATE", .offset = 0x10, .fields = {{28, 1, FieldAccess::WriteOnly}, {29, 3}}})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((written & 1U << 28) == 0) return;
        buffers_[2]->set(buffers_[0]->value());
        buffers_[3]->set(buffers_[1]->value());
        const std::uint64_t now = count();
        buffers_[0]->set(static_cast<std::uint32_t>(now));
        buffers_[1]->set(static_cast<std::uint32_t>(now >> 32));
      });
  constexpr std::array<const char*, 4> kBuffers{"BUF0_LOW", "BUF0_HIGH", "BUF1_LOW", "BUF1_HIGH"};
  for (std::uint32_t i = 0; i < 4; ++i) {
    buffers_[i] = &add_register({.name = kBuffers[i], .offset = 0x14 + 4 * i, .fields = kReadOnly});
  }
  add_register({.name = "OVERFLOW", .offset = 0x24, .fields = kWriteOnly});
  add_register({.name = "DATE", .offset = 0x3FC, .reset = 0x0211'1150});
}

void LpTimer::on_reset() {
  base_ = 0;
  since_ = clock_.now();
  for (Target& target : targets_) {
    target.armed = false;
    system().cancel(target.event);
  }
  update();
}

std::uint64_t LpTimer::count() const {
  return (base_ + (clock_.now() - since_) / period_) & kCountMask;
}

void LpTimer::set_period(std::uint64_t period) {
  if (period == period_) return;
  base_ = count();
  since_ = clock_.now();
  period_ = period;
  for (Target& target : targets_) arm(target);
}

// A target that has passed counts as reached.
void LpTimer::arm(Target& target) {
  if (!target.armed) return;
  const std::uint64_t at = std::uint64_t{target.high->value() & 0xFFFF} << 32 | target.low->value();
  const std::uint64_t now = count();
  clock_.schedule(target.event, at <= now ? clock_.now() : since_ + (at - base_) * period_);
}

void LpTimer::reached(Target& target) {
  target.armed = false;
  target.raw->set(target.raw->value() | kReached);
  update();
}

void LpTimer::update() {
  interrupt.set((targets_[0].raw->value() & targets_[0].enable->value()) != 0);
  lp_interrupt.set((targets_[1].raw->value() & targets_[1].enable->value()) != 0);
  if (on_wake) on_wake((targets_[1].raw->value() & kReached) != 0);
}

LpPeri::LpPeri(riscv::Hart& hart, std::uint32_t wait_states)
    : Peripheral(wait_states), hart_(hart) {
  add_register({.name = "CLK_EN", .reset = 0x7F00'0000, .fields = {{24, 8}}});
  reset_ = &add_register({.name = "RESET_EN", .offset = 0x04, .fields = {{23, 1}, {25, 7}}});
  // As with UART0, its registers read as zero while it is in reset. Its clock's bit in CLK_EN does
  // not stop them.
  reset_->on_write([this](std::uint32_t, std::uint32_t previous) {
    if (uart_ == nullptr) return;
    const bool held = (reset_->value() & kUartReset) != 0;
    if (held && (previous & kUartReset) == 0) uart_->reset_module();
    uart_->set_silent(held);
  });
  add_register({.name = "CPU", .offset = 0x0C, .reset = 0x8000'0000, .fields = {{31, 1}}});
  add_register({.name = "BUS_TIMEOUT", .offset = 0x10, .reset = 0xBFFF'C000, .fields = {{14, 18}}});
  memory_ = &add_register(
      {.name = "MEM_CTRL",
       .offset = 0x1C,
       .reset = 0x8000'0000,
       .fields = {{0, 1, FieldAccess::WriteOnly}, {1, 1, FieldAccess::ReadOnly}, {29, 3}}});
  memory_->on_write([this](std::uint32_t written, std::uint32_t) {
    if ((written & 1) != 0) memory_->set(memory_->value() & ~kUartWoke);
    if (uart_ != nullptr) uart_->set_wake_enable((memory_->value() & kUartWakeEnable) != 0);
  });
  add_register({.name = "INTERRUPT_SOURCE", .offset = 0x20, .fields = kReadOnly})
      .on_read([this](std::uint32_t) { return sources_; });
}

void LpPeri::set_uart(Uart& uart) {
  uart_ = &uart;
  uart.wake.connect([this](bool met) {
    if (met) memory_->set(memory_->value() | kUartWoke);
  });
}

void LpPeri::on_reset() {
  if (uart_ != nullptr) {
    uart_->set_silent(false);
    uart_->set_wake_enable(false);
  }
  hart_.set_interrupt(kInterruptLine, sources_ != 0);
}

void LpPeri::set_source(std::uint32_t source, bool level) {
  sources_ = level ? sources_ | source : sources_ & ~source;
  hart_.set_interrupt(kInterruptLine, sources_ != 0);
}

LpIo::LpIo(std::uint32_t wait_states) : Peripheral(wait_states) {
  for (std::uint32_t n = 0; n < 8; ++n) {
    pads_[n] = &add_register(
        {.name = "GPIO" + std::to_string(n), .offset = 0x48 + 4 * n, .fields = {{0, 15}}});
    pads_[n]->on_write([this](std::uint32_t, std::uint32_t) {
      if (on_pads) on_pads();
    });
  }
}

LpAon::LpAon(std::uint32_t wait_states) : Peripheral(wait_states) {
  mux_ = &add_register({.name = "GPIO_MUX", .offset = 0x28, .fields = {{0, 8}}});
  mux_->on_write([this](std::uint32_t, std::uint32_t) {
    if (on_pads) on_pads();
  });
  // A write with bit 30 set puts the choice in bit 31 to use, and bit 29 shows the one in use.
  bus_ = &add_register({.name = "LPBUS",
                        .offset = 0x48,
                        .reset = 0xB020'0000,
                        .fields = {{30, 1, FieldAccess::WriteOnly}, {31, 1}}});
  bus_->on_write([this](std::uint32_t written, std::uint32_t) {
    if ((written & 1U << 30) == 0) return;
    bus_->set((bus_->value() & ~(1U << 29)) | (written >> 31) << 29);
    if (on_sram_mode) on_sram_mode();
  });
  add_register({.name = "LPCORE", .offset = 0x50, .fields = {{31, 1}}});
}

LpTee::LpTee(std::uint32_t wait_states) : Peripheral(wait_states) {
  mode_ = &add_register({.name = "M0_MODE_CTRL", .reset = 3, .fields = {{0, 2}}});
  add_register({.name = "CLOCK_GATE", .offset = 0x04, .reset = 1, .fields = {{0, 1}}});
  add_register({.name = "FORCE_ACC_HP", .offset = 0x90, .fields = {{0, 1}}});
  add_register({.name = "DATE", .offset = 0xFC, .reset = 0x0220'5270, .fields = {{0, 28}}});
}

LpApm::LpApm(bool first, std::uint32_t wait_states) : Peripheral(wait_states) {
  const std::uint32_t filters = first ? 1 : 3;
  add_register({.name = "REGION_FILTER_EN", .reset = 1, .fields = {{0, 4}}});
  for (std::uint32_t n = 0; n < 4; ++n) {
    const std::string name = "REGION" + std::to_string(n);
    add_register({.name = name + "_ADDR_START", .offset = 0x04 + 12 * n});
    add_register({.name = name + "_ADDR_END", .offset = 0x08 + 12 * n, .reset = 0xFFFF'FFFF});
    add_register({.name = name + "_PMS_ATTR", .offset = 0x0C + 12 * n, .fields = {{0, 12}}});
  }
  control_ = &add_register(
      {.name = "FUNC_CTRL", .offset = 0xC4, .reset = filters, .fields = {{0, first ? 1U : 2U}}});
  status_ = &add_register({.name = "M0_STATUS", .offset = 0xC8, .fields = kReadOnly});
  add_register({.name = "M0_STATUS_CLR", .offset = 0xCC, .fields = kWriteOnly})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((written & 1) != 0) status_->set(0);
      });
  add_register({.name = "M0_EXCEPTION_INFO0", .offset = 0xD0, .fields = kReadOnly});
  add_register({.name = "M0_EXCEPTION_INFO1", .offset = 0xD4, .fields = kReadOnly});
  add_register(
      {.name = "INT_EN", .offset = first ? 0xD8U : 0xE8U, .fields = {{0, first ? 1U : 2U}}});
  add_register(
      {.name = "CLOCK_GATE", .offset = first ? 0xDCU : 0xECU, .reset = 1, .fields = {{0, 1}}});
  add_register({.name = "DATE",
                .offset = first ? 0x7FCU : 0xFCU,
                .reset = 0x0220'5240,
                .fields = {{0, 28}}});
}

}  // namespace fluffy::esp32c6
