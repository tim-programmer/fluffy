// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "core/cpu.hpp"
#include "system/system.hpp"

namespace fluffy {

// Arm semihosting: lets firmware print and exit through BKPT 0xAB. Firmware may be
// hostile, so it cannot open host files. Only the console is available.
class Semihosting {
 public:
  using Output = std::function<void(std::string_view)>;

  Semihosting(System& system, Output output) : system_(system), output_(std::move(output)) {}

  // Handles a BKPT by the core on the given port. Returns false if it is not a semihosting
  // call.
  bool handle(Cpu& cpu, PortId port, std::uint32_t comment);

  // Set once the firmware has exited, which also stops the system.
  [[nodiscard]] std::optional<std::uint32_t> exit_code() const { return exit_code_; }
  void reset() {
    exit_code_.reset();
    features_position_ = 0;
  }

 private:
  bool guest_read(Addr addr, std::span<std::uint8_t> out) const;
  bool guest_write(Addr addr, std::span<const std::uint8_t> in) const;
  std::uint32_t call(std::uint32_t operation, std::uint32_t parameter);
  std::optional<std::uint32_t> argument(std::uint32_t block, unsigned index);
  std::uint32_t open(std::uint32_t block);
  std::uint32_t write(std::uint32_t block);
  std::uint32_t read(std::uint32_t block);
  void exit(std::uint32_t code);

  System& system_;
  const Cpu* cpu_ = nullptr;  // The core making the current call.
  PortId port_{};             // Of the core making the call.
  Output output_;
  std::optional<std::uint32_t> exit_code_;
  std::size_t features_position_ = 0;
};

}  // namespace fluffy
