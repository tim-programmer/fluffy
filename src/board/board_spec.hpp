// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "board/toml.hpp"
#include "core/config.hpp"
#include "system/device.hpp"
#include "system/system.hpp"

namespace fluffy {

struct MemorySpec {
  std::string name;
  Addr base = 0;
  std::uint32_t size = 0;
  bool writable = true;
  std::uint32_t wait_states = 0;
  std::uint8_t fill = 0;
  std::size_t banks = 1;
  std::uint8_t permissions = kPermitAll;
  int line = 0;                    // In the board file.
  std::vector<Addr> aliases = {};  // Further addresses where the same memory appears.
};

struct PeripheralSpec {
  std::string name;
  std::string type;  // uart, core-control, registers, svd or model, or one the host adds.
  Addr base = 0;
  std::uint32_t size = 0x1000;
  // Interrupt lines for the peripheral's outputs, in order, raised on each listed core.
  std::vector<unsigned> irqs;
  std::vector<unsigned> cores{0};
  std::optional<Unmodelled> unmodelled;  // Otherwise the board's default.
  std::uint32_t wait_states = 0;
  // For svd: the file, relative to the board file, and the peripheral's name in it.
  std::string svd;
  std::string svd_peripheral;
  // For model: the shared library, relative to the board file, and options passed to it.
  std::string library;
  std::string options;
  // Anything else in the peripheral's table, for types the host adds.
  toml::Value table{toml::Table{}, 0};
};

// What a board file describes. See docs/BOARDS.md.
struct BoardSpec {
  std::string name;
  CoreConfig core{};
  unsigned cores = 1;
  std::vector<MemorySpec> memories;
  std::vector<PeripheralSpec> peripherals;
  Unmodelled unmapped = Unmodelled::Fault;    // Storage is not allowed here.
  Unmodelled unmodelled = Unmodelled::Fault;  // Default for peripherals.
  std::filesystem::path directory;            // For relative paths in the file.
};

// A problem in a board file, shown as "file:line: message".
class BoardFileError : public std::runtime_error {
 public:
  BoardFileError(int line, const std::string& message, const std::string& file = "board")
      : std::runtime_error(file + (line > 0 ? ":" + std::to_string(line) : "") + ": " + message),
        line_(line),
        message_(message) {}
  [[nodiscard]] int line() const { return line_; }
  [[nodiscard]] const std::string& message() const { return message_; }

 private:
  int line_;
  std::string message_;
};

// Throws BoardFileError for anything not valid, including unknown keys.
[[nodiscard]] BoardSpec parse_board(std::string_view text, std::filesystem::path directory = {});
[[nodiscard]] BoardSpec load_board(const std::filesystem::path& file);

}  // namespace fluffy
