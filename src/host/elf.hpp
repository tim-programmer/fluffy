// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "system/system.hpp"

namespace fluffy {

struct ElfSegment {
  Addr load_addr = 0;  // Where the bytes are stored, which is flash for initialised data.
  std::vector<std::uint8_t> bytes;
};

// The ELF machines Fluffy runs.
enum class ElfMachine : std::uint16_t { Arm = 40, RiscV = 243 };

struct ElfImage {
  Addr entry = 0;
  std::vector<ElfSegment> segments;
  ElfMachine machine = ElfMachine::Arm;
  std::uint32_t flags = 0;  // e_flags: for RISC-V, the ABI and whether C is used.
};

// RISC-V e_flags.
inline constexpr std::uint32_t kElfRiscvCompressed = 0x1;
inline constexpr std::uint32_t kElfRiscvFloatAbi = 0x6;
inline constexpr std::uint32_t kElfRiscvEmbedded = 0x8;

struct ElfError {
  std::string message;
};

// Parses a 32-bit little-endian executable for `machine`. The input may be hostile. A RISC-V
// executable must use the soft-float ABI with all 32 integer registers (ILP32); whether it
// needs the C extension is left in `flags` for the caller to check against its hart.
[[nodiscard]] std::variant<ElfImage, ElfError> parse_elf(std::span<const std::uint8_t> file,
                                                         ElfMachine machine = ElfMachine::Arm);

// Defined code symbols in an optional ELF32 symbol table. Thumb addresses have the state bit
// cleared, which RISC-V addresses, always even, do not have. Stripped images have no symbols.
struct CodeSymbol {
  Addr address;
  std::uint32_t size;
  bool function;
  std::string name;
};
std::vector<CodeSymbol> code_symbols(std::span<const std::uint8_t> file);

// Writes the image through one master's memory map, as a flash programmer would.
// Zero-initialised data is left to the firmware's own startup code. Returns an empty
// string on success. On failure, some segments may already have been written.
[[nodiscard]] std::string load_elf(const ElfImage& image, System& system, PortId port);

}  // namespace fluffy
