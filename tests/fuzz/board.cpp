// SPDX-License-Identifier: Apache-2.0
#include <cstdlib>

#include "board/board_spec.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  try {
    // Only parse the description. Never open libraries or files named by an input.
    const auto board = fluffy::parse_board({reinterpret_cast<const char*>(data), size});
    if (fluffy::core_count(board) == 0 || fluffy::core_count(board) > 8) std::abort();
  } catch (const fluffy::BoardFileError&) {
  }
  return 0;
}
