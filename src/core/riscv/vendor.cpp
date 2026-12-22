// SPDX-License-Identifier: Apache-2.0
#include "core/riscv/vendor.hpp"

#include <array>
#include <bit>

namespace fluffy::riscv {
namespace {

constexpr std::uint32_t kOpcode = 0x7F;

constexpr std::array<VendorInstruction, 1> kXfluffyInstructions{{{
    .name = "fluffy.rot",
    .mask = 0xFE00'707F,
    .match = 0x0000'000B,
    .extra_cycles = 1,
    .execute = [](const VendorInstruction::Operands& operands) -> std::optional<std::uint32_t> {
      return std::rotr(operands.rs1, static_cast<int>(operands.rs2 & 31));
    },
}}};

}  // namespace

constinit const VendorExtension kXfluffy{.name = "xfluffy", .instructions = kXfluffyInstructions};

const VendorExtension* vendor_extension(std::string_view name) {
  return name == kXfluffy.name ? &kXfluffy : nullptr;
}

std::string_view validate(std::span<const VendorExtension* const> extensions) noexcept {
  for (std::size_t i = 0; i < extensions.size(); ++i) {
    if (extensions[i] == nullptr) continue;
    const auto instructions = extensions[i]->instructions;
    for (std::size_t n = 0; n < instructions.size(); ++n) {
      const VendorInstruction& one = instructions[n];
      const std::uint32_t opcode = one.match & kOpcode;
      if ((one.mask & kOpcode) != kOpcode ||
          (opcode != 0x0B && opcode != 0x2B && opcode != 0x5B && opcode != 0x7B)) {
        return "a vendor instruction is outside the opcodes for vendors";
      }
      if (one.execute == nullptr) return "a vendor instruction does nothing";
      // Against those after it.
      for (std::size_t j = i; j < extensions.size(); ++j) {
        if (extensions[j] == nullptr) continue;
        const auto others = extensions[j]->instructions;
        for (std::size_t m = j == i ? n + 1 : 0; m < others.size(); ++m) {
          if (((one.match ^ others[m].match) & one.mask & others[m].mask) == 0) {
            return "two vendor instructions share an encoding";
          }
        }
      }
    }
  }
  return {};
}

}  // namespace fluffy::riscv
