// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>

#include "board/uart.hpp"
#include "core/cpu.hpp"
#include "system/system.hpp"

namespace fluffy {

// One core with flash, RAM and a UART. The addresses match Arm's MPS2 boards, so the
// same image also runs on other emulators of those.
class GenericBoard {
 public:
  static constexpr Addr kFlash = 0x0000'0000;
  static constexpr Addr kRam = 0x2000'0000;
  static constexpr Addr kUart = 0x4000'4000;
  static constexpr unsigned kUartReceiveIrq = 0;
  static constexpr unsigned kUartTransmitIrq = 1;

  struct Options {
    CoreConfig core{};
    std::uint32_t flash_size = 4U << 20;
    std::uint32_t ram_size = 4U << 20;
    std::function<void(char)> uart_output = [](char) {};
    // For comparing the optimised paths with the plain one.
    Cpu::Direct direct_memory = Cpu::Direct::CodeAndData;
  };

  explicit GenericBoard(Options options);

  // Handles BKPT instructions, for semihosting.
  std::function<bool(std::uint32_t comment)> on_breakpoint;

  [[nodiscard]] System& system() { return system_; }
  [[nodiscard]] Cpu& cpu() { return cpu_; }
  [[nodiscard]] Uart& uart() { return *uart_; }
  [[nodiscard]] PortId port() const { return port_; }

 private:
  Cpu cpu_;
  System system_;
  PortId port_;
  Uart* uart_;
  Event reset_;
};

}  // namespace fluffy
