// SPDX-License-Identifier: Apache-2.0
#include "board/uart.hpp"

#include <algorithm>
#include <utility>

#include "system/system.hpp"

namespace fluffy {
namespace {

// STATE
constexpr std::uint32_t kTxFull = 1U << 0;
constexpr std::uint32_t kRxFull = 1U << 1;
constexpr std::uint32_t kRxOverrun = 1U << 3;
// CTRL
constexpr std::uint32_t kTxEnable = 1U << 0;
constexpr std::uint32_t kRxEnable = 1U << 1;
// CTRL has the matching enables two bits higher.
constexpr std::uint32_t kTxInterrupt = 1U << 0;
constexpr std::uint32_t kRxInterrupt = 1U << 1;

constexpr std::uint32_t kMinimumDivider = 16;

}  // namespace

Uart::Uart(std::function<void(char)> output, std::uint32_t wait_states)
    : Peripheral(wait_states),
      output_(std::move(output)),
      data_(add_register({.name = "DATA", .offset = 0x00, .fields = {{0, 8}}})),
      state_(add_register(
          {.name = "STATE",
           .offset = 0x04,
           .fields = {{0, 2, FieldAccess::ReadOnly}, {2, 2, FieldAccess::WriteOneToClear}}})),
      control_(add_register({.name = "CTRL", .offset = 0x08, .fields = {{0, 7}}})),
      interrupts_(add_register(
          {.name = "INTSTATUS", .offset = 0x0C, .fields = {{0, 4, FieldAccess::WriteOneToClear}}})),
      divider_(add_register({.name = "BAUDDIV", .offset = 0x10, .fields = {{0, 20}}})),
      transmit_done_([this] { transmitted(); }),
      receive_done_([this] { arrived(); }) {
  data_.on_write([this](std::uint32_t written, std::uint32_t previous) {
    // Reads return received characters, so keep what was there.
    data_.set(previous);
    if ((request().addr & 3) != 0) return;
    if ((control_.value() & kTxEnable) == 0) return;
    if ((state_.value() & kTxFull) != 0) {
      state_.set(state_.value() | 1U << 2);  // Overrun: the character is lost.
      set_interrupt(1U << 2);
      return;
    }
    if (output_) output_(static_cast<char>(written & 0xFF));
    state_.set(state_.value() | kTxFull);
    system().schedule(transmit_done_, character_time());
  });
  data_.on_read([this](std::uint32_t stored) {
    if ((request().addr & 3) == 0) state_.set(state_.value() & ~kRxFull);
    return stored;
  });
  control_.on_write([this](std::uint32_t, std::uint32_t) {
    if ((control_.value() & kRxEnable) == 0) {
      if (receive_done_.pending()) system().cancel(receive_done_);
    } else if (!incoming_.empty() && !receive_done_.pending()) {
      system().schedule(receive_done_, character_time());
    }
    update_interrupts();
  });
  interrupts_.on_write([this](std::uint32_t, std::uint32_t) { update_interrupts(); });
}

void Uart::on_reset() {
  if (transmit_done_.pending()) system().cancel(transmit_done_);
  if (receive_done_.pending()) system().cancel(receive_done_);
  update_interrupts();
}

std::uint32_t Uart::character_time() const {
  return 10 * std::max(divider_.value(), kMinimumDivider);
}

void Uart::receive(std::string_view text) {
  incoming_.insert(incoming_.end(), text.begin(), text.end());
  if (!incoming_.empty() && !receive_done_.pending() && (control_.value() & kRxEnable) != 0) {
    system().schedule(receive_done_, character_time());
  }
}

void Uart::transmitted() {
  state_.set(state_.value() & ~kTxFull);
  set_interrupt(kTxInterrupt);
}

void Uart::arrived() {
  if ((control_.value() & kRxEnable) == 0 || incoming_.empty()) return;
  if ((state_.value() & kRxFull) != 0) {
    state_.set(state_.value() | kRxOverrun);
    set_interrupt(1U << 3);
  }
  data_.set(static_cast<std::uint8_t>(incoming_.front()));
  incoming_.pop_front();
  state_.set(state_.value() | kRxFull);
  set_interrupt(kRxInterrupt);
  if (!incoming_.empty()) system().schedule(receive_done_, character_time());
}

// The status bit is set only if that interrupt is enabled.
void Uart::set_interrupt(std::uint32_t bit) {
  interrupts_.set(interrupts_.value() | (bit & (control_.value() >> 2)));
  update_interrupts();
}

void Uart::update_interrupts() {
  transmit_irq.set((interrupts_.value() & (kTxInterrupt | (1U << 2))) != 0);
  receive_irq.set((interrupts_.value() & (kRxInterrupt | (1U << 3))) != 0);
}

}  // namespace fluffy
