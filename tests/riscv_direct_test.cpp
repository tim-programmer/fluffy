// SPDX-License-Identifier: Apache-2.0
// Random programs on RV32 harts with and without direct memory, which must agree in every cycle.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "core/riscv/hart.hpp"
#include "system/peripheral.hpp"
#include "system/system.hpp"

namespace fluffy::riscv {
namespace {

constexpr Addr kCode = 0x8000'0000;   // RAM, with data beside the code.
constexpr Addr kSlow = 0x2000'0000;   // Memory with wait states, also with code.
constexpr Addr kAlias = 0x9000'0000;  // The RAM again.
constexpr Addr kDevice = 0x4000'0000;
constexpr std::uint32_t kSize = 0x1000;
// Returns from interrupts, and waits at kStuck after an exception.
constexpr Addr kHandler = 0x7000'0000;
constexpr Addr kStuck = kHandler + 12;
constexpr std::array<std::uint32_t, 4> kHandlerCode{
    0x3420'2FF3,  // csrr t6, mcause
    0x000F'D463,  // bgez t6, kStuck
    0x3020'0073,  // mret
    0x0000'006F,  // j .
};

// A register that counts its reads, and records when it is accessed.
class Counter final : public Peripheral {
 public:
  explicit Counter(System& system) : Peripheral(1) {
    add_register({.name = "COUNT", .offset = 0})
        .on_read([this, &system](std::uint32_t) {
          log.emplace_back(system.now(), ++count_);
          return count_;
        })
        .on_write([this, &system](std::uint32_t value, std::uint32_t) {
          log.emplace_back(system.now(), value);
        });
  }
  std::vector<std::pair<Cycle, std::uint32_t>> log;

 private:
  std::uint32_t count_ = 0;
};

struct Shape {
  std::uint32_t extensions = kM | kC;
  Profile profile = Profile::Generic;
  unsigned harts = 1;
  std::size_t banks = 1;
  bool vendor = false;  // With kXfluffy.
};

struct Machine {
  Machine(const Shape& setup, bool direct) : tick([this] { toggle(); }) {
    for (unsigned i = 0; i < setup.harts; ++i) {
      harts.push_back(
          std::make_unique<Hart>(Config{.profile = setup.profile,
                                        .extensions = setup.extensions,
                                        .reset_pc = i == 0 ? kCode : kSlow,
                                        .vendor = {setup.vendor ? &kXfluffy : nullptr}}));
      const PortId port = system.add_master(*harts.back());
      harts.back()->connect({.wake = [this, port] { system.wake(port); }});
    }
    ram = &system.add_device<Memory>(kSize, Memory::Options{.banks = setup.banks});
    system.map_all(kCode, kSize, *ram);
    system.map_all(kAlias, kSize, *ram);
    slow = &system.add_device<Memory>(kSize, Memory::Options{.wait_states = 2});
    system.map_all(kSlow, kSize, *slow);
    handler = &system.add_device<Memory>(kSize);
    system.map_all(kHandler, kSize, *handler);
    device = &system.add_device<Counter>(system);
    system.map_all(kDevice, 0x100, *device);
    for (unsigned i = 0; i < setup.harts; ++i) {
      if (direct) harts[i]->use_direct_memory(&system.direct_memory(PortId{i}));
      harts[i]->reset(0);
    }
    system.schedule(tick, 97);
  }
  void toggle() {
    level = !level;
    for (const auto& hart : harts) hart->set_interrupt(11, level);
    system.schedule(tick, level ? 13 : 211);
  }

  System system;
  std::vector<std::unique_ptr<Hart>> harts;
  Memory* ram = nullptr;
  Memory* slow = nullptr;
  Memory* handler = nullptr;
  Counter* device = nullptr;
  Event tick;
  bool level = false;
};

class Programs {
 public:
  Programs(unsigned seed, const Shape& setup) : random_(seed), setup_(setup) {}

