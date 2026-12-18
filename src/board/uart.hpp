// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>

#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy {

// A simple UART with the register layout of the one in Arm's Cortex-M System Design Kit,
// as found on the MPS2 boards. Each character takes ten bit times.
class Uart final : public Peripheral {
 public:
  explicit Uart(std::function<void(char)> output, std::uint32_t wait_states = 0);

  // Queues characters to arrive one after another. Call it between runs or from events.
  void receive(std::string_view text);

  Signal receive_irq;
  Signal transmit_irq;

 private:
  void on_reset() override;
  void transmitted();
  void arrived();
  void set_interrupt(std::uint32_t bit);
  void update_interrupts();
  [[nodiscard]] std::uint32_t character_time() const;

  std::function<void(char)> output_;
  std::deque<char> incoming_;
  Register& data_;
  Register& state_;
  Register& control_;
  Register& interrupts_;
  Register& divider_;
  Event transmit_done_;
  Event receive_done_;
};

}  // namespace fluffy
