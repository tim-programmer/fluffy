// SPDX-License-Identifier: Apache-2.0
//
// Replays the random instruction comparison in hw/compare against results captured from a
// real RP2040.
#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "board/generic_board.hpp"
#include "host/elf.hpp"
#include "host/semihosting.hpp"

namespace fluffy {
namespace {

constexpr Addr kResults = 0x2002'0000;
constexpr std::size_t kHeader = 3;  // Magic number, seed and fault count.
constexpr std::size_t kWords = kHeader + 64;

std::vector<std::uint8_t> load(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), {}};
}

std::array<std::uint32_t, kWords> words(const std::vector<std::uint8_t>& bytes) {
  std::array<std::uint32_t, kWords> result{};
  EXPECT_EQ(bytes.size(), sizeof result);
  std::memcpy(result.data(), bytes.data(), std::min(bytes.size(), sizeof result));
  return result;
}

// The same firmware as the exceptions test, which checks itself, by every route to memory.
TEST(Firmware, RunsByEveryMemoryPath) {
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/exceptions.elf"));
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  for (const auto path : {Cpu::Direct::None, Cpu::Direct::Code, Cpu::Direct::CodeAndData}) {
    std::string printed;
    GenericBoard board(
        {.uart_output = [&](char c) { printed.push_back(c); }, .direct_memory = path});
    Semihosting semihosting(board.system(), board.port(), board.cpu(), [](std::string_view) {});
    board.on_breakpoint = [&](std::uint32_t comment) { return semihosting.handle(comment); };
    ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), board.system(), board.port()), "");
    EXPECT_EQ(board.system().run(10'000'000), StopReason::Stopped);
    EXPECT_EQ(semihosting.exit_code(), 0U);
    EXPECT_EQ(printed, "uart\n");
  }
}

class Compare : public testing::TestWithParam<int> {};

TEST_P(Compare, MatchesRp2040) {
  const std::string seed = std::to_string(GetParam());
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/compare" + seed + ".elf"));
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  const auto& image = std::get<ElfImage>(parsed);

  GenericBoard board({});
  Semihosting semihosting(board.system(), board.port(), board.cpu(), [](std::string_view) {});
  board.on_breakpoint = [&](std::uint32_t comment) { return semihosting.handle(comment); };
  // The image lives entirely in RAM, so add a vector table to start it.
  const std::array<std::uint32_t, 2> vectors{0x2001'0000, image.entry};
  std::array<std::uint8_t, sizeof vectors> bytes{};
  std::memcpy(bytes.data(), vectors.data(), bytes.size());
  ASSERT_TRUE(board.system().debug_write(board.port(), 0, bytes));
  ASSERT_EQ(load_elf(image, board.system(), board.port()), "");
  ASSERT_EQ(board.system().run(1'000'000'000), StopReason::Stopped);
  ASSERT_EQ(semihosting.exit_code(), 0U);

  std::vector<std::uint8_t> memory(kWords * 4);
  ASSERT_TRUE(board.system().debug_read(board.port(), kResults, memory));
  const auto actual = words(memory);
  const auto expected = words(load(FLUFFY_CAPTURES "/rp2040-b1-seed" + seed + ".bin"));
  for (std::size_t i = 0; i < kHeader; ++i) ASSERT_EQ(actual[i], expected[i]) << "word " << i;
  for (std::size_t i = kHeader; i < kWords; ++i) {
    EXPECT_EQ(actual[i], expected[i]) << "chunk " << i - kHeader;
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, Compare, testing::Values(1, 2, 3));

}  // namespace
}  // namespace fluffy