  std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>(random_() % n); }

  // Registers 1 to 5 hold addresses, and few instructions write them.
  std::uint32_t reg() { return below(8) == 0 ? below(32) : 6 + below(10); }
  std::uint32_t rd() { return below(200) == 0 ? below(32) : below(12) == 0 ? 0 : 6 + below(10); }
  std::uint32_t base() { return 1 + below(5); }

  std::uint32_t word() {
    const std::uint32_t f3 = below(8);
    if (setup_.vendor && below(12) == 0) return reg() << 20 | reg() << 15 | rd() << 7 | 0x0B;
    switch (below(24)) {
      case 0:
        return below(1 << 20) << 12 | rd() << 7 | 0x37;
      case 1:
        return below(1 << 20) << 12 | rd() << 7 | 0x17;
      case 2:  // JAL, near
        return (below(32) << 1) << 20 | rd() << 7 | 0x6F;
      case 3:  // JALR
        return below(256) << 20 | base() << 15 | rd() << 7 | 0x67;
      case 4:
      case 5:
      case 6:  // Branches, near, forwards or back
        return (below(3) == 0 ? 0xFE00'0080U : 0U) | reg() << 20 | reg() << 15 | f3 << 12 |
               (below(16) << 1) << 7 | 0x63;
      case 7:
      case 8:
      case 9:
      case 10:
        return aligned(f3, below(2048)) << 20 | base() << 15 | f3 << 12 | rd() << 7 | 0x03;
      case 11:
      case 12:
      case 13: {
        const std::uint32_t size = below(3);
        const std::uint32_t imm = aligned(size, below(2048));
        return (imm >> 5) << 25 | reg() << 20 | base() << 15 | size << 12 | (imm & 31) << 7 | 0x23;
      }
      case 14:
        return below(8) == 0 ? 0x1050'0073 : 0x0000'000F;  // WFI, FENCE
      case 15:
        return below(4) == 0 ? 0x73 : 0x0000'2073 | 0xB00U << 20 | rd() << 7;  // ECALL, mcycle
      case 16:  // Atomics, for a hart with them
        return below(4) << 27 | reg() << 20 | base() << 15 | 2 << 12 | rd() << 7 | 0x2F;
      case 17:
        return below(8) == 0 ? static_cast<std::uint32_t>(random_()) : 0x13;
      case 18:
      case 19:
      case 20: {
        const std::uint32_t f7 = std::array{0U, 1U, 0x20U}[below(3)];
        return f7 << 25 | reg() << 20 | reg() << 15 | f3 << 12 | rd() << 7 | 0x33;
      }
      default:
        return (f3 % 4 == 1 ? below(32) | below(2) << 10 : below(4096)) << 20 | reg() << 15 |
               f3 << 12 | rd() << 7 | 0x13;
    }
  }

  std::vector<std::uint8_t> code() {
    std::vector<std::uint8_t> bytes;
    const auto put = [&](std::uint32_t value, unsigned size) {
      for (unsigned i = 0; i < size; ++i)
        bytes.push_back(static_cast<std::uint8_t>(value >> 8 * i));
    };
    while (bytes.size() < kSize) {
      if ((setup_.extensions & kC) != 0 && below(2) == 0) {
        put(half(), 2);
      } else {
        put(word(), 4);
      }
    }
    bytes.resize(kSize);
    return bytes;
  }

 private:
  static std::uint32_t scale(std::uint32_t size) { return 1U << (size & 3) % 3; }
  // Mostly.
  std::uint32_t aligned(std::uint32_t size, std::uint32_t value) {
    return below(40) == 0 ? value : value / scale(size) * scale(size);
  }
  std::uint32_t half() {
    for (;;) {
      const auto value = static_cast<std::uint32_t>(random_() & 0xFFFF);
      if ((value & 3) == 3) continue;
      const std::uint32_t written = value >> 7 & 31;
      // Leave the address registers alone, and most of what jumps far.
      if ((value & 3) != 0 && written < 6 && below(50) != 0) continue;
      if ((value & 3) == 1 && (value >> 13 == 1 || value >> 13 == 5) && below(20) != 0) continue;
      return value;
    }
  }

  std::mt19937_64 random_;
  Shape setup_;
};

using Case = std::tuple<int, unsigned>;
constexpr std::array<Shape, 7> kSetups{{
    {},
    {.extensions = kM},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp},
    {.extensions = kM | kA | kC, .harts = 2, .banks = 4},
    {.extensions = kC, .harts = 2},
    {.vendor = true},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp, .vendor = true},
}};

