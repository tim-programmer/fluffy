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
#include <tuple>
#include <vector>

#include "board/generic_board.hpp"
#include "host/elf.hpp"
#include "host/semihosting.hpp"

namespace fluffy {
namespace {

constexpr Addr kResults = 0x2002'0000;
constexpr Addr kIoPort = 0xD000'0000;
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
    Semihosting semihosting(board.system(), [](std::string_view) {});
    board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
      return semihosting.handle(board.cpu(core), board.port(core), comment);
    };
    ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), board.system(), board.port()), "");
    EXPECT_EQ(board.system().run(10'000'000), StopReason::Stopped);
    EXPECT_EQ(semihosting.exit_code(), 0U);
    EXPECT_EQ(printed, "uart\n");
  }
}

// Three cores starting, stopping, waking and interrupting each other, by every route to memory.
TEST(Firmware, SeveralCoresByEveryMemoryPath) {
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/cores.elf"));
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  for (const auto path : {Cpu::Direct::None, Cpu::Direct::Code, Cpu::Direct::CodeAndData}) {
    GenericBoard board({.cores = 3, .direct_memory = path});
    Semihosting semihosting(board.system(), [](std::string_view) {});
    board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
      return semihosting.handle(board.cpu(core), board.port(core), comment);
    };
    ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), board.system(), board.port()), "");
    EXPECT_EQ(board.system().run(10'000'000), StopReason::Stopped);
    EXPECT_EQ(semihosting.exit_code(), 0U) << "path " << static_cast<int>(path);
  }
}

