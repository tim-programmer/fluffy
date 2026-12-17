// SPDX-License-Identifier: Apache-2.0
//
// An example vendor peripheral: a countdown timer with an interrupt. It uses only the
// public extension interface.
#pragma once

#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"
#include "system/system.hpp"

namespace fluffy::test {

class SampleTimer final : public Peripheral {
 public:
  static constexpr std::uint32_t kLoad = 0x0;    // Writing starts the timer.
  static constexpr std::uint32_t kCount = 0x4;   // Cycles left.
  static constexpr std::uint32_t kStatus = 0x8;  // Bit 0: expired. Write one to clear.

  SampleTimer()
      : load_(add_register({.name = "LOAD", .offset = kLoad})),
        status_(add_register({.name = "STATUS",
                              .offset = kStatus,
                              .fields = {{.lsb = 0, .access = FieldAccess::WriteOneToClear}}})),
        expiry_([this] {
          status_.set(1);
          irq.set(true);
        }) {
    load_.on_write(
        [this](std::uint32_t, std::uint32_t) { system().schedule(expiry_, load_.value()); });
    // Worked out only when asked for, so a running timer costs nothing.
    add_register({.name = "COUNT", .offset = kCount, .fields = {{0, 32, FieldAccess::ReadOnly}}})
        .on_read([this](std::uint32_t) {
          return expiry_.pending() ? static_cast<std::uint32_t>(expiry_.when() - system().now())
                                   : 0;
        });
    status_.on_write([this](std::uint32_t, std::uint32_t) { irq.set(status_.value() != 0); });
  }

  Signal irq;

 private:
  void on_reset() override {
    if (expiry_.pending()) system().cancel(expiry_);
    irq.set(false);
  }

  Register& load_;
  Register& status_;
  Event expiry_;
};

}  // namespace fluffy::test