class RiscvDirect : public testing::TestWithParam<Case> {};

TEST_P(RiscvDirect, MatchesTheBus) {
  const Shape& setup = kSetups[static_cast<std::size_t>(std::get<0>(GetParam()))];
  Programs programs(std::get<1>(GetParam()), setup);
  Machine direct(setup, true);
  Machine bus(setup, false);
  const auto ram = programs.code();
  const auto slow = programs.code();
  for (Machine* m : {&direct, &bus}) {
    ASSERT_TRUE(m->ram->debug_write(0, ram));
    ASSERT_TRUE(m->slow->debug_write(0, slow));
  }
  std::vector<std::uint8_t> handler;
  for (const std::uint32_t word : kHandlerCode) {
    for (int i = 0; i < 32; i += 8) handler.push_back(static_cast<std::uint8_t>(word >> i));
  }
  for (Machine* m : {&direct, &bus}) ASSERT_TRUE(m->handler->debug_write(0, handler));
  const auto restart = [&](unsigned i) {
    const Addr pc = (programs.below(3) == 0 ? kSlow : kCode) + programs.below(kSize / 8) * 4;
    std::array<std::uint32_t, 32> values{};
    for (auto& v : values) v = programs.below(4) == 0 ? programs.below(16) : programs.below(~0U);
    values[1] = kCode + programs.below(512) * 4;
    values[2] = kSlow + programs.below(256) * 4;
    values[3] = kDevice - programs.below(512) * 4;
    values[4] = kAlias + programs.below(512) * 4;
    values[5] = pc / 1024 * 1024 + programs.below(256) * 4;
    for (Machine* m : {&direct, &bus}) {
      Hart& hart = *m->harts[i];
      for (unsigned r = 1; r < 32; ++r) hart.set_reg(r, values[r]);
      EXPECT_TRUE(hart.set_csr(0x305, kHandler));
      EXPECT_TRUE(hart.set_csr(0x304, 1U << 11));
      EXPECT_TRUE(hart.set_csr(0x300, 0x1888));
      hart.set_pc(pc);
    }
  };
  for (unsigned i = 0; i < setup.harts; ++i) restart(i);
  std::uint64_t traps = 0;
  for (unsigned slice = 0; slice < 3000; ++slice) {
    const Cycle until = direct.system.now() + 1 + programs.below(slice % 4 == 0 ? 300 : 9);
    const std::uint64_t limit = programs.below(5) == 0 ? 1 + programs.below(20) : 0;
    const bool breakpoint = programs.below(8) == 0;
    const Addr stop = direct.harts[0]->pc() + programs.below(16) * 2;
    std::array<StopReason, 2> reasons{};
    std::size_t n = 0;
    for (Machine* m : {&direct, &bus}) {
      Hart& hart = *m->harts[0];
      if (breakpoint) hart.add_breakpoint(stop);
      for (const auto& h : m->harts) h->resume(true);
      if (limit != 0) hart.set_instruction_limit(hart.instructions() + limit);
      reasons[n++] = m->system.run(until);
      if (breakpoint) hart.remove_breakpoint(stop);
      hart.set_instruction_limit(kNever);
    }
    ASSERT_EQ(reasons[0], reasons[1]) << slice;
    ASSERT_EQ(direct.system.now(), bus.system.now()) << slice;
    for (unsigned i = 0; i < setup.harts; ++i) {
      // When one hart halts, the other may or may not have acted yet in that cycle.
      if (i != 0 && reasons[0] == StopReason::Stopped) continue;
      Hart& a = *direct.harts[i];
      Hart& b = *bus.harts[i];
      ASSERT_EQ(a.pc(), b.pc()) << slice;
      ASSERT_EQ(a.running_or_next(), b.running_or_next()) << slice;
      ASSERT_EQ(a.between_instructions(), b.between_instructions()) << slice;
      ASSERT_EQ(a.instructions(), b.instructions()) << slice;
      ASSERT_EQ(a.halt_reason(), b.halt_reason()) << slice;
      for (unsigned r = 0; r < 32; ++r) ASSERT_EQ(a.reg(r), b.reg(r)) << slice << " x" << r;
      ASSERT_EQ(a.last_trap().has_value(), b.last_trap().has_value());
      if (a.last_trap()) {
        ASSERT_EQ(a.last_trap()->cause, b.last_trap()->cause) << slice;
        ASSERT_EQ(a.last_trap()->pc, b.last_trap()->pc) << slice;
        ASSERT_EQ(a.last_trap()->value, b.last_trap()->value) << slice;
      }
      if ((a.pc() == kStuck || slice % 32 == 0) && a.between_instructions() &&
          reasons[0] != StopReason::Stopped) {
        ++traps;
        restart(i);
      }
    }
    ASSERT_EQ(direct.device->log, bus.device->log) << slice;
    if (slice % 100 == 0) {
      std::vector<std::uint8_t> x(kSize), y(kSize);
      for (const auto part : {&Machine::ram, &Machine::slow}) {
        ASSERT_TRUE((direct.*part)->debug_read(0, x));
        ASSERT_TRUE((bus.*part)->debug_read(0, y));
        ASSERT_EQ(x, y) << slice;
      }
      // New code, as a debugger or DMA would write it.
      if (slice % 500 == 0) {
        const auto fresh = programs.code();
        for (Machine* m : {&direct, &bus}) ASSERT_TRUE(m->ram->debug_write(0, fresh));
      }
    }
  }
  EXPECT_GT(direct.harts[0]->instructions(), 20'000U);
  EXPECT_GT(traps, 50U);
  // Fewer accesses over the bus are the point of it.
  if (setup.harts == 1) {
    EXPECT_LT(direct.system.bus_accesses(), bus.system.bus_accesses() / 2);
  }
}

void write_words(Memory& memory, const std::vector<std::uint32_t>& words) {
  std::vector<std::uint8_t> bytes;
  for (const std::uint32_t word : words) {
    for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
  }
  ASSERT_TRUE(memory.debug_write(0, bytes));
}

// A loop changes the end of an instruction before it, which was decoded with the old bytes.
TEST(RiscvDirectMemory, RunsCodeChangedOnItsOwnPage) {
  struct Store {
    std::uint32_t instruction;
    std::uint32_t value;
  };
  for (const Store store : {Store{0x0070'9123, 0x0053},       // sh x7, 2(x1)
                            Store{0x0070'A023, 0x0053'0313},  // sw x7, 0(x1)
                            Store{0x0070'8123, 0x53}}) {      // sb x7, 2(x1)
    Machine m({}, true);
    write_words(*m.ram, {0x0013'0313,  // addi x6, x6, 1, which becomes addi x6, x6, 5
                         store.instruction, 0xFF9F'F06F});  // j kCode
    Hart& hart = *m.harts[0];
    hart.set_reg(1, kCode);
    hart.set_reg(7, store.value);
    hart.set_instruction_limit(10);
    EXPECT_EQ(m.system.run(10'000), StopReason::Stopped);
    EXPECT_EQ(hart.reg(6), 1U + 5 + 5 + 5) << std::hex << store.instruction;
    EXPECT_LT(m.system.bus_accesses(), 5U);
  }
}

// Another master can hold the memory for longer than the hart's own access would take.
TEST(RiscvDirectMemory, WaitsForBusyMemory) {
  std::array<Cycle, 2> cycles{};
  for (const bool direct : {false, true}) {
    Machine m({}, direct);
    write_words(*m.ram, {0x0013'0313, 0x0000'006F});  // addi x6, x6, 1; j .
    const DirectWindow window = m.system.direct_memory(PortId{0}).window(kCode);
    ASSERT_NE(window.data, nullptr);
    window.arbiter(0).free_at = 20;
    Hart& hart = *m.harts[0];
    hart.set_instruction_limit(1);
    EXPECT_EQ(m.system.run(90), StopReason::Stopped);
    EXPECT_EQ(hart.reg(6), 1U);
    cycles[direct ? 1 : 0] = m.system.now();

    // The same, without a limit, for which the hart would go over the bus.
    Machine free({}, direct);
    write_words(*free.ram, {0x0013'0313, 0xFFDF'F06F});  // addi x6, x6, 1; j kCode
    free.system.direct_memory(PortId{0}).window(kCode).arbiter(0).free_at = 20;
    free.system.run(60);
    EXPECT_EQ(free.harts[0]->reg(6), 10U) << direct;  // Four cycles each, from cycle 20.
  }
  EXPECT_EQ(cycles[0], cycles[1]);
}

// What a callback does can end the run, or bring its next event closer.
TEST(RiscvDirectMemory, ReturnsToTheSystemAfterACallback) {
  Machine m({}, true);
  write_words(*m.ram, {0x0010'0073, 0x0013'0313, 0xFFDF'F06F});  // ebreak; 1: addi x6, x6, 1; j 1b
  m.harts[0]->connect({.wake = [] {},
                       .ebreak =
                           [&m] {
                             m.system.stop();
                             return true;
                           }});
  EXPECT_EQ(m.system.run(90), StopReason::Stopped);
  EXPECT_LE(m.harts[0]->reg(6), 1U);
}

constexpr std::uint32_t atomic(std::uint32_t funct5, unsigned rd, unsigned addr, unsigned src) {
  return funct5 << 27 | src << 20 | addr << 15 | 2 << 12 | rd << 7 | 0x2F;
}

// Two harts add to one word, 500 times each, through different addresses for it.
TEST(RiscvAtomics, HartsShareACounter) {
  constexpr std::uint32_t kMinusOne = 0xFFF2'8293;  // addi x5, x5, -1
  const std::vector<std::uint32_t> amo{
      atomic(0x00, 6, 1, 2),  // amoadd.w x6, x2, (x1)
      kMinusOne,
      0xFE02'9CE3,  // bnez x5, amo
      0x0000'006F,
  };
  const std::vector<std::uint32_t> lr_sc{
      atomic(0x02, 6, 1, 0),  // lr.w x6, (x1)
      0x0023'0333,            // add x6, x6, x2
      atomic(0x03, 7, 1, 6),  // sc.w x7, x6, (x1)
      0xFE03'9AE3,            // bnez x7, lr
      kMinusOne,
      0xFE02'96E3,  // bnez x5, lr
      0x0000'006F,
  };
  for (const auto& code : {amo, lr_sc}) {
    for (const bool direct : {false, true}) {
      Machine m({.extensions = kM | kA | kC, .harts = 2}, direct);
      write_words(*m.ram, code);
      write_words(*m.slow, code);
      for (unsigned i = 0; i < 2; ++i) {
        m.harts[i]->set_reg(1, (i == 0 ? kCode : kAlias) + 0x800);
        m.harts[i]->set_reg(2, 1);
        m.harts[i]->set_reg(5, 500);
      }
      m.system.run(60'000);
      std::array<std::uint8_t, 4> word{};
      ASSERT_TRUE(m.ram->debug_read(0x800, word));
      EXPECT_EQ(word[0] | word[1] << 8, 1000) << code.size() << direct;
      EXPECT_EQ(m.harts[0]->reg(5) + m.harts[1]->reg(5), 0U);
    }
  }
}

// A write by anyone else to the reserved word makes SC.W fail, however it gets there.
TEST(RiscvAtomics, OtherWritesEndAReservation) {
  for (const std::uint32_t offset : {0x800U, 0x803U, 0xC00U}) {
    Machine m({.extensions = kM | kA | kC}, true);
    write_words(*m.ram, {atomic(0x02, 6, 1, 0), 0x0000'0013, atomic(0x03, 7, 1, 2), 0x0000'006F});
    Hart& hart = *m.harts[0];
    hart.set_reg(1, kCode + 0x800);
    hart.set_reg(7, 9);
    hart.set_instruction_limit(2);
    ASSERT_EQ(m.system.run(90), StopReason::Stopped);
    const std::array<std::uint8_t, 1> byte{0x55};
    ASSERT_TRUE(m.system.debug_write(PortId{0}, kAlias + offset, byte));
    hart.resume();
    m.system.run(90);
    EXPECT_EQ(hart.reg(7), offset == 0xC00 ? 0U : 1U);
  }
}

// User mode needs the PMP's leave for every access, however the hart would have made it.
TEST(RiscvDirectMemory, KeepsToThePmp) {
  Machine m({.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp}, true);
  write_words(*m.ram, {0x3020'0073,    // mret, to the next instruction in user mode
                       0x0000'A303,    // lw x6, 0(x1)
                       0x0000'0073});  // ecall
  for (const bool allowed : {false, true}) {
    Hart& hart = *m.harts[0];
    hart.reset(m.system.now());
    hart.set_reg(1, kSlow);
    ASSERT_TRUE(hart.set_csr(0x3B0, kSlow >> 2));             // One word of data.
    ASSERT_TRUE(hart.set_csr(0x3B1, (kCode + 0x1000) >> 2));  // Execute only, below.
    ASSERT_TRUE(hart.set_csr(0x3A0, 0x0C00 | (allowed ? 0x11 : 0)));
    ASSERT_TRUE(hart.set_csr(0x341, kCode + 4));
    ASSERT_TRUE(hart.set_csr(0x305, kHandler));
    ASSERT_TRUE(hart.set_csr(0x300, 0));
    hart.set_instruction_limit(allowed ? 3 : 2);
    write_words(*m.handler, {0x0000'006F});
    m.system.run(m.system.now() + 60);
    ASSERT_TRUE(hart.last_trap().has_value());
    EXPECT_EQ(hart.last_trap()->cause, allowed ? 8U : 5U);
  }
}

// Nothing is read from a word that may not be written.
TEST(RiscvAtomics, FaultWithoutReading) {
  Machine m({.extensions = kM | kA | kC}, true);
  m.system.protect_all(kDevice, 0x100, kPermitRead);
  write_words(*m.ram, {atomic(0x00, 6, 1, 2)});
  write_words(*m.handler, {0x0000'006F});
  Hart& hart = *m.harts[0];
  hart.set_reg(1, kDevice);
  ASSERT_TRUE(hart.set_csr(0x305, kHandler));
  m.system.run(20);
  ASSERT_TRUE(hart.last_trap().has_value());
  EXPECT_EQ(hart.last_trap()->cause, 7U);
  EXPECT_TRUE(m.device->log.empty());
}

INSTANTIATE_TEST_SUITE_P(Seeds, RiscvDirect,
                         testing::Combine(testing::Range(0, 7), testing::Range(1U, 9U)),
                         [](const testing::TestParamInfo<Case>& test) {
                           return "setup" + std::to_string(std::get<0>(test.param)) + "_seed" +
                                  std::to_string(std::get<1>(test.param));
                         });

}  // namespace
}  // namespace fluffy::riscv
