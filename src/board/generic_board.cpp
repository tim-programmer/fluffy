// SPDX-License-Identifier: Apache-2.0
#include "board/generic_board.hpp"

#include <utility>

namespace fluffy {

GenericBoard::GenericBoard(Options options)
    : cpu_(options.core), port_(system_.add_master(cpu_)), reset_([this] {
        uart_->reset();
        system_.hold(port_);
        system_.release(port_);
      }) {
  system_.map(port_, kFlash, options.flash_size,
              system_.add_device<Memory>(options.flash_size,
                                         Memory::Options{.writable = false, .fill = 0xFF}));
  system_.map(port_, kRam, options.ram_size, system_.add_device<Memory>(options.ram_size));
  uart_ = &system_.add_device<Uart>(std::move(options.uart_output));
  system_.map(port_, kUart, 0x1000, *uart_);

  uart_->receive_irq.connect(
      [this](bool level) { cpu_.set_irq(kUartReceiveIrq, level, system_.now()); });
  uart_->transmit_irq.connect(
      [this](bool level) { cpu_.set_irq(kUartTransmitIrq, level, system_.now()); });
  cpu_.use_direct_memory(system_.direct_memory(port_), options.direct_memory);
  cpu_.connect(
      {.wake = [this] { system_.wake(port_); },
       .breakpoint =
           [this](std::uint32_t comment) { return on_breakpoint && on_breakpoint(comment); },
       .system_reset = [this] { system_.schedule(reset_, 1); },
       .send_event = {}});
}

}  // namespace fluffy
