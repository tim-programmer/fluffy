// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/cpu.hpp"
#include "system/peripheral.hpp"
#include "system/system.hpp"

namespace fluffy {

// Lets the cores of a generic board tell themselves apart, start and stop each other, and
// interrupt each other. There is no standard for this, so the layout is our own:
//
//   0x00       ID       Number of the core that reads it.
//   0x04       COUNT    Number of cores.
//   0x08       PENDING  One bit per core whose interrupt is raised. Write ones to raise.
//   0x0C       CLEAR    Write ones to lower the interrupts of those cores.
//   0x20 + 8n  VECTORS  Address of the vector table that core n starts with. As in VTOR, the
//                       low seven bits are ignored.
//   0x24 + 8n  RUN      Writing 1 resets and starts core n, and 0 stops it.
class CoreControl final : public Peripheral {
 public:
  struct Core {
    Cpu* cpu;
    PortId port;
  };
  // Ports must be numbered in the order of the cores, from zero.
  CoreControl(std::vector<Core> cores, unsigned irq, std::uint32_t wait_states = 0);

  // Back to only the first core running, as after power-on, from the given reset vector tables.
  void restart(Addr vectors);
  void restart(std::span<const Addr> vectors);

 private:
  void raise(std::uint32_t mask, bool level);

  std::vector<Core> cores_;
  unsigned irq_;
  Register* pending_ = nullptr;
  std::vector<Register*> vectors_;
  std::vector<Register*> run_;
};

}  // namespace fluffy
