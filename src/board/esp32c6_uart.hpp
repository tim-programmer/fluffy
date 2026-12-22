// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>

#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy::esp32c6 {

// The ESP32-C6's UART0, at 0x60000000, as a revision v0.1 chip behaves. hw/esp32c6/uart.c
// measures it.
//
// Modelled: the two FIFOs of 132 bytes, the bit rate and frame length, loopback, the FIFO
// resets, the receive timeout, and the interrupts for the FIFOs' thresholds, overflow, timeout
// and the end of transmission. The other registers hold what is written. The registers that the
// chip copies to the UART's own clock take effect when REG_UPDATE is written.
//
// The clock is 40 MHz, two CPU cycles, as a reset halt leaves it: the registers that change it
// are not modelled.
class Uart final : public Peripheral {
 public:
  static constexpr std::size_t kFifoSize = 132;

  explicit Uart(std::function<void(char)> output, std::uint32_t wait_states = 0);

  // Queues characters to arrive one after another. Call it between runs or from events.
  void receive(std::string_view text);

  Signal interrupt;

 private:
  void on_reset() override;
  // Makes the values written to CLKDIV, CONF0 and TOUT_CONF take effect.
  void apply();
  void send(std::uint8_t byte);
  void start_frame();
  void frame_sent();
  void frame_arrived();
  void store(std::uint8_t byte);
  void refill();
  void clear_received();
  [[nodiscard]] std::size_t received() const { return ring_count_ + front_.size(); }
  std::uint32_t take();
  void start_timeout();
  void update_interrupts();
  // CPU cycles for a number of half bits.
  [[nodiscard]] Cycle half_bits(std::uint32_t count) const;
  [[nodiscard]] Cycle frame_time() const;

  std::function<void(char)> output_;
  std::deque<std::uint8_t> transmit_;  // Waiting, without the byte being sent.
  // The receive FIFO: a ring of 128 bytes, and four more that have left it, next to be read. A
  // byte that finds the ring full still goes in and moves `write_` on, so it replaces the oldest,
  // and bytes come out late from then on, until the FIFO is reset.
  std::array<std::uint8_t, 128> ring_{};
  std::size_t write_ = 0;
  std::size_t read_ = 0;
  std::size_t ring_count_ = 0;
  std::deque<std::uint8_t> front_;
  std::deque<std::uint8_t> incoming_;  // From the host, not yet arrived.
  std::uint8_t sending_ = 0;
  bool timed_out_ = false;

  Register* raw_ = nullptr;
  Register* enable_ = nullptr;
  Register* divider_ = nullptr;
  Register* conf0_ = nullptr;
  Register* conf1_ = nullptr;
  Register* timeout_ = nullptr;
  // As applied.
  std::uint32_t divider_now_ = 0;
  std::uint32_t conf0_now_ = 0;
  std::uint32_t timeout_now_ = 0;

  Event sent_;
  Event arrived_;
  Event idle_;
};

}  // namespace fluffy::esp32c6
