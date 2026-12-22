// SPDX-License-Identifier: Apache-2.0
#include "host/firmware.hpp"

#include <string_view>

namespace fluffy {

std::variant<ElfImage, ElfError> parse_firmware(std::span<const std::uint8_t> file,
                                                const BoardSpec& spec) {
  return parse_elf(file, spec.riscv ? ElfMachine::RiscV : ElfMachine::Arm);
}

std::string install_firmware(Board& board, const ElfImage& image, Semihosting& semihosting) {
  riscv::Hart* hart = board.hart();
  if (hart == nullptr) {
    board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
      return semihosting.handle(board.cpu(core), board.port(core), comment);
    };
    return load_elf(image, board.system(), board.port());
  }
  riscv::Config config = hart->config();
  if ((image.flags & kElfRiscvCompressed) != 0 && (config.extensions & riscv::kC) == 0) {
    return "needs the C extension, which the hart does not have";
  }
  if (board.spec().riscv->elf_entry) config.reset_pc = image.entry;
  if (const std::string_view problem = riscv::validate(config); !problem.empty()) {
    return "bad entry address: " + std::string(problem);
  }
  std::string problem = load_elf(image, board.system(), board.port());
  if (!problem.empty()) return problem;
  board.on_ebreak = [&semihosting, hart] { return semihosting.handle(*hart, Board::port()); };
  hart->set_reset_pc(config.reset_pc);
  board.reset();
  return {};
}

}  // namespace fluffy
