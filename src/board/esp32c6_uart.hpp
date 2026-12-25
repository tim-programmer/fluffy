// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string_view>

#include "board/esp32c6_clocks.hpp"
#include "board/serial_port.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy::esp32c6 {

// The ESP32-C6's UART0, at 0x60000000, or its LP UART, at 0x600B1400, as a revision v0.1 chip
// behaves. hw/esp32c6/uart.c, line.c and lpuart.c measure them.
//
// Modelled: the two FIFOs of 132 bytes, the bit rate and frame formats, loopback, parity and
// framing errors, breaks, the FIFO resets, the receive timeout, hardware and software flow
// control, command characters, RS-485, and their interrupts. The other registers hold what is
// written. The registers that the chip copies to the UART's own clock take effect when REG_UPDATE
// is written.
//
// The line itself is modelled in loopback only, where the receiver samples each bit. Otherwise
// whole bytes come and go, CTS and DSR are low, as on a board that leaves them unconnected, and
// nothing outside sees RTS, DTR or a break.
//
// The LP UART has FIFOs of 20 bytes, counts and limits that begin three bits further up, no RS-485
// mode, and a condition that wakes the LP core. A write to its full FIFO waits for room, where
// UART0 loses the byte.
class Uart final : public Peripheral, public SerialPort {
 public:
  enum class Kind : std::uint8_t { Uart0, Lp };

  Uart(Clock& clock, std::function<void(char)> output, std::uint32_t wait_states = 0,
       Kind kind = Kind::Uart0);

  // Its clock has changed. While there is none, nothing is sent or received, and what
  // REG_UPDATE should apply waits.
  void clock_changed();
  // A reset by the clock registers. It gives other values than a reset of the chip, after which
  // the ROM sets the UART up.
  void reset_module();

  void receive(std::string_view text) override;

  // For the LP UART: its receiver's pin, whether it is an input and its level when nothing is
  // received, and the enable of its wake-up, in LPPERI. While the pin is no input it reads low, and
  // bytes from outside are lost.
  void set_pin(bool input, bool level);
  void set_wake_enable(bool on);

  Signal interrupt;
  Signal wake;  // The LP UART's condition is met, until its enable is cleared.

 private:
  // What the transmitter is doing. After a break it rests for the idle time. It turns between
  // frames in RS-485 mode, if it is to listen, and the LP UART's does before a frame from idle.
  enum class Phase : std::uint8_t { Idle, Frame, Break, Rest, Turn };

  // The registers that REG_UPDATE applies, as last applied.
  struct Settings {
    std::uint32_t divider = 0;
    std::uint32_t conf0 = 0;
    std::uint32_t timeout = 0;
    std::uint32_t hardware_flow = 0;
    std::uint32_t software_flow = 0;
    std::uint32_t break_bits = 0;
    std::uint32_t idle = 0;
    std::uint32_t rs485 = 0;
    std::uint32_t command_before = 0;
    std::uint32_t command_after = 0;
    std::uint32_t command_gap = 0;
    std::uint32_t command = 0;
  };

  void on_reset() override;
  void apply();
  void send(std::uint8_t byte);

  // The transmitter.
  void transmit_next();
  void start_frame(std::uint8_t byte);
  void advance();  // The next bit, or the end of the phase.
  void frame_sent();
  void rest();
  [[nodiscard]] bool stopped_by_software() const;

  // The receiver.
  void frame_arrived();
  void line_changed();
  void sample();
  void frame_sampled();
  void store(std::uint8_t byte);
  void look_for_command(std::uint8_t byte);
  void refill();
  void clear_received();
  [[nodiscard]] std::size_t received() const { return ring_count_ + front_.size(); }
  std::uint32_t take();
  void start_timeout();
  void start_arrival();

  // The wake-up condition: characters, and whether a byte is kept from the FIFO.
  bool look_for_wake(std::uint8_t byte);
  void meet_wake();
  [[nodiscard]] unsigned wake_mode() const { return sleep_conf_->value() >> 26 & 3; }

  // A count or limit in a register, the first or second one there.
  [[nodiscard]] std::uint32_t limit(std::uint32_t value, unsigned which) const {
    return value >> (8 * which + (lp_ ? 3 : 0)) & (lp_ ? 0x1F : 0xFF);
  }
  [[nodiscard]] std::size_t fifo_size() const { return ring_size_ + 4; }
  [[nodiscard]] const Clock::Period& source() const { return lp_ ? clock_.lp_uart : clock_.uart0; }

