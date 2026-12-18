// SPDX-License-Identifier: Apache-2.0
//
// Reads CMSIS-SVD files (https://open-cmsis-pack.github.io/svd-spec/) into register
// declarations, so that a vendor peripheral starts as a complete stub.
#pragma once

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/bus.hpp"
#include "system/peripheral.hpp"

namespace fluffy {

struct SvdInterrupt {
  std::string name;
  unsigned number = 0;
};

struct SvdPeripheral {
  std::string name;
  std::string description;
  Addr base = 0;
  std::uint32_t size = 0x1000;  // To the end of the last address block.
  std::vector<SvdInterrupt> interrupts;
  // Sorted by offset. Registers in clusters are named CLUSTER.REGISTER, and those in arrays
  // have the index in place of %s.
  std::vector<RegisterSpec> registers;
  // Registers that could not be used, such as those that overlap others, with why.
  std::vector<std::string> skipped;
};

struct SvdDevice {
  std::string name;
  std::vector<SvdPeripheral> peripherals;

  [[nodiscard]] const SvdPeripheral* find(std::string_view name) const;
};

class SvdError : public std::runtime_error {
 public:
  SvdError(int line, const std::string& message, const std::string& file = "svd")
      : std::runtime_error(file + (line > 0 ? ":" + std::to_string(line) : "") + ": " + message),
        line_(line),
        message_(message) {}
  [[nodiscard]] int line() const { return line_; }
  [[nodiscard]] const std::string& message() const { return message_; }

 private:
  int line_;
  std::string message_;
};

// Throw SvdError if the file cannot be read or is not valid.
[[nodiscard]] SvdDevice parse_svd(std::string_view text);
[[nodiscard]] SvdDevice load_svd(const std::filesystem::path& file);

// A C header declaring the peripheral's registers for the model interface in
// include/fluffy/model.h, with names prefixed by `prefix`.
[[nodiscard]] std::string svd_to_c(const SvdPeripheral& peripheral, std::string_view prefix);

}  // namespace fluffy
