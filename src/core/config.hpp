// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace fluffy {

enum class CoreType : std::uint8_t { CortexM0Plus, CortexM4, CortexM33, CortexM7 };

// How a system's implementation-defined attribution unit (IDAU) marks memory for a core with
// the Security extension. The core's SAU can make an address more secure, never less.
enum class Security : std::uint8_t { NonSecure, NonSecureCallable, Secure, Exempt };
struct IdauRegion {
  std::uint32_t base = 0;
  std::uint64_t size = 0;
  Security security = Security::NonSecure;
  int number = -1;  // Reported by TT as IREGION, or -1 for none.
};

// Implementation options for one core. Cores in the same system may differ.
struct CoreConfig {
  CoreType type = CoreType::CortexM0Plus;
  bool mpu = false;
  bool fpu = false;
  bool dsp = false;  // Always present on the M4 and M7, so must be set there.
  bool trustzone = false;
  // M33 only: coprocessors 0 to 7 on the coprocessor interface, one bit each, and those of
  // them whose instructions are custom instructions (CDE) instead. CPACR and NSACR keep the
  // bits of these alone. One without a Coprocessor attached is present but not modelled.
  std::uint8_t coprocessors = 0;
  std::uint8_t custom_instructions = 0;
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
  unsigned mpu_regions = 8;  // With an MPU. The M7 may have 16.
  // M7 only: the bytes of its caches, 4 to 64 KB each, or zero for none. Firmware can find
  // them, turn them on and maintain them, but data and cycles are the same as with them off.
  std::uint32_t instruction_cache = 0;
  std::uint32_t data_cache = 0;
  // M7 only: the wait states of the flash at 0x08000000, or -1 if it takes no time of its own.
  int flash_wait_states = -1;
  // M7 only: how many cycles of the core one of the AXI bus takes, 1 or 2.
  unsigned bus_divider = 1;
  std::uint32_t vector_table = 0;  // VTOR at reset.
  std::uint32_t cpuid = 0;         // Non-zero overrides CPUID (0xE000ED00).
  std::uint32_t systick_calib = 0; // Value returned by SYST_CALIB (0xE000E01C).
  // M0+ only: the single-cycle I/O port. Single loads and stores there take one cycle, not
  // two. A size of zero means there is none.
  std::uint32_t io_port_base = 0;
  std::uint32_t io_port_size = 0;
  // With the Security extension: the IDAU. Addresses in no region are Non-secure, and in no
  // IDAU region. 0xE0000000 to 0xEFFFFFFF is always exempt from attribution.
  std::vector<IdauRegion> idau{};
};

// Returns an empty string if the core can be built with these options, otherwise
// a description of the first problem found.
[[nodiscard]] std::string_view validate(const CoreConfig& config) noexcept;

// The number of priority bits, with zero replaced by the core's usual number.
[[nodiscard]] unsigned priority_bits(const CoreConfig& config) noexcept;

}  // namespace fluffy
