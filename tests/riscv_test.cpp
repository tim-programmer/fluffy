// SPDX-License-Identifier: Apache-2.0
// The RV32 hart, from raw instruction words, so that no cross compiler is needed.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "board/board.hpp"
#include "board/esp32c6_uart.hpp"
#include "core/riscv/hart.hpp"
#include "host/elf.hpp"
#include "system/system.hpp"

namespace fluffy::riscv {
namespace {

constexpr Addr kRam = 0x8000'0000;
constexpr std::uint32_t kRamSize = 0x1'0000;
constexpr Addr kData = kRam + 0x8000;
constexpr Addr kVector = kRam + 0x4000;

// Encoders for the instructions the tests use. Registers by number.
constexpr std::uint32_t r(std::uint32_t f7, unsigned rs2, unsigned rs1, std::uint32_t f3,
                          unsigned rd, std::uint32_t op) {
  return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}
constexpr std::uint32_t i(std::int32_t imm, unsigned rs1, std::uint32_t f3, unsigned rd,
                          std::uint32_t op) {
  return (static_cast<std::uint32_t>(imm) & 0xFFF) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}
constexpr std::uint32_t s(std::int32_t imm, unsigned rs2, unsigned rs1, std::uint32_t f3) {
  const auto u = static_cast<std::uint32_t>(imm);
  return (u >> 5 & 0x7F) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | (u & 0x1F) << 7 | 0x23;
}
constexpr std::uint32_t addi(unsigned rd, unsigned rs1, std::int32_t imm) {
  return i(imm, rs1, 0, rd, 0x13);
}
constexpr std::uint32_t lui(unsigned rd, std::uint32_t upper) {
  return upper << 12 | rd << 7 | 0x37;
}
constexpr std::uint32_t add(unsigned rd, unsigned a, unsigned b) { return r(0, b, a, 0, rd, 0x33); }
constexpr std::uint32_t mop(std::uint32_t f3, unsigned rd, unsigned a, unsigned b) {
  return r(1, b, a, f3, rd, 0x33);
}
constexpr std::uint32_t lw(unsigned rd, unsigned rs1, std::int32_t imm) {
  return i(imm, rs1, 2, rd, 3);
}
constexpr std::uint32_t load(std::uint32_t f3, unsigned rd, unsigned rs1, std::int32_t imm) {
  return i(imm, rs1, f3, rd, 3);
}
constexpr std::uint32_t sw(unsigned rs2, unsigned rs1, std::int32_t imm) {
  return s(imm, rs2, rs1, 2);
}
constexpr std::uint32_t csr(std::uint32_t f3, unsigned rd, unsigned number, unsigned rs1) {
  return number << 20 | rs1 << 15 | f3 << 12 | rd << 7 | 0x73;
}
constexpr std::uint32_t csrr(unsigned rd, unsigned number) { return csr(2, rd, number, 0); }
constexpr std::uint32_t csrw(unsigned number, unsigned rs1) { return csr(1, 0, number, rs1); }
constexpr std::uint32_t amo(std::uint32_t f5, unsigned rd, unsigned addr, unsigned src) {
  return f5 << 27 | src << 20 | addr << 15 | 2 << 12 | rd << 7 | 0x2F;
}
constexpr std::uint32_t kEcall = 0x0000'0073;
constexpr std::uint32_t kEbreak = 0x0010'0073;
constexpr std::uint32_t kMret = 0x3020'0073;
constexpr std::uint32_t kWfi = 0x1050'0073;

// Loads 32-bit words or 16-bit halves into RAM. A half is given as 0x1'0000 | bits.
constexpr std::uint32_t half(std::uint32_t bits) { return 0x1'0000 | bits; }

// A hart, RAM and nothing else. Accesses outside the RAM fault.
struct Machine {
  explicit Machine(Config config = {.reset_pc = kRam}) : hart(config) {
    port = system.add_master(hart);
    system.map_all(kRam, kRamSize, system.add_device<Memory>(kRamSize));
    hart.connect({.wake = [this] { system.wake(port); }});
    hart.reset(0);
  }

  void load(Addr addr, std::initializer_list<std::uint32_t> code) {
    for (const std::uint32_t word : code) {
      if (word >> 16 == 1) {
        const std::array<std::uint8_t, 2> bytes{static_cast<std::uint8_t>(word),
                                                static_cast<std::uint8_t>(word >> 8)};
        ASSERT_TRUE(system.debug_write(port, addr, bytes));
        addr += 2;
      } else {
        poke(addr, word);
        addr += 4;
      }
    }
  }
  void poke(Addr addr, std::uint32_t word) {
    const std::array<std::uint8_t, 4> bytes{
        static_cast<std::uint8_t>(word), static_cast<std::uint8_t>(word >> 8),
        static_cast<std::uint8_t>(word >> 16), static_cast<std::uint8_t>(word >> 24)};
    ASSERT_TRUE(system.debug_write(port, addr, bytes));
  }
  std::uint32_t peek(Addr addr) {
    std::array<std::uint8_t, 4> bytes{};
    EXPECT_TRUE(system.debug_read(port, addr, bytes));
    return static_cast<std::uint32_t>(bytes[0] | bytes[1] << 8 | bytes[2] << 16 | bytes[3] << 24);
  }
  // Runs the code at kRam, which must end in WFI with nothing pending.
  StopReason run(std::initializer_list<std::uint32_t> code) {
    load(kRam, code);
    return system.run(100'000);
  }

  Hart hart;
  System system;
  PortId port{};
};

TEST(RiscvHart, RunsIntegerInstructions) {
  Machine m;
  EXPECT_EQ(m.run({addi(1, 0, 5), addi(2, 0, -3), add(3, 1, 2), r(0x20, 2, 1, 0, 4, 0x33),
                   lui(5, 0x12345), addi(5, 5, 0x678), i(4, 5, 1, 6, 0x13),
                   i(0x404, 2, 5, 7, 0x13),  // SRAI by 4
                   i(-1, 1, 3, 8, 0x13),     // SLTIU 5 < 0xFFFFFFFF
                   0x0000'0997,              // AUIPC x19, 0
                   kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(3), 2U);
  EXPECT_EQ(m.hart.reg(4), 8U);
  EXPECT_EQ(m.hart.reg(5), 0x12345678U);
  EXPECT_EQ(m.hart.reg(6), 0x23456780U);
  EXPECT_EQ(m.hart.reg(7), 0xFFFFFFFFU);
  EXPECT_EQ(m.hart.reg(8), 1U);
  EXPECT_EQ(m.hart.reg(19), kRam + 36);
  EXPECT_EQ(m.hart.instructions(), 11U);
}

TEST(RiscvHart, KeepsX0Zero) {
  Machine m;
  EXPECT_EQ(m.run({addi(0, 0, 7), add(1, 0, 0), kWfi}), StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(0), 0U);
  EXPECT_EQ(m.hart.reg(1), 0U);
}

TEST(RiscvHart, DividesAsTheSpecificationSays) {
  Machine m;
  // x1 = INT_MIN, x2 = -1, x3 = 0, x4 = 7
  EXPECT_EQ(m.run({lui(1, 0x80000), addi(2, 0, -1), addi(4, 0, 7), mop(4, 10, 1, 2),
                   mop(6, 11, 1, 2),                    // DIV and REM overflow
                   mop(4, 12, 4, 3), mop(5, 13, 4, 3),  // DIV, DIVU by zero
                   mop(6, 14, 4, 3), mop(7, 15, 4, 3),  // REM, REMU by zero
                   mop(1, 16, 1, 1), mop(3, 17, 2, 2),  // MULH, MULHU
                   mop(2, 18, 2, 2), mop(0, 19, 2, 4),  // MULHSU, MUL
                   kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(10), 0x80000000U);
  EXPECT_EQ(m.hart.reg(11), 0U);
  EXPECT_EQ(m.hart.reg(12), 0xFFFFFFFFU);
  EXPECT_EQ(m.hart.reg(13), 0xFFFFFFFFU);
  EXPECT_EQ(m.hart.reg(14), 7U);
  EXPECT_EQ(m.hart.reg(15), 7U);
  EXPECT_EQ(m.hart.reg(16), 0x40000000U);
  EXPECT_EQ(m.hart.reg(17), 0xFFFFFFFEU);
  EXPECT_EQ(m.hart.reg(18), 0xFFFFFFFFU);
  EXPECT_EQ(m.hart.reg(19), 0xFFFFFFF9U);
}

TEST(RiscvHart, LoadsAndStoresEverySize) {
  Machine m;
  m.poke(kData, 0x80FF7F01);
  EXPECT_EQ(m.run({lui(1, kData >> 12), load(0, 2, 1, 3), load(4, 3, 1, 3), load(1, 4, 1, 2),
                   load(5, 5, 1, 2), lw(6, 1, 0), s(5, 6, 1, 0) /* SB at +5 */,
                   s(6, 6, 1, 1) /* SH at +6 */, kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(2), 0xFFFFFF80U);
  EXPECT_EQ(m.hart.reg(3), 0x80U);
  EXPECT_EQ(m.hart.reg(4), 0xFFFF80FFU);
  EXPECT_EQ(m.hart.reg(5), 0x80FFU);
  EXPECT_EQ(m.peek(kData + 4), 0x7F010100U);
}

TEST(RiscvHart, RunsCompressedInstructions) {
  Machine m;
  m.load(kRam + 0x100, {half(0x8082)});  // C.JR ra: back from C.JAL's call
  EXPECT_EQ(m.run({lui(2, kData >> 12),  // sp
                   half(0x4515),         // C.LI a0, 5
                   half(0x0511),         // C.ADDI a0, 4
                   half(0x85AA),         // C.MV a1, a0
                   half(0x95AA),         // C.ADD a1, a0
                   half(0xC02E),         // C.SWSP a1, 0(sp)
                   half(0x4602),         // C.LWSP a2, 0(sp)
                   half(0x717D),         // C.ADDI16SP -16
                   half(0x0034),         // C.ADDI4SPN a3, sp, 8
                   half(0x20F5),         // C.JAL +0xEC, to kRam + 0x100
                   half(0xC111),         // C.BEQZ a0, +4: not taken
                   half(0x8D09),         // C.SUB a0, a0: zero
                   half(0xC111),         // C.BEQZ a0, +4: taken, past the next
                   half(0x4705),         // C.LI a4, 1: skipped
                   kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(10), 0U);
  EXPECT_EQ(m.hart.reg(11), 18U);
  EXPECT_EQ(m.hart.reg(12), 18U);
  EXPECT_EQ(m.hart.reg(2), kData - 16);
  EXPECT_EQ(m.hart.reg(13), kData - 8);
  EXPECT_EQ(m.hart.reg(1), kRam + 0x16);  // C.JAL links two bytes on.
  EXPECT_EQ(m.hart.reg(14), 0U);
}

TEST(RiscvHart, FetchesA32BitInstructionAtAHalfwordBoundary) {
  Machine m;
  EXPECT_EQ(m.run({half(0x0001), addi(1, 0, 42), kWfi}), StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(1), 42U);
}

// Installs a handler at kVector that records mcause, mepc and mtval in x28..x30 and skips
// the instruction that trapped (two or four bytes, from its low bits).
void install_handler(Machine& m) {
  m.load(kVector,
         {csrr(28, 0x342), csrr(29, 0x341), csrr(30, 0x343), load(5, 31, 29, 0),  // LHU x31, 0(x29)
          i(3, 31, 7, 31, 0x13), addi(31, 31, -3),  // ANDI 3, ADDI -3: zero if 32-bit
          0x000F'9463,                              // BNEZ x31, +8
          addi(29, 29, 2), addi(29, 29, 2),         // mepc += 4 or 2
          csrw(0x341, 29), kMret});
}

TEST(RiscvHart, TrapsOnIllegalInstructionsWithTheirBits) {
  Machine m;
  install_handler(m);
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   half(0x0000), half(0x0001), 0x4000'1013, 0xFFFF'FFFF, kWfi}),
            StopReason::Asleep);
  ASSERT_TRUE(m.hart.last_trap());
  EXPECT_EQ(m.hart.last_trap()->cause, kIllegalInstruction);
  EXPECT_EQ(m.hart.last_trap()->value, 0xFFFFFFFFU);
  EXPECT_EQ(m.hart.last_trap()->pc, kRam + 20);
  EXPECT_EQ(*m.hart.csr(0x300) & 0x1888, 0x1880U);  // After MRET: MPP machine, MPIE set
}

TEST(RiscvHart, TrapsOnInstructionsOfMissingExtensions) {
  Machine m({.extensions = 0, .reset_pc = kRam});
  install_handler(m);
  // Without C, fetches are 32 bits, and compressed encodings are illegal 32-bit words.
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   mop(0, 2, 1, 1), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.last_trap()->cause, kIllegalInstruction);
  EXPECT_EQ(m.hart.last_trap()->value, mop(0, 2, 1, 1));
  EXPECT_EQ(m.hart.reg(2), 0U);
  EXPECT_EQ(*m.hart.csr(0x301), 0x40000100U);
}

TEST(RiscvHart, EntersAndReturnsFromTraps) {
  Machine m;
  install_handler(m);
  EXPECT_EQ(
      m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1), kEcall,
             addi(20, 28, 0), addi(21, 30, 0), kEbreak, addi(22, 28, 0), addi(23, 30, 0), kWfi}),
      StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(20), kMachineCall);
  EXPECT_EQ(m.hart.reg(21), 0U);
  EXPECT_EQ(m.hart.reg(22), kBreakpoint);
  EXPECT_EQ(m.hart.reg(23), kRam + 24);  // The generic profile reports EBREAK's address.
  // ECALL and EBREAK do not retire. The handler runs 11 instructions for each.
  EXPECT_EQ(m.hart.instructions(), 3U + 2 + 2 + 1 + 2 * 11);
}

TEST(RiscvHart, Esp32C6ReportsEcallAndEbreakBits) {
  Machine m(esp32c6_hp(kRam));
  install_handler(m);
  // The C6's vectored mtvec wants 256-byte alignment, which kVector has.
  EXPECT_EQ(m.run({lui(1, kVector >> 12), csrw(0x305, 1), kEcall, addi(20, 30, 0), half(0x9002),
                   half(0x0001), addi(21, 30, 0), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(20), kEcall);
  EXPECT_EQ(m.hart.reg(21), 0x9002U);
  EXPECT_EQ(*m.hart.csr(0x305), kVector | 1);
}

TEST(RiscvHart, MisalignedAccessesTrapOnTheGenericProfile) {
  Machine m;
  install_handler(m);
  m.poke(kData, 0x44332211);
  m.poke(kData + 4, 0x88776655);
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   lui(2, kData >> 12), addi(3, 0, 9), lw(3, 2, 1), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.last_trap()->cause, kLoadMisaligned);
  EXPECT_EQ(m.hart.last_trap()->value, kData + 1);
  EXPECT_EQ(m.hart.reg(3), 9U);
}

// Read and written on a revision v0.1 chip.
TEST(RiscvHart, Esp32C6HasItsCounterAtTwoAddresses) {
  Hart hart({.profile = Profile::Esp32C6Hp, .extensions = kM | kA | kC});
  hart.reset(0);
  EXPECT_EQ(hart.csr(0x801), hart.csr(0x7E1));
  ASSERT_TRUE(hart.set_csr(0x801, 1));
  EXPECT_EQ(hart.csr(0x7E1), 1U);
  ASSERT_TRUE(hart.set_csr(0x802, 0x1234));
  EXPECT_EQ(hart.csr(0x7E2), 0x1234U);
  ASSERT_TRUE(hart.set_csr(0x7E0, 1));
  EXPECT_EQ(hart.csr(0x800), 1U);
  ASSERT_TRUE(hart.set_csr(0x800, 0));
  EXPECT_EQ(hart.csr(0x7E0), 0U);
}

TEST(RiscvHart, Esp32C6CompletesMisalignedAccesses) {
  Machine m(esp32c6_hp(kRam));
  m.poke(kData, 0x44332211);
  m.poke(kData + 4, 0x88776655);
  EXPECT_EQ(m.run({lui(2, kData >> 12), lw(3, 2, 1), load(1, 4, 2, 3), lui(5, 0xA1B2C), sw(5, 2, 5),
                   kWfi}),
            StopReason::Asleep);
  EXPECT_FALSE(m.hart.last_trap());
  EXPECT_EQ(m.hart.reg(3), 0x55443322U);
  EXPECT_EQ(m.hart.reg(4), 0x00005544U);
  EXPECT_EQ(m.peek(kData + 4), 0xB2C00055U);
  EXPECT_EQ(m.peek(kData + 8), 0x000000A1U);
}

TEST(RiscvHart, ReportsAccessFaultsWithoutWritingTheDestination) {
  Machine m;
  install_handler(m);
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   addi(3, 0, 9), lw(3, 0, 16), addi(20, 28, 0), addi(21, 30, 0), sw(3, 0, 32),
                   addi(22, 28, 0), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(3), 9U);
  EXPECT_EQ(m.hart.reg(20), kLoadFault);
  EXPECT_EQ(m.hart.reg(21), 16U);
  EXPECT_EQ(m.hart.reg(22), kStoreFault);
}

TEST(RiscvHart, ReportsFetchFaults) {
  Machine m;
  install_handler(m);
  // The handler cannot skip an instruction it cannot read, so it goes back to x1.
  m.load(kVector, {csrr(28, 0x342), csrr(30, 0x343), csrw(0x341, 1), kMret});
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   i(0x100, 0, 0, 1, 0x67) /* JALR ra, 0x100(x0) */, kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(28), kFetchFault);
  EXPECT_EQ(m.hart.reg(30), 0x100U);
  EXPECT_EQ(m.hart.current_instruction(), kRam + 16);
}

TEST(RiscvHart, TakesVectoredInterruptsAndWakesFromWfi) {
  Machine m;
  // Interrupt 11 goes to kVector + 44, which counts in x20 and masks the interrupt.
  m.load(kVector + 44, {addi(20, 20, 1), csr(3, 0, 0x304, 21) /* CSRRC mie, x21 */, kMret});
  EXPECT_EQ(m.run({lui(1, kVector >> 12), addi(1, 1, 1), csrw(0x305, 1),  // vectored
                   lui(21, 1), addi(21, 21, -2048),                       // 0x800: MEIE
                   csrw(0x304, 21), csr(6, 0, 0x300, 8) /* CSRRSI mstatus, MIE */, kWfi,
                   addi(22, 0, 1), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(22), 0U);
  const Addr sleeping = m.hart.pc();
  m.hart.set_interrupt(11, true);
  EXPECT_EQ(m.system.run(m.system.now() + 1000), StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(20), 1U);
  EXPECT_EQ(m.hart.reg(22), 1U);
  EXPECT_EQ(m.hart.last_trap()->cause, kInterruptBit | 11);
  EXPECT_EQ(m.hart.last_trap()->pc, sleeping);
}

TEST(RiscvHart, CountsCyclesAndInstructions) {
  Machine m;
  EXPECT_EQ(m.run({csrr(1, 0xB02), csrr(2, 0xB02), addi(3, 0, 100), csrw(0xB02, 3), csrr(4, 0xB02),
                   csrr(5, 0xC00), csrr(6, 0xB80), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(1), 0U);
  EXPECT_EQ(m.hart.reg(2), 1U);
  EXPECT_EQ(m.hart.reg(4), 100U);
  EXPECT_GT(m.hart.reg(5), 0U);
  EXPECT_EQ(m.hart.reg(6), 0U);
}

TEST(RiscvHart, ChecksCsrAccess) {
  Machine m;
  install_handler(m);
  EXPECT_EQ(m.run({lui(1, kVector >> 12), i(kVector & 0xFFF, 1, 0, 1, 0x13), csrw(0x305, 1),
                   csr(2, 3, 0xF11, 0),  // CSRRS x3, mvendorid, x0: reads, no write
                   csr(1, 0, 0xF11, 1),  // CSRRW mvendorid: read-only
                   addi(20, 28, 0), addi(28, 0, 0), csrr(4, 0x7FF),  // nothing there
                   addi(21, 28, 0), kWfi}),
            StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(20), kIllegalInstruction);
  EXPECT_EQ(m.hart.reg(21), kIllegalInstruction);
  EXPECT_EQ(m.hart.last_trap()->value, csrr(4, 0x7FF));
}

TEST(RiscvHart, RunsAtomicOperations) {
  Machine m(esp32c6_hp(kRam));
  m.poke(kData, 10);
  EXPECT_EQ(
      m.run({lui(1, kData >> 12), addi(2, 0, 5), amo(0x00, 3, 1, 2),  // AMOADD: x3 = 10, memory 15
             amo(0x02, 4, 1, 0),                                      // LR: 15
             amo(0x03, 5, 1, 2),                                      // SC: succeeds, memory 5
             amo(0x03, 6, 1, 2),                                      // SC: fails, no reservation
             addi(7, 0, -1), amo(0x10, 8, 1, 7),                      // AMOMIN: x8 = 5, memory -1
             kWfi}),
      StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(3), 10U);
  EXPECT_EQ(m.hart.reg(4), 15U);
  EXPECT_EQ(m.hart.reg(5), 0U);
  EXPECT_EQ(m.hart.reg(6), 1U);
  EXPECT_EQ(m.hart.reg(8), 5U);
  EXPECT_EQ(m.peek(kData), 0xFFFFFFFFU);
}

TEST(RiscvHart, HaltsAtBreakpointsAndGoesOn) {
  Machine m;
  m.hart.add_breakpoint(kRam + 4);
  EXPECT_EQ(m.run({addi(1, 0, 1), addi(1, 1, 1), kWfi}), StopReason::Stopped);
  EXPECT_EQ(m.hart.pc(), kRam + 4);
  EXPECT_EQ(m.hart.reg(1), 1U);
  EXPECT_EQ(m.hart.halt_reason(), HaltReason::Breakpoint);
  m.hart.resume();
  EXPECT_EQ(m.system.run(m.system.now() + 100), StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(1), 2U);
}

TEST(RiscvHart, StepsAndHaltsOnRequest) {
  Machine m;
  install_handler(m);
  m.load(kRam, {addi(1, 0, 1), kEcall, addi(1, 1, 1), kWfi, addi(1, 1, 1), kWfi});
  EXPECT_TRUE(m.hart.set_csr(0x305, kVector));
  const auto run = [&] { return m.system.run(m.system.now() + 1000); };
  const auto step = [&] {
    m.hart.resume();
    m.hart.step();
    return run();
  };
  m.hart.halt();
  EXPECT_EQ(run(), StopReason::Stopped);
  EXPECT_EQ(m.hart.halt_reason(), HaltReason::Requested);
  EXPECT_EQ(m.hart.pc(), kRam);
  EXPECT_EQ(step(), StopReason::Stopped);
  EXPECT_EQ(m.hart.pc(), kRam + 4);
  EXPECT_EQ(m.hart.reg(1), 1U);
  EXPECT_EQ(step(), StopReason::Stopped);  // The ECALL: into the handler.
  EXPECT_EQ(m.hart.pc(), kVector);
  EXPECT_EQ(m.hart.instructions(), 1U);
  m.hart.set_pc(kRam + 12);
  EXPECT_EQ(step(), StopReason::Stopped);  // WFI: asleep after it.
  EXPECT_EQ(m.hart.pc(), kRam + 16);
  EXPECT_TRUE(m.hart.between_instructions());
  EXPECT_EQ(step(), StopReason::Asleep);
  m.hart.set_pc(kRam + 16);  // Wakes it.
  m.hart.resume();
  EXPECT_EQ(run(), StopReason::Asleep);
  EXPECT_EQ(m.hart.reg(1), 2U);
}

TEST(RiscvHart, LimitsInstructions) {
  Machine m;
  m.load(kRam, {addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1), kEcall});
  const auto run = [&](std::uint64_t more) {
    m.hart.resume(true);
    m.hart.set_instruction_limit(m.hart.instructions() + more);
    return m.system.run(m.system.now() + 100'000);
  };
  EXPECT_EQ(run(2), StopReason::Stopped);
  EXPECT_EQ(m.hart.halt_reason(), HaltReason::InstructionLimit);
  EXPECT_EQ(m.hart.reg(1), 2U);
  // The trap vector, 0, is not mapped, so the hart traps for ever. That ends too.
  EXPECT_EQ(run(50), StopReason::Stopped);
  EXPECT_EQ(m.hart.halt_reason(), HaltReason::InstructionLimit);
  EXPECT_EQ(m.hart.instructions(), 3U);
  EXPECT_EQ(m.hart.last_trap()->cause, kFetchFault);
}

TEST(RiscvHart, WatchesData) {
  Machine m(esp32c6_hp(kRam));
  m.load(kRam, {lui(1, kData >> 12), addi(2, 0, 5), sw(2, 1, 4), lw(3, 1, 0), lw(4, 1, 2),
                amo(0x00, 5, 1, 2), kWfi});
  const auto run = [&] {
    m.hart.resume();
    return m.system.run(m.system.now() + 1000);
  };
  m.hart.add_watchpoint(kData, 4, Watch::Read);
  EXPECT_EQ(run(), StopReason::Stopped);  // Not at the store, which is beside it.
  EXPECT_EQ(m.hart.halt_reason(), HaltReason::Watchpoint);
  EXPECT_EQ(m.hart.pc(), kRam + 16);
  EXPECT_EQ(run(), StopReason::Stopped);  // A misaligned load of its last two bytes.
  EXPECT_EQ(m.hart.pc(), kRam + 20);
  EXPECT_EQ(m.hart.watched_address(), kData + 2);
  m.hart.remove_watchpoint(kData, 4, Watch::Read);
  m.hart.add_watchpoint(kData + 3, 1, Watch::Write);
  EXPECT_EQ(run(), StopReason::Stopped);  // The atomic operation writes too.
  EXPECT_EQ(m.hart.pc(), kRam + 24);
  EXPECT_EQ(m.hart.watched_address(), kData + 3);
  EXPECT_EQ(m.hart.watched_kind(), Watch::Write);
  EXPECT_EQ(run(), StopReason::Asleep);
}

TEST(RiscvHart, CallsCodeAndTrapHooks) {
  Machine m;
  install_handler(m);
  m.load(kRam, {addi(1, 1, 1), addi(1, 1, 16), addi(2, 0, 7), kEcall, kWfi});
  EXPECT_TRUE(m.hart.set_csr(0x305, kVector));
  std::vector<Addr> seen;
  std::uint64_t first = 0;
  first = m.hart.add_code_hook(kRam, kRam + 8, [&](Addr at) {
    seen.push_back(at);
    if (at == kRam + 4) {
      m.hart.set_pc(at + 4);  // Skips it.
      m.hart.remove_code_hook(first);
    }
  });
  m.hart.add_code_hook(kRam + 8, kRam + 12, [&](Addr at) {
    seen.push_back(at);
    m.hart.halt();
  });
  std::vector<Trap> traps;
  m.hart.on_trap([&](const Trap& trap, Cycle) {
    traps.push_back(trap);
    EXPECT_FALSE(m.hart.between_instructions());
    EXPECT_EQ(m.hart.running_or_next(), trap.pc);
    EXPECT_EQ(m.hart.csr(0x342), 0U);  // mcause, not yet changed
  });
  EXPECT_EQ(m.system.run(1000), StopReason::Stopped);  // After the instruction hooked.
  EXPECT_EQ(m.hart.pc(), kRam + 12);
  EXPECT_EQ(m.hart.reg(1), 1U);
  EXPECT_EQ(m.hart.reg(2), 7U);
  m.hart.resume();
  EXPECT_EQ(m.system.run(2000), StopReason::Asleep);
  EXPECT_EQ(seen, (std::vector<Addr>{kRam, kRam + 4, kRam + 8}));
  ASSERT_EQ(traps.size(), 1U);
  EXPECT_EQ(traps[0].cause, kMachineCall);
  EXPECT_EQ(traps[0].pc, kRam + 12);
}

TEST(RiscvHart, TracesInstructionsOnce) {
  Machine m;
  install_handler(m);
  std::vector<std::pair<Cycle, Addr>> trace;
  m.hart.trace_instructions([&](Cycle at, Addr pc) {
    if (pc < kVector) trace.emplace_back(at, pc);
  });
  m.load(kRam, {lui(1, kData >> 12), sw(1, 1, 0), kEcall, kWfi});
  EXPECT_TRUE(m.hart.set_csr(0x305, kVector));
  // Ending runs part-way through instructions changes nothing.
  while (m.system.run(m.system.now() + 1) == StopReason::Limit) {
  }
  ASSERT_EQ(trace.size(), 4U);
  for (std::size_t n = 0; n < trace.size(); ++n) {
    EXPECT_EQ(trace[n].second, kRam + 4 * n);  // The ECALL too, though it does not retire.
    if (n > 0) {
      EXPECT_GT(trace[n].first, trace[n - 1].first);
    }
  }
}

// Whatever cycle a run ends at, the PC can be moved, and a breakpoint set there stops the next run.
TEST(RiscvHart, ChangesCourseDuringAFetch) {
  for (Cycle cycle = 0; cycle < 8; ++cycle) {
    for (const bool compressed : {false, true}) {
      Machine m({.extensions = kM | (compressed ? kC : 0U), .reset_pc = kRam});
      m.load(kRam, {addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1),
                    addi(1, 1, 1), addi(1, 1, 1), addi(1, 1, 1), kWfi});
      m.load(kRam + 0x100, {addi(2, 0, 7), kWfi});
      EXPECT_EQ(m.system.run(cycle), StopReason::Limit);
      ASSERT_TRUE(m.hart.between_instructions());
      const Addr at = m.hart.pc();
      const std::uint32_t before = m.hart.reg(1);
      EXPECT_EQ(at, kRam + 4 * before);
      m.hart.resume(true);
      m.hart.add_breakpoint(at);
      EXPECT_EQ(m.system.run(1000), StopReason::Stopped) << cycle;
      EXPECT_EQ(m.hart.pc(), at);
      EXPECT_EQ(m.hart.reg(1), before);
      m.hart.resume(true);
      EXPECT_EQ(m.system.run(m.system.now() + cycle % 3), StopReason::Limit);
      const std::uint32_t kept = m.hart.reg(1);
      m.hart.set_pc(kRam + 0x100);
      EXPECT_EQ(m.system.run(2000), StopReason::Asleep);
      EXPECT_EQ(m.hart.reg(1), kept);
      EXPECT_EQ(m.hart.reg(2), 7U);
    }
  }
}

TEST(RiscvHart, ResetsPartWayThroughAnInstruction) {
  for (Cycle cycle = 0; cycle < 20; ++cycle) {
    Machine m;
    m.load(kRam,
           {lui(1, kData >> 12), addi(2, 2, 1), sw(2, 1, 0), lw(3, 1, 0), addi(4, 4, 1), kWfi});
    m.system.run(cycle);
    m.system.hold(m.port);
    m.system.release(m.port);
    EXPECT_EQ(m.system.run(1000), StopReason::Asleep) << cycle;
    EXPECT_EQ(m.hart.reg(2), 1U) << cycle;
    EXPECT_EQ(m.hart.reg(3), 1U) << cycle;
    EXPECT_EQ(m.hart.reg(4), 1U) << cycle;
    EXPECT_EQ(m.hart.instructions(), 6U) << cycle;
  }
}

TEST(RiscvHart, DebuggerWritesCounters) {
  Machine m;
  EXPECT_TRUE(m.hart.set_csr(0xB02, 100));
  EXPECT_EQ(m.hart.csr(0xB02), 100U);
  EXPECT_TRUE(m.hart.set_csr(0xB82, 7));
  EXPECT_EQ(m.hart.csr(0xB82), 7U);
  EXPECT_EQ(m.hart.csr(0xB02), 100U);
  EXPECT_TRUE(m.hart.set_csr(0xB00, 5, 1000));
  EXPECT_EQ(m.hart.csr(0xB00, 1010), 15U);
  EXPECT_FALSE(m.hart.set_csr(0xF11, 1));
  EXPECT_FALSE(m.hart.set_csr(0x1300, 1));
  EXPECT_FALSE(m.hart.csr(0x1300).has_value());
}

TEST(RiscvHart, RejectsBadConfigurations) {
  EXPECT_THROW(Hart({.profile = Profile::Esp32C6Hp, .extensions = kM | kC}), std::invalid_argument);
  EXPECT_THROW(Hart({.extensions = kM, .reset_pc = 2}), std::invalid_argument);
  EXPECT_THROW(Hart({.extensions = 1U << ('F' - 'A')}), std::invalid_argument);
  EXPECT_NO_THROW(Hart({.extensions = kC, .reset_pc = 2}));
}

constexpr std::uint32_t rot(unsigned rd, unsigned a, unsigned b) { return r(0, b, a, 0, rd, 0x0B); }

TEST(RiscvVendor, AddsAnInstruction) {
  const auto code = {lui(1, 0x12345), addi(1, 1, 0x678), addi(2, 0, 36),
                     rot(3, 1, 2),    rot(0, 1, 2),      kWfi};
  Machine with({.reset_pc = kRam, .vendor = {&kXfluffy}});
  with.run(code);
  EXPECT_FALSE(with.hart.last_trap().has_value());
  EXPECT_EQ(with.hart.reg(3), 0x8123'4567U);
  EXPECT_EQ(with.hart.reg(0), 0U);
  EXPECT_EQ(with.hart.instructions(), 6U);
  EXPECT_EQ(*with.hart.csr(0x301), 0x4080'1104U);

  // Each takes a cycle more than an ADD in its place.
  Machine adds;
  adds.run({lui(1, 0x12345), addi(1, 1, 0x678), addi(2, 0, 36), add(3, 1, 2), add(0, 1, 2),
            csrr(4, 0xB00), kWfi});
  Machine timed({.reset_pc = kRam, .vendor = {&kXfluffy}});
  timed.run({lui(1, 0x12345), addi(1, 1, 0x678), addi(2, 0, 36), rot(3, 1, 2), rot(0, 1, 2),
             csrr(4, 0xB00), kWfi});
  EXPECT_EQ(timed.hart.reg(4), adds.hart.reg(4) + 2);

  // Without the extension, the first traps, as does an encoding beside it that it leaves alone.
  for (const bool enabled : {false, true}) {
    Config config{.reset_pc = kRam};
    if (enabled) config.vendor[0] = &kXfluffy;
    Machine m(config);
    m.load(kVector, {kWfi});
    m.load(kRam, {lui(1, kVector >> 12), csrw(0x305, 1), addi(3, 0, 7),
                  rot(3, 1, 2) | (enabled ? 1U << 12 : 0U)});
    m.system.run(1000);
    ASSERT_TRUE(m.hart.last_trap().has_value());
    EXPECT_EQ(m.hart.last_trap()->cause, 2U);
    EXPECT_EQ(m.hart.last_trap()->pc, kRam + 12);
    EXPECT_EQ(m.hart.reg(3), 7U);
  }
}

TEST(RiscvVendor, RejectsWhatCannotWork) {
  VendorInstruction instruction = kXfluffy.instructions[0];
  const VendorExtension other{.name = "xother", .instructions = {&instruction, 1}};
  EXPECT_THROW(Hart({.vendor = {&kXfluffy, &other}}), std::invalid_argument);  // The same encoding.
  EXPECT_THROW(Hart({.vendor = {&other, nullptr, &kXfluffy}}), std::invalid_argument);
  EXPECT_NO_THROW(Hart({.vendor = {&other}}));
  instruction.match |= 1U << 12;
  EXPECT_NO_THROW(Hart({.vendor = {&kXfluffy, &other}}));
  instruction.match = 0x33;  // A standard opcode.
  EXPECT_THROW(Hart({.vendor = {&other}}), std::invalid_argument);
  instruction = kXfluffy.instructions[0];
  instruction.mask = 0x7000;
  EXPECT_THROW(Hart({.vendor = {&other}}), std::invalid_argument);
  instruction = kXfluffy.instructions[0];
  instruction.execute = nullptr;
  EXPECT_THROW(Hart({.vendor = {&other}}), std::invalid_argument);
}

std::vector<std::uint8_t> read_file(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), {}};
}

TEST(RiscvElf, AcceptsRiscvExecutablesOnlyWhenAskedFor) {
  const auto file = read_file(FLUFFY_SOURCE_DIR "/hw/captures/esp32c6-probe.elf");
  ASSERT_FALSE(file.empty());
  EXPECT_TRUE(std::holds_alternative<ElfError>(parse_elf(file)));
  const auto parsed = parse_elf(file, ElfMachine::RiscV);
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  const auto& image = std::get<ElfImage>(parsed);
  EXPECT_EQ(image.entry, 0x40800000U);
  EXPECT_EQ(image.machine, ElfMachine::RiscV);
  EXPECT_NE(image.flags & kElfRiscvCompressed, 0U);

  auto hard_float = file;
  hard_float[36] |= 0x4;  // Double-precision ABI.
  EXPECT_TRUE(std::holds_alternative<ElfError>(parse_elf(hard_float, ElfMachine::RiscV)));
  auto embedded = file;
  embedded[36] |= 0x8;
  EXPECT_TRUE(std::holds_alternative<ElfError>(parse_elf(embedded, ElfMachine::RiscV)));
}

using Pairs = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The signature that a probe wrote on an ESP32-C6 revision v0.1. `name` is that of the files in
// hw/captures.
Pairs captured(const std::string& name) {
  Pairs pairs;
  std::ifstream capture(FLUFFY_SOURCE_DIR "/hw/captures/" + name + ".txt");
  for (std::string line; std::getline(capture, line);) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    std::string tag, value;
    fields >> tag >> value;
    pairs.emplace_back(std::stoul(tag, nullptr, 16), std::stoul(value, nullptr, 16));
  }
  return pairs;
}

// Runs the same ELF on the board file for the chip, and gives the signature it writes.
// `expected_warnings` are the accesses to unmapped addresses.
void run_probe(const std::string& name, unsigned expected_warnings, Pairs& pairs,
               Cycle limit = 40'000'000) {
  const auto file = read_file(FLUFFY_SOURCE_DIR "/hw/captures/" + name + ".elf");
  const auto parsed = parse_elf(file, ElfMachine::RiscV);
  ASSERT_TRUE(std::holds_alternative<ElfImage>(parsed));
  const auto& image = std::get<ElfImage>(parsed);

  unsigned warnings = 0;
  Board board(load_board(FLUFFY_SOURCE_DIR "/boards/esp32c6.toml"),
              {.warn = [&](const AccessProblem&) { ++warnings; }});
  ASSERT_NE(board.hart(), nullptr);
  Hart& hart = *board.hart();
  System& system = board.system();
  const PortId port = board.port();
  ASSERT_EQ(load_elf(image, system, port), "");
  hart.set_reset_pc(image.entry);
  board.reset();
  Addr done = 0;
  for (const CodeSymbol& symbol : code_symbols(file)) {
    if (symbol.name == "done") done = symbol.address;
  }
  ASSERT_NE(done, 0U);
  hart.add_breakpoint(done);
  ASSERT_EQ(system.run(limit), StopReason::Stopped);
  ASSERT_EQ(hart.pc(), done);
  EXPECT_EQ(warnings, expected_warnings);

  std::array<std::uint8_t, 4> word{};
  const auto read = [&](Addr addr) {
    EXPECT_TRUE(system.debug_read(port, addr, word));
    return static_cast<std::uint32_t>(word[0] | word[1] << 8 | word[2] << 16 | word[3] << 24);
  };
  const Addr signature = 0x4080'E000;
  const std::uint32_t count = std::min(read(signature), 1023U);
  for (std::uint32_t n = 0; n < count; ++n) {
    pairs.emplace_back(read(signature + 4 + 8 * n), read(signature + 8 + 8 * n));
  }
}

// Expects both to match. `not_modelled` has the tags of values that are not expected to.
void compare_with_chip(const std::string& name, unsigned expected_warnings,
                       const std::vector<std::uint32_t>& not_modelled = {}) {
  const Pairs expected = captured(name);
  ASSERT_FALSE(expected.empty());
  Pairs pairs;
  ASSERT_NO_FATAL_FAILURE(run_probe(name, expected_warnings, pairs));
  EXPECT_EQ(pairs.size(), expected.size());
  for (std::size_t n = 0; n < std::min(pairs.size(), expected.size()); ++n) {
    const auto [tag, value] = pairs[n];
    EXPECT_EQ(tag, expected[n].first) << "pair " << n;
    if (std::find(not_modelled.begin(), not_modelled.end(), tag) != not_modelled.end()) continue;
    EXPECT_EQ(value, expected[n].second) << "tag 0x" << std::hex << tag;
  }
}

// The pairs of images for both CPUs. An LP core that goes on after a bad wake can leave out values,
// so the tags are compared one by one. `allowed` says how far a tag's values may be off, or nothing
// if they are not compared.
using Allowed = std::function<std::optional<std::uint32_t>(std::uint32_t tag)>;
void compare_both(const std::string& name, unsigned expected_warnings, std::size_t least,
                  const Allowed& allowed) {
  Pairs pairs;
  ASSERT_NO_FATAL_FAILURE(run_probe(name, expected_warnings, pairs, 400'000'000));
  std::map<std::uint32_t, std::vector<std::uint32_t>> chip;
  std::map<std::uint32_t, std::vector<std::uint32_t>> fluffy;
  for (const auto& [tag, value] : captured(name)) chip[tag].push_back(value);
  for (const auto& [tag, value] : pairs) {
    fluffy[tag].push_back(value);
    if (!allowed(tag)) continue;
    EXPECT_TRUE(chip.contains(tag)) << "tag 0x" << std::hex << tag;
  }
  std::size_t compared = 0;
  for (const auto& [tag, values] : chip) {
    const std::optional<std::uint32_t> off = allowed(tag);
    if (!off) continue;
    const std::vector<std::uint32_t>& ours = fluffy[tag];
    ASSERT_EQ(ours.size(), values.size()) << "tag 0x" << std::hex << tag;
    for (std::size_t n = 0; n < values.size(); ++n, ++compared) {
      const std::uint32_t apart = ours[n] > values[n] ? ours[n] - values[n] : values[n] - ours[n];
      EXPECT_LE(apart, *off) << std::hex << "tag 0x" << tag << ": 0x" << ours[n] << ", chip 0x"
                             << values[n];
    }
  }
  EXPECT_GE(compared, least);  // So that `allowed` cannot leave out more unnoticed.
}

TEST(Esp32C6, LpCoreProbeMatchesTheChip) {
  // The warnings are for the places with nothing that the LP core reads on purpose.
  compare_both("esp32c6-lp", 15, 830, [](std::uint32_t tag) -> std::optional<std::uint32_t> {
    // Its clock in 10 ms: the crystal's, by a loop of 61 cycles, and the RC oscillator's, which
    // drifts.
    if (tag >> 16 == 0x0300) return 62;
    if (tag >> 16 == 0x0301) return 0x100;
    // The HP CPU reads LP SRAM while it counts, so its counters of cycles and waits differ.
    const std::uint32_t csr = tag & 0xFFF;
    if ((tag >> 24 == 0x22 || tag >> 24 == 0x24) &&
        (csr == 0xB00 || csr == 0xB03 || csr == 0xB04)) {
      return {};
    }
    // Places with nothing for it give what was last on the bus.
    if (tag == 0x2A01'0000 || tag == 0x2A02'0000 || tag == 0x2A0F'0000) return {};
    return 0;
  });
}

TEST(Esp32C6, LpWakeProbeMatchesTheChip) {
  compare_both("esp32c6-lpwake", 0, 400, [](std::uint32_t tag) -> std::optional<std::uint32_t> {
    // Sleep with neither stall nor reset. On the chip the LP core loses the load it was making, and
    // goes on with some other value once it is woken.
    if (tag >> 16 == 0x2400 && (tag & 0xFF) >= 0x40) return {};
    // Stall without reset comes back running garbage, and is not modelled. It left a pair behind.
    if (tag >> 16 == 0x2401 || tag == 0x2501'0000) return {};
    // How often one CPU got in between the other's accesses, and how long it waited at most.
    if ((tag >> 16 == 0x2502 || tag >> 16 == 0x2503) && (tag & 0xF) >= 2) return {};
    // What earlier runs left in the LP UART and the LP timer, and the timer's RC oscillator.
    if (tag == 0x200F'0008 || tag == 0x2700'0008) return {};
    if (tag == 0x2701'0000) return 4;
    // Times, seen by loops of about 25 cycles.
    if (tag >> 24 == 0x28) return (tag & 0xF) == 2 ? 0 : 25;
    return 0;
  });
}

TEST(Esp32C6, LpUartProbeMatchesTheChip) {
  // It reads a gap between registers.
  compare_both("esp32c6-lpuart", 7, 580, [](std::uint32_t tag) -> std::optional<std::uint32_t> {
    // The states of its machines and of the FIFO between its clocks.
    if (tag == 0x5000'0070 || tag == 0x5001'0090 || tag == 0x5002'0090) return {};
    // Times of 100 bits, in steps of 50 ticks.
    if (tag >> 24 == 0x51 && (tag & 0xFFFF) <= 4) return 1;
    return 0;
  });
}

TEST(Esp32C6, LpLineProbeMatchesTheChip) {
  // One time, in half bits, falls next to a step.
  compare_both("esp32c6-lpline", 0, 880, [](std::uint32_t tag) -> std::optional<std::uint32_t> {
    return tag == 0x1034'001E ? 1 : 0;
  });
}

TEST(Esp32C6, LpDevicesTakeTheTimeOfTheChip) {
  compare_both("esp32c6-lptimes", 0, 140, [](std::uint32_t tag) -> std::optional<std::uint32_t> {
    // HP SRAM's banks hold up accesses to the same word a little.
    if (tag >> 4 == 0x710'0000) return 5;
    // The CPU does not wait for a store until its next one, so it notices the full FIFO one later.
    if (tag == 0x7200'0015 || tag == 0x7200'0016) return {};
    // Loops of about 25 cycles see the frames' ends.
    if (tag >> 24 == 0x73) return 25;
    if (tag >> 24 == 0x74) return {};
    return 3;
  });
}

TEST(Esp32C6, ProbeMatchesTheChip) {
  compare_with_chip("esp32c6-probe", 5);  // It reads and writes address 0 on purpose.
}

TEST(Esp32C6, InterruptProbeMatchesTheChip) { compare_with_chip("esp32c6-intc", 0); }

// The same with the block at 0x20001000 in charge, as the ROM leaves the chip, and what selects it.
TEST(Esp32C6, InterruptProbeMatchesTheChipWithThePlicSelected) {
  compare_with_chip("esp32c6-plic", 0,
                    {// Cycles from a change that lets a line in to the handler.
                     0x5420'0010, 0x5420'0011, 0x5420'0012, 0x5420'0110, 0x5420'0111, 0x5420'0112});
}

TEST(Esp32C6, ClintProbeMatchesTheChip) { compare_with_chip("esp32c6-clint", 0); }

TEST(Esp32C6, AtomicsProbeMatchesTheChip) {
  compare_with_chip("esp32c6-atomic", 10);  // Address 0, and the CPU's PLIC block.
}

TEST(Esp32C6, ClockProbeMatchesTheChip) {
  // Without its bus clock, a device on the chip gives whatever the bus last carried.
  compare_with_chip("esp32c6-clock", 0, {0x4000'0000, 0x4007'0000});
}

TEST(Esp32C6, LineProbeMatchesTheChip) { compare_with_chip("esp32c6-line", 0); }

// Cycles. Each pair holds those of three runs of a sequence, and its instructions.
TEST(Esp32C6, TimingProbeIsCloseToTheChip) {
  const Pairs chip = captured("esp32c6-timing");
  Pairs pairs;
  ASSERT_NO_FATAL_FAILURE(run_probe("esp32c6-timing", 0, pairs));
  ASSERT_EQ(pairs.size(), chip.size());
  // `hw/esp32c6/timing.py show` lists such a file beside the capture.
  if (const char* path = std::getenv("FLUFFY_WRITE_TIMING")) {
    std::ofstream out(path);
    out << std::hex << std::showbase;
    for (const auto& [a, b] : pairs) out << a << ' ' << b << '\n';
  }
  unsigned exact = 0;
  for (std::size_t n = 0; n < pairs.size(); ++n) {
    if (pairs[n] == chip[n]) ++exact;
    const std::array<std::uint32_t, 3> runs{pairs[n].first & 0xFFFF, pairs[n].first >> 16,
                                            pairs[n].second & 0xFFFF};
    const std::array<std::uint32_t, 3> real{chip[n].first & 0xFFFF, chip[n].first >> 16,
                                            chip[n].second & 0xFFFF};
    for (unsigned run = 0; run < 3; ++run) {
      EXPECT_NEAR(runs[run], real[run], 3) << "case " << n << ", run " << run;
    }
  }
  EXPECT_EQ(chip.size(), 169U);
  EXPECT_EQ(exact, 144U);  // Raise it when the model improves.
}

// Whole pieces of code: text, CRC, random numbers, sorting, matrix filling and multiplication,
// each as (cycles, instructions), twice, then the result of all.
TEST(Esp32C6, BenchmarkTakesAboutAsLongAsOnTheChip) {
  const Pairs chip = captured("esp32c6-mix");
  Pairs pairs;
  ASSERT_NO_FATAL_FAILURE(run_probe("esp32c6-mix", 0, pairs));
  ASSERT_EQ(pairs.size(), 13U);
  ASSERT_EQ(chip.size(), 13U);
  EXPECT_EQ(pairs.back(), chip.back());
  for (std::size_t n = 0; n < 12; ++n) {
    EXPECT_EQ(pairs[n].second, chip[n].second) << "part " << n;
    // Fluffy has no conflicts between code and data in one bank of SRAM.
    const double ratio = static_cast<double>(pairs[n].first) / chip[n].first;
    EXPECT_GT(ratio, 0.95) << "part " << n;
    EXPECT_LT(ratio, 1.001) << "part " << n;
  }
}

TEST(Esp32C6, PrivilegeProbeMatchesTheChip) {
  compare_with_chip(
      "esp32c6-priv", 17,  // Address 0, the ROM, and gaps between registers.
      {
          // An interrupt from user mode leaves the instruction it interrupted in mtval.
          0x3007'0001,
          0x3008'0001,
          // A load whose second word may not be read changes its register all the same.
          0x2002'0400,
          0x2004'0400,
          0x2006'0400,
          0x2008'0400,
          0x3108'0000,  // The ROM, which is not modelled.
      });
}

TEST(Esp32C6, SystemTimerProbeMatchesTheChip) { compare_with_chip("esp32c6-systimer", 0); }

TEST(Esp32C6, UartProbeMatchesTheChip) {
  compare_with_chip("esp32c6-uart", 2);  // It reads two gaps between registers.
}

// A byte and an alarm on their way keep their time when the CPU's clock doubles half-way.
TEST(Esp32C6, DevicesKeepTimeWhenTheCpuClockChanges) {
  std::string output;
  Board board(load_board(FLUFFY_SOURCE_DIR "/boards/esp32c6.toml"),
              {.uart_output = [&](char c) { output += c; }});
  System& system = board.system();
  const std::array<std::uint8_t, 4> spin{0x6F, 0, 0, 0};
  ASSERT_TRUE(system.debug_write(board.port(), 0x4080'0000, spin));
  board.hart()->set_reset_pc(0x4080'0000);
  board.reset();
  auto& uart = static_cast<esp32c6::Uart&>(*board.device("uart0"));
  auto& timer = static_cast<esp32c6::SystemTimer&>(*board.device("systimer"));
  auto& pcr = static_cast<esp32c6::Pcr&>(*board.device("pcr"));
  const auto write = [](Peripheral& device, Addr offset, std::uint32_t data) {
    device.access({.addr = offset, .data = data, .write = true});
  };
  // Alarm 0 at tick 1400, which is cycle 7000 of 80 MHz, near the byte's 6943.
  write(timer, 0x20, 1400);
  write(timer, 0x50, 1);
  write(timer, 0x00, 0x4600'0000 | 1U << 24);
  write(uart, 0, 'x');
  system.run(3500);
  write(pcr, 0x118, 0);  // 160 MHz.
  // The other half takes twice as many cycles: until 10386 and 10500.
  system.run(10'380);
  EXPECT_EQ(output, "");
  system.run(10'395);
  EXPECT_EQ(output, "x");
  system.run(10'490);
  EXPECT_EQ(timer.access({.addr = 0x68}).data & 1, 0U);
  system.run(10'510);
  EXPECT_EQ(timer.access({.addr = 0x68}).data & 1, 1U);
}

// Bytes from the host can stop and start the transmitter, and form a command.
TEST(Esp32C6, ClockRegistersOfOtherDevicesHoldWhatIsWritten) {
  Board board(load_board(FLUFFY_SOURCE_DIR "/boards/esp32c6.toml"), {});
  board.reset();
  const std::array<std::uint32_t, 5> code{0x6009'60B7,   // lui x1, 0x60096
                                          0x01C0'A103,   // lw x2, 0x1C(x1), of MSPI_CLK_CONF
                                          0x0000'AE23,   // sw x0, 0x1C(x1)
                                          0x01C0'A183,   // lw x3, 0x1C(x1)
                                          0x0000'006F};  // j .
  for (std::uint32_t i = 0; i < code.size(); ++i) {
    std::array<std::uint8_t, 4> bytes{};
    for (unsigned n = 0; n < 4; ++n) bytes[n] = static_cast<std::uint8_t>(code[i] >> (8 * n));
    ASSERT_TRUE(board.system().debug_write(board.port(), 0x4080'0000 + 4 * i, bytes));
  }
  board.hart()->set_reg(3, 1);
  board.hart()->set_pc(0x4080'0000);
  board.system().run(200);
  EXPECT_EQ(board.hart()->reg(2), 0x300U);
  EXPECT_EQ(board.hart()->reg(3), 0U);
}

TEST(Esp32C6, UartObeysFlowControlFromTheHost) {
  std::string output;
  Board board(load_board(FLUFFY_SOURCE_DIR "/boards/esp32c6.toml"),
              {.uart_output = [&](char c) { output += c; }});
  System& system = board.system();
  const std::array<std::uint8_t, 4> spin{0x6F, 0, 0, 0};
  ASSERT_TRUE(system.debug_write(board.port(), 0x4080'0000, spin));
  board.hart()->set_reset_pc(0x4080'0000);
  board.reset();
  auto& uart = static_cast<esp32c6::Uart&>(*board.device("uart0"));
  const auto write = [&](Addr offset, std::uint32_t data) {
    uart.access({.addr = offset, .data = data, .write = true});
  };
  const auto raw = [&] { return uart.access({.addr = 0x04}).data; };
  constexpr Cycle kFrame = 6945;
  write(0x3C, 0x1311 | 1U << 17 | 1U << 18);  // Software flow control, its bytes deleted.
  write(0x54, 20);
  write(0x98, 1);
  uart.receive("\x13");
  system.run(2 * kFrame);
  write(0, 'a');
  system.run(6 * kFrame);
  EXPECT_EQ(output, "");
  EXPECT_EQ(raw() >> 9 & 3, 2U);
  uart.receive("\x11");
  system.run(9 * kFrame);
  EXPECT_EQ(output, "a");
  EXPECT_EQ(raw() >> 9 & 3, 3U);
  EXPECT_EQ(uart.access({.addr = 0x1C}).data & 0xFF, 0U);

  // After the idle time that the reset value of PRE_IDLE_NUM asks for.
  system.run(300 * kFrame);
  uart.receive("+++");
  system.run(304 * kFrame);
  EXPECT_EQ(raw() >> 18 & 1, 0U);
  system.run(306 * kFrame);
  EXPECT_EQ(raw() >> 18 & 1, 1U);

  // CTS is low. Inverted, it stops the transmitter.
  write(0x20, 0x0014'001C | 1U << 13);
  write(0x24, 0x6001 | 1U << 16);
  write(0x98, 1);
  write(0, 'b');
  system.run(310 * kFrame);
  EXPECT_EQ(output, "a");
  write(0x24, 0x6001);
  system.run(312 * kFrame);
  EXPECT_EQ(output, "ab");
}

// What the probe cannot see from inside the chip: bytes to and from the host, and their timing.
TEST(Esp32C6, UartSendsAndReceives) {
  std::string output;
  Board board(load_board(FLUFFY_SOURCE_DIR "/boards/esp32c6.toml"),
              {.uart_output = [&](char c) { output += c; }});
  auto& uart = static_cast<esp32c6::Uart&>(*board.device("uart0"));
  System& system = board.system();
  // The hart spins, so that time passes.
  const std::array<std::uint8_t, 4> spin{0x6F, 0, 0, 0};
  ASSERT_TRUE(system.debug_write(board.port(), 0x4080'0000, spin));
  board.hart()->set_reset_pc(0x4080'0000);
  board.reset();
  const auto run = [&](Cycle cycles) { system.run(system.now() + cycles); };
  const auto status = [&] { return uart.access({.addr = 0x1C}).data & 0xFF'00FF; };

  for (const char c : std::string("Hi")) {
    uart.access({.addr = 0, .data = static_cast<std::uint32_t>(c), .write = true});
  }
  EXPECT_EQ(status(), 0x1'0000U);  // One is on its way.
  // 115200 baud: 6943 cycles of 80 MHz for each frame.
  run(6900);
  EXPECT_EQ(output, "");
  run(100);
  EXPECT_EQ(output, "H");
  run(7000);
  EXPECT_EQ(output, "Hi");

  uart.receive("ok");
  run(6900);
  EXPECT_EQ(status(), 0U);
  run(100);
  EXPECT_EQ(status(), 1U);
  run(7000);
  EXPECT_EQ(status(), 2U);
  EXPECT_EQ(uart.access({.addr = 0}).data, 'o');
  EXPECT_EQ(uart.access({.addr = 0}).data, 'k');
  EXPECT_EQ(status(), 0U);
}

TEST(Esp32C6, InterruptDevicesNeedEachOtherAndTheHart) {
  const auto build = [](const std::string& profile, const std::string& types) {
    std::string text = "[core]\ntype = \"riscv32\"\nprofile = \"" + profile + "\"\n";
    std::istringstream list(types);
    unsigned n = 0;
    for (std::string type; list >> type; ++n) {
      text += "[[peripheral]]\nname = \"p" + std::to_string(n) + "\"\ntype = \"esp32c6-" + type +
              "\"\nbase = " + std::to_string(0x1000 * (n + 1)) + "\n";
    }
    const Board board(parse_board(text), {});
  };
  EXPECT_NO_THROW(build("esp32-c6-hp", "intmtx intpri plic"));
  EXPECT_NO_THROW(build("esp32-c6-hp", "plic intpri intmtx"));
  EXPECT_NO_THROW(build("esp32-c6-hp", "clint intpri intmtx"));
  EXPECT_THROW(build("esp32-c6-hp", "clint"), BoardFileError);
  EXPECT_NO_THROW(build("esp32-c6-hp", "intmtx intpri"));
  EXPECT_THROW(build("generic", "intmtx intpri"), BoardFileError);
  EXPECT_THROW(build("esp32-c6-hp", "intmtx"), BoardFileError);
  EXPECT_THROW(build("esp32-c6-hp", "intpri plic"), BoardFileError);
  EXPECT_THROW(build("esp32-c6-hp", "intmtx intpri intpri"), BoardFileError);
}

// A peripheral's irqs are matrix sources, up to 76, and reset disconnects them.
TEST(Esp32C6, PeripheralsDriveMatrixSources) {
  const auto text = [](unsigned irq) {
    return "unmodelled = \"warn\"\n[core]\ntype = \"riscv32\"\nprofile = \"esp32-c6-hp\"\n"
           "[[peripheral]]\nname = \"line\"\ntype = \"test-line\"\nbase = 0x1000\nirqs = [" +
           std::to_string(irq) +
           "]\n[[peripheral]]\nname = \"m\"\ntype = \"esp32c6-intmtx\"\nbase = 0x2000\n"
           "[[peripheral]]\nname = \"i\"\ntype = \"esp32c6-intpri\"\nbase = 0x3000\n";
  };
  EXPECT_THROW((void)parse_board(text(77)), BoardFileError);
  Signal line;
  Board board(parse_board(text(76)), {.types = {{"test-line", [&](Board& b, const PeripheralSpec&) {
                                                   auto& block =
                                                       b.system().add_device<RegisterBlock>();
                                                   return MadePeripheral{&block, &block, {&line}};
                                                 }}}});
  const auto write = [&](const char* device, std::uint32_t offset, std::uint32_t data) {
    const auto response =
        board.device(device)->access({.addr = offset, .data = data, .write = true});
    EXPECT_FALSE(response.fault);
  };
  const auto setup = [&] {
    write("m", 4 * 76, 31);
    write("i", 0, 1U << 31);
    EXPECT_TRUE(board.hart()->set_csr(0x304, 0xFFFF'FFFF));
  };
  // The hart sees a change 14 cycles later.
  const auto run = [&](Cycle cycles) { board.system().run(board.system().now() + cycles); };
  setup();
  EXPECT_EQ(board.hart()->csr(0x344), 0U);
  line.set(true);
  run(13);
  EXPECT_EQ(board.hart()->csr(0x344), 0U);
  run(2);
  EXPECT_EQ(board.hart()->csr(0x344), 1U << 31);
  EXPECT_EQ(board.device("m")->access({.addr = 0x13C}).data, 1U << 12);
  board.reset();
  EXPECT_TRUE(board.hart()->set_csr(0x304, 0xFFFF'FFFF));
  EXPECT_EQ(board.hart()->csr(0x344), 0U);
  setup();
  run(15);
  EXPECT_EQ(board.hart()->csr(0x344), 1U << 31);
}

}  // namespace
}  // namespace fluffy::riscv
