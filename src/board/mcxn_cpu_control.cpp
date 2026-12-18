// SPDX-License-Identifier: Apache-2.0
#include "board/mcxn_cpu_control.hpp"

namespace fluffy {
namespace {

constexpr std::uint32_t kClockEnable = 1U << 3;
constexpr std::uint32_t kReset = 1U << 5;
constexpr std::uint32_t kKey = 0xC0C4;

bool running(std::uint32_t control) { return (control & (kClockEnable | kReset)) == kClockEnable; }

}  // namespace

McxnCpuControl::McxnCpuControl(Cpu& cpu0, Cpu& cpu1, PortId cpu1_port, std::uint32_t wait_states)
    : Peripheral(wait_states), cpu0_(cpu0), cpu1_(cpu1), cpu1_port_(cpu1_port) {
  control_ = &add_register({.name = "CPUCTRL",
                            .offset = 0x800,
                            .reset = kClockEnable | kReset,
                            .fields = {{.lsb = 3}, {.lsb = 5}}});
  control_->on_write([this](std::uint32_t written, std::uint32_t previous) {
    if (written >> 16 != kKey) control_->set(previous);
    update(previous);
  });
  boot_ = &add_register({.name = "CPBOOT", .offset = 0x804, .fields = {{.lsb = 7, .width = 25}}});
  add_register({.name = "CPUSTAT",
                .offset = 0x80C,
                .fields = {{.width = 4, .access = FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) {
        // CPU1 is neither while stopped.
        const bool on = running(control_->value());
        return (cpu0_.asleep() ? 1U : 0U) | (on && cpu1_.asleep() ? 2U : 0U) |
               (cpu0_.locked_up() ? 4U : 0U) | (on && cpu1_.locked_up() ? 8U : 0U);
      });
}

void McxnCpuControl::on_reset() { system().hold(cpu1_port_); }

void McxnCpuControl::update(std::uint32_t previous) {
  const bool was = running(previous);
  const bool is = running(control_->value());
  if (was == is) return;
  system().hold(cpu1_port_);
  if (!is) return;
  cpu1_.set_reset_vectors(boot_->value());
  system().release(cpu1_port_);
}

}  // namespace fluffy
