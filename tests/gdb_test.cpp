// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "board/board.hpp"
#include "host/gdb_session.hpp"

namespace fluffy {
namespace {

constexpr Addr kCounter = 0x2000'0100;

// Core 0 starts core 1, then counts in r2 for ever. Core 1 counts in r3, and stores each
// count at kCounter.
const std::vector<std::uint16_t> kProgram = [] {
  std::vector<std::uint16_t> code(0x68);
  const auto words = [&](std::size_t at, std::uint32_t value) {
    code[at / 2] = static_cast<std::uint16_t>(value);
    code[at / 2 + 1] = static_cast<std::uint16_t>(value >> 16);
  };
  words(0x00, 0x2000'1000);  // Core 0's vector table.
  words(0x04, 0x41);
  const std::array<std::uint16_t, 8> core0{
      0x4803,  // 40: ldr r0, =0x4001F000
      0x4904,  // 42: ldr r1, =0x80
      0x6281,  // 44: str r1, [r0, #0x28]   VECTORS 1
      0x2101,  // 46: movs r1, #1
      0x62C1,  // 48: str r1, [r0, #0x2C]   RUN 1
      0x3201,  // 4a: adds r2, #1
      0xE7FD,  // 4c: b 4a
      0xBF00,  // 4e: nop
  };
  std::copy(core0.begin(), core0.end(), code.begin() + 0x40 / 2);
  words(0x50, GenericBoard::kCoreControl);
  words(0x54, 0x80);
  words(0x80, 0x2000'2000);  // Core 1's vector table.
  words(0x84, 0xC1);
  const std::array<std::uint16_t, 6> core1{
      0x4D02,  // c0: ldr r5, =kCounter
      0x3301,  // c2: adds r3, #1
      0x602B,  // c4: str r3, [r5]
      0xE7FC,  // c6: b c2
      0xBF00,  // c8: nop
      0xBF00,  // ca: nop
  };
  std::copy(core1.begin(), core1.end(), code.begin() + 0xC0 / 2);
  words(0xCC, kCounter);
  return code;
}();

std::string hex_word(std::uint32_t value) {
  std::string hex;
  for (int i = 0; i < 4; ++i) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    const auto byte = static_cast<std::uint8_t>(value >> (8 * i));
    hex += kDigits[byte >> 4];
    hex += kDigits[byte & 15];
  }
  return hex;
}

class Gdb : public testing::Test {
 protected:
  Gdb()
      : board_({.cores = 2}),
        session_({.system = board_.system(),
                  .cores = {{&board_.cpu(0), board_.port(0)}, {&board_.cpu(1), board_.port(1)}},
                  .reset = [this] { board_.reset(); },
                  .exit_code = [] { return std::optional<std::uint32_t>(); }}) {
    std::vector<std::uint8_t> bytes;
    for (const std::uint16_t half : kProgram) {
      bytes.push_back(static_cast<std::uint8_t>(half));
      bytes.push_back(static_cast<std::uint8_t>(half >> 8));
    }
    EXPECT_TRUE(board_.system().debug_write(board_.port(), 0, bytes));
    session_.reset();
  }

  std::string send(std::string_view packet, bool interrupt = false) {
    return session_.handle(packet, [=] { return interrupt; });
  }

  GenericBoard board_;
  GdbSession session_;
};

TEST_F(Gdb, ReplaysFraming) {
  EXPECT_EQ(replay_gdb(session_, "$?#00$?#3f"), "-+$T05thread:1;#d7");
}

TEST_F(Gdb, DescribesTheTarget) {
  EXPECT_NE(send("qSupported:multiprocess+").find("qXfer:features:read+"), std::string::npos);
  EXPECT_EQ(send("qfThreadInfo"), "m1,2");
  EXPECT_EQ(send("qsThreadInfo"), "l");
  EXPECT_EQ(send("qC"), "QC1");
  EXPECT_EQ(send("T2"), "OK");
  EXPECT_EQ(send("T3"), "E01");
  const std::string description = send("qXfer:features:read:target.xml:0,fff");
  EXPECT_EQ(description.substr(0, 6), "l<?xml");
  EXPECT_NE(description.find("org.gnu.gdb.arm.m-profile"), std::string::npos);
  EXPECT_EQ(send("vCont?"), "vCont;c;C;s;S");
  EXPECT_EQ(send("Xunknown"), "E01");
  EXPECT_EQ(send("!"), "");  // Not supported.
}

TEST_F(Gdb, StopsAtTheFirstInstruction) {
  EXPECT_EQ(send("?"), "T05thread:1;");
  EXPECT_EQ(send("pf"), hex_word(0x40));
  EXPECT_EQ(send("pd"), hex_word(0x2000'1000));
  const std::string all = send("g");
  EXPECT_EQ(all.size(), 21U * 8);
  EXPECT_EQ(all.substr(15 * 8, 8), hex_word(0x40));
}

TEST_F(Gdb, BreakpointOnTheSecondCore) {
  EXPECT_EQ(send("Z0,c4,2"), "OK");
  EXPECT_EQ(send("c"), "T05thread:2;swbreak:;");
  EXPECT_EQ(send("qC"), "QC2");
  EXPECT_EQ(send("p3"), hex_word(1));
  EXPECT_EQ(send("pf"), hex_word(0xC4));
  EXPECT_EQ(send("c"), "T05thread:2;swbreak:;");  // Steps over the breakpoint, round the loop once.
  EXPECT_EQ(send("p3"), hex_word(2));
  EXPECT_EQ(send("m20000100,4"), hex_word(1));
  // The other core has been running all along.
  EXPECT_EQ(send("Hg1"), "OK");
  EXPECT_NE(send("p2"), hex_word(0));
}

TEST_F(Gdb, StepsOneCore) {
  EXPECT_EQ(send("Z0,c2,2"), "OK");
  EXPECT_EQ(send("c"), "T05thread:2;swbreak:;");
  EXPECT_EQ(send("z0,c2,2"), "OK");
  EXPECT_EQ(send("vCont;s:2;c"), "T05thread:2;");
  EXPECT_EQ(send("pf"), hex_word(0xC4));
  EXPECT_EQ(send("p3"), hex_word(1));
  EXPECT_EQ(send("Hc2"), "OK");
  EXPECT_EQ(send("s"), "T05thread:2;");
  EXPECT_EQ(send("pf"), hex_word(0xC6));
  EXPECT_EQ(send("m20000100,4"), hex_word(1));
}

TEST_F(Gdb, Watchpoint) {
  EXPECT_EQ(send("Z2,20000100,4"), "OK");
  EXPECT_EQ(send("c"), "T05thread:2;watch:20000100;");
  EXPECT_EQ(send("z2,20000100,4"), "OK");
  EXPECT_EQ(send("Z3,20000100,4"), "OK");  // Nothing reads it.
  EXPECT_EQ(send("c", true), "T02thread:2;");
}

TEST_F(Gdb, WritesRegistersAndMemory) {
  EXPECT_EQ(send("P2=" + hex_word(0x1234)), "OK");
  EXPECT_EQ(send("p2"), hex_word(0x1234));
  EXPECT_EQ(send("M20000200,4:" + hex_word(0xCAFE)), "OK");
  EXPECT_EQ(send("m20000200,4"), hex_word(0xCAFE));
  EXPECT_EQ(send("X20000204,0:"), "OK");
  EXPECT_EQ(send("X20000204,2:}]}#"), "OK");  // Escaped bytes: 0x7D and 0x03.
  EXPECT_EQ(send("m20000204,2"), "7d03");
  EXPECT_EQ(send("M20000200,4:12"), "E01");
  EXPECT_EQ(send("mzz,4"), "E01");
  EXPECT_EQ(send("m0,100000"), "E01");
  EXPECT_EQ(send("P99=00000000"), "E01");
}

// With an FPU, D0 to D15 and FPSCR follow the core's registers, D registers being two S.
TEST(GdbFpu, FloatingPointRegisters) {
  GenericBoard board({.core = {.type = CoreType::CortexM4, .fpu = true, .dsp = true}});
  GdbSession session({.system = board.system(),
                      .cores = {{&board.cpu(0), board.port(0)}},
                      .reset = [&] { board.reset(); },
                      .exit_code = [] { return std::optional<std::uint32_t>(); }});
  const auto send = [&](std::string_view packet) {
    return session.handle(packet, [] { return false; });
  };
  // A vector table, and b . at 0x40.
  const std::vector<std::uint8_t> program{0x00, 0x10, 0x00, 0x20, 0x41, 0, 0, 0};
  EXPECT_TRUE(board.system().debug_write(board.port(), 0, program));
  EXPECT_TRUE(
      board.system().debug_write(board.port(), 0x40, std::vector<std::uint8_t>{0xFE, 0xE7}));
  session.reset();
  const std::string description = send("qXfer:features:read:target.xml:0,fff");
  EXPECT_NE(description.find("org.gnu.gdb.arm.vfp"), std::string::npos);
  EXPECT_NE(description.find("name=\"d15\""), std::string::npos);
  EXPECT_EQ(description.substr(description.size() - 9), "</target>");
  // D1, register 22, is S2 and S3. FPSCR is register 37.
  EXPECT_EQ(send("P16=" + hex_word(0x3F800000) + hex_word(0xC0000000)), "OK");
  EXPECT_EQ(board.cpu(0).fp_reg(2), 0x3F800000U);
  EXPECT_EQ(board.cpu(0).fp_reg(3), 0xC0000000U);
  EXPECT_EQ(send("p16"), hex_word(0x3F800000) + hex_word(0xC0000000));
  EXPECT_EQ(send("P16=" + hex_word(0)), "E01");  // Too short.
  EXPECT_EQ(send("P25=" + hex_word(0xFFFFFFFF)), "OK");
  EXPECT_EQ(board.cpu(0).fpscr(), 0xF7C0009FU);  // Only what FPSCR keeps.
  EXPECT_EQ(send("p26"), "E01");
  // g and G carry all of them.
  const std::string all = send("g");
  EXPECT_EQ(all.size(), (21 * 4 + 16 * 8 + 4) * 2U);
  EXPECT_EQ(send("G" + all), "OK");
  EXPECT_EQ(send("g"), all);
  EXPECT_EQ(send("G" + all.substr(8)), "E01");
}

TEST_F(Gdb, MonitorCommands) {
  EXPECT_EQ(send("M20000200,4:" + hex_word(0xCAFE)), "OK");
  EXPECT_EQ(send("Z0,c4,2"), "OK");
  EXPECT_EQ(send("c"), "T05thread:2;swbreak:;");
  EXPECT_EQ(send("z0,c4,2"), "OK");
  EXPECT_EQ(send("qRcmd,7265736574"), "OK");  // reset
  EXPECT_EQ(send("?"), "T05thread:1;");
  EXPECT_EQ(send("Hg1"), "OK");
  EXPECT_EQ(send("pf"), hex_word(0x40));
  EXPECT_EQ(send("m20000200,4"), hex_word(0xCAFE));  // Reset leaves memory alone.
  EXPECT_FALSE(send("qRcmd,6379636c6573").empty());  // cycles
}

TEST_F(Gdb, DetachResumesEveryCore) {
  EXPECT_EQ(send("Z0,c4,2"), "OK");
  EXPECT_EQ(send("c"), "T05thread:2;swbreak:;");
  // Detaching even with breakpoints still installed must clear them so cores run freely.
  EXPECT_EQ(send("D"), "OK");
  EXPECT_TRUE(session_.finished());
  EXPECT_TRUE(session_.detached());
  board_.system().run(board_.system().now() + 1000);
  EXPECT_GT(board_.cpu(1).reg(3), 10U);
}

TEST_F(Gdb, ProtocolValidationAndPointNormalization) {
  EXPECT_EQ(send("X20000200,1:A}"), "E01");
  EXPECT_EQ(send("Z2,20000200,0"), "E01");
  EXPECT_EQ(send("Z0,c5,2"), "OK");
  EXPECT_EQ(send("z0,c4,2"), "OK");
  EXPECT_EQ(send("vCont;s:1;bogus"), "E01");
}

TEST_F(Gdb, ReadsSystemControlSpaceRegisters) {
  // Cortex-M0+ CPUID at 0xE000ED00 and VTOR at 0xE000ED08.
  EXPECT_EQ(send("me000ed00,4"), hex_word(0x410CC601));
  EXPECT_EQ(send("me000ed08,4"), hex_word(0x00000000));
}

// An RV32 hart: x0 to x31 and pc in g and G, and CSRs one at a time, from 65.
class GdbRiscv : public testing::Test {
 protected:
  static constexpr Addr kRam = 0x8000'0000;

  GdbRiscv()
      : board_(load_board(FLUFFY_SOURCE_DIR "/boards/riscv32.toml"), {}),
        session_({.system = board_.system(),
                  .cores = {{board_.core(), board_.port()}},
                  .reset = [this] { board_.reset(); },
                  .exit_code = [] { return std::optional<std::uint32_t>(); }}) {
    const std::array<std::uint32_t, 9> code{
        0x8000'0137,  // 00: lui sp, 0x80000
        0x0201'0293,  // 04: addi t0, sp, 0x20
        0x3052'9073,  // 08: csrw mtvec, t0
        0x0015'0513,  // 0c: addi a0, a0, 1
        0x10A1'2023,  // 10: sw a0, 0x100(sp)
        0x0000'0073,  // 14: ecall
        0x1050'0073,  // 18: wfi
        0xFF1F'F06F,  // 1c: j 0c
        0x0000'006F,  // 20: j 20, the trap handler
    };
    std::vector<std::uint8_t> bytes;
    for (const std::uint32_t word : code) {
      for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
    }
    EXPECT_TRUE(board_.system().debug_write(board_.port(), kRam, bytes));
    board_.hart()->set_reset_pc(kRam);
    session_.reset();
  }

  std::string send(std::string_view packet, bool interrupt = false) {
    return session_.handle(packet, [=] { return interrupt; });
  }

  Board board_;
  GdbSession session_;
};

TEST_F(GdbRiscv, DescribesTheTarget) {
  std::string description;
  for (std::size_t at = 0;; at += 0x400) {
    std::array<char, 8> digits{};
    const auto end = std::to_chars(digits.begin(), digits.end(), at, 16).ptr;
    const std::string part =
        send("qXfer:features:read:target.xml:" + std::string(digits.begin(), end) + ",400");
    description += part.substr(1);
    if (part[0] == 'l') break;
  }
  EXPECT_NE(description.find("<architecture>riscv:rv32</architecture>"), std::string::npos);
  EXPECT_NE(description.find("<reg name=\"pc\" bitsize=\"32\" regnum=\"32\""), std::string::npos);
  EXPECT_NE(description.find("<reg name=\"mstatus\" bitsize=\"32\" regnum=\"833\""),
            std::string::npos);
  EXPECT_EQ(description.find("mpcer"), std::string::npos);  // Only on the ESP32-C6.
  EXPECT_EQ(description.substr(description.size() - 9), "</target>");
}

TEST_F(GdbRiscv, ReadsAndWritesRegisters) {
  EXPECT_EQ(send("?"), "T05thread:1;");
  EXPECT_EQ(send("p20"), hex_word(kRam));
  EXPECT_EQ(send("Pa=" + hex_word(0x1234)), "OK");
  EXPECT_EQ(send("P0=" + hex_word(0x1234)), "OK");  // Ignored.
  std::string all = send("g");
  EXPECT_EQ(all.size(), 33U * 8);
  EXPECT_EQ(all.substr(0, 8), hex_word(0));
  EXPECT_EQ(all.substr(10 * 8, 8), hex_word(0x1234));
  all.replace(11 * 8, 8, hex_word(0x5678));
  EXPECT_EQ(send("G" + all), "OK");
  EXPECT_EQ(send("pb"), hex_word(0x5678));
  EXPECT_EQ(send("G" + all.substr(8)), "E01");
  EXPECT_EQ(send("P20=" + hex_word(kRam + 1)), "E01");  // No instruction is there.
  // CSRs: mscratch, then a read-only one, one there is not, and numbers past them all.
  EXPECT_EQ(send("P381=" + hex_word(0xCAFE)), "OK");
  EXPECT_EQ(send("p381"), hex_word(0xCAFE));
  EXPECT_EQ(board_.hart()->csr(0x340), 0xCAFEU);
  EXPECT_EQ(send("pf55"), hex_word(0));
  EXPECT_EQ(send("Pf55=" + hex_word(1)), "E01");
  EXPECT_EQ(send("p42"), "E01");
  EXPECT_EQ(send("p21"), "E01");
  EXPECT_EQ(send("P21=" + hex_word(1)), "E01");
  EXPECT_EQ(send("p1041"), "E01");
  EXPECT_EQ(send("pffffffff"), "E01");
}

// The second hart has a clock four times slower, and its counters count that.
TEST(GdbRiscvHarts, ShowsEachAsAThread) {
  Board board(load_board(FLUFFY_SOURCE_DIR "/tests/riscv_harts.toml"), {});
  GdbSession session({.system = board.system(),
                      .cores = {{board.core(0), board.port(0), {}},
                                {board.core(1), board.port(1), [&] { return board.core_now(1); }}},
                      .reset = [&] { board.reset(); },
                      .exit_code = [] { return std::optional<std::uint32_t>(); }});
  const auto send = [&](std::string_view packet) {
    return session.handle(packet, [] { return false; });
  };
  const auto put = [&](unsigned core, Addr at, const std::vector<std::uint32_t>& words) {
    std::vector<std::uint8_t> bytes;
    for (const std::uint32_t word : words) {
      for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
    }
    ASSERT_TRUE(board.system().debug_write(board.port(core), at, bytes));
  };
  put(0, 0x8000'0000, {0x0015'0513, 0xFFDF'F06F});               // addi a0, a0, 1; j .-4
  put(1, 0x5000'0000, {0xB000'25F3, 0x0015'0513, 0xFF9F'F06F});  // csrr a1, mcycle; the same
  board.hart(0)->set_reset_pc(0x8000'0000);
  session.reset();
  board.system().release(board.port(1));

  EXPECT_EQ(send("qfThreadInfo"), "m1,2");
  EXPECT_EQ(send("Hg2"), "OK");
  EXPECT_EQ(send("pf55"), hex_word(1));  // mhartid
  EXPECT_EQ(send("p20"), hex_word(0x5000'0000));
  EXPECT_EQ(send("Z0,50000004,2"), "OK");
  EXPECT_EQ(send("c").substr(0, 13), "T05thread:2;s");
  EXPECT_EQ(send("p20"), hex_word(0x5000'0004));
  EXPECT_EQ(send("Pb41=" + hex_word(1000)), "OK");  // mcycle
  EXPECT_EQ(send("pb41"), hex_word(1000));
  const Cycle from = board.core_now(1);
  const Cycle system = board.system().now();
  EXPECT_EQ(send("c").substr(0, 12), "T05thread:2;");
  const Cycle cycles = board.core_now(1) - from;
  EXPECT_NEAR(static_cast<double>(board.system().now() - system), static_cast<double>(4 * cycles),
              4);
  EXPECT_EQ(send("pb41"), hex_word(static_cast<std::uint32_t>(1000 + cycles)));
  EXPECT_EQ(send("pa"), hex_word(1));
  EXPECT_EQ(send("Hg1"), "OK");
  EXPECT_EQ(send("pf55"), hex_word(0));
}

TEST_F(GdbRiscv, StopsStepsAndWatches) {
  EXPECT_EQ(send("Z0,80000001,2"), "E01");
  EXPECT_EQ(send("Z0,8000000c,4"), "OK");
  EXPECT_EQ(send("c"), "T05thread:1;swbreak:;");
  EXPECT_EQ(send("p20"), hex_word(kRam + 0xC));
  EXPECT_EQ(send("s"), "T05thread:1;");
  EXPECT_EQ(send("pa"), hex_word(1));
  EXPECT_EQ(send("Z2,80000100,4"), "OK");
  EXPECT_EQ(send("c"), "T05thread:1;watch:80000100;");
  EXPECT_EQ(send("m80000100,4"), hex_word(1));
  EXPECT_EQ(send("p20"), hex_word(kRam + 0x14));
  // Across a trap, into its handler. mepc and mcause say where from and why.
  EXPECT_EQ(send("s"), "T05thread:1;");
  EXPECT_EQ(send("p20"), hex_word(kRam + 0x20));
  EXPECT_EQ(send("p382"), hex_word(kRam + 0x14));
  EXPECT_EQ(send("p383"), hex_word(11));
  // Asleep in WFI: a step ends after it, and registers can still be changed.
  EXPECT_EQ(send("P20=" + hex_word(kRam + 0x18)), "OK");
  EXPECT_EQ(send("s"), "T05thread:1;");
  EXPECT_EQ(send("p20"), hex_word(kRam + 0x1C));
  EXPECT_EQ(send("c", true), "T02thread:1;");
  EXPECT_EQ(send("Pa=" + hex_word(9)), "OK");
  EXPECT_EQ(send("P20=" + hex_word(kRam + 0x1C)), "OK");  // On from the WFI.
  EXPECT_EQ(send("c"), "T05thread:1;swbreak:;");
  EXPECT_EQ(send("p20"), hex_word(kRam + 0xC));
  EXPECT_EQ(send("qRcmd,7265736574"), "OK");  // reset
  EXPECT_EQ(send("p20"), hex_word(kRam));
}

}  // namespace
}  // namespace fluffy
