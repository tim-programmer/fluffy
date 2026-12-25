// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <variant>

#include "board/board.hpp"
#include "host/elf.hpp"
#include "host/semihosting.hpp"

namespace fluffy {

// Parses an ELF for the architecture of a board's cores.
[[nodiscard]] std::variant<ElfImage, ElfError> parse_firmware(std::span<const std::uint8_t> file,
                                                              const BoardSpec& spec);

// Loads an image into a new board, ready to run, with semihosting for all its cores. RV32
// harts then start at the image's entry, unless the board gives them a reset address. Returns an
// empty string, or what is wrong. The semihosting must outlive the board's runs.
[[nodiscard]] std::string install_firmware(Board& board, const ElfImage& image,
                                           Semihosting& semihosting);

}  // namespace fluffy
