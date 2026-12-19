// SPDX-License-Identifier: Apache-2.0
#include "host/elf.hpp"

#include "board/board.hpp"

using namespace fluffy;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span file(data, size);
  const auto result = parse_elf(file);
  if (const auto* image = std::get_if<ElfImage>(&result)) {
    (void)code_symbols(file);
    // A loader test only. No guest instructions run.
    static GenericBoard board({.flash_size = 65536, .ram_size = 65536});
    (void)load_elf(*image, board.system(), board.port());
  }
  return 0;
}
