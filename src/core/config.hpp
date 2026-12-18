// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

namespace fluffy {

enum class CoreType : std::uint8_t { CortexM0Plus, CortexM4, CortexM33 };

// Implementation options for one core. Cores in the same system may differ.
struct CoreConfig {
  CoreType type = CoreType::CortexM0Plus;
  bool mpu = false;
  bool fpu = false;
  bool dsp = false;  // Always present on the M4, so must be set there.
  bool trustzone = false;
  bool coprocessors = false;
  bool custom_instructions = false;
  bool slow_multiplier = false;  // M0+ only: 32 cycles instead of 1.
  bool unprivileged = true;      // M0+ only: optional there, always present elsewhere.
  bool vtor = true;              // M0+ only: optional there, always present elsewhere.
  unsigned irq_count = 32;       // External interrupts.
  // Bits of each exception priority, from the top: 2 on the M0+, 3 to 8 elsewhere. Zero
  // means the usual number for the core: 2 on the M0+, 4 otherwise.
  unsigned priority_bits = 0;
  // M4 only: the bit-band regions at 0x22000000 and 0x42000000, which alias each bit of the
  // first megabyte of SRAM and of peripherals as a word.
  bool bitband = false;
  std::uint32_t vector_table = 0;  // VTOR at reset.
  // M0+ only: the single-cycle I/O port. Single loads and stores there take one cycle, not
  // two. A size of zero means there is none.
  std::uint32_t io_port_base = 0;
  std::uint32_t io_port_size = 0;
};

// Returns an empty string if the core can be built with these options, otherwise
// a description of the first problem found.
[[nodiscard]] std::string_view validate(const CoreConfig& config) noexcept;

// The number of priority bits, with zero replaced by the core's usual number.
[[nodiscard]] unsigned priority_bits(const CoreConfig& config) noexcept;

}  // namespace fluffy
