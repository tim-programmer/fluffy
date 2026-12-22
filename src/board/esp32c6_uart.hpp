// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>

#include "board/esp32c6_clocks.hpp"
#include "board/serial_port.hpp"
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
class Uart final : public Peripheral, public SerialPort {
 public:
  static constexpr std::size_t kFifoSize = 132;

  Uart(Clock& clock, std::function<void(char)> output, std::uint32_t wait_states = 0);

  // Its clock has changed. While there is none, nothing is sent or received, and what
  // REG_UPDATE should apply waits.
  void clock_changed();
  // A reset by the clock registers. It gives other values than a reset of the chip, after which
  // the ROM sets the UART up.
  void reset_module();

  void receive(std::string_view text) override;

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
  void start_arrival();
  [[nodiscard]] bool stopped() const { return clock_.uart0.numerator == 0; }
  // How long a number of half bits take, on `clock_`.
  [[nodiscard]] std::uint64_t half_bits(std::uint32_t count) const;
  [[nodiscard]] std::uint64_t frame_time() const;

  Clock& clock_;
  bool update_waits_ = false;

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
