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
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "board/board.hpp"
#include "core/m7_cache.hpp"
#include "core/m7_pipeline.hpp"
#include "core/thumb.hpp"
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
// match is always accepted, and capture.py --compare remains strict. The first of five sweeps may
// be `first` cycles off. The board runs `slice` cycles at a time.
void replay_m7(const std::string& name, const std::map<std::string, unsigned>& pending,
               unsigned first = 0, Cycle slice = 1'000'000) {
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
  StopReason stopped = StopReason::Limit;
  while (stopped != StopReason::Stopped && board.system().now() < 1'000'000) {
    stopped = board.system().run(board.system().now() + slice);
  }
  ASSERT_EQ(stopped, StopReason::Stopped);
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
    bool matches = true;
    for (unsigned run = 0; run < 5; ++run) {
      unsigned expected = 0;
      ASSERT_TRUE(row >> expected);
      const auto got = r[16 + run * samples + i];
      if (run == 0 && std::max(got, expected) - std::min(got, expected) <= first) continue;
      if (expected != got) {
        if (matches) std::cout << label << ": chip " << expected << ", model " << got << '\n';
        matches = false;
        const auto known = pending.find(label);
        EXPECT_EQ(got, known == pending.end() ? expected : known->second)
            << label << " run " << run;
      }
    }
  }
  EXPECT_FALSE(std::getline(capture, line));
}

constexpr Addr kItcmHandler = 0x2000;
constexpr Addr kAxiHandler = 0x2401'2000;
constexpr Addr kDtcmVectors = 0x2000'8000;
constexpr Addr kAxiVectors = 0x2400'8000;

// Handlers for SVC and PendSV, and where they, the vectors and the stack are.
struct Handlers {
  std::vector<std::uint16_t> svc{};
  std::vector<std::uint16_t> pendsv{};
  Addr at = kItcmHandler;
  Addr vectors = kDtcmVectors;
  Addr stack = 0x2001'0000;
};

// Cycles between two reads of DWT_CYCCNT with instructions between them, which follow an ISB at
// the start of 32 aligned bytes.
class M7Cycles : public ::testing::Test {
 protected:
  using Code = std::vector<std::uint16_t>;
  static constexpr Addr kItcm = 0x1000;
  static constexpr Addr kAxi = 0x2401'0000;
  static constexpr Addr kStart = kAxi - 0x100;
  Addr data_ = 0x2401'7000;  // What R6 is.
  Cpu::Direct path_ = Cpu::Direct::CodeAndData;
  static constexpr Addr kFlash = 0x0801'0000;
  int flash_waits_ = -1;  // With 0 or more there is flash.
  unsigned bus_ = 1;      // How many cycles one of the AXI bus takes.

  static Code repeat(const Code& code, unsigned times, Code before = {}) {
    for (unsigned n = 0; n < times; ++n) before.insert(before.end(), code.begin(), code.end());
    return before;
  }
  static Code join(Code a, const Code& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
  }

  std::uint32_t measure(Addr at, const Code& body, Cycle slice = 100'000) {
    const auto regs = run(at, body, slice, {.vectors = kAxiVectors});
    return regs[5] - regs[4];
  }

