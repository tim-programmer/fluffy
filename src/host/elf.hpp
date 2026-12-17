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

struct ElfImage {
  Addr entry = 0;
  std::vector<ElfSegment> segments;
};

struct ElfError {
  std::string message;
};

// Parses a 32-bit little-endian Arm executable. The input may be hostile.
[[nodiscard]] std::variant<ElfImage, ElfError> parse_elf(std::span<const std::uint8_t> file);

// Writes the image through one master's memory map, as a flash programmer would.
// Zero-initialised data is left to the firmware's own startup code. Returns an empty
// string on success. On failure, some segments may already have been written.
[[nodiscard]] std::string load_elf(const ElfImage& image, System& system, PortId port);

}  // namespace fluffy
