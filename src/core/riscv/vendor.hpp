// SPDX-License-Identifier: Apache-2.0
// Instructions of a vendor's own, which a hart runs without its decoder knowing of them.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "core/bus.hpp"

namespace fluffy::riscv {

// One 32-bit instruction in one of the four opcodes that the standard leaves to vendors: 0x0B,
// 0x2B, 0x5B and 0x7B. It reads up to two registers and writes one, and goes nowhere near memory,
// CSRs or the PC.
struct VendorInstruction {
  std::string_view name;
  // It is the instruction if `bits & mask == match`. The mask must cover the opcode.
  std::uint32_t mask = 0;
  std::uint32_t match = 0;
  std::uint8_t extra_cycles = 0;
  struct Operands {
    std::uint32_t bits = 0;  // The whole instruction.
    std::uint32_t rs1 = 0;   // The values of the registers in the usual two places.
    std::uint32_t rs2 = 0;
  };
  // Gives the value for the usual rd, or nothing for an illegal instruction.
  std::optional<std::uint32_t> (*execute)(const Operands& operands) = nullptr;
};

struct VendorExtension {
  std::string_view name;  // Starting with an x, as the standard asks.
  std::span<const VendorInstruction> instructions;
};

// A sample, `xfluffy`. Its one instruction, fluffy.rot, rotates rs1 right by the low five bits of
// rs2. An R-type instruction in opcode 0x0B, with zero in both function fields.
extern const VendorExtension kXfluffy;

// The extension that board files and the C interface know by this name, or null.
[[nodiscard]] const VendorExtension* vendor_extension(std::string_view name);

// Returns an empty string, or what is wrong with extensions used together.
[[nodiscard]] std::string_view validate(
    std::span<const VendorExtension* const> extensions) noexcept;

}  // namespace fluffy::riscv