// Runs a program from hw/ as a bench RP2040 would, and returns what it left in memory.
std::vector<std::uint8_t> run_from_ram(const std::string& name, Cpu::Direct path,
                                       std::size_t size) {
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/" + name + ".elf"));
  if (!std::holds_alternative<ElfImage>(parsed)) {
    ADD_FAILURE() << "cannot read " << name;
    return {};
  }
  const auto& image = std::get<ElfImage>(parsed);
  // The RP2040 has an MPU and an I/O port. Only one register of the port is used.
  GenericBoard board({.core = {.mpu = true, .io_port_base = kIoPort, .io_port_size = 0x1000},
                      .direct_memory = path});
  board.system().map(board.port(), kIoPort, 0x1000,
                     board.system().add_device<Memory>(std::uint32_t{0x1000}));
  Semihosting semihosting(board.system(), [](std::string_view) {});
  board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
    return semihosting.handle(board.cpu(core), board.port(core), comment);
  };
  // The image lives entirely in RAM, so add a vector table to start it.
  const std::array<std::uint32_t, 2> vectors{0x2001'0000, image.entry};
  std::array<std::uint8_t, sizeof vectors> bytes{};
  std::memcpy(bytes.data(), vectors.data(), bytes.size());
  EXPECT_TRUE(board.system().debug_write(board.port(), 0, bytes));
  EXPECT_EQ(load_elf(image, board.system(), board.port()), "");
  EXPECT_EQ(board.system().run(1'000'000'000), StopReason::Stopped);
  EXPECT_EQ(semihosting.exit_code(), 0U);
  std::vector<std::uint8_t> memory(size);
  EXPECT_TRUE(board.system().debug_read(board.port(), kResults, memory));
  return memory;
}

constexpr std::array kPaths{Cpu::Direct::Code, Cpu::Direct::CodeAndData};

class Compare : public testing::TestWithParam<int> {};

TEST_P(Compare, MatchesRp2040) {
  const std::string seed = std::to_string(GetParam());
  const auto expected = words(load(FLUFFY_CAPTURES "/rp2040-b1-seed" + seed + ".bin"));
  for (const auto path : kPaths) {
    const auto actual = words(run_from_ram("compare" + seed, path, kWords * 4));
    for (std::size_t i = 0; i < kHeader; ++i) ASSERT_EQ(actual[i], expected[i]) << "word " << i;
    for (std::size_t i = kHeader; i < kWords; ++i) {
      EXPECT_EQ(actual[i], expected[i]) << "chunk " << i - kHeader;
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, Compare, testing::Values(1, 2, 3));

// Reads the number of the core that asks, like the RP2040's CPUID register.
struct CoreId : Device {
  DeviceResponse access(const BusRequest& request) override { return {.data = request.master}; }
};

// Runs hw/dual on two cores, with memory laid out as on the RP2040: striped RAM in four banks,
// and two more banks of 4 KB, one for each core's stack and code.
std::vector<std::uint8_t> run_dual(int seed, Cpu::Direct path) {
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/dual" + std::to_string(seed) + ".elf"));
  if (!std::holds_alternative<ElfImage>(parsed)) {
    ADD_FAILURE() << "cannot read dual" << seed;
    return {};
  }
  const auto& image = std::get<ElfImage>(parsed);
  GenericBoard board({.core = {.mpu = true, .io_port_base = kIoPort, .io_port_size = 0x1000},
                      .cores = 2,
                      .ram_size = 0x4'0000,
                      .ram_banks = 4,
                      .direct_memory = path});
  System& system = board.system();
  system.map_all(kIoPort, 0x1000, system.add_device<CoreId>());
  system.map_all(0x2004'0000, 0x1000, system.add_device<Memory>(std::uint32_t{0x1000}));
  system.map_all(0x2004'1000, 0x1000, system.add_device<Memory>(std::uint32_t{0x1000}));
  Semihosting semihosting(system, [](std::string_view) {});
  board.on_breakpoint = [&](unsigned core, std::uint32_t comment) {
    return semihosting.handle(board.cpu(core), board.port(core), comment);
  };
  const std::array<std::uint32_t, 2> vectors{0x2001'0000, image.entry};
  std::array<std::uint8_t, sizeof vectors> bytes{};
  std::memcpy(bytes.data(), vectors.data(), bytes.size());
  EXPECT_TRUE(system.debug_write(board.port(), 0, bytes));
  EXPECT_EQ(load_elf(image, system, board.port()), "");
  EXPECT_EQ(system.run(3'000'000'000), StopReason::Stopped);
  EXPECT_EQ(semihosting.exit_code(), 0U);
  std::vector<std::uint8_t> memory(kWords * 4);
  EXPECT_TRUE(system.debug_read(board.port(), kResults, memory));
  return memory;
}

class Dual : public testing::TestWithParam<std::tuple<int, Cpu::Direct>> {};

// Both cores run random code at once, contending for the same banks of RAM and waking each
// other with events. Chunks 32 to 63 add SysTick interrupts.
TEST_P(Dual, MatchesRp2040) {
  const auto [seed, path] = GetParam();
#ifdef FLUFFY_SANITIZE
  // Every data access goes through the bus on this path, which takes over eight minutes with
  // the sanitizers. Firmware.SeveralCoresByEveryMemoryPath covers it instead.
  if (path == Cpu::Direct::Code) GTEST_SKIP() << "too slow with the sanitizers";
#endif
  const auto expected =
      words(load(FLUFFY_CAPTURES "/rp2040-b1-dual-seed" + std::to_string(seed) + ".bin"));
  const auto actual = words(run_dual(seed, path));
  for (std::size_t i = 0; i < kHeader; ++i) ASSERT_EQ(actual[i], expected[i]) << "word " << i;
  for (std::size_t i = kHeader; i < kWords; ++i) {
    EXPECT_EQ(actual[i], expected[i]) << "chunk " << i - kHeader;
  }
}

std::string dual_name(const testing::TestParamInfo<Dual::ParamType>& test) {
  const auto [seed, path] = test.param;
  return "seed" + std::to_string(seed) + (path == Cpu::Direct::Code ? "_code" : "_code_and_data");
}

INSTANTIATE_TEST_SUITE_P(Seeds, Dual,
                         testing::Combine(testing::Values(2, 3, 4), testing::ValuesIn(kPaths)),
                         dual_name);

// The layout of the results in hw/timing/timing.c.
struct TimingRecord {
  std::array<char, 24> name;
  std::array<std::uint32_t, 18> words;
};

TEST(Timing, MatchesRp2040) {
  const auto expected = load(FLUFFY_CAPTURES "/rp2040-b1-timing.bin");
  ASSERT_GT(expected.size(), 8U);
  for (const auto path : kPaths) {
    const auto actual = run_from_ram("timing", path, expected.size());
    ASSERT_EQ(actual.size(), expected.size());
    // The magic number and the number of probes.
    ASSERT_TRUE(std::equal(actual.begin(), actual.begin() + 8, expected.begin()));
    for (std::size_t at = 8; at < expected.size(); at += sizeof(TimingRecord)) {
      TimingRecord want{}, got{};
      std::memcpy(&want, &expected[at], sizeof want);
      std::memcpy(&got, &actual[at], sizeof got);
      ASSERT_EQ(got.name, want.name);
      EXPECT_EQ(got.words, want.words) << want.name.data();
    }
  }
}

}  // namespace
}  // namespace fluffy
