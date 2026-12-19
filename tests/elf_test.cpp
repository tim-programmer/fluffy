// SPDX-License-Identifier: Apache-2.0
#include "host/elf.hpp"

#include <gtest/gtest.h>

#include <array>
#include <fstream>
#include <iterator>
#include <random>

#include "scripted_master.hpp"

namespace fluffy {
namespace {

using Bytes = std::vector<std::uint8_t>;

void put32(Bytes& file, std::size_t at, std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) file[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

// One segment of four bytes, stored at 0x100 and run from 0x20000000.
Bytes sample() {
  Bytes file(88);
  constexpr std::array<std::uint8_t, 6> kIdent{0x7F, 'E', 'L', 'F', 1, 1};
  std::copy(kIdent.begin(), kIdent.end(), file.begin());
  file[16] = 2;   // Executable.
  file[18] = 40;  // Arm.
  put32(file, 24, 0x101);
  put32(file, 28, 52);
  file[42] = 32;
  file[44] = 1;
  put32(file, 52, 1);  // Loadable.
  put32(file, 56, 84);
  put32(file, 60, 0x2000'0000);
  put32(file, 64, 0x100);
  put32(file, 68, 4);
  put32(file, 72, 64);  // The rest is zero-initialised.
  put32(file, 84, 0xDEADBEEF);
  return file;
}

TEST(Elf, LoadsAtTheLoadAddress) {
  const auto parsed = parse_elf(sample());
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  const auto& image = std::get<ElfImage>(parsed);
  EXPECT_EQ(image.entry, 0x101U);

  test::ScriptedMaster m({test::read(0x100)});
  System system;
  const PortId port = system.add_master(m);
  system.map(port, 0, 0x200, system.add_device<Memory>(0x200, Memory::Options{.writable = false}));
  EXPECT_EQ(load_elf(image, system, port), "");
  system.run();
  EXPECT_EQ(m.results.at(0).data, 0xDEADBEEFU);
}

TEST(Elf, ReportsSegmentsWithNowhereToGo) {
  const auto parsed = parse_elf(sample());
  test::ScriptedMaster m({});
  System system;
  const PortId port = system.add_master(m);
  EXPECT_EQ(load_elf(std::get<ElfImage>(parsed), system, port),
            "no single memory holds 4 bytes at 0x00000100");
}

TEST(Elf, RejectsBadFiles) {
  const auto rejected = [](const Bytes& file) {
    return std::holds_alternative<ElfError>(parse_elf(file));
  };
  EXPECT_TRUE(rejected({}));
  for (const std::size_t at : {0U, 4U, 5U, 16U, 18U, 42U, 44U}) {
    Bytes file = sample();
    file[at] = 0;
    EXPECT_TRUE(rejected(file)) << "byte " << at;
  }
  for (const std::size_t at : {28U, 56U, 68U}) {
    Bytes file = sample();
    put32(file, at, 0xFFFF'FFFF);
    EXPECT_TRUE(rejected(file)) << "word " << at;
  }
  Bytes cut = sample();
  while (!cut.empty()) {
    cut.pop_back();
    EXPECT_TRUE(rejected(cut));
  }
}

TEST(Elf, CodeSymbolsCheckSectionAndStringBounds) {
  Bytes file = sample();
  file.resize(268);
  put32(file, 32, 88);
  file[46] = 40;
  file[48] = 4;
  put32(file, 128 + 8, 4); // Executable section.
  put32(file, 168 + 4, 2); // Symbol table.
  put32(file, 168 + 16, 248);
  put32(file, 168 + 20, 16);
  put32(file, 168 + 24, 3);
  put32(file, 168 + 36, 16);
  put32(file, 208 + 16, 264); // String table.
  put32(file, 208 + 20, 4);
  put32(file, 248, 1);
  put32(file, 252, 0x101);
  file[260] = 2;
  file[262] = 1;
  file[265] = 'o';
  file[266] = 'k';
  const auto symbols = code_symbols(file);
  ASSERT_EQ(symbols.size(), 1U);
  EXPECT_EQ(symbols.front().name, "ok");
  EXPECT_EQ(symbols.front().address, 0x100U);
  EXPECT_TRUE(symbols.front().function);
  file[267] = 'x';
  EXPECT_TRUE(code_symbols(file).empty());
  file[267] = 0;
  for (const auto at : {32, 184, 188, 192, 224, 228, 248}) {
    auto bad = file;
    put32(bad, static_cast<std::size_t>(at), 0xFFFF'FFFF);
    EXPECT_TRUE(code_symbols(bad).empty());
  }
  while (!file.empty()) {
    file.pop_back();
    EXPECT_TRUE(code_symbols(file).empty());
  }
}

TEST(Elf, SurvivesCorruption) {
  std::mt19937 random(1);
  for (int i = 0; i < 20'000; ++i) {
    Bytes file = sample();
    for (int n = 0; n < 4; ++n) file[random() % file.size()] = static_cast<std::uint8_t>(random());
    (void)parse_elf(file);
    (void)code_symbols(file);
  }
}

#ifdef FLUFFY_TEST_FIRMWARE
TEST(Elf, LoadsToolchainOutput) {
  std::ifstream stream(FLUFFY_TEST_FIRMWARE "/minimal.elf", std::ios::binary);
  const Bytes file{std::istreambuf_iterator<char>(stream), {}};
  const auto parsed = parse_elf(file);
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  test::ScriptedMaster m({test::read(0), test::read(4), test::read(8)});
  System system;
  const PortId port = system.add_master(m);
  system.map(port, 0, 0x1000,
             system.add_device<Memory>(0x1000, Memory::Options{.writable = false}));
  ASSERT_EQ(load_elf(std::get<ElfImage>(parsed), system, port), "");
  system.run();
  EXPECT_EQ(m.results.at(0).data, 0x2000'1000U);  // Initial stack pointer.
  EXPECT_EQ(m.results.at(1).data, 0x0000'0009U);  // Reset vector, with the Thumb bit.
  EXPECT_EQ(m.results.at(2).data, 0xE7FE'BF30U);  // wfi, then a branch to itself.
}
#endif

TEST(Elf, RejectsAmplificationAndFileSizeExceedingMemSize) {
  // Build a minimal valid ARM ET_EXEC header with 2 PT_LOAD headers pointing to the same bytes.
  Bytes file(52 + 64 + 64, 0);
  const auto put16 = [&](std::size_t off, std::uint16_t v) {
    file[off] = static_cast<std::uint8_t>(v);
    file[off + 1] = static_cast<std::uint8_t>(v >> 8);
  };
  const auto put32 = [&](std::size_t off, std::uint32_t v) {
    put16(off, static_cast<std::uint16_t>(v));
    put16(off + 2, static_cast<std::uint16_t>(v >> 16));
  };
  file[0] = 0x7F;
  file[1] = 'E';
  file[2] = 'L';
  file[3] = 'F';
  file[4] = 1;  // 32-bit
  file[5] = 1;  // LE
  put16(16, 2);   // ET_EXEC
  put16(18, 40);  // EM_ARM
  put32(28, 52);  // e_phoff
  put16(42, 32);  // e_phentsize
  put16(44, 1);   // e_phnum

  // Case 1: p_filesz > p_memsz must fail.
  put32(52 + 0, 1);    // PT_LOAD
  put32(52 + 4, 116);  // p_offset
  put32(52 + 12, 0);   // p_paddr
  put32(52 + 16, 32);  // p_filesz
  put32(52 + 20, 16);  // p_memsz < p_filesz
  EXPECT_TRUE(std::holds_alternative<ElfError>(parse_elf(file)));

  // Case 2: Multiple PT_LOAD headers duplicating bytes past file.size() must fail.
  put16(44, 2);
  put32(52 + 4, 0);
  put32(52 + 16, 120);
  put32(52 + 20, 120);
  put32(84 + 0, 1);
  put32(84 + 4, 0);
  put32(84 + 12, 0x100);
  put32(84 + 16, 120);
  put32(84 + 20, 120);
  EXPECT_TRUE(std::holds_alternative<ElfError>(parse_elf(file)));
}

}  // namespace
}  // namespace fluffy
