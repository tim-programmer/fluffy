// SPDX-License-Identifier: Apache-2.0
#include "host/firmware.hpp"

#include <string_view>

namespace fluffy {

std::variant<ElfImage, ElfError> parse_firmware(std::span<const std::uint8_t> file,
                                                const BoardSpec& spec) {
  return parse_elf(file, !spec.harts.empty() ? ElfMachine::RiscV : ElfMachine::Arm);
}

std::string install_firmware(Board& board, const ElfImage& image, Semihosting& semihosting) {
  if (board.hart() == nullptr) {
    board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
      return semihosting.handle(board.cpu(core), board.port(core), comment);
    };
    return load_elf(image, board.system(), board.port());
  }
  for (unsigned core = 0; core < board.core_count(); ++core) {
    if (!board.spec().harts[core].elf_entry) continue;  // It has code of its own.
    riscv::Config config = board.hart(core)->config();
    if ((image.flags & kElfRiscvCompressed) != 0 && (config.extensions & riscv::kC) == 0) {
      return "needs the C extension, which the hart does not have";
    }
    config.reset_pc = image.entry;
    if (const std::string_view problem = riscv::validate(config); !problem.empty()) {
      return "bad entry address: " + std::string(problem);
    }
  }
  std::string problem = load_elf(image, board.system(), board.port());
  if (!problem.empty()) return problem;
  board.on_ebreak = [&](unsigned core) {
    return semihosting.handle(*board.hart(core), Board::port(core));
  };
  for (unsigned core = 0; core < board.core_count(); ++core) {
    if (board.spec().harts[core].elf_entry) board.hart(core)->set_reset_pc(image.entry);
  }
  board.reset();
  return {};
}

}  // namespace fluffy
