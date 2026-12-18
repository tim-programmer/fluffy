// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <utility>

#include "system/device.hpp"

namespace fluffy {

// A device made of two functions, for simple models and for ones written for emulators
// with this style of interface. Offsets are from the start of the device, and values are
// in the low bits. A missing function reads as zero, or ignores writes.
//
// These functions cannot report a fault, and are not told who is asking. Use Peripheral
// for registers with interrupts, timing or access rules.
class CallbackDevice final : public Device {
 public:
  using Read = std::function<std::uint64_t(std::uint64_t offset, unsigned size)>;
  using Write = std::function<void(std::uint64_t offset, unsigned size, std::uint64_t value)>;
  using Access = std::function<DeviceResponse(const BusRequest& request)>;

  CallbackDevice(Read read, Write write, std::uint32_t wait_states = 0)
      : read_(std::move(read)), write_(std::move(write)), wait_states_(wait_states) {}

  explicit CallbackDevice(Access handler, std::uint32_t wait_states = 0)
      : handler_(std::move(handler)), wait_states_(wait_states) {}

  DeviceResponse access(const BusRequest& request) override {
    if (handler_) {
      DeviceResponse response = handler_(request);
      if (response.wait_states == 0) response.wait_states = wait_states_;
      const auto size = static_cast<unsigned>(request.size);
      if (!request.write && size < 4) response.data &= (1U << (size * 8)) - 1;
      return response;
    }
    DeviceResponse response{.wait_states = wait_states_};
    const auto size = static_cast<unsigned>(request.size);
    if (request.write) {
      if (write_) write_(request.addr, size, request.data);
    } else if (read_) {
      // Keep the promise that data above the access size is zero.
      const std::uint64_t mask = (std::uint64_t{1} << (size * 8)) - 1;
      response.data = static_cast<std::uint32_t>(read_(request.addr, size) & mask);
    }
    return response;
  }

 private:
  Read read_;
  Write write_;
  Access handler_;
  std::uint32_t wait_states_;
};

}  // namespace fluffy
