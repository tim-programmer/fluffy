// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include "core/bus.hpp"

namespace fluffy {

class System;

struct DeviceResponse {
  std::uint32_t data = 0;
  bool fault = false;
  std::uint32_t wait_states = 0;
  // Nothing is modelled at this address. The system reports it, and the device's policy
  // decides the rest of the response.
  bool unmodelled = false;
};

// What happens on access to a part of a device that is not modelled.
enum class Unmodelled : std::uint8_t {
  Fault,    // A bus error.
  Warn,     // Reported. Reads as zero, and writes are ignored.
  Storage,  // Silently behaves as plain read-write memory.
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
  void set_banks(std::size_t count) {
    if (system_ != nullptr) throw std::logic_error("banks cannot be changed after attachment");
    if (!std::has_single_bit(count) || count > DirectWindow::kPageSize / 4) {
      throw std::invalid_argument("the number of banks must be a power of two, up to 256");
    }
    arbiters_.assign(count, {});
  }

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
  // Memory owned by the host, which must outlive the device. `fill` is not used. If the host
  // changes it during a run, code already decoded from it may be used; write through
  // debug_write instead to avoid that.
  Memory(std::span<std::uint8_t> host, Options options);

  DeviceResponse access(const BusRequest& request) override;
  DirectWindow direct() override;
  bool debug_read(std::uint32_t offset, std::span<std::uint8_t> out) override;
  bool debug_write(std::uint32_t offset, std::span<const std::uint8_t> in) override;

 private:
  [[nodiscard]] bool contains(std::uint64_t offset, std::uint64_t size) const {
    return offset <= size_ && size <= size_ - offset;
  }

  void touch(std::uint32_t offset, std::size_t size);

  std::vector<std::uint8_t> owned_;
  std::uint8_t* data_;
  std::size_t size_;
  std::vector<std::uint32_t> versions_;
  Options options_;
};

}  // namespace fluffy
