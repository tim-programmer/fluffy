// SPDX-License-Identifier: Apache-2.0
// Link this driver against either M13 or the current libraries. Use the same
// RAM image for both runs, stopping before the return to the DFU bootloader.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "board/board.hpp"
#include "host/elf.hpp"

int main(int argc, char** argv) try {
  using namespace fluffy;
  if (argc != 3 && argc != 4)
    throw std::runtime_error("usage: h723 board.toml mixed.elf [capture.csv]");
  auto spec = load_board(argv[1]);
  spec.core.vector_table = 0x2400'8000;
  Board board(spec, {});
  std::ifstream stream(argv[2], std::ios::binary);
  if (!stream) throw std::runtime_error("cannot open the benchmark image");
  const std::vector<std::uint8_t> file{std::istreambuf_iterator<char>(stream), {}};
  const auto parsed = parse_elf(file);
  if (const auto* error = std::get_if<ElfError>(&parsed)) throw std::runtime_error(error->message);
  const auto error = load_elf(std::get<ElfImage>(parsed), board.system(), board.port());
  if (!error.empty()) throw std::runtime_error(error);
  board.cpu().set_special(20, 4);  // CONTROL.FPCA at handoff from ROM.
  const auto symbols = code_symbols(file);
  const auto done = std::find_if(symbols.begin(), symbols.end(),
                                 [](const auto& s) { return s.name == "batch_done"; });
  if (done == symbols.end()) throw std::runtime_error("missing batch_done symbol");
  board.cpu().add_breakpoint(done->address);
  const auto start = std::chrono::steady_clock::now();
  const auto reason = board.system().run(300'000'000);
  const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - start;
  if (reason != StopReason::Stopped || board.cpu().reg(15) != done->address)
    throw std::runtime_error("benchmark did not reach batch_done");

  std::array<std::uint32_t, 19> result{};
  std::array<std::uint8_t, sizeof result> bytes{};
  if (!board.system().debug_read(board.port(), 0x2400'9000, bytes))
    throw std::runtime_error("cannot read result buffer");
  std::memcpy(result.data(), bytes.data(), bytes.size());
  if (result[1] != 0x411fc272 || result[8] != 0x20026 || (result[9] & 0x30000) ||
      result[10] != 0x4d37524d || result[12] != bytes.size() || !result[16] || result[17] ||
      result[18] != 0x75076540)
    throw std::runtime_error("unexpected processor, cache state or firmware result");
  std::cout << result[16] << " DWT cycles, checksum " << std::hex << result[18] << std::dec << ", "
            << board.cpu().instructions() << " instructions, " << board.system().now()
            << " system cycles, " << wall.count() << " seconds\n";
  if (argc == 4) {
    // The first run that was captured on the board: its cycles are the third field.
    std::ifstream capture(argv[3]);
    std::string line, field;
    std::getline(capture, line);
    for (int n = 0; n < 3; ++n) std::getline(capture, field, ',');
    if (!capture) throw std::runtime_error("cannot read the capture");
    const double board_cycles = std::stod(field);
    const double off = result[16] / board_cycles - 1;
    std::cout << "The board took " << field << ". The difference is " << off * 100 << "%\n";
    if (std::abs(off) > 0.005) throw std::runtime_error("more than 0.5% from the board");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
