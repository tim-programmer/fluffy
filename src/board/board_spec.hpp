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
#include "core/riscv/config.hpp"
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
  bool privileged_only = false;    // See kPrivilegedOnly.
  int line = 0;                    // In the board file.
  std::vector<unsigned> visible_to = {};  // The cores that have it in their map. Empty for all.
  std::vector<unsigned> core_wait_states = {};  // For each core, if not all `wait_states`.
  std::vector<Addr> aliases = {};  // Further addresses where the same memory appears.
};

struct PeripheralSpec {
  std::string name;
  std::string type;  // uart, gpio, core-control, registers, svd or model, or one the host adds.
  Addr base = 0;
  std::uint32_t size = 0x1000;
  // Interrupt lines for the peripheral's outputs, in order, raised on each listed core.
  std::vector<unsigned> irqs;
  std::vector<unsigned> cores{0};
  // The inputs of the board's DMA request multiplexer for its requests, in order.
  std::vector<unsigned> dma_requests{};
  // How many of the core's cycles the peripheral's own clock takes, if it has one.
  std::uint32_t clock_cycles = 1;
  std::vector<Addr> aliases;  // Further addresses where the same registers appear.
  std::optional<Unmodelled> unmodelled;  // Otherwise the board's default.
  std::uint32_t wait_states = 0;
  std::optional<std::uint32_t> write_wait_states{};  // The same, unless given.
  bool privileged_only = false;  // See kPrivilegedOnly.
  std::vector<unsigned> visible_to{};  // The cores that have it in their map. Empty for all.
  // For each core, if they differ. Both or neither are given.
  std::vector<unsigned> core_wait_states{};
  std::vector<unsigned> core_write_wait_states{};
  // For svd: the file, relative to the board file, and the peripheral's name in it.
  std::string svd;
  std::string svd_peripheral;
  // For model: the shared library, relative to the board file, and options passed to it.
  std::string library;
  std::string options;
  // Anything else in the peripheral's table, for types the host adds.
  toml::Value table{toml::Table{}, 0};
};

// An RV32 hart, from a [core] table with type = "riscv32".
struct RiscvCoreSpec {
  riscv::Config config{};
  // Start at the ELF's entry address, which the host gives through Board::set_entry. Otherwise
  // start at config.reset_pc.
  bool elf_entry = true;
  // Does nothing until something releases it. Not for the first hart.
  bool held = false;
  // How many of the first hart's cycles one of this hart's takes. The first's is 1.
  std::uint32_t clock_divider = 1;
};

// What a board file describes. See docs/BOARDS.md.
struct BoardSpec {
  std::string name;
  CoreConfig core{};  // The first cores'.
  unsigned cores = 1;  // How many have it.
  // Cores after those, each with its own configuration, from further [[core]] tables.
  std::vector<CoreConfig> other_cores;
  // In place of the Arm cores, RV32 harts. The first one's clock is the system's.
  std::vector<RiscvCoreSpec> harts;
  std::vector<MemorySpec> memories;
  std::vector<PeripheralSpec> peripherals;
  Unmodelled unmapped = Unmodelled::Fault;    // Storage is not allowed here.
  Unmodelled unmodelled = Unmodelled::Fault;  // Default for peripherals.
  std::filesystem::path directory;            // For relative paths in the file.
};

[[nodiscard]] inline unsigned core_count(const BoardSpec& spec) {
  if (!spec.harts.empty()) return static_cast<unsigned>(spec.harts.size());
  return spec.cores + static_cast<unsigned>(spec.other_cores.size());
}
[[nodiscard]] inline const CoreConfig& core_config(const BoardSpec& spec, unsigned core) {
  return core < spec.cores ? spec.core : spec.other_cores.at(core - spec.cores);
}

// How many external interrupts a core has: for an RV32 hart, its mip lines, or for the first hart
// of a board with an ESP32-C6's interrupt matrix, that matrix's sources.
[[nodiscard]] unsigned interrupt_count(const BoardSpec& spec, unsigned core);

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
