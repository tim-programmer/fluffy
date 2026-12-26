// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "system/peripheral.hpp"

namespace fluffy {

// DMAMUX1 of ST's STM32H7, which connects the peripherals' requests to the streams of DMA1 and
// DMA2. The registers are as in RM0433 section 17.6. Its synchronization and its own requests
// (the generators) are not modelled.
class Stm32h7Dmamux final : public Peripheral {
 public:
  static constexpr unsigned kChannels = 16;
  static constexpr unsigned kRequests = 128;

  explicit Stm32h7Dmamux(std::uint32_t wait_states = 0);

  // A peripheral's request, by its number in the manual's table. 0 is none.
  void request(unsigned number, bool level);

  // Told of a channel's output. Channels 0 to 7 are the streams of DMA1, and the rest those of
  // DMA2.
  std::function<void(unsigned channel, bool level)> on_request;
  std::function<void(const std::string&)> log;  // For what is not modelled.

 private:
  void on_reset() override;
  void update(unsigned channel);

  std::array<Register*, kChannels> channels_{};
  std::array<bool, kRequests> requests_{};
  std::array<bool, kChannels> outputs_{};
};

}  // namespace fluffy
