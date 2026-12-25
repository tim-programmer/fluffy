// SPDX-License-Identifier: Apache-2.0
#include <array>

#include "board/board.hpp"
#include "host/gdb_session.hpp"

using namespace fluffy;

namespace {

void handle(GdbSession& session, std::string_view input) {
  session.reset();
  if (input.starts_with('$')) {
    (void)replay_gdb(session, input);
  } else {
    (void)session.handle(input, [] { return true; });
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  GenericBoard board({.cores = 2, .flash_size = 4096, .ram_size = 4096});
  constexpr std::array<std::uint8_t, 10> image{0, 16, 0, 32, 9, 0, 0, 0, 0x30, 0xbf};  // WFI
  board.system().debug_write(board.port(), 0, image);
  GdbSession session({board.system(),
                      {{&board.cpu(), board.port()}, {&board.cpu(1), board.port(1)}},
                      [&] { board.reset(); },
                      [] { return std::optional<std::uint32_t>{}; }});
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  handle(session, input);

  // The same for an RV32 hart.
  BoardSpec spec;
  spec.harts = {RiscvCoreSpec{}};
  spec.memories.push_back({.name = "ram", .size = 4096});
  Board riscv(spec, {});
  constexpr std::array<std::uint8_t, 4> wfi{0x73, 0, 0x50, 0x10};
  riscv.system().debug_write(riscv.port(), 0, wfi);
  GdbSession riscv_session({riscv.system(),
                            {{riscv.core(), riscv.port()}},
                            [&] { riscv.reset(); },
                            [] { return std::optional<std::uint32_t>{}; }});
  handle(riscv_session, input);
  return 0;
}
