// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_clocks.hpp"

#include <algorithm>
#include <string>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

constexpr std::uint32_t kClockOn = 1U << 0;
constexpr std::uint32_t kInReset = 1U << 1;
constexpr std::uint32_t kFunctionClockOn = 1U << 22;
constexpr std::uint32_t kForce120 = 1U << 16;

}  // namespace

std::uint64_t Clock::now() const { return base_ + (system_.now() - since_) * period_; }

void Clock::set_cpu_period(std::uint64_t period) {
  if (period == period_) return;
  base_ = now();
  since_ = system_.now();
  period_ = period;
  std::erase_if(deadlines_, [](const Deadline& d) { return !d.event->pending(); });
  for (const Deadline& deadline : deadlines_) place(deadline);
}

void Clock::schedule(Event& event, std::uint64_t time) {
  const auto found = std::find_if(deadlines_.begin(), deadlines_.end(),
                                  [&](const Deadline& d) { return d.event == &event; });
  if (found == deadlines_.end()) {
    deadlines_.push_back({&event, time});
  } else {
    found->time = time;
  }
  place({&event, time});
}

void Clock::place(const Deadline& deadline) {
  const std::uint64_t at = now();
  const std::uint64_t left = deadline.time > at ? deadline.time - at : 0;
  system_.schedule(*deadline.event, (left + period_ - 1) / period_);
}

Pcr::Pcr(Clock& clock, std::uint32_t wait_states) : Peripheral(wait_states), clock_(clock) {
  add_module("UART0", 0x00, uart0);
  uart_clock_ = &add_register(
      {.name = "UART0_SCLK_CONF", .offset = 0x04, .reset = 0x0070'0000, .fields = {{.width = 23}}});
  uart_clock_->on_write([this](std::uint32_t, std::uint32_t) { update_devices(); });
  add_register({.name = "UART0_PD_CTRL", .offset = 0x08, .reset = 2, .fields = {{1, 2}}});
  add_module("SYSTIMER", 0x54, timer);
  timer_clock_ = &add_register({.name = "SYSTIMER_FUNC_CLK_CONF",
                                .offset = 0x58,
                                .reset = kFunctionClockOn,
                                .fields = {{20, 1}, {22, 1}}});
  timer_clock_->on_write([this](std::uint32_t, std::uint32_t) { update_devices(); });
  add_module("INTMTX", 0x90, matrix);
  source_ = &add_register(
      {.name = "SYSCLK_CONF", .offset = 0x110, .reset = 0x2801'0200, .fields = {{16, 2}}});
  cpu_ = &add_register(
      {.name = "CPU_FREQ_CONF", .offset = 0x118, .reset = 0x100, .fields = {{0, 17}}});
  bus_ = &add_register(
      {.name = "AHB_FREQ_CONF", .offset = 0x11C, .reset = 0x300, .fields = {{0, 16}}});
  for (Register* reg : {source_, cpu_, bus_}) {
    reg->on_write([this](std::uint32_t, std::uint32_t) { update_cpu(); });
  }
  add_register({.name = "APB_FREQ_CONF", .offset = 0x120, .fields = {{0, 16}}});
  add_register({.name = "SYSCLK_FREQ_QUERY_0",
                .offset = 0x124,
                .reset = 0x1'E014,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}});
  add_register({.name = "PLL_DIV_CLK_EN", .offset = 0x128, .reset = 0x7F, .fields = {{0, 7}}});
  add_register({.name = "CTRL_TICK_CONF", .offset = 0x130, .reset = 0x1'0727, .fields = {{0, 18}}});
  add_register({.name = "CTRL_32K_CONF", .offset = 0x134, .fields = {{0, 2}}});
}

// While its bus clock is off or it is held in reset, a device's registers read as zero and ignore
// writes. The chip gives whatever was last on the bus.
void Pcr::add_module(const std::string& name, std::uint32_t offset, Module& module) {
  Register& conf = add_register(
      {.name = name + "_CONF", .offset = offset, .reset = kClockOn, .fields = {{0, 2}}});
  conf.on_write([&conf, &module](std::uint32_t, std::uint32_t previous) {
    if (module.device == nullptr) return;
    const std::uint32_t now = conf.value();
    if ((now & kInReset) != 0 && (previous & kInReset) == 0) module.reset();
    module.device->set_silent((now & (kClockOn | kInReset)) != kClockOn);
  });
}

void Pcr::on_reset() {
  for (const Module* module : {&uart0, &timer, &matrix}) {
    if (module->device != nullptr) module->device->set_silent(false);
  }
  update_cpu();
  update_devices();
}

void Pcr::update_cpu() {
  const std::uint32_t source = source_->value() >> 16 & 3;
  if (source == 1) {
    const std::uint32_t divider = cpu_->value() >> 8 & 0xFF;
    const std::uint64_t mhz = (cpu_->value() & kForce120) != 0 ? 120
                              : divider == 1                   ? 80
                              : divider == 3                   ? 40
                                                               : 160;
    clock_.set_cpu_period(Clock::kMhz / mhz);
    return;
  }
  // The crystal, or the oscillator. The CPU cannot be slower than the bus.
  const std::uint32_t divider = cpu_->value() & 0xFF;
  const bool divides = (divider == 1 || divider == 3) && (bus_->value() & 0xFF) >= divider;
  clock_.set_cpu_period(Clock::kMhz / (source == 2 ? 20 : 40) * (divides ? divider + 1 : 1));
}

void Pcr::update_devices() {
  const std::uint32_t uart = uart_clock_->value();
  Clock::Period period{.numerator = 0};
  const std::uint32_t source = uart >> 20 & 3;
  if (source != 0 && (uart & kFunctionClockOn) != 0) {
    // The divider is a whole number, plus a fraction of at most 1.
    const std::uint64_t whole = (uart >> 12 & 0xFF) + 1;
    const std::uint64_t over = (uart >> 6 & 0x3F) == 0 ? 64 : uart >> 6 & 0x3F;
    const std::uint64_t part = std::min<std::uint64_t>(uart & 0x3F, over);
    const std::uint64_t mhz = source == 1 ? 80 : source == 2 ? 20 : 40;
    period = {.numerator = Clock::kMhz / mhz * (whole * over + part), .denominator = over};
  }
  const bool timer_runs = (timer_clock_->value() & kFunctionClockOn) != 0;
  if (period != clock_.uart0) {
    clock_.uart0 = period;
    if (uart0.clock_changed) uart0.clock_changed();
  }
  if (timer_runs != clock_.timer_runs) {
    clock_.timer_runs = timer_runs;
    if (timer.clock_changed) timer.clock_changed();
  }
}

}  // namespace fluffy::esp32c6
