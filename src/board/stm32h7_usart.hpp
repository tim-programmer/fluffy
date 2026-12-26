// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>

#include "board/serial_port.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy {

// A USART or UART of ST's STM32H7, for asynchronous characters of 7 to 9 bits, with or without the
// FIFOs, and with requests for DMA. The registers are as in RM0433 section 48.8, and what that
// leaves open as hw/stm32h723/requests.c found on an STM32H723.
//
// Not modelled: the synchronous, LIN, IrDA and smartcard modes, automatic baud rate detection,
// mute mode, breaks, and the RTS, CTS and DE lines.
class Stm32h7Usart final : public Peripheral, public SerialPort {
 public:
  // `clock_cycles` is how many of the core's cycles one of its kernel clock takes.
  Stm32h7Usart(std::string name, Output output, std::uint32_t clock_cycles,
               std::uint32_t wait_states = 0);

  void receive(std::string_view text) override;

  Signal interrupt;
  Signal receive_request;  // For DMA.
  Signal transmit_request;

  std::function<void(const std::string&)> log;  // For what is not modelled.

 private:
  static constexpr unsigned kFifo = 16;

  void on_reset() override;
  void controlled(std::uint32_t previous);
  void write(std::uint32_t character);
  std::uint32_t read();
  void next_character();
  void next_arrival();
  void sent();
  void arrived();
  void took(std::uint32_t character);
  void silent();
  void timed_out();

  void update();
  void stop();
  [[nodiscard]] bool on(std::uint32_t bit) const { return (cr1_.value() & bit) != 0; }
  [[nodiscard]] bool fifo() const;
  [[nodiscard]] unsigned capacity() const { return fifo() ? kFifo : 1; }
  [[nodiscard]] std::uint32_t status() const;
  [[nodiscard]] std::uint32_t data_mask() const;
  [[nodiscard]] std::uint64_t half_bits() const;  // Of a character.
  [[nodiscard]] Cycle cycles(std::uint64_t half_bits) const;

  std::string name_;
  std::uint32_t clock_cycles_;
  std::deque<char> incoming_;           // From the host.
  std::deque<std::uint32_t> transmit_;  // The FIFO, or the one register.
  std::deque<std::uint32_t> receive_;
  std::uint32_t last_ = 0;  // What RDR reads when there is nothing in it.
  std::uint32_t shifting_ = 0;
  std::uint32_t flags_ = 0;  // Those of ISR that stay until they are cleared.
  bool preamble_ = false;    // An idle frame goes first.
  std::uint32_t block_ = 0;  // Characters that came in, for EOBF.
  Cycle enabled_ = 0;
  Cycle started_ = 0;  // When the character that is sent did.
  bool said_ = false;
  Register& cr1_;
  Register& cr2_;
  Register& cr3_;
  Register& brr_;
  Register& rtor_;
  Register& presc_;
  Event transmit_done_;
  Event receive_done_;
  Event idle_;
  Event timeout_;
};

}  // namespace fluffy
