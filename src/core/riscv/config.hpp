// SPDX-License-Identifier: Apache-2.0
// Options for an RV32 hart. See docs/DESIGN-RISCV.md.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/bus.hpp"
#include "core/riscv/vendor.hpp"

namespace fluffy::riscv {

// Extensions beyond RV32I, as their bits in misa.
enum Extension : std::uint32_t {
  kA = 1U << ('A' - 'A'),  // Atomics
  kC = 1U << ('C' - 'A'),  // Compressed instructions
  kM = 1U << ('M' - 'A'),  // Multiplication and division
};
inline constexpr std::uint32_t kKnownExtensions = kA | kC | kM;

// What the hart is beyond its extensions: its CSRs, privilege modes and the choices the
// architecture leaves to an implementation.
enum class Profile : std::uint8_t {
  // Machine mode only, the standard CSRs and counters, misaligned accesses trap.
  Generic,
  // The ESP32-C6 high-performance CPU, RV32IMAC with user mode, as measured on revision
  // v0.1: see hw/esp32c6. Misaligned accesses complete, ECALL and EBREAK put their own
  // instruction bits in mtval, and there are no standard counters.
  Esp32C6Hp,
  // The ESP32-C6's low-power core, an Ibex with atomics, as measured on the same chip. It has a
  // prefetch buffer, and one port for instructions and data: see lp_core.cpp.
  Esp32C6Lp,
};

struct Config {
  Profile profile = Profile::Generic;
  std::uint32_t extensions = kM | kC;
  Addr reset_pc = 0;
  std::uint32_t hart_id = 0;  // As mhartid has it.
  // Vendors' extensions, in any order, each of which must outlive the hart. Null for none.
  std::array<const VendorExtension*, 4> vendor{};
};

// The ESP32-C6 HP CPU's configuration.
[[nodiscard]] constexpr Config esp32c6_hp(Addr reset_pc = 0x4000'0000) {
  return {.profile = Profile::Esp32C6Hp, .extensions = kM | kA | kC, .reset_pc = reset_pc};
}

// The ESP32-C6 LP core's.
[[nodiscard]] constexpr Config esp32c6_lp(Addr reset_pc = 0x5000'0080) {
  return {.profile = Profile::Esp32C6Lp,
          .extensions = kM | kA | kC,
          .reset_pc = reset_pc,
          .hart_id = 1};
}

// A profile's configuration, by the name that board files and the C interface use, or nothing if
// there is no such profile.
[[nodiscard]] std::optional<Config> profile_named(std::string_view name);
[[nodiscard]] std::string_view profile_name(Profile profile);

// Makes the list of extensions all that the hart has beyond RV32I. Returns an empty string, or
// what is wrong with the list.
[[nodiscard]] std::string set_extensions(Config& config, const std::vector<std::string>& names);

// Returns an empty string if the hart can be built with these options, otherwise
// a description of the first problem found.
[[nodiscard]] std::string_view validate(const Config& config) noexcept;

}  // namespace fluffy::riscv