  void raise(std::uint32_t interrupts) { raw_->set(raw_->value() | interrupts); }
  // Follows changes of the FIFOs, the settings and the transmitter: the pins, the flow control
  // characters, the next frame and the interrupts.
  void update();
  [[nodiscard]] bool looped() const;
  [[nodiscard]] bool request_to_send() const;      // The pins' levels, before inversion. Low is
  [[nodiscard]] bool data_terminal_ready() const;  // active.
  [[nodiscard]] bool clear_to_send() const;
  [[nodiscard]] bool data_set_ready() const;
  void update_interrupts();
  [[nodiscard]] bool stopped() const { return source().numerator == 0; }
  // How long a number of half bits take, on `clock_`.
  [[nodiscard]] std::uint64_t half_bits(std::uint64_t count) const;
  [[nodiscard]] unsigned data_bits() const;
  [[nodiscard]] unsigned parity_bits() const;
  [[nodiscard]] std::uint64_t frame_halves() const;

  Clock& clock_;
  const bool lp_;
  const std::size_t ring_size_;  // Of each FIFO, but for the four bytes that have left it.
  bool update_waits_ = false;

  std::size_t written_ = 0;            // To the transmit FIFO, since it was reset.
  std::deque<std::uint8_t> transmit_;  // Waiting, without the byte being sent or held.
  // Taken from the FIFO as the frame before it ended. A FIFO reset does not lose it.
  std::optional<std::uint8_t> held_;
  Phase phase_ = Phase::Idle;
  std::uint64_t phase_began_ = 0;
  std::uint8_t sending_ = 0;
  std::uint32_t bits_ = 0;  // The frame, start bit first, and which bit is out.
  unsigned bit_ = 0;
  bool by_bit_ = false;  // In loopback.
  bool level_ = true;    // The transmitter's, before inversion.

  bool stopped_by_xoff_ = false;
  bool xon_wanted_ = false;
  bool xoff_wanted_ = false;
  enum class Asked : std::uint8_t { Nothing, Xon, Xoff } asked_ = Asked::Nothing;

  bool line_ = true;  // The receiver's input.
  bool sampling_ = false;
  std::uint64_t edge_ = 0;  // When the frame being received began.
  std::uint32_t samples_ = 0;
  unsigned sample_count_ = 0;
  unsigned commands_ = 0;  // Command characters in a row.
  std::uint64_t last_received_ = 0;

  bool cts_ = false;
  bool dsr_ = false;

  bool pin_input_ = true;
  bool pin_ = true;

  bool wake_enabled_ = false;
  bool wake_met_ = false;
  unsigned wake_count_ = 0;       // Edges, or characters that match.
  bool wake_skips_edge_ = false;  // The first one after loopback is not counted.

  // The receive FIFO: a ring of 128 bytes, or 16, and four more that have left it, next to be read.
  // A byte that finds the ring full still goes in and moves `write_` on, so it replaces the oldest,
  // and bytes come out late from then on, until the FIFO is reset.
  std::array<std::uint8_t, 128> ring_{};
  std::size_t write_ = 0;
  std::size_t read_ = 0;
  std::size_t ring_count_ = 0;
  std::deque<std::uint8_t> front_;
  std::deque<std::uint8_t> incoming_;  // From the host, not yet arrived.
  bool timed_out_ = false;

  Register* raw_ = nullptr;
  Register* enable_ = nullptr;
  Register* divider_ = nullptr;
  Register* conf0_ = nullptr;
  Register* conf1_ = nullptr;
  Register* timeout_ = nullptr;
  Register* hardware_flow_ = nullptr;
  Register* software_flow_ = nullptr;
  Register* flow_limits_ = nullptr;
  Register* break_bits_ = nullptr;
  Register* idle_bits_ = nullptr;
  Register* rs485_ = nullptr;
  Register* command_before_ = nullptr;
  Register* command_after_ = nullptr;
  Register* command_gap_ = nullptr;
  Register* command_ = nullptr;
  Register* sleep_conf_ = nullptr;
  Register* wake_first_ = nullptr;
  Register* wake_rest_ = nullptr;
  Register* clocks_ = nullptr;
  Settings now_{};

  Event sent_;
  Event arrived_;
  Event sample_;
  Event idle_;
  Event command_found_;
};

}  // namespace fluffy::esp32c6
