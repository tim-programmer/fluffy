// SPDX-License-Identifier: Apache-2.0
//
// Base class for memory-mapped peripherals. Registers are declared as data, and code
// is needed only for those with side effects. See tests/sample_timer.hpp.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "system/device.hpp"

namespace fluffy {

enum class FieldAccess : std::uint8_t {
  ReadWrite,
  ReadOnly,   // Writes are ignored.
  WriteOnly,  // Reads as zero. Handlers can still see the value.
  WriteOneToClear,
  WriteOneToSet,
  ReadToClear,  // Writes are ignored.
};

struct Field {
  unsigned lsb = 0;
  unsigned width = 1;
  FieldAccess access = FieldAccess::ReadWrite;
};

struct RegisterSpec {
  std::string name;
  std::uint32_t offset = 0;
  std::uint32_t reset = 0;
  AccessSize size = AccessSize::Word;
  // Bits outside every field keep their reset value. With no fields at all, the whole
  // register is read-write.
  std::vector<Field> fields{};
  bool privileged_only = false;
  bool secure_only = false;
};

class Register {
 public:
  // Returns what the master reads, given the stored value. Runs before any
  // read-to-clear fields are cleared.
  using ReadHandler = std::function<std::uint32_t(std::uint32_t stored)>;
  // Runs after the stored value is updated. `written` is the raw data in register
  // position, zero in any bytes that were not written.
  using WriteHandler = std::function<void(std::uint32_t written, std::uint32_t previous)>;

  explicit Register(RegisterSpec spec);

  Register& on_read(ReadHandler handler);
  Register& on_write(WriteHandler handler);

  [[nodiscard]] const RegisterSpec& spec() const { return spec_; }
  // Direct access for the peripheral itself, ignoring access types.
  [[nodiscard]] std::uint32_t value() const { return value_; }
  void set(std::uint32_t value) {
    const unsigned bits = static_cast<unsigned>(spec_.size) * 8;
    value_ = bits == 32 ? value : value & ((1U << bits) - 1);
  }

 private:
  friend class Peripheral;
  std::uint32_t read(std::uint32_t lanes);
  void write(std::uint32_t data, std::uint32_t lanes);

  RegisterSpec spec_;
  std::uint32_t value_;
  std::uint32_t read_write_ = 0;
  std::uint32_t write_only_ = 0;
  std::uint32_t one_to_clear_ = 0;
  std::uint32_t one_to_set_ = 0;
  std::uint32_t read_to_clear_ = 0;
  ReadHandler read_handler_;
  WriteHandler write_handler_;
};

class Peripheral : public Device {
 public:
  // Accesses that cross a register boundary, or lack the required privilege or security,
  // fault. Narrow accesses within a register work. Those that miss every register follow
  // the policy for unmodelled registers.
  DeviceResponse access(const BusRequest& request) final;

  // Restores every register's reset value, clears any storage for unmodelled registers, then
  // calls on_reset().
  void reset();

  // For devices that take longer to write than to read.
  void set_write_wait_states(std::uint32_t wait_states) { write_wait_states_ = wait_states; }

  // While silent, every read gives zero and writes are ignored, as for a device whose bus clock is
  // off.
  void set_silent(bool silent) { silent_ = silent; }

  // What accesses that miss every register do. The default is a fault. Storage covers the
  // first `span` bytes; beyond that, misses fault.
  void set_unmodelled(Unmodelled policy, std::uint32_t span = 0x1000);

 protected:
  explicit Peripheral(std::uint32_t wait_states = 0)
      : wait_states_(wait_states), write_wait_states_(wait_states) {}

  // For use in constructors. The reference stays valid for the peripheral's life.
  // Throws std::invalid_argument if the register is malformed or overlaps another.
  Register& add_register(RegisterSpec spec);

  virtual void on_reset() {}

  // The register with this name, or null.
  [[nodiscard]] Register* find_register(std::string_view name);

  // The access being handled, for handlers that need to know which master made it, or how.
  [[nodiscard]] const BusRequest& request() const { return request_; }
  // Makes the access being handled take this many of its master's cycles longer.
  void wait(std::uint32_t cycles) { more_waits_ += cycles; }

 private:
  DeviceResponse miss(const BusRequest& request, DeviceResponse response);

  std::vector<std::unique_ptr<Register>> registers_;  // Sorted by offset.
  std::uint32_t wait_states_;
  std::uint32_t write_wait_states_;
  Unmodelled unmodelled_ = Unmodelled::Fault;
  std::vector<std::uint8_t> storage_;
  bool silent_ = false;
  BusRequest request_{};
  std::uint32_t more_waits_ = 0;
};

// A peripheral whose registers are added from outside, such as from an SVD file. With no
// behaviour added, it is a stub that holds what is written to it.
class RegisterBlock : public Peripheral {
 public:
  explicit RegisterBlock(std::uint32_t wait_states = 0) : Peripheral(wait_states) {}

  using Peripheral::add_register;
  using Peripheral::find_register;
};

}  // namespace fluffy
