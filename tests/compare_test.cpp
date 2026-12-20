// SPDX-License-Identifier: Apache-2.0
//
// Replays the random instruction comparison in hw/compare against results captured from a
// real RP2040.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "board/board.hpp"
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

TEST(Firmware, Stm32h723Dfu) {
  auto spec = load_board(FLUFFY_SOURCE_DIR "/hw/stm32h723/board.toml");
  spec.core.vector_table = 0x2400'8000;
  Board board(spec, {});
  const auto parsed = parse_elf(load(FLUFFY_TEST_FIRMWARE "/stm32h723_dfu.elf"));
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), board.system(), board.port()), "");
  // USB boot ROM leaves CONTROL.FPCA set. Hardware SVC returns via 0xffffffe9.
  board.cpu().set_special(20, 4);
  bool reset = false;
  board.on_reset_request = [&](unsigned, Board::ResetCause cause, Addr, Cycle) {
    reset = cause == Board::ResetCause::SysResetReq;
    board.system().stop();
  };
  ASSERT_EQ(board.system().run(100'000), StopReason::Stopped);
  ASSERT_TRUE(reset);
  std::array<std::uint32_t, 11> r{};
  std::array<std::uint8_t, sizeof r> bytes{};
  ASSERT_TRUE(board.system().debug_read(board.port(), 0x2400'9000, bytes));
  std::memcpy(r.data(), bytes.data(), bytes.size());
  ASSERT_EQ(r[0], 16U);
  ASSERT_EQ(r[1], 0x411fc272U);
  ASSERT_EQ(r[2], 23U);
  ASSERT_EQ(r[3], 17U);
  ASSERT_EQ(r[4], 11U);
  ASSERT_EQ(r[8], 0x20026U);
  ASSERT_EQ(r[9] & 0x30000U, 0U);
  ASSERT_EQ(r[10], 0x4d37524dU);
  std::ifstream capture(FLUFFY_CAPTURES "/stm32h723-dfu.txt");
  std::string expected;
  ASSERT_TRUE(std::getline(capture, expected));
  std::ostringstream actual;
  actual << "CPUID=" << std::hex << r[1] << std::dec << " SMUAD=" << r[2] << " UDIV=" << r[3]
         << " SVC_IPSR=" << r[4] << " restored_r2=" << r[0];
  EXPECT_EQ(actual.str(), expected);
  ASSERT_TRUE(std::getline(capture, expected));
  std::ostringstream timing;
  timing << "DWT empty=" << r[5] << " adds16=" << r[6] << " svc=" << r[7];
  EXPECT_EQ(timing.str(), expected);
}

// Each pending value is the current model prediction for an unresolved timing.
// Fail on any new difference or change to an unresolved result. A hardware
// match is always accepted, and capture.py --compare remains strict.
void replay_m7(const std::string& name, const std::map<std::string, unsigned>& pending,
               std::set<std::string> verified = {}) {
  const bool partial = !verified.empty();
  auto spec = load_board(FLUFFY_SOURCE_DIR "/hw/stm32h723/board.toml");
  spec.core.vector_table = 0x2400'8000;
  Board board(spec, {});
  const auto file = load(FLUFFY_TEST_FIRMWARE "/stm32h723_" + name + ".elf");
  const auto parsed = parse_elf(file);
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), board.system(), board.port()), "");
  board.cpu().set_special(20, 4);  // Same DFU handoff as the single probe.
  const auto symbols = code_symbols(file);
  const auto done = std::find_if(symbols.begin(), symbols.end(),
                                 [](const auto& s) { return s.name == "batch_done"; });
  ASSERT_NE(done, symbols.end());
  board.cpu().add_breakpoint(done->address);
  ASSERT_EQ(board.system().run(100'000), StopReason::Stopped);
  ASSERT_EQ(board.cpu().reg(15), done->address);
  std::array<std::uint32_t, 256> r{};
  std::array<std::uint8_t, sizeof r> bytes{};
  ASSERT_TRUE(board.system().debug_read(board.port(), 0x2400'9000, bytes));
  std::memcpy(r.data(), bytes.data(), bytes.size());
  ASSERT_EQ(r[0], 16U);
  ASSERT_EQ(r[1], 0x411fc272U);
  ASSERT_EQ(r[2], 23U);
  ASSERT_EQ(r[3], 17U);
  ASSERT_EQ(r[4], 11U);
  ASSERT_EQ(r[8], 0x20026U);
  ASSERT_EQ(r[9] & 0x30000U, 0U);
  ASSERT_EQ(r[10], 0x4d37524dU);
  ASSERT_EQ(r[12], bytes.size());
  std::ifstream capture(FLUFFY_CAPTURES "/stm32h723-" + name + ".csv");
  std::string line;
  ASSERT_TRUE(std::getline(capture, line));
  constexpr unsigned samples = 48;
  for (unsigned i = 0; i < samples; ++i) {
    ASSERT_TRUE(std::getline(capture, line));
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    std::string label;
    ASSERT_TRUE(row >> label);
    const bool required = !partial || verified.erase(label) != 0;
    bool matches = true;
    for (unsigned run = 0; run < 5; ++run) {
      unsigned expected = 0;
      ASSERT_TRUE(row >> expected);
      const auto got = r[16 + run * samples + i];
      if (expected != got) {
        if (matches) std::cout << label << ": chip " << expected << ", model " << got << '\n';
        matches = false;
        if (!required) continue;
        const auto known = pending.find(label);
        EXPECT_EQ(got, known == pending.end() ? expected : known->second)
            << label << " run " << run;
      }
    }
  }
  EXPECT_FALSE(std::getline(capture, line));
  EXPECT_TRUE(verified.empty()) << "Missing a required probe in " << name;
}

// M14 is in progress. Require every verified probe to remain exact across
// all five passes. The host runner reports all differences with --compare.
TEST(Firmware, Stm32h723Pipeline) {
  replay_m7("pipeline", {},
            {"empty", "eor_dep", "eor_pair", "logic_pair", "shift_dep", "crc_unrolled",
             "cmp_pair", "mov_pair", "mla_dep", "dsp_pair", "ldr_pair", "ldr_same",
             "ldr_use", "ldr_other", "ldr_cmp", "ldrh_pair", "str_pair", "ldr_opposite",
             "ldr_same_bank"});
}

TEST(Firmware, Stm32h723Flow) {
  std::set<std::string> verified;
  for (unsigned count = 1; count <= 8; ++count) {
    verified.insert("load" + std::to_string(count));
    verified.insert("store" + std::to_string(count));
  }
  replay_m7("flow", {}, verified);
}

TEST(Firmware, Stm32h723Context) { replay_m7("context", {}); }

TEST(Firmware, Stm32h723Integer) { replay_m7("integer", {}); }

// The core timing profiles buffer results in DTCM. Every sample in every
// sweep must agree, including both kinds of extended exception frame.
TEST(Firmware, Stm32h723BatchDtcm) { replay_m7("batch_dtcm", {}); }
TEST(Firmware, Stm32h723SplitDtcm) { replay_m7("split_dtcm", {}); }
TEST(Firmware, Stm32h723ItcmDtcm) { replay_m7("itcm_dtcm", {}); }
TEST(Firmware, Stm32h723FramesDtcm) { replay_m7("frames_dtcm", {}); }

// Keep the original shared-AXI captures as a separate contention check.
TEST(Firmware, Stm32h723Itcm) {
  replay_m7("itcm",
            {{"svc", 45}, {"svc_off8", 45}, {"svc_off16", 45}, {"svc4", 177}, {"svc8", 353}});
}

TEST(Firmware, Stm32h723Batch) {
  replay_m7("batch",
            {{"addw16", 16}, {"nop32", 17}, {"svc_off4", 48}, {"svc4", 189}, {"svc8", 377}});
}

TEST(Firmware, Stm32h723Split) {
  replay_m7("split", {{"entry_off6", 27}, {"entry_off12", 27}, {"return_off12", 18}});
}

TEST(Firmware, Stm32h723Frames) {
  const std::map<std::string, unsigned> pending{
      {"basic_entry_off6", 27},  {"basic_entry_off12", 27}, {"basic_return_off12", 19},
      {"lazy_entry_off2", 27},   {"lazy_entry_off10", 27},  {"lazy_return_off4", 18},
      {"lazy_return_off12", 18}, {"eager_entry_off2", 28},  {"eager_entry_off4", 28},
      {"eager_return_off2", 22}, {"eager_return_off4", 22}};
  replay_m7("frames", pending);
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
