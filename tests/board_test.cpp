// SPDX-License-Identifier: Apache-2.0
#include "board/board.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "board/svd.hpp"
#include "board/xml.hpp"
#include "board/toml.hpp"

namespace fluffy {
namespace {

toml::Value parsed(std::string_view text) {
  auto result = toml::parse(text);
  if (const auto* error = std::get_if<toml::Error>(&result)) {
    ADD_FAILURE() << "line " << error->line << ": " << error->message;
    return {};
  }
  return std::get<toml::Value>(std::move(result));
}

int error_line(std::string_view text) {
  const auto result = toml::parse(text);
  const auto* error = std::get_if<toml::Error>(&result);
  return error == nullptr ? 0 : error->line;
}

TEST(Toml, Values) {
  const toml::Value root = parsed(R"(
# A comment
name = "a \"b\"\n"   # Another
literal = 'C:\path'
count = 1_000
hex = 0xFF_FF
negative = -5
binary = 0b101
yes = true
list = [1, 2,
  3,  # Spread over lines.
]
point = { x = 1, y = "two" }
dotted.key = 7
)");
  EXPECT_EQ(std::get<std::string>(root.find("name")->data), "a \"b\"\n");
  EXPECT_EQ(std::get<std::string>(root.find("literal")->data), "C:\\path");
  EXPECT_EQ(std::get<std::int64_t>(root.find("count")->data), 1000);
  EXPECT_EQ(std::get<std::int64_t>(root.find("hex")->data), 0xFFFF);
  EXPECT_EQ(std::get<std::int64_t>(root.find("negative")->data), -5);
  EXPECT_EQ(std::get<std::int64_t>(root.find("binary")->data), 5);
  EXPECT_TRUE(std::get<bool>(root.find("yes")->data));
  EXPECT_EQ(std::get<toml::Array>(root.find("list")->data).size(), 3U);
  EXPECT_EQ(std::get<std::string>(root.find("point")->find("y")->data), "two");
  EXPECT_EQ(std::get<std::int64_t>(root.find("dotted")->find("key")->data), 7);
  EXPECT_EQ(root.find("hex")->line, 6);
}

TEST(Toml, Tables) {
  const toml::Value root = parsed(R"(
[core]
count = 2
[[memory]]
name = "a"
[[memory]]
name = "b"
[core.extra]
on = true
)");
  EXPECT_EQ(std::get<std::int64_t>(root.find("core")->find("count")->data), 2);
  EXPECT_TRUE(std::get<bool>(root.find("core")->find("extra")->find("on")->data));
  const auto& memories = std::get<toml::Array>(root.find("memory")->data);
  ASSERT_EQ(memories.size(), 2U);
  EXPECT_EQ(std::get<std::string>(memories[1].find("name")->data), "b");
}

TEST(Toml, Errors) {
  EXPECT_EQ(error_line("a = 1\nb = \n"), 2);
  EXPECT_EQ(error_line("a = 1\na = 2\n"), 2);
  EXPECT_EQ(error_line("[t]\n[t]\n"), 2);
  EXPECT_EQ(error_line("a = \"open\n"), 1);
  EXPECT_EQ(error_line("a = 1 2\n"), 1);
  EXPECT_EQ(error_line("a = [1, 2\n"), 2);
  EXPECT_EQ(error_line("a = 1.5\n"), 1);
  EXPECT_EQ(error_line("a = 99999999999999999999\n"), 1);
}

constexpr std::string_view kBoard = R"(
name = "test"
unmapped = "warn"

[core]
count = 2
mpu = true

[[memory]]
name = "rom"
base = 0x0
size = 0x10000
writable = false
access = "rx"

[[memory]]
name = "ram"
base = 0x2000_0000
size = 0x8000
banks = 4

[[peripheral]]
name = "serial"
type = "uart"
base = 0x4000_0000
irqs = [3, 4]
cores = [1]

[[peripheral]]
name = "scratch"
type = "registers"
base = 0x4000_1000
size = 0x100

[[peripheral]]
name = "cores"
type = "core-control"
base = 0x4001_F000
irqs = [5]
)";

TEST(BoardFile, RejectsUnusedKeysBeforeReturningAllocatedAliases) {
  EXPECT_THROW((void)parse_board(R"(
[[memory]]
name = "ram"
base = 0
size = 4096
aliases = [8192]
unknown = true
)"), BoardFileError);
}

TEST(Toml, LimitsDottedKeys) {
  std::string key = "a";
  for (int i = 1; i < 64; ++i) key += ".a";
  EXPECT_EQ(error_line(key + " = 1"), 0);
  EXPECT_EQ(error_line(key + ".a = 1"), 1);
}

TEST(BoardFile, Reads) {
  const BoardSpec spec = parse_board(kBoard);
  EXPECT_EQ(spec.name, "test");
  EXPECT_EQ(spec.cores, 2U);
  EXPECT_TRUE(spec.core.mpu);
  ASSERT_EQ(spec.memories.size(), 2U);
  EXPECT_FALSE(spec.memories[0].writable);
  EXPECT_EQ(spec.memories[0].permissions, kPermitRead | kPermitExecute);
  EXPECT_EQ(spec.memories[1].banks, 4U);
  ASSERT_EQ(spec.peripherals.size(), 3U);
  EXPECT_EQ(spec.peripherals[0].irqs, (std::vector<unsigned>{3, 4}));
  EXPECT_EQ(spec.peripherals[0].cores, (std::vector<unsigned>{1}));
  EXPECT_EQ(spec.unmapped, Unmodelled::Warn);
}

TEST(BoardFile, CoreOptions) {
  const BoardSpec spec =
      parse_board("[core]\ntype = \"cortex-m4\"\npriority-bits = 3\nbitband = true\n");
  EXPECT_EQ(spec.core.type, CoreType::CortexM4);
  EXPECT_EQ(spec.core.priority_bits, 3U);
  EXPECT_TRUE(spec.core.bitband);
}

TEST(BoardFile, Caches) {
  const BoardSpec spec = parse_board(
      "[core]\ntype = \"cortex-m7\"\ninstruction-cache = 0x4000\ndata-cache = 0x8000\n");
  EXPECT_EQ(spec.core.instruction_cache, 0x4000U);
  EXPECT_EQ(spec.core.data_cache, 0x8000U);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m4\"\ndata-cache = 0x8000\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m7\"\ndata-cache = 0x5000\n"),
               BoardFileError);
}

