// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "system/peripheral.hpp"

namespace fluffy {

// A simple bank of 32 externally driven input pins and 32 output pins.
class Gpio final : public Peripheral {
 public:
  explicit Gpio(std::uint32_t wait_states)
      : Peripheral(wait_states),
        input_(
            add_register({.name = "IN", .offset = 0, .fields = {{0, 32, FieldAccess::ReadOnly}}})) {
    add_register({.name = "OUT", .offset = 4});
  }

  void drive(std::uint32_t value, std::uint32_t mask) {
    input_.set((input_.value() & ~mask) | (value & mask));
  }

 private:
  Register& input_;
};

}  // namespace fluffy