  std::array<std::uint32_t, 13> run(Addr at, const Code& body, Cycle slice,
                                    const Handlers& handlers) {
    auto spec = load_board(FLUFFY_SOURCE_DIR "/hw/stm32h723/board.toml");
    spec.core.vector_table = handlers.vectors;
    spec.core.bus_divider = bus_;
    if (flash_waits_ >= 0) {
      spec.core.flash_wait_states = flash_waits_;
      spec.memories.push_back({.name = "flash", .base = 0x0800'0000, .size = 0x10'0000});
    }
    Board board(spec, {.direct_memory = path_});
    const auto write = [&](Addr addr, const Code& code) {
      if (code.empty()) return;
      std::vector<std::uint8_t> bytes(code.size() * 2);
      std::memcpy(bytes.data(), code.data(), bytes.size());
      EXPECT_TRUE(board.system().debug_write(board.port(), addr, bytes));
    };
    const auto vector = [&](unsigned number, std::uint32_t value) {
      write(handlers.vectors + number * 4,
            {static_cast<std::uint16_t>(value), static_cast<std::uint16_t>(value >> 16)});
    };
    vector(0, handlers.stack);
    vector(1, kStart | 1);
    vector(11, handlers.at | 1);
    vector(14, (handlers.at + 0x100) | 1);
    write(handlers.at, handlers.svc);
    write(handlers.at + 0x100, handlers.pendsv);
    // DEMCR.TRCENA, DWT_CTRL.CYCCNTENA and CPACR, then the start of the measured code.
    write(kStart, {0x6001, 0x6013, 0xF8CA, 0xB000, 0x4738});
    Code code(14, 0xBF00);
    code = join(code, {0xF3BF, 0x8F6F});  // ISB
    code = join(code, {0xF8D9, 0x4000});  // LDR.W R4, [R9]
    code = join(code, body);
    code = join(code, {0xF8D9, 0x5000});  // LDR.W R5, [R9]
    code = join(code, repeat({0xBF00}, 24));
    write(at, code);
    Cpu& cpu = board.cpu();
    cpu.add_breakpoint(kStart);
    EXPECT_EQ(board.system().run(100'000), StopReason::Stopped);
    cpu.remove_breakpoint(kStart);
    cpu.set_reg(0, 0xE000'EDFC);
    cpu.set_reg(1, 0x0100'0000);
    cpu.set_reg(2, 0xE000'1000);
    cpu.set_reg(3, 1);
    cpu.set_reg(6, data_);
    cpu.set_reg(7, at | 1);
    cpu.set_reg(8, 0xE000'ED04);  // ICSR, and PENDSVSET.
    cpu.set_reg(9, 0xE000'1004);
    cpu.set_reg(10, 0xE000'ED88);
    cpu.set_reg(11, 0x00F0'0000);
    cpu.set_reg(12, 0x1000'0000);
    const Addr end = at + static_cast<Addr>(code.size() * 2) - 4;
    cpu.add_breakpoint(end);
    StopReason stopped = StopReason::Limit;
    for (unsigned n = 0; n < 1000 && stopped != StopReason::Stopped; ++n) {
      stopped = board.system().run(board.system().now() + slice);
    }
    EXPECT_EQ(stopped, StopReason::Stopped);
    EXPECT_EQ(cpu.reg(15), end);
    std::array<std::uint32_t, 13> regs{};
    for (unsigned n = 0; n < regs.size(); ++n) regs[n] = cpu.reg(n);
    return regs;
  }

  // Cycles from before `body` to its handler's first instruction, and from its last to after the
  // return.
  using Both = std::pair<std::uint32_t, std::uint32_t>;
  Both interrupted(Addr at, const Code& body, Handlers handlers = {}, Code last = {0x4770}) {
    Code handler{0xF8D9, 0xA000};                                     // LDR.W R10, [R9]
    handler = join(repeat({0xBF00}, 30, handler), {0xF8D9, 0xB000});  // LDR.W R11, [R9]
    handlers.svc = handlers.pendsv = join(handler, last);
    // The board's probes began 4 bytes into a line.
    const auto regs = run(at + 4, body, 100'000, handlers);
    return {regs[10] - regs[4], regs[5] - regs[11]};
  }
};

const std::vector<std::uint16_t> kNop{0xBF00};
const std::vector<std::uint16_t> kAdds{0x3201};              // ADDS R2, #1
const std::vector<std::uint16_t> kAddW{0xF102, 0x0201};      // ADD.W R2, R2, #1
const std::vector<std::uint16_t> kMrs{0xF3EF, 0x8205};       // MRS R2, IPSR
const std::vector<std::uint16_t> kLoad{0xF8D6, 0x3000};      // LDR.W R3, [R6]
const std::vector<std::uint16_t> kStore{0xF8C6, 0x3000};     // STR.W R3, [R6]
const std::vector<std::uint16_t> kLoadBack{0xF8D6, 0x5000};  // LDR.W R5, [R6]
const std::vector<std::uint16_t> kLoadFar{0xF8D6, 0x5400};   // LDR.W R5, [R6, #1024]

// MRS, MSR, CPS and barriers wait for what is before them, and nothing overlaps them.
TEST_F(M7Cycles, SpecialInstructionsStandAlone) {
  for (const Addr at : {kItcm, kAxi}) {
    EXPECT_EQ(measure(at, {}), 1U);
    EXPECT_EQ(measure(at, kMrs), 6U);
    EXPECT_EQ(measure(at, repeat(kMrs, 2)), 10U);
    EXPECT_EQ(measure(at, repeat(kMrs, 3)), 14U);
    EXPECT_EQ(measure(at, repeat(kNop, 6, kMrs)), 9U);
    EXPECT_EQ(measure(at, {0xF3BF, 0x8F5F}), 6U);  // DMB
  }
}

// A load from AXI SRAM blocks. Two words of one doubleword are read at once, if both loads
// issue together.
TEST_F(M7Cycles, AxiLoads) {
  const auto then = [](Code a, const Code& b) { return join(std::move(a), b); };
  EXPECT_EQ(measure(kItcm, kLoad), 7U);
  EXPECT_EQ(measure(kItcm, repeat(kNop, 12, kLoad)), 12U);
  EXPECT_EQ(measure(kItcm, then(kLoad, {0xF8D6, 0x5004})), 7U);
  EXPECT_EQ(measure(kItcm, then(kLoad, {0xF8D6, 0x500C})), 10U);
  EXPECT_EQ(measure(kItcm, then(kLoad, {0xF8D6, 0x5008})), 13U);
  EXPECT_EQ(measure(kItcm, {0xF8D6, 0x2002}), 13U);  // Not aligned.
  EXPECT_EQ(measure(kItcm, {0xE9D6, 0x2300}), 7U);   // LDRD
  EXPECT_EQ(measure(kItcm, {0xE9D6, 0x2301}), 10U);  // From two doublewords.
}

// The store buffer keeps what was stored last, and gives it to a load.
TEST_F(M7Cycles, AxiStores) {
  EXPECT_EQ(measure(kItcm, join(repeat(kAdds, 1, kStore), kLoadBack)), 4U);
  EXPECT_EQ(measure(kItcm, join(repeat(kAdds, 16, kStore), kLoadBack)), 17U);
  EXPECT_EQ(measure(kItcm, join(kStore, kLoadFar)), 8U);  // One more than without the store.
  EXPECT_EQ(measure(kItcm, repeat(kStore, 16)), 18U);
}

// Loads and stores of several registers go by where in a line of 32 bytes they start. All as
// measured on an STM32H723.
TEST_F(M7Cycles, AxiMultiples) {
  // Two to eight of R0 to R3, R7, R8, R10 and R11.
  constexpr std::array<std::uint16_t, 9> kLists{0, 0, 0x3, 0x7, 0xF, 0x8F, 0x18F, 0x58F, 0xD8F};
  const std::uint32_t loads[][8] = {
      {7, 8, 7, 8, 7, 8, 7, 10},        {8, 9, 8, 9, 8, 9, 13, 11},
      {8, 9, 8, 9, 8, 15, 13, 11},      {9, 10, 9, 10, 14, 16, 14, 12},
      {9, 10, 9, 16, 14, 16, 14, 12},   {10, 11, 15, 17, 15, 17, 15, 13},
      {10, 17, 15, 17, 15, 17, 15, 13},
  };
  for (unsigned n = 2; n <= 8; ++n) {
    for (unsigned word = 0; word < 8; ++word) {
      data_ = 0x2401'7000 + 4 * word;
      const Code load{0xE896, kLists[n]};
      EXPECT_EQ(measure(kItcm, load), loads[n - 2][word]) << n << " from " << word;
      const std::uint32_t stored = 1 + (word % 2 + n + 1) / 2;  // As in DTCM.
      EXPECT_EQ(measure(kItcm, {0xE886, kLists[n]}), stored) << n << " to " << word;
    }
  }
  // What was pushed is taken from the store buffer, unless that is too small. Then the pop waits
  // until the first line has been written.
  const auto back = [&](unsigned n, unsigned word, unsigned nops) {
    data_ = 0x2401'7040 + 4 * word;
    return measure(kItcm, join(repeat(kNop, nops, {0xE926, kLists[n]}), {0xE8B6, kLists[n]}));
  };
  EXPECT_EQ(back(2, 0, 0), 4U);
  EXPECT_EQ(back(2, 1, 0), 5U);
  EXPECT_EQ(back(3, 0, 0), 6U);
  EXPECT_EQ(back(3, 1, 0), 5U);
  EXPECT_EQ(back(4, 0, 0), 5U);
  EXPECT_EQ(back(4, 1, 0), 6U);
  EXPECT_EQ(back(4, 1, 1), 7U);
  EXPECT_EQ(back(8, 1, 1), 28U);
  EXPECT_EQ(back(8, 2, 1), 24U);
  EXPECT_EQ(back(8, 5, 1), 24U);
}

// When a line has to go, what was stored to it first is the first that a load can no longer take
// from the store buffer. As measured on an STM32H723.
TEST_F(M7Cycles, AxiLinesLeaveInOrder) {
  const auto strd = [](unsigned at) {  // STRD R1, R2, [R6, #at]
    return Code{0xE9C6, static_cast<std::uint16_t>(0x1200 | at / 4)};
  };
  const auto then_load = [&](unsigned at) {
    const Code stores = join(join(join(strd(24), strd(32)), strd(8)), strd(16));
    return measure(kItcm, join(stores, {0xF8D6, static_cast<std::uint16_t>(0x1000 | at)}));
  };
  EXPECT_EQ(then_load(20), 7U);   // Stored last,
  EXPECT_EQ(then_load(12), 6U);   // the one before,
  EXPECT_EQ(then_load(28), 21U);  // and first.
  EXPECT_EQ(then_load(36), 6U);   // The other line stays.

  // A load waits for the line it needs, and not for one that has long to go. The model is not exact
  // here: the board takes 49.
  data_ = 0x2401'7014;
  Code code{0xE9D6, 0x120A, 0xE926, 0x000F};  // LDRD R1, R2, [R6, #40]; STMDB R6!, {R0-R3}
  code = join(code, {0xF846, 0x1C10});        // STR R1, [R6, #-16]
  code = join(code, strd(28));
  code = join(code, {0xF8C6, 0x1038, 0xE946, 0x120A});    // STR R1, [R6, #56]; STRD [R6, #-40]
  code = join(repeat(kNop, 12, code), {0xE946, 0x1208});  // STRD R1, R2, [R6, #-32]
  EXPECT_EQ(measure(kItcm, join(code, {0xE8B6, 0x0D8F})), 54U);  // LDM R6!, eight registers
}

// Loads and stores of floating-point registers take what others do. As measured on an STM32H723.
TEST_F(M7Cycles, FloatingPointTransfers) {
  const Code one{0xED96, 0x8A00};       // VLDR S16, [R6]
  const Code two{0xED96, 0x8B00};       // VLDR D8, [R6]
  const Code put{0xED86, 0x8B00};       // VSTR D8, [R6]
  const Code four{0xEC96, 0x8A04};      // VLDM R6, {S16-S19}
  const Code put_four{0xEC86, 0x8A04};  // VSTM R6, {S16-S19}
  for (const Addr data : {0x2000'A000U, 0x2401'7000U}) {
    const std::uint32_t more = data < 0x2400'0000 ? 0 : 5;
    data_ = data;
    EXPECT_EQ(measure(kItcm, one), 2 + more);
    EXPECT_EQ(measure(kItcm, two), 2 + more);
    EXPECT_EQ(measure(kItcm, repeat(two, 2)), 3 + 2 * more);
    EXPECT_EQ(measure(kItcm, repeat(put, 2)), 3U);
    EXPECT_EQ(measure(kItcm, four), 3 + more);
    EXPECT_EQ(measure(kItcm, put_four), 3U);
    data_ = data + 4;
    EXPECT_EQ(measure(kItcm, two), 2 + (more == 0 ? 0 : 8));
    EXPECT_EQ(measure(kItcm, repeat(put, 2)), 5U);
  }
}

// Remembering what the pipeline did gives the same cycles as working all of it out. Loops of random
// instructions, whose accesses move and whose branches change their mind, run through both.
TEST(M7Pipeline, RemembersExactly) {
  struct Line {
    Op op;
    m7::Info info;
    m7::Access access;
    Addr pc = 0;
    std::uint32_t step = 0;  // How far the address moves each time round.
  };
  const char* const seed = std::getenv("M7_SEED");  // For more than the usual rounds.
  std::mt19937 random(seed != nullptr ? static_cast<unsigned>(std::atoi(seed)) : 1);
  const auto below = [&](std::uint32_t n) { return static_cast<std::uint32_t>(random() % n); };
  constexpr std::array<Addr, 10> kPlaces{
      0x4000,      0x2000'1000, 0x2400'9000, 0xE000'E100,           0x2000'1100,
      0x2400'9000, 0x2400'9020, 0x2400'9058, m7::kInCache + 0x9000, m7::kInCache + 0x9018};
  for (unsigned round = 0; round < 1200; ++round) {
    // The last rounds have a bus at half the core clock. The last of those with each bus have flash
    // with wait states, and three in four of them run from there.
    const unsigned bus = round < 800 ? 1 : 2;
    const bool flash = bus == 1 ? round >= 600 : round >= 1050;
    const int waits = flash ? static_cast<int>(round / 4 % 16) : -1;
    m7::Pipeline remembers(true, waits, bus);
    m7::Pipeline works_out(false, waits, bus);
    const Addr base = flash && round % 4 != 0 ? 0x0800'8000 : round % 2 == 0 ? 0x1000 : 0x2400'8000;
    // Every other time that code is in AXI SRAM, the instruction cache is on.
    const bool cached = round % 4 == 3;
    Addr fetched = 0;
    const auto look = [&](Addr pc, bool wide) {
      if (!cached) return m7::Lines::kNotCached;
      const auto line = [&](Addr number) {
        const bool misses = number != fetched && below(6) == 0;
        fetched = number;
        return misses ? m7::Lines::kMisses : m7::Lines::kHits;
      };
      const unsigned first = line(pc >> 5);
      return wide && (pc & 31) == 30 ? first | line((pc >> 5) + 1) << 2 : first;
    };
    std::vector<Line> body;
    Addr pc = base + 2 * below(16);
    while (body.size() < 24) {
      Line line;
      line.pc = pc;
      const std::uint32_t half = below(0x10000);
      line.op = decode_v7m(half, is_wide(half) ? below(0x10000) : 0, true, true, false, true);
      if (below(16) == 0) line.op = decode_v7m(0xFBB2, 0xF2F3, true, true, false, true);  // UDIV
      if (below(16) == 0) line.op = decode_v7m(0x435A, 0, true, true, false, true);       // MULS
      line.info = m7::info(line.op);
      if (below(8) == 0) line.info.make_conditional();
      if (line.info.memory) {
        const bool dual = line.info.kind == m7::Class::Dual;
        m7::Access& x = line.access;
        x.addr = kPlaces[below(kPlaces.size())] + below(16);
        x.size = dual ? 4 + 4 * below(8) : line.info.both ? 8 : 1U << below(3);
        if (flash && below(3) == 0)
          x.addr =
              (below(2) == 0 ? 0x0800'9000 : m7::kInCache + m7::kFlashInCache + 0x9000) + below(64);
        x.floating = dual && below(4) == 0;
        x.write = dual ? below(2) == 0 : line.info.kind == m7::Class::Store;
        x.multiple = dual;
        x.elsewhere = x.write && !x.is_private() && below(4) == 0;
        if (m7::in_flash(x.addr)) x.write = x.elsewhere = false;
        if (dual) x.addr &= ~3U;
        if (dual && !x.write) x.loaded = static_cast<std::uint16_t>(below(0x2000));
        if (below(4) == 0) x.writeback = static_cast<std::uint8_t>(below(8));
        line.step = 4 * below(4);
      }
      pc += line.info.wide ? 4 : 2;
      body.push_back(line);
    }
    for (unsigned times = 0; times < 400; ++times) {
      for (std::size_t n = 0; n < body.size(); ++n) {
        const Line& line = body[n];
        m7::Access access = line.access;
        access.addr += line.step * (times % 32);
        if (m7::in_cache(access.addr) && below(8) == 0)
          access.later = static_cast<std::uint8_t>(1 + below(30));
        if (m7::in_flash(access.addr))
          access.flash = static_cast<std::uint8_t>(below(2) == 0 ? 1 : waits + 1);
        const unsigned code = look(line.pc, line.info.wide);
        const Cycle extra = below(4) == 0 ? below(100) : 3;
        const bool taken = !line.info.conditional || below(16) < 14;
        const Addr after = line.pc + (line.info.wide ? 4 : 2);
        const Addr next = n + 1 == body.size() ? body[0].pc : body[n + 1].pc;
        const auto run = [&](m7::Pipeline& p) {
          Cycle t = 0;
          if (line.info.memory) {
            t = p.issue(line.op, line.info, line.pc, access, 0, code);
          } else {
            t = p.issue(line.op, line.info, line.pc, 0, code);
          }
          if (line.info.kind == m7::Class::Other) p.busy(t + extra);
          if (line.info.memory && access.is_private()) p.followed(body[0].info, after);
          if (line.info.branch && !p.went(line.info, line.pc, next, taken)) {
            p.branched(line.info, line.pc, next, after, taken);
            if (p.misled() && body[0].info.kind == m7::Class::Load) {
              p.misled(body[0].info, body[0].access);
            }
          }
          return std::pair{t, p.cycle()};
        };
        ASSERT_EQ(run(remembers), run(works_out)) << round << ' ' << times << ' ' << n;
      }
      if (below(50) == 0) {  // An exception, with its frame in AXI SRAM.
        const Cycle now = remembers.cycle() + below(30);
        const m7::Access frame{
            .addr = 0x2400'9000 + 8 * below(16), .size = 32, .write = true, .multiple = true};
        remembers.stacked(frame, now);
        works_out.stacked(frame, now);
        remembers.restart(now + 10, body[0].pc);
        works_out.restart(now + 10, body[0].pc);
      }
      if (below(50) == 0) {  // An exception's read of a vector or a line of code.
        const Cycle now = remembers.cycle() + below(30);
        const bool last = below(2) == 0, code = below(2) == 0;
        const m7::Frame frame{
            .nearby = below(2) == 0, .at_end = below(2) == 0, .floating = below(2) == 0};
        remembers.entered(now, frame);
        works_out.entered(now, frame);
        const Cycle wait = remembers.fetches(now, last, code);
        ASSERT_EQ(wait, works_out.fetches(now, last, code));
        remembers.restart(now + 10 + wait, body[0].pc);
        works_out.restart(now + 10 + wait, body[0].pc);
      }
      if (below(50) == 0) {
        const m7::Access frame{.addr = 0x2400'9000 + 8 * below(16), .size = 32, .multiple = true};
        const Cycle now = remembers.cycle() + below(8);
        bool read = false, reads = false;
        const Cycle wait = remembers.unstacks(frame, now, true, read);
        ASSERT_EQ(wait, works_out.unstacks(frame, now, true, reads));
        ASSERT_EQ(read, reads);
      }
      if (below(50) == 0) {
        const Cycle now = remembers.cycle() + below(30);
        const unsigned code = look(body[0].pc, body[0].info.wide);
        remembers.restart(now, body[0].pc, code);
        works_out.restart(now, body[0].pc, code);
      }
    }
  }
}

// The data cache beside the pipeline, with the board's numbers from k2.py, k4.py and k5.py.
class M7DataCache : public ::testing::Test {
 protected:
  // Issues LDR.W or STR.W, each in the line after the other, and returns when it did.
  Cycle access(Addr addr, bool write, m7::Cacheable how = {true, true, true}) {
    const Op op = decode_v7m(write ? 0xF8C6 : 0xF8D6, 0x3000, true, true, false, true);
    m7::Access x{.addr = addr, .size = 4, .write = write};
    const Cycle earliest =
        cache_.issues(x, pipeline_.cycle(), false, wrote_, [&](Addr) { return how; });
    wrote_ = write;
    const Cycle t = pipeline_.issue(op, m7::info(op), pc_, x, earliest);
    pc_ += 4;
    if (m7::in_cache(x.addr)) cache_.issued(x, t);
    return t;
  }
  // As after a DSB.
  void rest() { pipeline_.busy(cache_.drained(pipeline_.cycle()) + 200); }
  // Puts lines in the cache, and waits until nothing is on its way.
  void warm(unsigned lines) {
    for (unsigned n = 0; n < lines; ++n) access(kData + 32 * n, false);
    rest();
  }
  std::vector<Cycle> times(const std::vector<std::pair<unsigned, bool>>& accesses) {
    std::vector<Cycle> t;
    for (const auto& [offset, write] : accesses) t.push_back(access(kData + offset, write));
    for (std::size_t n = t.size(); n-- > 0;) t[n] -= t[0];
    return t;
  }

  static constexpr Addr kData = 0x2401'8000;
  m7::DataCache cache_{0x8000};
  m7::Pipeline pipeline_;
  Addr pc_ = 0x1000;
  bool wrote_ = false;
};

using Cycles = std::vector<Cycle>;

TEST_F(M7DataCache, Loads) {
  // Misses are 6 cycles apart. The rest of a line follows its first doubleword.
  EXPECT_EQ(times({{0, false}, {32, false}, {64, false}, {96, false}}), (Cycles{0, 6, 12, 18}));
  rest();
  EXPECT_EQ(times({{0x110, false}, {0x108, false}}), (Cycles{0, 3}));
  rest();
  EXPECT_EQ(times({{0, false}, {4, false}, {32, false}, {36, false}}), (Cycles{0, 0, 1, 1}));
}

TEST_F(M7DataCache, Stores) {
  warm(16);
  // Four places. Then one is free 9 cycles after a store of half a doubleword.
  EXPECT_EQ(times({{0, true}, {8, true}, {16, true}, {24, true}, {32, true}, {40, true}}),
            (Cycles{0, 1, 2, 3, 9, 11}));
  rest();
  // Both halves share a place.
  EXPECT_EQ(times({{0, true},
                   {4, true},
                   {8, true},
                   {12, true},
                   {16, true},
                   {20, true},
                   {24, true},
                   {28, true},
                   {32, true},
                   {36, true}}),
            (Cycles{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
  rest();
  // Two halves that stay make a transfer wait, but not one that comes after a DSB.
  for (const bool before : {false, true}) {
    if (before) times({{0x100, true}, {0x108, true}});
    pipeline_.busy(pipeline_.cycle() + 200);
    m7::Access x{.addr = kData + 0x140, .size = 32, .write = true, .multiple = true};
    static_cast<void>(
        cache_.issues(x, pipeline_.cycle(), false, false, [](Addr) { return m7::Cacheable{}; }));
    EXPECT_GE(x.later, before ? 3 : 0);
    EXPECT_LE(x.later, before ? 4 : 0);
    rest();
  }
  // A load of the same word, which cannot issue with the store, and of another line.
  EXPECT_EQ(times({{0, true}, {0, false}}), (Cycles{0, 3}));
  rest();
  EXPECT_EQ(times({{0, true}, {64, false}}), (Cycles{0, 0}));
}

TEST_F(M7DataCache, WhatStaysInIt) {
  // Five lines share a set of four ways.
  for (unsigned n = 0; n < 5; ++n) access(kData + 0x2000 * n, false);
  EXPECT_EQ(cache_.tags().find(kData >> 5), nullptr);
  EXPECT_NE(cache_.tags().find((kData + 0x2000) >> 5), nullptr);
  // A line that is written as a whole does not go to the cache. Part of one does.
  for (unsigned n = 0; n < 32; n += 4) access(kData + 0x100 + n, true);
  access(kData + 0x200, true);
  rest();
  cache_.settle();
  EXPECT_EQ(cache_.tags().find((kData + 0x100) >> 5), nullptr);
  ASSERT_NE(cache_.tags().find((kData + 0x200) >> 5), nullptr);
  EXPECT_TRUE(cache_.tags().find((kData + 0x200) >> 5)->dirty);
  // Not if stores do not allocate, or nothing is cached.
  access(kData + 0x300, true, {.reads = true});
  access(kData + 0x320, false, {});
  cache_.settle();
  EXPECT_EQ(cache_.tags().find((kData + 0x300) >> 5), nullptr);
  EXPECT_EQ(cache_.tags().find((kData + 0x320) >> 5), nullptr);
}

// Code that turns on the caches runs with them from the next instruction on.
TEST_F(M7Cycles, CachesTurnedOnByTheCode) {
  // LDR R1 from CCR, ORR.W R1, R1, #0x30000, MOVS R2, #0
  const Code before{0xF64E, 0x5014, 0xF2CE, 0x0000, 0x6801, 0xF441, 0x3140, 0x2200};
  // DSB, ISB, MOVS R2, #100, then as often LDR.W R3, [R6], SUBS R2, #1 and BNE.
  const Code after{0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F, 0x2264, 0xF8D6, 0x3000, 0x3A01, 0xD1FB};
  const auto with = [&](const Code& store, Cycle slice) {
    return measure(kAxi, join(join(before, store), after), slice);
  };
  const std::uint32_t off = with({0xBF00}, 100'000);
  const std::uint32_t one = with({0x6001}, 100'000);  // STR R1, [R0]
  // STM R0!, {R1, R2}, which goes on to SHPR1 after CCR.
  const std::uint32_t two = with({0xC006}, 100'000);
  EXPECT_LT(one + 200, off);
  EXPECT_LE(two, one + 5);
  EXPECT_GE(two + 5, one);
  for (const Cycle slice : {Cycle{5}, Cycle{7}, Cycle{13}}) {
    EXPECT_EQ(with({0x6001}, slice), one) << slice;
    EXPECT_EQ(with({0xC006}, slice), two) << slice;
  }
}

// With both caches on and everything in them, an exception takes what it does in tightly coupled
// memory, and enters a cycle sooner if its vector and handler are both cached (the lab's k8.py).
TEST_F(M7Cycles, ExceptionsWithTheCachesOn) {
  // CCR to R0, LDR R1, [R0], ORR.W R1, R1, #0x30000, STR R1, [R0], DSB, ISB and MOVS R2, #5.
  const Code on{0xF64E, 0x5014, 0xF2CE, 0x0000, 0x6801, 0xF441, 0x3140,
                0x6001, 0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F, 0x2205, 0xBF00};
  // From the start of a line: DSB, NOPs, ISB, LDR.W R4, [R9], SVC, LDR.W R1, [R9] and DSB.
  Code loop = repeat({0xBF00}, 14, {0xF3BF, 0x8F4F});
  loop = join(loop, {0xF3BF, 0x8F6F, 0xF8D9, 0x4000, 0xDF00, 0xF8D9, 0x1000, 0xF3BF, 0x8F4F});
  loop = join(repeat({0xBF00}, 8, loop), {0x3A01});  // SUBS R2, #1, then BNE.
  loop.push_back(static_cast<std::uint16_t>(0xD100 | ((256 - loop.size() - 2) & 0xFF)));
  const Code body = join(on, loop);
  // LDR.W R10, [R9], four NOPs, LDR.W R11, [R9] and BX LR.
  const Code handler{0xF8D9, 0xA000, 0xBF00, 0xBF00, 0xBF00, 0xBF00, 0xF8D9, 0xB000, 0x4770};
  for (const Addr at : {kItcm, kAxi}) {
    for (unsigned place = 0; place < 8; ++place) {
      const Handlers handlers{.svc = handler,
                              .at = (place & 2) != 0 ? kAxiHandler : kItcmHandler,
                              .vectors = (place & 4) != 0 ? kAxiVectors : kDtcmVectors,
                              .stack = (place & 1) != 0 ? 0x2401'8000U : 0x2001'0000U};
      const Both board{place >= 6 ? 18 : 19, at == kAxi ? 15 : 14};
      for (const auto path : {Cpu::Direct::CodeAndData, Cpu::Direct::Code}) {
        path_ = path;
        for (const Cycle slice : {Cycle{7}, Cycle{13}, Cycle{100'000}}) {
          const auto regs = run(at, body, slice, handlers);
          EXPECT_EQ(Both(regs[10] - regs[4], regs[1] - regs[11]), board)
              << at << ' ' << place << ' ' << slice;
        }
      }
    }
  }
}

// The lab's f1.py and f3.py measured these with 2 and 7 wait states and the caches off. R6 is in
// flash.
TEST_F(M7Cycles, Flash) {
  data_ = 0x0800'0400;
  const Addr nearby = kFlash + 8;  // The probes began here in a line.
  const Code nop_w{0xF3AF, 0x8000};
  const Code load12{0xF8D6, 0x500C};
  const Code load36{0xF8D6, 0x5024};
  struct Case {
    Addr at;
    Code body;
    std::uint32_t two, seven;
  };
  const std::vector<Case> cases{
      {kItcm, kLoad, 8, 13},
      {kItcm, join(kLoad, {0xF8D6, 0x5004}), 8, 13},  // Of one doubleword,
      {kItcm, join(kLoad, load12), 11, 16},           // of one line,
      {kItcm, join(kLoad, load36), 13, 23},           // and of two.
      {kItcm, {0xF8D6, 0x201E}, 15, 25},              // Not aligned, from two lines.
      {nearby, repeat(nop_w, 16), 18, 28},
      {nearby, repeat(nop_w, 32), 36, 56},
      {nearby, repeat(nop_w, 64), 72, 112},
  };
  for (const auto path : {Cpu::Direct::CodeAndData, Cpu::Direct::Code}) {
    path_ = path;
    for (const Cycle slice : {Cycle{7}, Cycle{100'000}}) {
      for (std::size_t n = 0; n < cases.size(); ++n) {
        const Case& x = cases[n];
        flash_waits_ = 2;
        EXPECT_EQ(measure(x.at, x.body, slice), x.two) << n << ' ' << slice;
        flash_waits_ = 7;
        EXPECT_EQ(measure(x.at, x.body, slice), x.seven) << n << ' ' << slice;
      }
    }
  }
}

// The lab's k3.py and f1.py measured these with the core at 64 MHz and the AXI bus at 32, and the
// caches off.
TEST_F(M7Cycles, BusAtHalfTheClock) {
  bus_ = 2;
  const Code nop_w{0xF3AF, 0x8000};
  for (const auto path : {Cpu::Direct::CodeAndData, Cpu::Direct::Code}) {
    path_ = path;
    for (const Cycle slice : {Cycle{7}, Cycle{100'000}}) {
      for (const unsigned lines : {2U, 4U, 8U}) {
        const Code body = repeat(nop_w, 8 * lines);
        flash_waits_ = -1;
        EXPECT_EQ(measure(kAxi + 8, body, slice), 14 * lines) << slice;
        flash_waits_ = 2;
        EXPECT_EQ(measure(kFlash + 8, body, slice), 16 * lines) << slice;
        flash_waits_ = 7;
        EXPECT_EQ(measure(kFlash + 8, body, slice), 26 * lines) << slice;
      }
      flash_waits_ = -1;
      for (const unsigned loads : {1U, 2U, 4U, 8U}) {
        // One more if the first does not start with a cycle of the bus.
        const std::uint32_t cycles = measure(kItcm, repeat(kLoad, loads), slice);
        EXPECT_EQ(cycles - cycles % 2, 10 * loads) << loads << ' ' << slice;
      }
    }
  }
}

// The lab's f4.py measured entry and return with the vectors, the handler and the code in flash.
TEST_F(M7Cycles, ExceptionsInFlash) {
  Code loop = repeat({0xBF00}, 14, {0xF3BF, 0x8F4F});  // As above, with the caches off.
  loop = join(loop, {0xF3BF, 0x8F6F, 0xF8D9, 0x4000, 0xDF00, 0xF8D9, 0x1000, 0xF3BF, 0x8F4F});
  loop = join(repeat({0xBF00}, 8, loop), {0x3A01});
  loop.push_back(static_cast<std::uint16_t>(0xD100 | ((256 - loop.size() - 2) & 0xFF)));
  const Code body = join(repeat({0xBF00}, 13, {0x2205}), loop);
  const Code handler{0xF8D9, 0xA000, 0xBF00, 0xBF00, 0xBF00, 0xBF00, 0xF8D9, 0xB000, 0x4770};
  struct Case {
    char vectors, handler, code;
    Both two, seven;
  };
  for (const Case& x :
       {Case{'T', 'T', 'F', {19, 20}, {19, 25}}, Case{'T', 'F', 'T', {24, 14}, {29, 14}},
        Case{'T', 'F', 'F', {24, 20}, {29, 25}}, Case{'A', 'T', 'F', {23, 20}, {25, 25}},
        Case{'A', 'F', 'T', {28, 14}, {33, 14}}, Case{'F', 'T', 'T', {22, 14}, {22, 14}},
        Case{'F', 'T', 'F', {24, 20}, {31, 25}}, Case{'F', 'F', 'F', {29, 20}, {41, 25}},
        Case{'T', 'F', 'A', {25, 19}, {30, 19}}, Case{'F', 'T', 'A', {26, 19}, {26, 19}},
        Case{'F', 'F', 'A', {33, 19}, {43, 19}}}) {
    const Handlers handlers{.svc = handler,
                            .at = x.handler == 'F' ? kFlash + 0x2000 : kItcmHandler,
                            .vectors = x.vectors == 'F'   ? kFlash + 0x4000
                                       : x.vectors == 'A' ? kAxiVectors
                                                          : kDtcmVectors};
    const Addr at = x.code == 'F' ? kFlash : x.code == 'A' ? kAxi : kItcm;
    for (const auto path : {Cpu::Direct::CodeAndData, Cpu::Direct::Code}) {
      path_ = path;
      for (const Cycle slice : {Cycle{7}, Cycle{100'000}}) {
        for (const int waits : {2, 7}) {
          flash_waits_ = waits;
          const auto regs = run(at, body, slice, handlers);
          EXPECT_EQ(Both(regs[10] - regs[4], regs[1] - regs[11]), waits == 2 ? x.two : x.seven)
              << x.vectors << x.handler << x.code << ' ' << waits << ' ' << slice;
        }
      }
    }
  }
}

// Two words go to DTCM in a cycle, whether or not the bus is used for the first.
TEST_F(M7Cycles, FloatingPointFramesInPieces) {
  // FPCCR = 0x80000000, VMOV S0, R2, DSB, ISB and SVC. The handler is two NOPs and BX LR.
  const Code body{0xF64E, 0x7034, 0xF2CE, 0x0000, 0xF04F, 0x4100, 0x6001,
                  0xEE00, 0x2A10, 0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F, 0xDF00};
  const auto cycles = [&](Cycle slice) {
    const auto regs = run(kItcm, body, slice, {.svc = {0xBF00, 0xBF00, 0x4770}});
    return regs[5] - regs[4];
  };
  const std::uint32_t whole = cycles(100'000);
  for (const auto path : {Cpu::Direct::CodeAndData, Cpu::Direct::Code}) {
    path_ = path;
    for (const Cycle slice : {Cycle{5}, Cycle{7}, Cycle{13}, Cycle{100'000}})
      EXPECT_EQ(cycles(slice), whole) << slice;
  }
}

// Where a run ends and the next begins does not matter.
TEST_F(M7Cycles, InSlices) {
  for (const auto& [at, bus] : {std::pair{kItcm, 1U}, {kAxi, 1U}, {kItcm, 2U}, {kAxi, 2U}}) {
    bus_ = bus;
    for (const Code& body : {repeat(kAdds, 20), repeat(kNop, 40), repeat(kStore, 10),
                             repeat(kLoad, 6), repeat(kMrs, 3),
                             // Pairs of loads from one doubleword.
                             repeat({0xF8D6, 0x3000, 0xF8D6, 0x5004}, 6)}) {
      const std::uint32_t whole = measure(at, body);
      for (Cycle slice = 5; slice < 14; ++slice)
        EXPECT_EQ(measure(at, body, slice), whole) << slice;
    }
  }
}

// The next line of AXI SRAM is read once the queue has room for it, which goes by the bytes and
// by the instructions in it. All as measured on an STM32H723.
TEST_F(M7Cycles, AxiLinesOfBothSizes) {
  const Code wide{0xF3AF, 0x8000};  // NOP.W
  const auto cycles = [&](unsigned narrow, unsigned wides) {
    return measure(kAxi, repeat(wide, wides, repeat(kNop, narrow)));
  };
  EXPECT_EQ(cycles(16, 4), 11U);
  EXPECT_EQ(cycles(14, 8), 17U);
  EXPECT_EQ(cycles(14, 12), 19U);
  EXPECT_EQ(cycles(16, 8), 17U);
  EXPECT_EQ(cycles(16, 12), 19U);
  EXPECT_EQ(cycles(16, 16), 25U);
  EXPECT_EQ(cycles(20, 8), 18U);
  EXPECT_EQ(cycles(20, 16), 26U);
  EXPECT_EQ(cycles(24, 4), 17U);
  EXPECT_EQ(cycles(24, 12), 25U);
  EXPECT_EQ(cycles(30, 16), 33U);
}

// What is stored to AXI SRAM is written there later, and code that is read meanwhile waits. When
// that is depends on a timer and on how much waits. All as measured on an STM32H723.
TEST_F(M7Cycles, AxiStoresAreWrittenLater) {
  const Code wide{0xF3AF, 0x8000};  // NOP.W
  // Stores R2 to words of the line at R6, `every` instructions from one to the next.
  const auto cycles = [&](std::initializer_list<unsigned> words, unsigned every, unsigned then) {
    Code body;
    for (const unsigned word : words) {
      body = join(body, {0xF8C6, static_cast<std::uint16_t>(0x2000 | (word * 4))});
      body = repeat(wide, every - 1, body);
    }
    return measure(kAxi, repeat(wide, then, body));
  };
  EXPECT_EQ(cycles({0}, 5, 135), 137U);
  EXPECT_EQ(cycles({0, 1, 2, 3}, 5, 120), 137U);
  EXPECT_EQ(cycles({0, 1, 2, 3, 4, 5}, 5, 110), 137U);
  // Half a doubleword costs more.
  EXPECT_EQ(cycles({0, 1, 2, 3, 4, 5, 6}, 5, 105), 142U);
  // Close together they need more room, and the line goes at once.
  EXPECT_EQ(cycles({0, 1, 2, 3, 4, 5, 6}, 3, 119), 140U);
  // Two lines, on the same tick of the timer and on different ones.
  EXPECT_EQ(cycles({0, 8}, 60, 40), 162U);
  EXPECT_EQ(cycles({0, 8}, 70, 20), 161U);
  EXPECT_EQ(cycles({0, 8}, 70, 80), 220U);
  // Back to a line that still waits.
  EXPECT_EQ(cycles({0, 32, 1}, 8, 150), 172U);
  EXPECT_EQ(cycles({0, 32, 1, 33}, 3, 60), 71U);
  EXPECT_EQ(cycles({0, 32, 1, 33}, 3, 150), 162U);
  EXPECT_EQ(cycles({0, 32, 1, 33, 2, 34}, 3, 60), 74U);
  EXPECT_EQ(cycles({0, 32, 33, 1}, 1, 150), 154U);
  // The fifth makes the line go, and what is stored to it soon after follows at once.
  EXPECT_EQ(cycles({0, 2, 4, 6}, 8, 104), 135U);
  EXPECT_EQ(cycles({0, 2, 4, 6, 0}, 8, 96), 141U);
  EXPECT_EQ(cycles({0, 2, 4, 6, 0, 0}, 8, 88), 142U);
  EXPECT_EQ(cycles({0, 2, 4, 6, 0, 0, 0, 0}, 8, 72), 144U);
  EXPECT_EQ(cycles({0, 2, 4, 6, 1, 3, 5, 7}, 8, 72), 143U);
}

// The second eight bytes of a line are late if the first sixteen of the line before held seven
// instructions or more. All as measured on an STM32H723.
TEST_F(M7Cycles, AxiSecondDoubleword) {
  const Code wide{0xF3AF, 0x8000};  // NOP.W
  // One word for each letter: a NOP.W, or two NOPs. Then NOP.W.
  const auto cycles = [&](std::string_view words, unsigned then) {
    Code body;
    for (const char word : words) body = word == 'W' ? join(body, wide) : repeat(kNop, 2, body);
    return measure(kAxi, repeat(wide, then, body));
  };
  EXPECT_EQ(cycles("nnnWWWW", 1), 8U);
  EXPECT_EQ(cycles("nnnWWWW", 3), 10U);
  EXPECT_EQ(cycles("nnnWWWW", 9), 17U);
  for (const auto* words : {"nnWWWWW", "WWWWnnn", "nWnWWWW", "WnnnWWW"}) {
    EXPECT_EQ(cycles(words, 1), 8U) << words;
    EXPECT_EQ(cycles(words, 3), 9U) << words;
    EXPECT_EQ(cycles(words, 9), 16U) << words;
  }
}

// The next line of AXI SRAM can be asked for while a divide is waited for. After a divide that had
// to wait for another, fewer instructions make room for it. All as measured on an STM32H723.
TEST_F(M7Cycles, AxiLineDuringDivide) {
  const Code wide{0xF3AF, 0x8000};    // NOP.W
  const Code divide{0xFBB7, 0xF2F3};  // UDIV R2, R7, R3
  const Code again{0xFBB2, 0xF2F3};   // UDIV R2, R2, R3
  const auto cycles = [&](unsigned nops, unsigned divides, unsigned wides) {
    const Code body = repeat(again, divides - 1, join(repeat(kNop, nops), divide));
    return measure(kAxi, repeat(wide, wides, join(body, kAdds)));
  };
  EXPECT_EQ(cycles(0, 1, 14), 31U);
  EXPECT_EQ(cycles(4, 1, 14), 33U);
  EXPECT_EQ(cycles(5, 1, 14), 28U);
  EXPECT_EQ(cycles(6, 1, 14), 30U);
  EXPECT_EQ(cycles(7, 1, 14), 30U);
  EXPECT_EQ(cycles(7, 1, 8), 26U);
  EXPECT_EQ(cycles(5, 2, 14), 51U);
  EXPECT_EQ(cycles(6, 2, 14), 52U);
  EXPECT_EQ(cycles(7, 2, 14), 47U);
  EXPECT_EQ(cycles(8, 2, 14), 49U);
}

// A branch waits for the flags of a MULS, even if they were set again since. What reads C does not
// issue with what sets it. In an IT block 16-bit instructions leave the flags alone. All as
// measured on an STM32H723.
TEST_F(M7Cycles, FlagsFromTheInstructionBefore) {
  constexpr std::uint16_t nop = 0xBF00;
  constexpr std::uint16_t muls = 0x435A;   // MULS R2, R3, R2
  constexpr std::uint16_t cmp = 0x2B03;    // CMP R3, #3
  constexpr std::uint16_t beq = 0xD000;    // Forward, and not taken.
  constexpr std::uint16_t adcs = 0x415A;   // ADCS R2, R3
  constexpr std::uint16_t adds = 0x3201;   // ADDS R2, #1
  constexpr std::uint16_t movs = 0x2201;   // MOVS R2, #1
  constexpr std::uint16_t ands = 0x401A;   // ANDS R2, R3
  constexpr std::uint16_t lsls = 0x005A;   // LSLS R2, R3, #1
  constexpr std::uint16_t moved = 0x001A;  // MOVS R2, R3
  constexpr std::uint16_t it = 0xBF08;     // IT EQ
  const auto cycles = [&](const Code& code) { return measure(kItcm, repeat(code, 8)); };
  EXPECT_EQ(cycles({muls, beq, nop}), 24U);
  EXPECT_EQ(cycles({muls, nop, beq, nop, nop}), 24U);
  EXPECT_EQ(cycles({muls, nop, nop, beq, nop}), 24U);
  EXPECT_EQ(cycles({muls, cmp, beq}), 16U);
  EXPECT_EQ(cycles({muls, muls, beq, nop}), 40U);
  EXPECT_EQ(cycles({muls, cmp, nop, beq}), 16U);
  EXPECT_EQ(cycles({cmp, adcs, nop}), 16U);
  EXPECT_EQ(cycles({adds, adcs, nop}), 16U);
  EXPECT_EQ(cycles({lsls, adcs, nop}), 16U);
  EXPECT_EQ(cycles({cmp, 0xEA4F, 0x0233, nop}), 16U);  // RRX R2, R3
  EXPECT_EQ(cycles({cmp, nop, adcs}), 12U);
  // These do not set C.
  EXPECT_EQ(cycles({moved, adcs, nop}), 12U);
  EXPECT_EQ(cycles({ands, adcs, nop}), 16U);
  EXPECT_EQ(cycles({movs, adcs, nop}), 12U);
  EXPECT_EQ(cycles({muls, adcs, nop}), 24U);
  EXPECT_EQ(cycles({it, muls, it, movs}), 16U);
  EXPECT_EQ(cycles({cmp, it, muls, it, movs, nop}), 24U);
  EXPECT_EQ(cycles({it, muls, nop, beq}), 16U);
}

// Exception entry and return go by where the vectors, the handler, the frame and the code are. An
// interrupt lets the code before it run for longer. All as measured on an STM32H723.
TEST_F(M7Cycles, ExceptionEntryAndReturn) {
  const Code svc{0xDF00};
  EXPECT_EQ(interrupted(kItcm, svc), Both(19, 14));
  EXPECT_EQ(interrupted(kAxi, svc), Both(19, 19));
  EXPECT_EQ(interrupted(kItcm, svc, {.at = kAxiHandler}), Both(23, 13));
  EXPECT_EQ(interrupted(kAxi, svc, {.at = kAxiHandler}), Both(23, 18));
  EXPECT_EQ(interrupted(kAxi, svc, {.vectors = kAxiVectors}).first, 23U);
  EXPECT_EQ(interrupted(kAxi, svc, {.at = kAxiHandler, .vectors = kAxiVectors}).first, 27U);
  // A frame in AXI SRAM, at each doubleword of a line.
  const std::array<std::uint32_t, 4> to_itcm{22, 17, 17, 17};
  const std::array<std::uint32_t, 4> to_axi{28, 23, 22, 21};
  for (unsigned n = 0; n < 4; ++n) {
    const Handlers handlers{.stack = 0x2401'8000 + n * 8};
    EXPECT_EQ(interrupted(kItcm, svc, handlers), Both(19, to_itcm[n]));
    EXPECT_EQ(interrupted(kAxi, svc, handlers), Both(19, to_axi[n]));
  }
  // PUSH {R4, LR}, eight NOPs and POP {R4, PC}.
  const Code pop = join(repeat(kNop, 8, {0xB510}), {0xBD10});
  EXPECT_EQ(interrupted(kItcm, svc, {}, pop), Both(19, 19));
  EXPECT_EQ(interrupted(kAxi, svc, {}, pop), Both(19, 24));
}

// A frame in AXI SRAM waits in the store buffer, as far as there is room. A return is quicker while
// it does. What the handler stores makes it go. All as measured on an STM32H723.
TEST_F(M7Cycles, FramesInTheStoreBuffer) {
  const auto cycles = [&](unsigned doubleword, const Code& last) {
    const Handlers handlers{.stack = 0x2401'8000 + doubleword * 8};
    return interrupted(kItcm, {0xDF00}, handlers, join(repeat(kNop, 30, last), {0x4770})).second;
  };
  const std::array<std::uint32_t, 4> nothing{37, 32, 32, 32};
  const std::array<std::uint32_t, 4> strd{38, 33, 33, 43};
  const std::array<std::uint32_t, 4> push{39, 34, 44, 44};
  const std::array<std::uint32_t, 4> str{37, 32, 32, 46};
  for (unsigned n = 0; n < 4; ++n) {
    EXPECT_EQ(cycles(n, {}), nothing[n]) << n;
    EXPECT_EQ(cycles(n, {0xE94D, 0x0110}), strd[n]) << n;  // STRD R0, R1, [SP, #-64]
    EXPECT_EQ(cycles(n, {0xB40F, 0xB004}), push[n]) << n;  // PUSH {R0-R3}; ADD SP, #16
    EXPECT_EQ(cycles(n, {0xF84D, 0x0C40}), str[n]) << n;   // STR R0, [SP, #-64]
  }
}

TEST_F(M7Cycles, InterruptsLetInstructionsFinish) {
  const Code pend{0xF8C8, 0xC000};  // STR.W R12, [R8]
  EXPECT_EQ(interrupted(kItcm, repeat(kAdds, 30, pend)), Both(16, 36));
  EXPECT_EQ(interrupted(kAxi, repeat(kAdds, 30, pend)), Both(16, 42));
  // A divide that would take too long starts again after the handler.
  EXPECT_EQ(interrupted(kItcm, join(pend, {0xBF00, 0xFBBC, 0xF2F3})).first, 16U);
  // The first handler pends the second, which reads the counter into R7.
  Handlers chain{.svc = {0xF8C8, 0xC000, 0xBF00, 0xBF00, 0xBF00, 0xBF00, 0xF8D9, 0xB000, 0x4770},
                 .pendsv = {0xF8D9, 0x7000, 0x4770}};
  const auto next = [&] {
    const auto regs = run(kItcm, {0xDF00}, 100'000, chain);
    return regs[7] - regs[11];
  };
  EXPECT_EQ(next(), 13U);
  chain.vectors = kAxiVectors;
  EXPECT_EQ(next(), 17U);
}

// A load of what was only just stored waits, for longer the more is still to be written to that
// half of the memory. All as measured on an STM32H723.
TEST_F(M7Cycles, ReloadsWhatWasStored) {
  const Code store{0xF8CD, 0x3000};  // STR.W R3, [SP]
  const Code half{0xF8AD, 0x3000};   // STRH.W R3, [SP]
  const Code other{0xF8CD, 0x3008};  // STR.W R3, [SP, #8]
  const Code load{0xF8DD, 0x3000};   // LDR.W R3, [SP]
  const auto cycles = [&](const Code& stores, unsigned adds, const Code& after = {}) {
    return measure(kItcm, join(join(repeat(kAdds, adds, stores), load), after));
  };
  EXPECT_EQ(cycles(store, 0), 8U);
  EXPECT_EQ(cycles(store, 1), 7U);
  EXPECT_EQ(cycles(store, 4), 7U);
  EXPECT_EQ(cycles(store, 5), 6U);
  EXPECT_EQ(cycles(repeat(store, 2), 0), 10U);
  EXPECT_EQ(cycles(repeat(store, 2), 1), 9U);
  EXPECT_EQ(cycles(repeat(store, 2), 4), 8U);
  EXPECT_EQ(cycles(repeat(store, 4), 0), 13U);
  EXPECT_EQ(cycles(repeat(store, 4), 1), 12U);
  // A store to the same half counts if it came before, but not one after it.
  EXPECT_EQ(cycles(join(other, store), 0), 10U);
  EXPECT_EQ(cycles(join(store, other), 0), 7U);
  // While part of a word is written the load tries again every other cycle.
  EXPECT_EQ(cycles(half, 0), 11U);
  EXPECT_EQ(cycles(half, 4), 10U);
  EXPECT_EQ(cycles(half, 5), 9U);
  EXPECT_EQ(cycles(half, 6), 10U);
  // What issues after it. An ADDS that was to issue with the load waits too.
  EXPECT_EQ(cycles(repeat(store, 2), 0, repeat(kAdds, 2)), 10U);
  EXPECT_EQ(cycles(store, 2, repeat(kAdds, 3)), 9U);
  EXPECT_EQ(cycles(repeat(store, 2), 0, {0x3301}), 10U);  // ADDS R3, #1
  EXPECT_EQ(cycles(store, 2, other), 9U);
  EXPECT_EQ(cycles(store, 0, other), 8U);
}

// When a loop ends, the line it is in is still there. A branch from it to another line does not
// wait for the rest of it. All as measured on an STM32H723.
TEST_F(M7Cycles, AxiLoopEnds) {
  // One more pass of a loop around a loop of `count` passes, `pad` halfwords into its line.
  const auto pass = [&](std::uint16_t count, unsigned pad) {
    const auto body = [&](std::uint16_t passes) {
      Code code = repeat(kNop, 13, {static_cast<std::uint16_t>(0x2300 | passes)});  // MOVS R3
      code.push_back(static_cast<std::uint16_t>(0x2500 | count));                   // MOVS R5
      code = repeat(kNop, pad, code);
      code = join(code, {0x3D01, 0xD1FD});  // SUBS R5, #1; BNE to it
      code = join(code, {0xF000, static_cast<std::uint16_t>(0xB800 | (43 - pad))});  // B.W
      code = repeat(kNop, 43 - pad, code);
      return join(code, {0x3B01, 0xD1CD});  // SUBS R3, #1; BNE to the MOVS R5
    };
    return measure(kAxi, body(6)) - measure(kAxi, body(5));
  };
  const std::pair<unsigned, std::uint32_t> known[] = {{0, 32}, {1, 31}, {2, 42}, {3, 32},
                                                      {4, 34}, {5, 33}, {8, 36}, {11, 36}};
  for (const auto& [pad, cycles] : known) {
    EXPECT_EQ(pass(12, pad), cycles) << pad;
    // A pass is one cycle, or two where the loop is in two doublewords.
    EXPECT_EQ(pass(40, pad), cycles + (pad == 2 ? 56U : 28U)) << pad;
  }
}

// AXI SRAM gives code 32 bytes at a time: a line in every 8 cycles, or 9 in some.
TEST_F(M7Cycles, AxiCode) {
  EXPECT_EQ(measure(kItcm, repeat(kNop, 48)), 24U);
  EXPECT_EQ(measure(kAxi, repeat(kNop, 13)), 8U);
  EXPECT_EQ(measure(kAxi, repeat(kNop, 24)), 13U);
  EXPECT_EQ(measure(kAxi, repeat(kNop, 31)), 17U);
  EXPECT_EQ(measure(kAxi, repeat(kNop, 48)), 26U);
  // A load waits for the line being read, and the next line for the load.
  EXPECT_EQ(measure(kAxi, join(repeat(kAddW, 8), kLoad)), 19U);
  EXPECT_EQ(measure(kAxi, join(repeat(kAddW, 15), kLoad)), 27U);
  EXPECT_EQ(measure(kAxi, join(repeat(kAddW, 24), kLoad)), 35U);
}

// Which of a load and a line of code AXI SRAM reads first depends on when the load issues. The
// board's numbers, with the first read of the counter 20 bytes into a line.
TEST_F(M7Cycles, AxiCodeAndLoads) {
  const auto loads = [&](const Code& before, const std::vector<std::uint32_t>& board) {
    for (unsigned n = 0; n < board.size(); ++n)
      EXPECT_EQ(measure(kAxi + 20, join(repeat(before, n), kLoad)), board[n]) << n;
  };
  loads(kNop, {9, 11, 11, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 18, 19, 19, 20, 20});
  loads(kAddW, {9,  11, 17, 17, 17, 17, 17, 17, 17, 19, 25, 25,
                25, 25, 25, 25, 25, 27, 33, 33, 33, 33, 33, 33});
}

// An exception reads its vector and its handler from AXI SRAM after what is being written there.
// The board's numbers for two lines stored to well before an SVC, less a cycle for every two NOPs.
TEST_F(M7Cycles, ExceptionsMeetWrites) {
  const Code stores{0xF8C6, 0x3000, 0xF8C6, 0x3020};  // STR.W R3, [R6] and [R6, #32]
  const auto entries = [&](unsigned first, Handlers handlers, const std::vector<unsigned>& board) {
    for (unsigned i = 0; i < board.size(); ++i) {
      const unsigned nops = first + 2 * i;
      const Code body = join(repeat(kNop, nops, stores), {0xDF00});  // SVC #0
      EXPECT_EQ(interrupted(kItcm, body, handlers).first - nops / 2, board[i]) << nops;
    }
  };
  entries(200, {}, {21, 21, 21, 21});
  entries(232, {.vectors = kAxiVectors}, {26, 26, 29, 28, 27});
  entries(246, {.vectors = kAxiVectors}, {29, 28, 27});
  entries(226, {.at = kAxiHandler}, {26, 26, 29, 28, 27});
  entries(240, {.at = kAxiHandler}, {29, 28, 27});
}

// A frame in DTCM needs a place in the store buffer too, so when four doublewords wait it makes
// their line go, and the vector comes later. All as measured on an STM32H723.
TEST_F(M7Cycles, FramesNeedRoom) {
  const std::array<unsigned, 5> board{23, 0, 26, 27, 28};
  for (const unsigned waiting : {0U, 2U, 3U, 4U}) {
    Code stores;
    for (unsigned n = 0; n < waiting; ++n)  // STR.W R3, [R6, #n * 8]
      stores = join(stores, {0xF8C6, static_cast<std::uint16_t>(0x3000 | (n * 8))});
    for (const unsigned nops : {2U, 4U, 8U, 20U, 60U}) {
      const Code body = join(repeat(kNop, nops, stores), {0xDF00});  // SVC #0
      EXPECT_EQ(interrupted(kItcm, body, {.vectors = kAxiVectors}).first - nops / 2, board[waiting])
          << waiting << " wait, " << nops;
    }
  }
}

// What is stored to a line that a store to DTCM made to go follows it until it is written, which
// takes longer for four doublewords than for three. All as measured on an STM32H723.
TEST_F(M7Cycles, StoresFollowTheirLine) {
  const auto cycles = [&](std::initializer_list<unsigned> offsets, unsigned nops) {
    Code body;
    for (const unsigned at : offsets)  // STR.W R3, [R6, #at]
      body = join(body, {0xF8C6, static_cast<std::uint16_t>(0x3000 | at)});
    body = repeat(kNop, nops, join(body, {0xF8CD, 0x3004}));  // STR.W R3, [SP, #4]
    body = repeat(kNop, 30, join(body, {0xF8C6, 0x3004}));    // STR.W R3, [R6, #4]
    return measure(kItcm, join(body, {0xF8D6, 0x3004})) - nops / 2;
  };
  for (const unsigned nops : {0U, 10U, 18U, 20U}) EXPECT_EQ(cycles({0, 8, 16, 20}, nops), 28U);
  for (const unsigned nops : {22U, 24U, 30U}) EXPECT_EQ(cycles({0, 8, 16, 20}, nops), 22U);
  for (const unsigned nops : {8U, 20U, 28U}) EXPECT_EQ(cycles({0, 8, 16, 24}, nops), 28U);
  for (const unsigned nops : {30U, 32U, 40U}) EXPECT_EQ(cycles({0, 8, 16, 24}, nops), 22U);
}

// The core first takes from the base register what memory a store goes to. One of two words whose
// base is at the end of DTCM asks for room among those to AXI SRAM, and makes their line go when
// three doublewords wait. All as measured on an STM32H723.
TEST_F(M7Cycles, StoresFromTheEndOfDtcm) {
  const Code inside{0xF64F, 0x72C0, 0xF2C2, 0x0201};  // MOVW R2, #0xFFC0; MOVT R2, #0x2001
  const Code end{0xF240, 0x0200, 0xF2C2, 0x0202};     // MOVW R2, #0; MOVT R2, #0x2002
  const Code word{0xF842, 0x3C40};                    // STR.W R3, [R2, #-64]
  const Code words{0xE942, 0x3310};                   // STRD R3, R3, [R2, #-64]
  const auto cycles = [&](const Code& base, unsigned waiting, const Code& store) {
    Code body = repeat(kNop, 20, base);
    for (unsigned n = 0; n < waiting; ++n)  // STR.W R3, [R6, #n * 8]
      body = join(body, {0xF8C6, static_cast<std::uint16_t>(0x3000 | (n * 8))});
    body = join(repeat(kNop, 8, body), store);
    return measure(kItcm, join(body, {0xF8D6, 0x3000}));  // LDR.W R3, [R6]
  };
  for (const Code& base : {inside, end}) {
    const unsigned more = base == end ? 1 : 0;
    EXPECT_EQ(cycles(base, 2, {}), 17U);
    EXPECT_EQ(cycles(base, 3, {}), 18U);
    EXPECT_EQ(cycles(base, 2, word), 18 + more);
    EXPECT_EQ(cycles(base, 3, word), 19 + more);
    EXPECT_EQ(cycles(base, 4, word), 40U);
    EXPECT_EQ(cycles(base, 2, words), 19 + more);
    EXPECT_EQ(cycles(base, 3, words), more == 0 ? 20U : 38U);
    EXPECT_EQ(cycles(base, 4, words), 40U);
  }
}

// Every probe has to match in all five passes, or keep its known difference.
TEST(Firmware, Stm32h723Pipeline) { replay_m7("pipeline", {{"ldr_post", 37}}); }

TEST(Firmware, Stm32h723Flow) { replay_m7("flow", {{"short_pad1", 35}, {"short_pad5", 36}}); }

TEST(Firmware, Stm32h723Context) { replay_m7("context", {}); }

TEST(Firmware, Stm32h723Integer) { replay_m7("integer", {}); }

// The core timing profiles buffer results in DTCM. Every sample in every
// sweep must agree, including both kinds of extended exception frame.
TEST(Firmware, Stm32h723BatchDtcm) { replay_m7("batch_dtcm", {}); }
TEST(Firmware, Stm32h723SplitDtcm) { replay_m7("split_dtcm", {{"pair6", 7}, {"mul7", 12}}); }
TEST(Firmware, Stm32h723ItcmDtcm) { replay_m7("itcm_dtcm", {}); }
TEST(Firmware, Stm32h723FramesDtcm) { replay_m7("frames_dtcm", {}); }

// Keep the original shared-AXI captures as a separate contention check.
TEST(Firmware, Stm32h723Itcm) {
  const std::map<std::string, unsigned> pending{
      {"svc_off2", 46}, {"svc_off4", 46}, {"svc2", 90}, {"svc8", 355}};
  replay_m7("itcm", pending);
}

TEST(Firmware, Stm32h723Batch) {
  const std::map<std::string, unsigned> pending{{"svc_off8", 49}, {"svc2", 96}};
  replay_m7("batch", pending);
}

TEST(Firmware, Stm32h723Split) {
  const std::map<std::string, unsigned> pending{{"pair6", 7}, {"mul7", 12}};
  replay_m7("split", pending);
}

TEST(Firmware, Stm32h723Frames) {
  const std::map<std::string, unsigned> pending{{"basic_return_off0", 20}, {"eager_entry_off2", 28},
                                                {"eager_return_off2", 22}, {"eager_entry_off4", 28},
                                                {"eager_return_off4", 22}};
  replay_m7("frames", pending);
}

// With code, data and stack in AXI SRAM and both caches on. The first sweep finds them empty. The
// others are exact, but for some that go to one address again and again.
TEST(Firmware, Stm32h723BatchCached) { replay_m7("batch_cached", {{"svc", 43}}, 6); }
TEST(Firmware, Stm32h723SplitCached) { replay_m7("split_cached", {}, 6); }
TEST(Firmware, Stm32h723FramesCached) {
  replay_m7("frames_cached", {}, 6);
  replay_m7("frames_cached", {}, 6, 7);
}
TEST(Firmware, Stm32h723PipelineCached) {
  replay_m7("pipeline_cached",
            {{"ldr_same", 17}, {"str_pair", 21}, {"ldr_same_bank", 17}, {"ldr_post", 37}}, 6);
}
TEST(Firmware, Stm32h723FlowCached) {
  const std::map<std::string, unsigned> pending{
      {"short_pad1", 35}, {"short_pad5", 36}, {"stack1", 17}, {"stack2", 17}, {"stack3", 25},
      {"stack4", 21},     {"stack6", 29},     {"stack8", 36}, {"store3", 14}, {"store4", 13},
      {"store5", 15},     {"store6", 18},     {"store7", 26}, {"store8", 23}, {"load3", 9}};
  replay_m7("flow_cached", pending, 6);
}

// One of the STM32H723's probes in C. Has it run to its end, and gives what was found, by the step
// it had reached.
struct H723Probe {
  using Kind = m7::StaleData::Kind;

  explicit H723Probe(const std::string& name) {
    auto spec = load_board(FLUFFY_SOURCE_DIR "/hw/stm32h723/board-dma.toml");
    spec.core.vector_table = 0x2400'8000;
    Board board(spec, {.uart_output = [](char) {}, .log = [](const std::string&) {}});
    board.on_stale = [&](const m7::StaleData& s) {
      std::array<std::uint8_t, 4> step{};
      ASSERT_TRUE(board.system().debug_read(board.port(), 0x2000'0000, step));
      ++found[step[0]][s.kind];
      told.push_back(s);
    };
    const auto file = load(FLUFFY_TEST_FIRMWARE "/stm32h723_" + name + ".elf");
    const auto parsed = parse_elf(file);
    const auto symbols = code_symbols(file);
    const auto done = std::find_if(symbols.begin(), symbols.end(),
                                   [](const auto& s) { return s.name == "batch_done"; });
    if (!std::holds_alternative<ElfImage>(parsed) || done == symbols.end() ||
        !load_elf(std::get<ElfImage>(parsed), board.system(), board.port()).empty()) {
      ADD_FAILURE() << name;
      return;
    }
    board.cpu().set_special(20, 4);
    board.cpu().add_breakpoint(done->address);
    EXPECT_EQ(board.system().run(20'000'000), StopReason::Stopped);
    std::array<std::uint32_t, 256> r{};
    std::array<std::uint8_t, sizeof r> bytes{};
    EXPECT_TRUE(board.system().debug_read(board.port(), 0x2400'9000, bytes));
    std::memcpy(r.data(), bytes.data(), bytes.size());
    EXPECT_EQ(r[10], 0x4d37524dU);

    std::ifstream capture(FLUFFY_CAPTURES "/stm32h723-" + name + ".csv");
    std::string line;
    EXPECT_TRUE(std::getline(capture, line));
    for (unsigned n = 16; std::getline(capture, line); ++n) {
      std::replace(line.begin(), line.end(), ',', ' ');
      std::istringstream row(line);
      Row& now = rows.emplace_back();
      EXPECT_TRUE(row >> now.name >> now.board);
      now.here = r.at(n);
    }
  }

  // Every mistake gives wrong data on the board and none here, and the rest is as on the board.
  // Times are close.
  void check(double part, double cycles) const {
    for (const Row& row : rows) {
      if (row.name.ends_with("_wrong") || row.name.ends_with("_right")) {
        EXPECT_EQ(row.here, 0U) << row.name;
        EXPECT_EQ(row.board != 0, row.name.ends_with("_wrong")) << row.name;
      } else if (row.name.starts_with("cycles_")) {
        EXPECT_NEAR(row.here, row.board, row.board * part + cycles) << row.name;
      } else {
        // At the end of the last character BUSY is still set on the board, but not after a read of
        // ISR.
        const std::uint32_t apart = row.name == "two_end_isr" ? 1U << 16 : 0;
        EXPECT_EQ(row.here | apart, row.board | apart)
            << row.name << std::hex << " " << row.here << " " << row.board;
      }
    }
  }

  struct Row {
    std::string name;
    std::uint32_t board = 0;
    std::uint32_t here = 0;
  };
  std::vector<Row> rows;
  std::map<unsigned, std::map<Kind, unsigned>> found;
  std::vector<m7::StaleData> told;
};

using Found = std::map<unsigned, std::map<m7::StaleData::Kind, unsigned>>;

// Each mistake in how the data cache is maintained around DMA1 is reported. The steps are twice the
// case, and 1 more where it is done right.
TEST(Firmware, Stm32h723Stale) {
  using Kind = m7::StaleData::Kind;
  const H723Probe probe("stale");
  probe.check(0.1, 20);
  EXPECT_EQ(probe.rows.size(), 63U);
  EXPECT_EQ(probe.found, (Found{{0, {{Kind::CoreReads, 64}}},
                                {2, {{Kind::OtherReads, 8}}},
                                {4, {{Kind::OtherReads, 8}}},
                                {6, {{Kind::BothWrote, 8}}},
                                {8, {{Kind::Dropped, 8}}}}));
  for (const m7::StaleData& s : probe.told) {
    EXPECT_GE(s.pc, 0x2400'8000U);
    EXPECT_LT(s.pc, 0x2400'9000U);
    EXPECT_EQ(s.by, s.kind == Kind::Dropped ? "" : "dma1 stream 0");
  }
}

// The same for code that is written while a cache can have what was there.
TEST(Firmware, Stm32h723Code) {
  using Kind = m7::StaleData::Kind;
  const H723Probe probe("code");
  probe.check(0, 0);
  EXPECT_EQ(probe.rows.size(), 8U);
  EXPECT_EQ(probe.found, (Found{{0, {{Kind::OldCode, 32}}},
                                {2, {{Kind::NewCode, 32}}},
                                {4, {{Kind::OldCode, 32}}},
                                {6, {{Kind::OldCode, 32}}}}));
  for (const m7::StaleData& s : probe.told)
    EXPECT_EQ(s.pc == 0, s.by == "dma1 stream 0") << std::hex << s.addr;
}

// And for a USART's DMA. What that and the DMA controller do is as on the board.
TEST(Firmware, Stm32h723Requests) {
  using Kind = m7::StaleData::Kind;
  const H723Probe probe("requests");
  probe.check(0.01, 80);
  EXPECT_EQ(probe.rows.size(), 91U);
  EXPECT_EQ(probe.found, (Found{{0, {{Kind::CoreReads, 32}}}, {2, {{Kind::OtherReads, 1}}}}));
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
