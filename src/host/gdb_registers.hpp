// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/core_view.hpp"

namespace fluffy {

// The registers GDB sees of one type of core, as GDB numbers them. The core given to read() and
// write() must be of that type.
class GdbRegisters {
 public:
  virtual ~GdbRegisters() = default;

  // The target description, in GDB's XML.
  [[nodiscard]] const std::string& description() const { return description_; }
  // Registers below this number travel together in g and G packets. Any others are only read and
  // written one at a time.
  [[nodiscard]] virtual unsigned general() const = 0;
  // In bytes: 4 or 8, or 0 if there is no such register.
  [[nodiscard]] virtual std::size_t size(unsigned number) const = 0;
  // Nothing if there is no such register.
  [[nodiscard]] virtual std::optional<std::uint64_t> read(const CoreView& core, unsigned number,
                                                          Cycle now) const = 0;
  // False if it cannot be written. The core must be between instructions.
  virtual bool write(const CoreView& core, unsigned number, std::uint64_t value,
                     Cycle now) const = 0;
  // The order in which to write the general registers when all of them are.
  [[nodiscard]] virtual std::vector<unsigned> write_order() const = 0;

 protected:
  std::string description_;
};

// For these cores: at least one, and all of one architecture.
[[nodiscard]] std::unique_ptr<GdbRegisters> gdb_registers(const std::vector<CoreView>& cores);

}  // namespace fluffy