TEST(BoardFile, FlashWaitStates) {
  EXPECT_EQ(parse_board("[core]\ntype = \"cortex-m7\"\n").core.flash_wait_states, -1);
  EXPECT_EQ(
      parse_board("[core]\ntype = \"cortex-m7\"\nflash-wait-states = 7\n").core.flash_wait_states,
      7);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m7\"\nflash-wait-states = 16\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m4\"\nflash-wait-states = 2\n"),
               BoardFileError);
}

TEST(BoardFile, BusDivider) {
  EXPECT_EQ(parse_board("[core]\ntype = \"cortex-m7\"\n").core.bus_divider, 1U);
  EXPECT_EQ(parse_board("[core]\ntype = \"cortex-m7\"\nbus-divider = 2\n").core.bus_divider, 2U);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m7\"\nbus-divider = 0\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m7\"\nbus-divider = 3\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board("[core]\ntype = \"cortex-m4\"\nbus-divider = 2\n"),
               BoardFileError);
}

TEST(BoardFile, SecurityAndCoprocessors) {
  const BoardSpec spec = parse_board(
      "[core]\ntype = \"cortex-m33\"\ntrustzone = true\ncoprocessors = [0, 3]\n"
      "custom-instructions = [4]\n"
      "[[idau]]\nbase = 0x1000_0000\nsize = 0x1000_0000\nsecurity = \"secure\"\nregion = 1\n"
      "[[idau]]\nbase = 0xE000_0000\nsize = 0x1000_0000\nsecurity = \"exempt\"\n");
  EXPECT_EQ(spec.core.coprocessors, 0x19);
  EXPECT_EQ(spec.core.custom_instructions, 0x10);
  ASSERT_EQ(spec.core.idau.size(), 2U);
  EXPECT_EQ(spec.core.idau[0].base, 0x1000'0000U);
  EXPECT_EQ(spec.core.idau[0].size, 0x1000'0000U);
  EXPECT_EQ(spec.core.idau[0].security, Security::Secure);
  EXPECT_EQ(spec.core.idau[0].number, 1);
  EXPECT_EQ(spec.core.idau[1].security, Security::Exempt);
  EXPECT_EQ(spec.core.idau[1].number, -1);
}

// Cores of different kinds, from [[core]] tables, and an IDAU only for those that have the
// Security extension.
TEST(BoardFile, DifferentCores) {
  const BoardSpec spec = parse_board(
      "[[core]]\ntype = \"cortex-m33\"\ntrustzone = true\nfpu = true\nirqs = 64\n"
      "[[core]]\ntype = \"cortex-m33\"\ncount = 2\nirqs = 8\n"
      "[[idau]]\nbase = 0x1000_0000\nsize = 0x1000_0000\nsecurity = \"secure\"\n");
  ASSERT_EQ(core_count(spec), 3U);
  EXPECT_TRUE(core_config(spec, 0).fpu);
  EXPECT_EQ(core_config(spec, 0).idau.size(), 1U);
  for (const unsigned core : {1U, 2U}) {
    EXPECT_FALSE(core_config(spec, core).fpu);
    EXPECT_FALSE(core_config(spec, core).trustzone);
    EXPECT_TRUE(core_config(spec, core).idau.empty());
    EXPECT_EQ(core_config(spec, core).irq_count, 8U);
  }
}

std::string board_error(std::string_view text) {
  try {
    (void)parse_board(text);
  } catch (const BoardFileError& error) {
    return error.what();
  }
  return "";
}

TEST(BoardFile, Errors) {
  EXPECT_EQ(board_error("nme = 1\n"), "board:1: unknown key 'nme' in the board file");
  EXPECT_EQ(board_error("[core]\ncount = 9\n"), "board:2: count in [core] must be from 1 to 8");
  EXPECT_EQ(board_error("[core]\ntype = \"m7\"\n"),
            "board:2: type in [core] must be one of cortex-m0plus, cortex-m4, cortex-m33, "
            "cortex-m7");
  EXPECT_EQ(board_error("[[memory]]\nname = \"a\"\nbase = 0\n"),
            "board:1: [[memory]] needs name, base and size");
  EXPECT_EQ(board_error("[[memory]]\nname = \"a\"\nbase = 0\nsize = 8\nspeed = 1\n"),
            "board:5: unknown key 'speed' in [[memory]]");
  EXPECT_EQ(board_error("[[memory]]\nname = \"a\"\nbase = 0\nsize = 8\n"
                        "[[memory]]\nname = \"b\"\nbase = 4\nsize = 8\n"),
            "board:5: b overlaps a");
  EXPECT_EQ(board_error("[[memory]]\nname = \"a\"\nbase = 0\nsize = 8\naccess = \"rq\"\n"),
            "board:5: access in [[memory]] must be letters from \"rwx\", such as \"rx\"");
  EXPECT_EQ(board_error("[[peripheral]]\nname = \"u\"\ntype = \"uart\"\nbase = 0\nirqs = [1]\n"
                        "cores = [3]\n"),
            "board:1: u is wired to core 3, but there are only 1");
  EXPECT_EQ(
      board_error("memory = 1\n"),
      "board:1: memory in the board file must be written as [[memory]] tables, not an integer");
  EXPECT_EQ(board_error("a = \n"), "board:1: expected a value");
  EXPECT_EQ(board_error("[core]\ntype = \"cortex-m4\"\npriority-bits = 9\n"),
            "board:3: priority-bits in [core] must be from 2 to 8");
  EXPECT_EQ(board_error("[[idau]]\nbase = 0\nsize = 16\nsecurity = \"secure\"\n"),
            "board:1: [[idau]] needs a core with trustzone = true");
  EXPECT_EQ(board_error("[core]\ntype = \"cortex-m33\"\ntrustzone = true\n"
                        "[[idau]]\nbase = 0\nsize = 16\n"),
            "board:4: [[idau]] needs base, size and security");
  EXPECT_EQ(board_error("[core]\ntype = \"cortex-m33\"\ncoprocessors = [8]\n"),
            "board:3: coprocessors in [core] must hold integers from 0 to 7");
  EXPECT_EQ(board_error("[core]\ntype = \"cortex-m4\"\ncoprocessors = [1]\n"),
            "board:1: [core]: the coprocessor interface requires Cortex-M33");
  EXPECT_EQ(board_error("[[core]]\ncount = 5\n[[core]]\ncount = 4\n"),
            "board:1: there can be 1 to 8 cores");
  EXPECT_EQ(board_error("core = 1\n"),
            "board:1: core in the board file must be a table, or [[core]] tables, not an "
            "integer");
  EXPECT_EQ(board_error("[[core]]\nirqs = 32\n[[core]]\nirqs = 4\n"
                        "[[peripheral]]\nname = \"u\"\ntype = \"uart\"\nbase = 0\nirqs = [5]\n"
                        "cores = [0, 1]\n"),
            "board:5: u uses interrupt 5, but core 1 has 4");
  try {
    Board board(parse_board("[[peripheral]]\nname = \"s\"\ntype = \"mcxn-cpu-control\"\n"
                            "base = 0x4000_0000\n"),
                {});
    ADD_FAILURE() << "built";
  } catch (const BoardFileError& error) {
    EXPECT_STREQ(error.what(), "board:1: mcxn-cpu-control needs a board with two cores");
  }
}

TEST(BoardFile, Builds) {
  std::string printed;
  std::vector<AccessProblem> warnings;
  Board board(parse_board(kBoard),
              {.uart_output = [&](char c) { printed.push_back(c); },
               .warn = [&](const AccessProblem& p) { warnings.push_back(p); }});
  EXPECT_EQ(board.cores(), 2U);
  EXPECT_NE(board.device("serial"), nullptr);
  EXPECT_EQ(board.device("missing"), nullptr);
  EXPECT_EQ(board.describe(0x4000'1010), "scratch+0x10");
  EXPECT_EQ(board.describe(0x5000'0000), "nothing");

  // Firmware: write to the scratch registers, read them back, read an unmapped address, and
  // print a character.
  const std::array<std::uint16_t, 16> code{
      0x4803,                          // 40 ldr r0, =0x40001000
      0x2142,                          // 42 movs r1, #0x42
      0x6081,                          // 44 str r1, [r0, #8]
      0x6882,                          // 46 ldr r2, [r0, #8]
      0x4B02,                          // 48 ldr r3, =0x50000000
      0x681C,                          // 4a ldr r4, [r3]
      0xE7FE,                          // 4c b .
      0xBF00,                          // 4e
      0x1000, 0x4000, 0x0000, 0x5000,  // 50: the literals
  };
  std::vector<std::uint8_t> bytes(0x100);
  const std::array<std::uint32_t, 2> vectors{0x2000'1000, 0x41};
  std::memcpy(bytes.data(), vectors.data(), sizeof vectors);
  std::memcpy(bytes.data() + 0x40, code.data(), sizeof code);
  ASSERT_TRUE(board.system().debug_write(board.port(), 0, bytes));
  board.reset();
  board.system().run(1000);
  EXPECT_EQ(board.cpu().reg(2), 0x42U);
  EXPECT_EQ(board.cpu().reg(4), 0U);  // Unmapped, and the board only warns.
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_EQ(warnings[0].kind, AccessProblem::Kind::Unmapped);
  EXPECT_EQ(warnings[0].addr, 0x5000'0000U);
  EXPECT_EQ(board.cpu().reg(15), 0x4CU);
  // The ROM may not be written.
  EXPECT_FALSE(board.cpu().locked_up());
}

// The same memory at a second address, as the nRF52840's RAM appears for instruction fetches.
TEST(BoardFile, Aliases) {
  constexpr std::string_view kAliased =
      "[[memory]]\nname = \"ram\"\nbase = 0x2000_0000\nsize = 0x1000\n"
      "aliases = [0x0080_0000]\n";
  Board board(parse_board(kAliased), {});
  const std::array<std::uint8_t, 4> word{1, 2, 3, 4};
  ASSERT_TRUE(board.system().debug_write(board.port(), 0x2000'0010, word));
  std::array<std::uint8_t, 4> read{};
  ASSERT_TRUE(board.system().debug_read(board.port(), 0x0080'0010, read));
  EXPECT_EQ(read, word);
  EXPECT_EQ(board_error(std::string(kAliased) + "[[memory]]\nname = \"b\"\nbase = 0x80_0800\n"
                                                "size = 8\n"),
            "board:6: b overlaps ram");
}

// A peripheral at a second address is the same peripheral.
TEST(BoardFile, PeripheralAliases) {
  constexpr std::string_view kAliased =
      "[[peripheral]]\nname = \"r\"\ntype = \"registers\"\nbase = 0x4000_0000\n"
      "size = 0x100\naliases = [0x5000_0000]\n";
  Board board(parse_board(kAliased), {});
  EXPECT_EQ(board.describe(0x5000'0010), "nothing");  // Named only at its base.
  EXPECT_EQ(board_error(std::string(kAliased) + "[[memory]]\nname = \"m\"\nbase = 0x5000_0080\n"
                                                "size = 8\n"),
            "board:1: r overlaps m");
}

// The MCXN947's SYSCON starts its second core only with the key, from CPBOOT's vectors.
TEST(BoardFile, McxnCpuControl) {
  Board board(parse_board("[[core]]\ntype = \"cortex-m33\"\n[[core]]\ntype = \"cortex-m33\"\n"
                          "[[memory]]\nname = \"ram\"\nbase = 0\nsize = 0x4000\n"
                          "[[peripheral]]\nname = \"syscon\"\ntype = \"mcxn-cpu-control\"\n"
                          "base = 0x4000_0000\n"),
              {});
  const std::array<std::uint16_t, 16> code{
      0x4803,          // 40 ldr r0, =0x40000800  CPUCTRL
      0x4904,          // 42 ldr r1, =0x8         clock on, without the key
      0x6001,          // 44 str r1, [r0]
      0x4A04,          // 46 ldr r2, =0x100
      0x6042,          // 48 str r2, [r0, #4]     CPBOOT
      0x4904,          // 4a ldr r1, =0xC0C40008  the same with the key
      0x6001,          // 4c str r1, [r0]
      0xE7FE,          // 4e b .
      0x0800, 0x4000,  // 50
      0x0008, 0x0000,  // 54
      0x0100, 0x0000,  // 58
      0x0008, 0xC0C4,  // 5c
  };
  std::vector<std::uint8_t> bytes(0x200);
  const std::array<std::uint32_t, 2> vectors{0x1000, 0x41};
  const std::array<std::uint32_t, 2> vectors1{0x2000, 0x141};
  const std::array<std::uint16_t, 2> code1{0x2077, 0xE7FE};  // movs r0, #0x77; b .
  std::memcpy(bytes.data(), vectors.data(), sizeof vectors);
  std::memcpy(bytes.data() + 0x40, code.data(), sizeof code);
  std::memcpy(bytes.data() + 0x100, vectors1.data(), sizeof vectors1);
  std::memcpy(bytes.data() + 0x140, code1.data(), sizeof code1);
  ASSERT_TRUE(board.system().debug_write(board.port(), 0, bytes));
  board.reset();
  // Until the write with the key, the second core is held.
  board.system().run(8);
  EXPECT_EQ(board.cpu(1).reg(0), 0U);
  board.system().run(100);
  EXPECT_EQ(board.cpu(1).reg(0), 0x77U);
  EXPECT_EQ(board.cpu(1).reg(15), 0x142U);
  EXPECT_EQ(board.cpu(1).reg(13), 0x2000U);
}

TEST(BoardFile, HostTypes) {
  int made = 0;
  Board::Options options;
  options.types["counter"] = [&](Board& board, const PeripheralSpec& spec) {
    ++made;
    EXPECT_EQ(std::get<std::int64_t>(spec.table.find("start")->data), 5);
    auto& device = board.system().add_device<Memory>(std::uint32_t{0x100});
    return MadePeripheral{&device, nullptr, {}};
  };
  Board board(parse_board("[[peripheral]]\nname = \"c\"\ntype = \"counter\"\nbase = 0\n"
                          "size = 0x100\nstart = 5\n"),
              std::move(options));
  EXPECT_EQ(made, 1);
  EXPECT_NE(board.device("c"), nullptr);
  EXPECT_THROW(Board(parse_board("[[peripheral]]\nname = \"c\"\ntype = \"what\"\nbase = 0\n"), {}),
               BoardFileError);

  const BoardSpec custom = parse_board(
      "[core]\ntype = \"cortex-m0plus\"\ncpuid = 0x410CC600\nsystick-calib = 0x40001234\n");
  EXPECT_EQ(custom.core.cpuid, 0x410CC600U);
  EXPECT_EQ(custom.core.systick_calib, 0x40001234U);
}

}  // namespace
}  // namespace fluffy

namespace fluffy {
namespace {

constexpr std::string_view kSvd = R"(<?xml version="1.0"?>
<!-- A comment -->
<device>
  <name>TEST</name>
  <size>32</size>
  <resetValue>0x0</resetValue>
  <peripherals>
    <peripheral>
      <name>UART0</name>
      <baseAddress>0x40000000</baseAddress>
      <size>16</size>
      <addressBlock><offset>0</offset><size>0x40</size></addressBlock>
      <interrupt><name>UART0</name><value>7</value></interrupt>
      <registers>
        <register>
          <name>DATA</name>
          <description>Data &amp; more &#x41;</description>
          <addressOffset>0</addressOffset>
          <resetValue>0x1234</resetValue>
        </register>
        <register>
          <name>ALT</name>
          <addressOffset>0</addressOffset>
          <alternateRegister>DATA</alternateRegister>
        </register>
        <register>
          <name>CTRL</name>
          <addressOffset>4</addressOffset>
          <size>32</size>
          <protection>p</protection>
          <resetValue>0xFF</resetValue>
          <resetMask>0x0F</resetMask>
          <fields>
            <field><name>A</name><bitRange>[3:0]</bitRange><access>read-only</access></field>
            <field><name>B</name><lsb>4</lsb><msb>5</msb><modifiedWriteValues>oneToSet</modifiedWriteValues></field>
            <field derivedFrom="A"><name>C</name><bitOffset>8</bitOffset><bitWidth>2</bitWidth></field>
          </fields>
        </register>
        <register>
          <name>SAME</name>
          <addressOffset>6</addressOffset>
        </register>
        <cluster>
          <name>CH[%s]</name>
          <dim>2</dim>
          <dimIncrement>0x10</dimIncrement>
          <addressOffset>0x10</addressOffset>
          <register>
            <name>R%s</name>
            <dim>2</dim>
            <dimIncrement>4</dimIncrement>
            <dimIndex>A,B</dimIndex>
            <addressOffset>0</addressOffset>
            <access>write-only</access>
          </register>
        </cluster>
      </registers>
    </peripheral>
    <peripheral derivedFrom="UART0">
      <name>UART1</name>
      <baseAddress>0x40001000</baseAddress>
      <interrupt><name>UART1</name><value>8</value></interrupt>
    </peripheral>
  </peripherals>
</device>
)";

TEST(Svd, Reads) {
  const SvdDevice device = parse_svd(kSvd);
  EXPECT_EQ(device.name, "TEST");
  ASSERT_EQ(device.peripherals.size(), 2U);
  const SvdPeripheral& uart = device.peripherals[0];
  EXPECT_EQ(uart.size, 0x40U);
  ASSERT_EQ(uart.interrupts.size(), 1U);
  EXPECT_EQ(uart.interrupts[0].number, 7U);

  std::vector<std::string> names;
  for (const RegisterSpec& r : uart.registers) names.push_back(r.name);
  EXPECT_EQ(names,
            (std::vector<std::string>{"DATA", "CTRL", "CH0.RA", "CH0.RB", "CH1.RA", "CH1.RB"}));
  EXPECT_EQ(uart.registers[0].size, AccessSize::Half);
  EXPECT_EQ(uart.registers[0].reset, 0x1234U);
  const RegisterSpec& ctrl = uart.registers[1];
  EXPECT_EQ(ctrl.size, AccessSize::Word);
  EXPECT_EQ(ctrl.reset, 0x0FU);
  EXPECT_TRUE(ctrl.privileged_only);
  ASSERT_EQ(ctrl.fields.size(), 3U);
  EXPECT_EQ(ctrl.fields[0].access, FieldAccess::ReadOnly);
  EXPECT_EQ(ctrl.fields[1].lsb, 4U);
  EXPECT_EQ(ctrl.fields[1].width, 2U);
  EXPECT_EQ(ctrl.fields[1].access, FieldAccess::WriteOneToSet);
  EXPECT_EQ(ctrl.fields[2].lsb, 8U);
  EXPECT_EQ(ctrl.fields[2].access, FieldAccess::ReadOnly);  // From A.
  EXPECT_EQ(uart.registers[5].offset, 0x24U);
  ASSERT_EQ(uart.registers[5].fields.size(), 1U);
  EXPECT_EQ(uart.registers[5].fields[0].access, FieldAccess::WriteOnly);
  EXPECT_EQ(uart.skipped, (std::vector<std::string>{"ALT: an alternate view of another register",
                                                    "SAME: overlaps CTRL"}));

  const SvdPeripheral* derived = device.find("UART1");
  ASSERT_NE(derived, nullptr);
  EXPECT_EQ(derived->base, 0x4000'1000U);
  EXPECT_EQ(derived->registers.size(), 6U);
  ASSERT_EQ(derived->interrupts.size(), 1U);
  EXPECT_EQ(derived->interrupts[0].number, 8U);
}

std::string svd_error(std::string_view text) {
  try {
    (void)parse_svd(text);
  } catch (const SvdError& error) {
    return error.what();
  }
  return "";
}

TEST(Svd, Errors) {
  EXPECT_EQ(svd_error("<device>\n<peripherals>\n</device>"), "svd:3: expected </peripherals>");
  EXPECT_EQ(svd_error("<chip/>"), "svd:1: the root element must be <device>");
  EXPECT_EQ(svd_error("<device><peripherals><peripheral><name>A</name>\n"
                      "<baseAddress>zz</baseAddress></peripheral></peripherals></device>"),
            "svd:2: <baseAddress> must be a number, not 'zz'");
  EXPECT_EQ(svd_error("<device><peripherals>\n<peripheral derivedFrom=\"B\"><name>A</name>"
                      "</peripheral></peripherals></device>"),
            "svd:2: derivedFrom names 'B', which is not found next to it");
  EXPECT_EQ(svd_error("<device>&bogus;</device>"), "svd:1: unknown entity '&bogus;'");
  // Arrays of arrays big enough to use up memory.
  EXPECT_EQ(
      svd_error("<device><peripherals><peripheral><name>A</name><baseAddress>0</baseAddress>"
                "<registers><cluster><name>C%s</name><dim>1024</dim><dimIncrement>0</dimIncrement>"
                "<addressOffset>0</addressOffset><register><name>R%s</name><dim>1024</dim>"
                "<dimIncrement>0</dimIncrement><addressOffset>0</addressOffset></register>"
                "</cluster></registers></peripheral></peripherals></device>"),
      "svd:1: more than 65536 registers");
  EXPECT_EQ(
      svd_error("<device><peripherals><peripheral><name>A</name><baseAddress>0</baseAddress>"
                "<registers><register><name>R%s</name><dim>2</dim><dimIncrement>4</dimIncrement>"
                "<dimIndex>0-4000000000</dimIndex><addressOffset>0</addressOffset></register>"
                "</registers></peripheral></peripherals></device>"),
      "svd:1: <dimIndex> must have <dim> entries");
}

TEST(Svd, WritesC) {
  const SvdDevice device = parse_svd(kSvd);
  const std::string header = svd_to_c(device.peripherals[0], "U_");
  EXPECT_NE(header.find("#define U_CH0_RA_OFFSET 0x10u\n"), std::string::npos);
  EXPECT_NE(header.find("#define U_UART0_IRQ 7u\n"), std::string::npos);
  EXPECT_NE(header.find("{sizeof(fluffy_register_spec), \"CTRL\", 0x4u, 0xFu, 4, "
                        "FLUFFY_REGISTER_PRIVILEGED, U_CTRL_fields, 3},"),
            std::string::npos);
  EXPECT_NE(header.find("/* Skipped SAME: overlaps CTRL */"), std::string::npos);
}

TEST(BoardFile, SvdStub) {
  Board board(parse_board(R"(
[[memory]]
name = "ram"
base = 0x2000_0000
size = 0x1000

[[peripheral]]
name = "ticker"
type = "svd"
svd = "ticker.svd"
peripheral = "TICKER"
base = 0x4002_0000
size = 0x100
)",
                          FLUFFY_SOURCE_DIR "/examples/vendor-timer"),
              {});
  Device& ticker = *board.device("ticker");
  const auto read = [&](Addr addr) {
    const DeviceResponse response = ticker.access({.addr = addr - 0x4002'0000});
    EXPECT_FALSE(response.fault);
    return response.data;
  };
  const auto write = [&](Addr addr, std::uint32_t value) {
    EXPECT_FALSE(ticker.access({.addr = addr - 0x4002'0000, .data = value, .write = true}).fault);
  };
  EXPECT_EQ(read(0x4002'00FC), 0x71C4'E001U);
  write(0x4002'00FC, 0);
  EXPECT_EQ(read(0x4002'00FC), 0x71C4'E001U);
  write(0x4002'0004, 0xFFFF'FFFF);
  EXPECT_EQ(read(0x4002'0004), 0xFF'FFFFU);
  EXPECT_THROW(
      Board(parse_board("[[peripheral]]\nname = \"t\"\ntype = \"svd\"\nsvd = \"ticker.svd\"\n"
                        "peripheral = \"NONE\"\nbase = 0\n",
                        FLUFFY_SOURCE_DIR "/examples/vendor-timer"),
            {}),
      BoardFileError);
}

TEST(Board, HardensTomlXmlSvdAndBoardSpecEdgeCases) {
  // Deeply nested TOML must return an error, not overflow the stack.
  std::string deep = "a = ";
  deep.append(200, '[');
  deep.append(200, ']');
  EXPECT_TRUE(std::holds_alternative<toml::Error>(toml::parse(deep)));

  // Duplicate table after [[array]] must be rejected.
  const auto dup = toml::parse("[core]\ntype = \"cortex-m0plus\"\n[[memory]]\nname = \"a\"\n"
                               "[core]\nirqs = 16\n");
  EXPECT_TRUE(std::holds_alternative<toml::Error>(dup));

  // Quoted dotted key must not collide with nested table.
  const auto dotted = toml::parse("[\"a.b\"]\nx = 1\n[a.b]\ny = 2\n");
  EXPECT_TRUE(std::holds_alternative<toml::Value>(dotted));

  // BoardSpec must reject size = 4 GB (no truncation to 0), non-power-of-two banks, and bad IDAU.
  EXPECT_THROW((void)parse_board("[[memory]]\nname = \"m\"\nbase = 0\nsize = 0x100000000\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board("[[memory]]\nname = \"m\"\nbase = 0\nsize = 0x1000\nbanks = 3\n"),
               BoardFileError);
  EXPECT_THROW((void)parse_board(
                   "[core]\ntype = \"cortex-m33\"\ntrustzone = true\n"
                   "[[idau]]\nbase = 0xF0000000\nsize = 0x20000000\nsecurity = \"secure\"\n"),
               BoardFileError);

  // XML overlapping comment/PI delimiters and NUL/surrogate refs must fail; UTF-8 BOM passes.
  EXPECT_TRUE(std::holds_alternative<xml::Error>(xml::parse("<!--><root/>")));
  EXPECT_TRUE(std::holds_alternative<xml::Error>(xml::parse("<?><root/>")));
  EXPECT_TRUE(std::holds_alternative<xml::Error>(xml::parse("<r>&#0;</r>")));
  EXPECT_TRUE(std::holds_alternative<xml::Error>(xml::parse("<r>&#xD800;</r>")));
  EXPECT_TRUE(std::holds_alternative<xml::Element>(xml::parse("\xEF\xBB\xBF<root/>")));

  // SVD UINT64_MAX dimIndex, 64-bit register resetValue, and cluster explosion must not hang/crash.
  const std::string max_dim =
      "<device><peripherals><peripheral><name>P</name><baseAddress>0</baseAddress><registers>"
      "<register><name>R%s</name><addressOffset>0</addressOffset><dim>1</dim><dimIncrement>4</dimIncrement>"
      "<dimIndex>0xFFFFFFFFFFFFFFFF-0xFFFFFFFFFFFFFFFF</dimIndex></register>"
      "</registers></peripheral></peripherals></device>";
  EXPECT_NO_THROW((void)parse_svd(max_dim));

  const std::string wide_reg =
      "<device><peripherals><peripheral><name>P</name><baseAddress>0</baseAddress><registers>"
      "<register><name>BIG</name><addressOffset>0</addressOffset><size>64</size>"
      "<resetValue>0x100000000</resetValue><resetMask>0xFFFFFFFFFFFFFFFF</resetMask></register>"
      "</registers></peripheral></peripherals></device>";
  const SvdDevice wide_dev = parse_svd(wide_reg);
  ASSERT_EQ(wide_dev.peripherals.size(), 1U);
  EXPECT_TRUE(wide_dev.peripherals[0].registers.empty());
  EXPECT_EQ(wide_dev.peripherals[0].skipped.size(), 1U);

  const std::string bad_range =
      "<device><peripherals><peripheral><name>P</name><baseAddress>0</baseAddress><registers>"
      "<register><name>R</name><addressOffset>0</addressOffset><fields>"
      "<field><name>F</name><bitRange>[-1:-2]</bitRange></field>"
      "</fields></register></registers></peripheral></peripherals></device>";
  EXPECT_THROW((void)parse_svd(bad_range), SvdError);
}

}  // namespace
}  // namespace fluffy

namespace fluffy {
namespace {

// The message alone, without the line.
std::string board_message(std::string_view text) {
  try {
    (void)parse_board(text);
  } catch (const BoardFileError& error) {
    return error.message();
  }
  return "";
}

TEST(RiscvBoard, ReadsRv32Cores) {
  const BoardSpec c6 = parse_board("[core]\ntype = \"riscv32\"\nprofile = \"esp32-c6-hp\"\n");
  ASSERT_EQ(c6.harts.size(), 1U);
  EXPECT_EQ(c6.harts.at(0).config.profile, riscv::Profile::Esp32C6Hp);
  EXPECT_EQ(c6.harts.at(0).config.extensions, riscv::kM | riscv::kA | riscv::kC);
  EXPECT_TRUE(c6.harts.at(0).elf_entry);

  const BoardSpec generic = parse_board(
      "[core]\ntype = \"riscv32\"\nextensions = [\"c\", \"zicsr\"]\nboot = \"reset-pc\"\n"
      "reset-pc = 0x8000_0002\n");
  ASSERT_EQ(generic.harts.size(), 1U);
  EXPECT_EQ(generic.harts.at(0).config.profile, riscv::Profile::Generic);
  EXPECT_EQ(generic.harts.at(0).config.extensions, riscv::kC);
  EXPECT_FALSE(generic.harts.at(0).elf_entry);
  EXPECT_EQ(generic.harts.at(0).config.reset_pc, 0x80000002U);

  const BoardSpec plain = parse_board("[core]\ntype = \"riscv32\"\n");
  EXPECT_EQ(plain.harts.at(0).config.extensions, riscv::kM | riscv::kC);
  EXPECT_EQ(
      parse_board("[core]\ntype = \"riscv32\"\nextensions = []\n").harts.at(0).config.extensions,
      0U);
  EXPECT_EQ(plain.harts.at(0).config.vendor[0], nullptr);
  const BoardSpec vendor =
      parse_board("[core]\ntype = \"riscv32\"\nextensions = [\"c\", \"xfluffy\"]\n");
  EXPECT_EQ(vendor.harts.at(0).config.extensions, riscv::kC);
  EXPECT_EQ(vendor.harts.at(0).config.vendor[0], &riscv::kXfluffy);
}

TEST(RiscvBoard, RejectsWhatAnRv32CoreCannotHave) {
  const std::string core = "[core]\ntype = \"riscv32\"\n";
  EXPECT_EQ(board_message(core + "extensions = [\"m\", \"f\"]\n"), "[core]: unknown extension 'f'");
  EXPECT_EQ(board_message(core + "extensions = [\"m\", \"m\"]\n"),
            "[core]: extension m is listed twice");
  EXPECT_EQ(board_message(core + "profile = \"esp32-c6-hp\"\nextensions = [\"m\"]\n"),
            "[core]: the extensions of esp32-c6-hp are fixed, so it takes no extensions key");
  EXPECT_EQ(board_message(core + "profile = \"k210\"\n"),
            "[core]: profile must be generic, esp32-c6-hp or esp32-c6-lp");
  EXPECT_EQ(board_message(core + "boot = \"reset-pc\"\n"),
            "[core]: boot = \"reset-pc\" needs reset-pc");
  EXPECT_EQ(board_message(core + "reset-pc = 0\n"), "[core]: reset-pc needs boot = \"reset-pc\"");
  EXPECT_EQ(board_message(core + "boot = \"reset-pc\"\nreset-pc = 1\n"),
            "[core]: the reset address is not aligned");
  EXPECT_EQ(board_message(core + "mpu = true\n"), "unknown key 'mpu' in [core]");
  const std::string cores = "[[core]]\ntype = \"riscv32\"\n";
  EXPECT_EQ(board_message(cores + "[[core]]\ntype = \"cortex-m4\"\n"),
            "a board cannot have both Arm cores and RV32 harts");
  EXPECT_EQ(board_message("[[core]]\ntype = \"cortex-m4\"\n" + cores),
            "a board cannot have both Arm cores and RV32 harts");
  EXPECT_EQ(board_message(core + "held = true\n"), "[core]: the first hart cannot be held");
  EXPECT_EQ(board_message(core + "clock-divider = 2\n"),
            "[core]: clock-divider is in cycles of the first hart, so not its own");
  EXPECT_EQ(board_message(cores + "[[core]]\ntype = \"riscv32\"\ncount = 8\n"),
            "there can be 1 to 8 cores");
  EXPECT_EQ(board_message(core + "[[peripheral]]\nname = \"c\"\ntype = \"core-control\"\nbase = 0\n"
                                 "irqs = [2]\n"),
            "core-control starts Arm cores, and this board has RV32 harts");
  EXPECT_EQ(board_message(core + "[[peripheral]]\nname = \"u\"\ntype = \"uart\"\nbase = 0\n"
                                 "irqs = [32]\n"),
            "u uses interrupt 32, but core 0 has 32");
}

const std::string kTwoHarts =
    "[[core]]\ntype = \"riscv32\"\nboot = \"reset-pc\"\nreset-pc = 0x8000_0000\n"
    "[[core]]\ntype = \"riscv32\"\nextensions = [\"a\"]\nboot = \"reset-pc\"\nreset-pc = 0x1000\n"
    "clock-divider = 4\nheld = true\n"
    "[[memory]]\nname = \"ram\"\nbase = 0x8000_0000\nsize = 0x1000\nwait-states = 2\n"
    "core-wait-states = [1, 0]\n"
    "[[memory]]\nname = \"first\"\nbase = 0x1000\nsize = 0x1000\nvisible-to = [0]\n"
    "[[memory]]\nname = \"second\"\nbase = 0x1000\nsize = 0x1000\nvisible-to = [1]\n"
    "[[peripheral]]\nname = \"uart0\"\ntype = \"uart\"\nbase = 0x4000_4000\n"
    "irqs = [16, 17]\ncores = [1]\n";

TEST(RiscvBoard, ReadsWhoSeesWhat) {
  const BoardSpec spec = parse_board(kTwoHarts);
  ASSERT_EQ(spec.harts.size(), 2U);
  EXPECT_EQ(core_count(spec), 2U);
  EXPECT_FALSE(spec.harts[0].held);
  EXPECT_TRUE(spec.harts[1].held);
  EXPECT_EQ(spec.harts[0].clock_divider, 1U);
  EXPECT_EQ(spec.harts[1].clock_divider, 4U);
  EXPECT_EQ(spec.harts[1].config.hart_id, 1U);
  EXPECT_EQ(spec.harts[1].config.extensions, riscv::kA);

  EXPECT_EQ(parse_board("[core]\ntype = \"riscv32\"\ncount = 3\n").harts.size(), 3U);
  const std::string memory = "[[memory]]\nname = \"m\"\nbase = 0\nsize = 16\n";
  const std::string two = "[core]\ncount = 2\n";
  EXPECT_EQ(board_message(two + memory + "visible-to = [2]\n"),
            "m is visible to core 2, but there are only 2");
  EXPECT_EQ(board_message(two + memory + "visible-to = []\n"),
            "visible-to must hold each core once, and at least one");
  EXPECT_EQ(board_message(two + memory + "visible-to = [1, 1]\n"),
            "visible-to must hold each core once, and at least one");
  EXPECT_EQ(board_message(two + memory + "core-wait-states = [1]\n"),
            "m needs core-wait-states for each of the 2 cores");
  EXPECT_EQ(board_message(two + memory + "visible-to = [0]\n" +
                          "[[memory]]\nname = \"n\"\nbase = 8\nsize = 16\n"),
            "n overlaps m");
  const std::string uart = "[[peripheral]]\nname = \"u\"\ntype = \"uart\"\nbase = 0\n";
  EXPECT_EQ(board_message(two + uart + "write-wait-states = 1\ncore-wait-states = [1, 2]\n"),
            "core-wait-states and core-write-wait-states must have the same length");
  const BoardSpec both = parse_board(two + uart + "core-wait-states = [1, 2]\n");
  EXPECT_EQ(both.peripherals[0].core_write_wait_states, (std::vector<unsigned>{1, 2}));
}

TEST(RiscvBoard, RunsHartsOnTheirOwnClocksAndMaps) {
  Board board(parse_board(kTwoHarts), {});
  System& system = board.system();
  ASSERT_EQ(board.core_count(), 2U);
  EXPECT_EQ(board.hart(2), nullptr);
  const auto put = [&](unsigned core, Addr at, const std::vector<std::uint32_t>& words) {
    std::vector<std::uint8_t> bytes;
    for (const std::uint32_t w : words) {
      for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(w >> i));
    }
    ASSERT_TRUE(system.debug_write(board.port(core), at, bytes));
  };
  // Each reads mhartid, and a word at 0x1800, which is not the same memory for both.
  // csrr x5, mhartid; lui x6, 0x2; lw x8, -0x800(x6), and the second reads mcycle; wfi
  put(0, 0x8000'0000, {0xF140'22F3, 0x0000'2337, 0x8003'2403, 0x1050'0073});
  put(1, 0x1000, {0xF140'22F3, 0x0000'2337, 0x8003'2403, 0xB000'24F3, 0x1050'0073});
  put(0, 0x1800, {0x11});
  put(1, 0x1800, {0x22});
  board.hart(0)->set_reset_pc(0x8000'0000);
  EXPECT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(board.hart(0)->reg(5), 0U);
  EXPECT_EQ(board.hart(0)->reg(8), 0x11U);
  EXPECT_EQ(board.hart(1)->instructions(), 0U);  // Held.

  system.release(board.port(1));
  const Cycle from = system.now();
  EXPECT_EQ(system.run(from + 1000), StopReason::Asleep);
  EXPECT_EQ(board.hart(1)->reg(5), 1U);
  EXPECT_EQ(board.hart(1)->reg(8), 0x22U);
  // Four instructions and a load, each a cycle of its own, which are four of the system's.
  EXPECT_NEAR(static_cast<double>(system.now() - from), 24, 4);
  EXPECT_EQ(board.core_now(0), system.now());
  EXPECT_EQ(board.core_now(1), system.now() / 4);
  EXPECT_EQ(board.system_cycle(1, 100), 400U);

  // The UART's interrupt goes to the second only.
  EXPECT_TRUE(board.set_irq(1, 20, true));
  EXPECT_FALSE(board.set_irq(1, 32, true));
  EXPECT_FALSE(board.set_irq(2, 0, true));
  auto& uart = *static_cast<Uart*>(board.device("uart0"));
  (void)uart.access({.addr = 0x08, .data = 0x0A, .write = true});
  uart.receive("x");
  (void)system.run(system.now() + 10'000);
  EXPECT_EQ(*board.hart(0)->csr(0x344), 0U);
  EXPECT_EQ(*board.hart(1)->csr(0x344), 1U << 16 | 1U << 20);

  // A reset holds it again.
  const std::uint64_t before = board.hart(1)->instructions();
  board.reset();
  (void)system.run(system.now() + 1000);
  EXPECT_EQ(board.hart(1)->instructions(), before);
}

TEST(RiscvBoard, WaitsAsEachCoreDoes) {
  // The same loop, on harts with one clock that wait 1 and 3 cycles for each access.
  Board board(parse_board("[core]\ntype = \"riscv32\"\nextensions = []\ncount = 2\n"
                          "[[memory]]\nname = \"a\"\nbase = 0\nsize = 0x400\nvisible-to = [0]\n"
                          "core-wait-states = [1, 0]\n"
                          "[[memory]]\nname = \"b\"\nbase = 0\nsize = 0x400\nvisible-to = [1]\n"
                          "core-wait-states = [0, 3]\n"),
              {});
  const std::array<std::uint8_t, 8> loop{0x93, 0x80, 0x10, 0x00, 0x6F, 0xF0, 0xDF, 0xFF};
  for (unsigned core = 0; core < 2; ++core) {
    ASSERT_TRUE(board.system().debug_write(board.port(core), 0, loop));
  }
  board.reset();
  const Cycle from = board.system().now();
  (void)board.system().run(from + 4001);
  EXPECT_NEAR(static_cast<double>(board.hart(0)->instructions()), 2000, 2);
  EXPECT_NEAR(static_cast<double>(board.hart(1)->instructions()), 1000, 2);
}

TEST(RiscvBoard, RunsTheHartAndRoutesInterruptsToIt) {
  Board board(
      parse_board("[core]\ntype = \"riscv32\"\nboot = \"reset-pc\"\nreset-pc = 0x8000_0000\n"
                  "[[memory]]\nname = \"ram\"\nbase = 0x8000_0000\nsize = 0x1000\n"
                  "[[peripheral]]\nname = \"uart0\"\ntype = \"uart\"\nbase = 0x4000_4000\n"
                  "irqs = [16, 17]\n"),
      {});
  ASSERT_NE(board.hart(), nullptr);
  EXPECT_EQ(board.cores(), 0U);
  EXPECT_THROW((void)board.cpu(), std::out_of_range);
  // ADDI x1, x0, 7, then WFI.
  const std::array<std::uint8_t, 8> code{0x93, 0x00, 0x70, 0x00, 0x73, 0x00, 0x50, 0x10};
  ASSERT_TRUE(board.system().debug_write(board.port(), 0x8000'0000, code));
  EXPECT_EQ(board.system().run(1000), StopReason::Asleep);
  EXPECT_EQ(board.hart()->reg(1), 7U);
  EXPECT_EQ(board.hart()->pc(), 0x8000'0008U);
  board.hart()->set_reset_pc(0x8000'0004);
  board.reset();
  EXPECT_EQ(board.hart()->pc(), 0x8000'0004U);
  EXPECT_EQ(board.hart()->reg(1), 0U);
  // The UART's receive interrupt reaches mip line 16.
  auto& uart = *static_cast<Uart*>(board.device("uart0"));
  (void)uart.access({.addr = 0x08, .data = 0x0A, .write = true});  // CTRL: RXEN and RXINTEN
  uart.receive("x");
  EXPECT_EQ(*board.hart()->csr(0x344) & (1U << 16), 0U);
  (void)board.system().run(board.system().now() + 10'000);
  EXPECT_NE(*board.hart()->csr(0x344) & (1U << 16), 0U);
}

}  // namespace
}  // namespace fluffy
