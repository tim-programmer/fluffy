// SPDX-License-Identifier: Apache-2.0
#include "board/generic_board.hpp"

#include <stdexcept>
#include <utility>

namespace fluffy {

GenericBoard::GenericBoard(Options options) : reset_([this] { reset(); }) {
  if (options.cores == 0 || options.cores > kMaxCores) {
    throw std::invalid_argument("the board can have 1 to 8 cores");
  }
  std::vector<CoreControl::Core> cores;
  for (unsigned i = 0; i < options.cores; ++i) {
    cpus_.push_back(std::make_unique<Cpu>(options.core));
    cores.push_back({cpus_.back().get(), system_.add_master(*cpus_.back(), {.held = i != 0})});
  }
  system_.map_all(kFlash, options.flash_size,
                  system_.add_device<Memory>(options.flash_size,
                                             Memory::Options{.writable = false, .fill = 0xFF}));
  system_.map_all(
      kRam, options.ram_size,
      system_.add_device<Memory>(options.ram_size, Memory::Options{.banks = options.ram_banks}));
  uart_ = &system_.add_device<Uart>(std::move(options.uart_output));
  system_.map_all(kUart, 0x1000, *uart_);
  control_ = &system_.add_device<CoreControl>(std::move(cores), kCoreIrq);
  system_.map_all(kCoreControl, 0x1000, *control_);

  // The first core handles the UART.
  uart_->receive_irq.connect(
      [this](bool level) { cpu().set_irq(kUartReceiveIrq, level, system_.now()); });
  uart_->transmit_irq.connect(
      [this](bool level) { cpu().set_irq(kUartTransmitIrq, level, system_.now()); });
  for (unsigned i = 0; i < options.cores; ++i) {
    cpu(i).use_direct_memory(system_.direct_memory(port(i)), options.direct_memory);
    cpu(i).connect({.wake = [this, i] { system_.wake(port(i)); },
                    .breakpoint =
                        [this, i](std::uint32_t comment) {
                          return on_breakpoint && on_breakpoint(i, comment);
                        },
                    .system_reset = [this] { system_.schedule(reset_, 1); },
                    .send_event =
                        [this, i] {
                          for (unsigned other = 0; other < cpus_.size(); ++other) {
                            if (other != i) cpu(other).receive_event(system_.now());
                          }
                        }});
  }
}

void GenericBoard::reset() {
  uart_->reset();
  control_->restart();
}

}  // namespace fluffy
