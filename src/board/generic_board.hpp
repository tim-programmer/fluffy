// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "board/core_control.hpp"
#include "board/uart.hpp"
#include "core/cpu.hpp"
#include "system/system.hpp"

namespace fluffy {

// One or more cores with flash, RAM and a UART. The addresses match Arm's MPS2 boards, so a
// single-core image also runs on other emulators of those. All cores share everything, and
// only the first one runs until it starts the others through CoreControl.
class GenericBoard {
 public:
  static constexpr Addr kFlash = 0x0000'0000;
  static constexpr Addr kRam = 0x2000'0000;
  static constexpr Addr kUart = 0x4000'4000;
  static constexpr Addr kCoreControl = 0x4001'F000;
  static constexpr unsigned kUartReceiveIrq = 0;
  static constexpr unsigned kUartTransmitIrq = 1;
  static constexpr unsigned kCoreIrq = 2;
  static constexpr unsigned kMaxCores = 8;

  struct Options {
    CoreConfig core{};
    unsigned cores = 1;
    std::uint32_t flash_size = 4U << 20;
    std::uint32_t ram_size = 4U << 20;
    std::size_t ram_banks = 1;  // See Device::set_banks.
    std::function<void(char)> uart_output = [](char) {};
    // For comparing the optimised paths with the plain one.
    Cpu::Direct direct_memory = Cpu::Direct::CodeAndData;
  };

  // Throws std::invalid_argument if the options are not valid.
  explicit GenericBoard(Options options);

  // Handles BKPT instructions, for semihosting.
  std::function<bool(unsigned core, std::uint32_t comment)> on_breakpoint;

  // Resets the whole board, as a core can through AIRCR.
  void reset();

  [[nodiscard]] System& system() { return system_; }
  [[nodiscard]] Cpu& cpu(unsigned core = 0) { return *cpus_.at(core); }
  [[nodiscard]] unsigned cores() const { return static_cast<unsigned>(cpus_.size()); }
  [[nodiscard]] Uart& uart() { return *uart_; }
  static constexpr PortId port(unsigned core = 0) { return PortId{core}; }

 private:
  std::vector<std::unique_ptr<Cpu>> cpus_;
  System system_;
  Uart* uart_ = nullptr;
  CoreControl* control_ = nullptr;
  Event reset_;
};

}  // namespace fluffy
