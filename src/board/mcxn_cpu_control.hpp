// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "core/cpu.hpp"
#include "system/peripheral.hpp"
#include "system/system.hpp"

namespace fluffy {

// The part of the SYSCON of NXP's MCXN94x that starts and stops the second core, CPU1, as
// NXP's device headers describe it and an MCXN947 behaves (hw/captures/mcxn947-dual.txt).
// Mapped at SYSCON's base, it models three registers:
//
//   0x800  CPUCTRL  Bit 3 enables CPU1's clock, and bit 5 holds it in reset. A write changes
//                   them only with 0xC0C4 in the top half, which reads as zero. CPU1 runs
//                   while its clock is on and it is not held, from reset when it starts.
//   0x804  CPBOOT   The vector table CPU1 starts with. The low seven bits read as zero.
//   0x80C  CPUSTAT  Bit 0 or 1: CPU0 or CPU1 is asleep. Bit 2 or 3: it is locked up.
//
// The rest of SYSCON is left to the board's policy for unmodelled registers.
class McxnCpuControl final : public Peripheral {
 public:
  McxnCpuControl(Cpu& cpu0, Cpu& cpu1, PortId cpu1_port, std::uint32_t wait_states = 0);

 private:
  void on_reset() override;
  void update(std::uint32_t previous);

  Cpu& cpu0_;
  Cpu& cpu1_;
  PortId cpu1_port_;
  Register* control_ = nullptr;
  Register* boot_ = nullptr;
};

}  // namespace fluffy
