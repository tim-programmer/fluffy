// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/bus.hpp"

namespace fluffy {

class System;

struct DeviceResponse {
  std::uint32_t data = 0;
  bool fault = false;
  std::uint32_t wait_states = 0;
};

// Anything that answers bus requests. `addr` in the request is an offset from the
// start of the device. The system guarantees that requests are aligned and that
// data above the access size is zero.
class Device {
 public:
  Device() = default;
  virtual ~Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  virtual DeviceResponse access(const BusRequest& request) = 0;

  // Plain memory can return a window over its whole contents, with base zero.
  virtual DirectWindow direct() { return {}; }

  // Host access for loaders and debuggers: no side effects and no time passes.
  // Returns false if the range is not plain memory.
  virtual bool debug_read(std::uint32_t /*offset*/, std::span<std::uint8_t> /*out*/) {
    return false;
  }
  virtual bool debug_write(std::uint32_t /*offset*/, std::span<const std::uint8_t> /*in*/) {
    return false;
  }

 protected:
  // Called once, when the device is added to a system.
  virtual void attached() {}
  [[nodiscard]] System& system() const { return *system_; }
  // Splits the device into banks that can be accessed at the same time. Consecutive words are
  // in different banks. `count` must be a power of two, up to 256.
  void set_banks(std::size_t count) { arbiters_.assign(count, {}); }

 private:
  friend class System;
  System* system_ = nullptr;
  std::vector<Arbiter> arbiters_ = std::vector<Arbiter>(1);  // Owned by the system.
};

// RAM, or ROM and flash when not writable. Debug writes always succeed.
class Memory final : public Device {
 public:
  struct Options {
    bool writable = true;
    std::uint32_t wait_states = 0;
    std::uint8_t fill = 0;
    std::size_t banks = 1;  // See Device::set_banks.
  };

  // `size` must be a non-zero multiple of four.
  explicit Memory(std::uint32_t size) : Memory(size, Options{}) {}
  Memory(std::uint32_t size, Options options);

  DeviceResponse access(const BusRequest& request) override;
  DirectWindow direct() override;
  bool debug_read(std::uint32_t offset, std::span<std::uint8_t> out) override;
  bool debug_write(std::uint32_t offset, std::span<const std::uint8_t> in) override;

 private:
  [[nodiscard]] bool contains(std::uint64_t offset, std::uint64_t size) const {
    return offset + size <= bytes_.size();
  }

  void touch(std::uint32_t offset, std::size_t size);

  std::vector<std::uint8_t> bytes_;
  std::vector<std::uint32_t> versions_;
  Options options_;
};

}  // namespace fluffy
