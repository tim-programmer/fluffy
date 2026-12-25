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
  bool locked = false;  // Locked PMP entries bind machine mode.
  bool waits = false;   // Each hart waits for memory in its own way.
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
    slow = &system.add_device<Memory>(kSize, Memory::Options{.wait_states = 2});
    for (int i = 0; i < static_cast<int>(setup.harts); ++i) {
      const PortId port{static_cast<std::size_t>(i)};
      const int more = setup.waits ? 1 : 0;
      system.map(port, kCode, kSize, *ram, 0, kPermitAll, {.read = i * more, .write = i * more});
      system.map(port, kAlias, kSize, *ram, 0, kPermitAll, {.read = 0, .write = more});
      system.map(port, kSlow, kSize, *slow, 0, kPermitAll, {.read = -more, .write = -more});
    }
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
        return below(4) == 0 ? 0x73 : 0x0000'2073 | csr() << 20 | rd() << 7;  // ECALL, a CSR read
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
  // The counters, some with a time of their own, and one that no hart has.
  std::uint32_t csr() {
    if (setup_.profile == Profile::Esp32C6Hp)
      return std::array{0x7E2U, 0x802U, 0x7E2U, 0x802U, 0x300U, 0x341U, 0x3A0U, 0xB00U}[below(8)];
    return std::array{0xB00U, 0xB02U, 0xC00U, 0xB80U, 0x300U, 0x341U, 0x344U, 0x7E2U}[below(8)];
  }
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
constexpr std::array<Shape, 10> kSetups{{
    {},
    {.extensions = kM},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp},
    {.extensions = kM | kA | kC, .harts = 2, .banks = 4},
    {.extensions = kC, .harts = 2},
    {.vendor = true},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp, .vendor = true},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp, .locked = true},
    {.extensions = kM | kA | kC, .harts = 2, .waits = true},
    {.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp, .waits = true},
}};

// Locked entries that share pages with other memory: parts of the slow memory and one word of the
// fast for reading only, a page of its alias without writing, and a device without reading.
void lock_parts(Hart& hart) {
  EXPECT_TRUE(hart.set_csr(0x3B0, (kSlow + 0x400) >> 2));
  EXPECT_TRUE(hart.set_csr(0x3B1, (kSlow + 0x900) >> 2));
  EXPECT_TRUE(hart.set_csr(0x3B2, (kCode + 0x840) >> 2));
  EXPECT_TRUE(hart.set_csr(0x3B3, (kAlias + 0x800) >> 2 | 0x7F));
  EXPECT_TRUE(hart.set_csr(0x3B4, kDevice >> 2 | 1));
  EXPECT_TRUE(hart.set_csr(0x3A0, 0x9D91'8900));
  EXPECT_TRUE(hart.set_csr(0x3A1, 0x9A));
}
// And then the first page of the fast memory without execution.
void lock_code(Hart& hart) {
  EXPECT_TRUE(hart.set_csr(0x3B5, kCode >> 2 | 0x7F));
  EXPECT_TRUE(hart.set_csr(0x3A1, 0x9B9A));
}

// The ESP32-C6's counter counts nothing until told what: 1 for cycles, 2 for instructions.
void count(Hart& hart, const Shape& setup, std::uint32_t events) {
  if (setup.profile == Profile::Esp32C6Hp) {
    EXPECT_TRUE(hart.set_csr(0x7E0, events));
  }
}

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
      count(hart, setup, 1 + std::get<1>(GetParam()) % 3);
      hart.set_pc(pc);
    }
  };
  for (unsigned i = 0; i < setup.harts; ++i) restart(i);
  std::uint64_t traps = 0;
  for (unsigned slice = 0; slice < 3000; ++slice) {
    if (setup.locked && slice == 1000) {
      for (Machine* m : {&direct, &bus}) lock_parts(*m->harts[0]);
    }
    if (setup.locked && slice == 2000) {
      for (Machine* m : {&direct, &bus}) lock_code(*m->harts[0]);
    }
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

// Programs that go round a loop, with calls, branches and loads and stores of every size, some of
// them beside the code. x1 is ra, x2 to x5 hold addresses, and x6 to x15 the rest.
class LoopingProgram {
 public:
  LoopingProgram(unsigned seed, std::uint32_t extensions, bool changes)
      : random_(seed),
        compressed_((extensions & kC) != 0),
        atomics_((extensions & kA) != 0),
        changes_(changes) {
    at_ = kData;
    for (auto& function : functions_) {
      if (at_ % 4 != 0 && pick(2) == 0) half(0x0001);
      function = at_;
      if (!patches_.empty() && pick(3) == 0) {  // Only a jump to another.
        const std::uint32_t other = pick(static_cast<std::uint32_t>(patches_.size()));
        jump(0, functions_[other]);
        patches_.push_back(patches_[other]);
        continue;
      }
      if (changes_ && seed % 2 == 0 && pick(2) == 0) {
        change_next();
      } else {
        if (pick(2) == 0) through();
        for (unsigned i = 0; i < 1 + pick(6); ++i) piece();
      }
      patches_.push_back(align());
      word(pick(256) << 20 | reg() << 15 | reg() << 7 | 0x13);  // ADDI, which the loop changes.
      if (compressed_ && pick(2) == 0) {
        half(0x8082);  // C.JR ra
      } else {
        word(0x0000'8067);
      }
    }
    start = align();
    word(1U << 20 | 26 << 15 | 26 << 7 | 0x13);  // ADDI x26,x26,1
    const std::uint32_t end = changes_ ? 0x500 : 0xB00;
    while (at_ < end) {
      piece();
      if (pick(4) == 0) call(functions_[pick(6)]);
      if (pick(9) == 0) skip();
      if (changes_ && pick(seed % 2 == 0 ? 40 : 20) == 0) change(patches_[pick(6)]);
      if (atomics_ && pick(60) == 0) late();
      if (pick(12) == 0) inner();
      if (pick(5) == 0) pointer();
    }
    jump(0, start);
    EXPECT_LT(at_, kPointer);
    at_ = kPointer;
    word(kCode + 0xC00);
    for (std::uint32_t at = 0xC00; at < kSize; ++at)
      image[at] = static_cast<std::uint8_t>(random_());
  }
  std::vector<std::uint8_t> image = std::vector<std::uint8_t>(kSize);
  std::uint32_t start = 0;

 private:
  std::uint32_t pick(std::uint32_t n) { return static_cast<std::uint32_t>(random_() % n); }
  std::uint32_t reg() { return pick(12) == 0 ? 0 : 6 + pick(10); }
  void half(std::uint32_t value) {
    image[at_++] = static_cast<std::uint8_t>(value);
    image[at_++] = static_cast<std::uint8_t>(value >> 8);
  }
  void word(std::uint32_t value) {
    half(value);
    half(value >> 16);
  }
  std::uint32_t align() {
    if (at_ % 4 != 0) half(0x0001);
    return at_;
  }
  void jump(std::uint32_t rd, std::uint32_t to) {
    const std::uint32_t by = to - at_;
    word((by >> 20 & 1) << 31 | (by >> 1 & 0x3FF) << 21 | (by >> 11 & 1) << 20 |
         (by >> 12 & 0xFF) << 12 | rd << 7 | 0x6F);
  }
  void branch(std::uint32_t f3, std::uint32_t a, std::uint32_t b, std::uint32_t by) {
    word((by >> 12 & 1) << 31 | (by >> 5 & 63) << 25 | b << 20 | a << 15 | f3 << 12 |
         (by >> 1 & 15) << 8 | (by >> 11 & 1) << 7 | 0x63);
  }
  void call(std::uint32_t to) {
    if (pick(3) == 0) address();
    if (pick(3) != 0) {
      jump(1, to);
      return;
    }
    const std::uint32_t by = to - at_;  // AUIPC, then JALR through the same register or another.
    const std::uint32_t through = pick(2) == 0 ? 1 : 6;
    word(((by + 0x800) & 0xFFFF'F000) | through << 7 | 0x17);
    word((by & 0xFFF) << 20 | through << 15 | 1 << 7 | 0x67);
  }
  // Loads or multiplies to make an address in x29, which always has one.
  void address() {
    if (pick(2) == 0) {
      word(((kPointer - 0xC00) & 0xFFF) << 20 | 2 << 15 | 2 << 12 | 29 << 7 |
           0x03);  // LW x29,-n(x2)
    } else {
      word(1U << 25 | 27 << 20 | 2 << 15 | 29 << 7 | 0x33);  // MUL x29,x2,x27, which is 1
    }
  }
  // Uses it soon or at once.
  void pointer() {
    address();
    for (unsigned i = pick(3); i != 0; --i) word(pick(256) << 20 | reg() << 15 | reg() << 7 | 0x13);
    through();
  }
  void through() { word(pick(190) << 22 | 29 << 15 | 2 << 12 | reg() << 7 | 0x03); }
  // A branch over a few instructions, on what they compute.
  void skip() {
    constexpr std::array<std::uint32_t, 6> kConditions{0, 1, 4, 5, 6, 7};
    const std::uint32_t from = at_;
    const std::uint32_t f3 = kConditions[pick(6)], a = reg(), b = reg();
    word(0);
    for (unsigned i = 0; i < 1 + pick(5); ++i) piece();
    const std::uint32_t end = at_;
    at_ = from;
    branch(f3, a, b, end - from);
    at_ = end;
  }
  // A loop of a few turns, on x28: the interrupt handler has x31.
  void inner() {
    word((1 + pick(12)) << 20 | 28 << 7 | 0x13);
    const std::uint32_t from = at_;
    for (unsigned i = 0; i < 1 + pick(5); ++i) piece();
    if (pick(2) == 0) call(functions_[pick(6)]);
    for (unsigned i = pick(4); i != 0; --i) {  // Jumps to jumps, over an instruction or not.
      jump(0, at_ + 4);
      if (pick(2) == 0) continue;
      at_ -= 4;
      jump(0, at_ + 8);
      word(1U << 20 | 6 << 15 | 6 << 7 | 0x13);  // ADDI x6,x6,1
    }
    word(0xFFFU << 20 | 28 << 15 | 28 << 7 | 0x13);
    branch(1, 28, 0, from - at_);
  }
  // Another ADDI rd,x0,n in place of a function's, with an n that changes every
  // few turns of the loop, so that the code before was translated.
  void change(std::uint32_t patch) {
    word(4 << 20 | 26 << 15 | 5 << 12 | 30 << 7 | 0x13);          // SRLI x30,x26,4
    word(15 << 20 | 30 << 15 | 7 << 12 | 30 << 7 | 0x13);         // ANDI x30,x30,15
    word(20 << 20 | 30 << 15 | 1 << 12 | 30 << 7 | 0x13);         // SLLI x30,x30,20
    word((reg() << 7 | 0x13) << 20 | 30 << 15 | 30 << 7 | 0x13);  // ADDI x30,x30,rest
    word((patch >> 5) << 25 | 30 << 20 | 5 << 15 | 2 << 12 | (patch & 31) << 7 | 0x23);
  }
  // The same to the very next instruction, but for 16 turns in 32 to data instead, so that a block
  // which holds both is made. The address is from that block or from the one before.
  void change_next() {
    const bool before = pick(2) == 0;
    const std::uint32_t patch = align() + (before ? 40 : 36);
    word(4 << 20 | 26 << 15 | 5 << 12 | 25 << 7 | 0x13);    // SRLI x25,x26,4
    word(1 << 20 | 25 << 15 | 7 << 12 | 25 << 7 | 0x13);    // ANDI x25,x25,1
    word(patch << 20 | 24 << 7 | 0x13);                     // ADDI x24,x0,patch
    word(1U << 25 | 24 << 20 | 25 << 15 | 25 << 7 | 0x33);  // MUL x25,x25,x24
    word(5 << 20 | 25 << 15 | 25 << 7 | 0x33);              // ADD x25,x25,x5
    if (before) jump(0, at_ + 4);
    word(15 << 20 | 26 << 15 | 7 << 12 | 30 << 7 | 0x13);  // ANDI x30,x26,15
    word(20 << 20 | 30 << 15 | 1 << 12 | 30 << 7 | 0x13);  // SLLI x30,x30,20
    word((reg() << 7 | 0x13) << 20 | 30 << 15 | 30 << 7 | 0x13);
    word(30 << 20 | 25 << 15 | 2 << 12 | 0x23);  // SW x30,0(x25)
    EXPECT_EQ(at_, patch);
  }
  // A block of 16 that ends in a load, one of two that waits for it after a load of its own, and
  // an atomic that uses that.
  void late() {
    word(30 << 20 | 28 << 7 | 0x13);
    const std::uint32_t from = at_;
    for (unsigned i = 0; i < 15; ++i) word(1U << 20 | 6 << 15 | 6 << 7 | 0x13);
    const std::uint32_t load = ((kPointer - 0xC00) & 0xFFF) << 20 | 2 << 15 | 2 << 12 | 0x03;
    word(load | 29 << 7);
    word(load | 24 << 7);
    word(29 << 15 | 2 << 12 | reg() << 7 | 0x03);
    word(reg() << 20 | 24 << 15 | 2 << 12 | reg() << 7 | 0x2F);  // AMOADD.W
    word(0xFFFU << 20 | 28 << 15 | 28 << 7 | 0x13);
    branch(1, 28, 0, from - at_);
  }
  void piece() {
    if (compressed_ && pick(2) == 0) {
      const std::uint32_t rd = 6 + pick(10), rs = 6 + pick(10), low = pick(6) + 2,
                          low2 = pick(6) + 2;
      switch (pick(7)) {
        case 0:
          return half(0x0001 | rd << 7 | pick(32) << 2);  // C.ADDI or a hint
        case 1:
          return half(0x4001 | rd << 7 | pick(32) << 2);  // C.LI
        case 2:
          return half(0x8002 | rd << 7 | rs << 2);  // C.MV
        case 3:
          return half(0x9002 | rd << 7 | rs << 2);  // C.ADD
        case 4:
          return half(0x8C01 | low << 7 | pick(4) << 5 | low2 << 2);  // C.SUB to C.AND
        case 5:
          return half(0x0002 | rd << 7 | (1 + pick(31)) << 2);  // C.SLLI
        default:
          return half(0x4002 | rd << 7 | pick(7) << 4);  // C.LWSP
      }
    }
    const std::uint32_t rd = reg(), a = reg(), b = reg(), f3 = pick(8);
    switch (pick(14)) {
      case 11: {  // Data on the functions' page.
        const std::uint32_t imm = pick(kData / 4) * 4;
        return pick(2) == 0
                   ? word(imm << 20 | 5 << 15 | 2 << 12 | rd << 7 | 0x03)
                   : word((imm >> 5) << 25 | b << 20 | 5 << 15 | 2 << 12 | (imm & 31) << 7 | 0x23);
      }
      case 0:
        return word(pick(1 << 20) << 12 | rd << 7 | (pick(2) == 0 ? 0x37 : 0x17));
      case 1:
      case 2:
      case 3: {
        constexpr std::array<std::uint32_t, 5> kLoads{0, 1, 2, 4, 5};
        const std::uint32_t size = kLoads[pick(5)];
        return word(offset(size & 3) << 20 | (2 + pick(3)) << 15 | size << 12 | rd << 7 | 0x03);
      }
      case 4:
      case 5: {
        const std::uint32_t size = pick(3), imm = offset(size);
        return word((imm >> 5) << 25 | b << 20 | (2 + pick(3)) << 15 | size << 12 |
                    (imm & 31) << 7 | 0x23);
      }
      case 6: {  // An address made here, from a register's low bits: x29 = x2 + (a & 0xFC).
        word(0xFCU << 20 | a << 15 | 7 << 12 | 25 << 7 | 0x13);
        word(25 << 20 | 2 << 15 | 29 << 7 | 0x33);
        return pick(2) == 0 ? word(29 << 15 | 2 << 12 | rd << 7 | 0x03)
                            : word(b << 20 | 29 << 15 | 2 << 12 | 0x23);
      }
      case 7:
      case 8:
        return word(1U << 25 | b << 20 | a << 15 | f3 << 12 | rd << 7 | 0x33);  // M
      case 9:
      case 10: {
        const std::uint32_t alternate = (f3 == 0 || f3 == 5) && pick(2) == 0 ? 0x20U << 25 : 0;
        return word(alternate | b << 20 | a << 15 | f3 << 12 | rd << 7 | 0x33);
      }
      case 12:
        if (pick(3) == 0)
          return word((atomics_ ? 0x7E2U : 0xB00U) << 20 | 2 << 12 | rd << 7 | 0x73);
        [[fallthrough]];
      default:
        if (f3 % 4 == 1) {
          return word((f3 == 5 && pick(2) == 0 ? 0x400U : 0U) << 20 | pick(32) << 20 | a << 15 |
                      f3 << 12 | rd << 7 | 0x13);
        }
        return word(pick(4096) << 20 | a << 15 | f3 << 12 | rd << 7 | 0x13);
    }
  }
  std::uint32_t offset(std::uint32_t size) { return pick(1024 >> size) << size; }

  std::mt19937_64 random_;
  bool compressed_;
  bool atomics_;
  bool changes_;
  std::array<std::uint32_t, 6> functions_{};
  static constexpr std::uint32_t kPointer = 0xBF8;  // Where the address of the data is.
  static constexpr std::uint32_t kData = 64;        // Before the functions, bytes of data.
  std::vector<std::uint32_t> patches_;
  std::uint32_t at_ = 0;
};

// A locked entry leaves the code as fast as it was where it allows everything.
void lock_unused(Hart& hart) {
  EXPECT_TRUE(hart.set_csr(0x3B0, kHandler >> 2 | 0x7F));
  EXPECT_TRUE(hart.set_csr(0x3B1, 0x7FFF'FFFF));
  EXPECT_TRUE(hart.set_csr(0x3A0, 0x9F9D));
}

TEST(RiscvLoops, MatchTheBusAtRandomStops) {
  std::uint64_t instructions = 0;
  [[maybe_unused]] std::uint64_t translated = 0;
  for (unsigned seed = 0; seed < 40; ++seed) {
    const Shape setup = seed % 2 == 0
                            ? Shape{.extensions = kM | (seed % 4 == 0 ? kC : 0U)}
                            : Shape{.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp};
    const LoopingProgram program(seed, setup.extensions, seed % 5 == 0 || seed % 7 == 0);
    Machine direct(setup, true);
    Machine bus(setup, false);
    std::mt19937_64 random(seed);
    const auto below = [&](std::uint64_t n) { return random() % n; };
    for (Machine* m : {&direct, &bus}) {
      ASSERT_TRUE(m->ram->debug_write(0, program.image));
      std::vector<std::uint8_t> handler;
      for (const std::uint32_t word : kHandlerCode) {
        for (int i = 0; i < 32; i += 8) handler.push_back(static_cast<std::uint8_t>(word >> i));
      }
      // The ESP32-C6 enters at line 11's own vector: j kHandler.
      handler.resize(44);
      for (int i = 0; i < 32; i += 8)
        handler.push_back(static_cast<std::uint8_t>(0xFD5F'F06FU >> i));
      ASSERT_TRUE(m->handler->debug_write(0, handler));
      Hart& hart = *m->harts[0];
      hart.set_reg(2, kCode + 0xC00);
      hart.set_reg(3, seed % 4 < 2 ? kCode + 0xC00 : kAlias + 0xC00);
      hart.set_reg(4, seed % 3 == 0 ? kSlow : kCode + 0xC00);
      hart.set_reg(5, kCode);
      hart.set_reg(27, 1);
      hart.set_reg(29, kCode + 0xC00);
      for (unsigned r = 6; r < 16; ++r) hart.set_reg(r, r * 0x1234'5677U);
      ASSERT_TRUE(hart.set_csr(0x305, kHandler));
      ASSERT_TRUE(hart.set_csr(0x304, 1U << 11));
      ASSERT_TRUE(hart.set_csr(0x300, 0x1888));
      count(hart, setup, 1 + seed % 3);
      hart.set_pc(kCode + program.start);
      if (seed % 4 == 3) lock_unused(hart);
    }
    for (unsigned stop = 0; stop < 300; ++stop) {
      const Cycle until = direct.system.now() + 1 + below(stop % 3 == 0 ? 40 : 2500);
      ASSERT_EQ(direct.system.run(until), bus.system.run(until));
      Hart& a = *direct.harts[0];
      Hart& b = *bus.harts[0];
      ASSERT_EQ(a.pc(), b.pc()) << "seed " << seed << " stop " << stop;
      ASSERT_EQ(a.instructions(), b.instructions()) << "seed " << seed << " stop " << stop;
      ASSERT_EQ(a.between_instructions(), b.between_instructions()) << seed;
      for (unsigned r = 0; r < 32; ++r) {
        ASSERT_EQ(a.reg(r), b.reg(r)) << "seed " << seed << " stop " << stop << " x" << r;
      }
      if (a.last_trap()) {
        ASSERT_NE(a.last_trap()->cause >> 31, 0U)
            << "seed " << seed << " cause " << a.last_trap()->cause << std::hex << " pc "
            << a.last_trap()->pc << " value " << a.last_trap()->value;
      }
    }
    std::vector<std::uint8_t> x(kSize), y(kSize);
    ASSERT_TRUE(direct.ram->debug_read(0, x));
    ASSERT_TRUE(bus.ram->debug_read(0, y));
    ASSERT_EQ(x, y) << seed;
    instructions += direct.harts[0]->instructions();
#ifdef FLUFFY_DBT
    translated += direct.harts[0]->translated_instructions();
    if (seed % 4 == 3) {
      EXPECT_GT(direct.harts[0]->translated_instructions() * 8, direct.harts[0]->instructions());
    }
#endif
  }
  EXPECT_GT(instructions, 40U * 50'000);
#ifdef FLUFFY_DBT
  RecordProperty("translated_percent", static_cast<int>(100 * translated / instructions));
  EXPECT_GT(translated * 100, instructions * 60);
#endif
}

// The wait that firmware makes for a time to pass.
// Functions with frames of all sizes that call the next one, and a loop that calls the first. The
// bounds change at each time that sp leaves them.
class StackProgram {
 public:
  explicit StackProgram(unsigned seed) : random_(seed) {
    std::vector<Addr> functions;
    for (unsigned depth = 0; depth < 6; ++depth) {
      const std::uint32_t frame = 16 * (1 + pick(6));
      functions.push_back(at_);
      const bool halves = pick(2) == 0;
      if (halves) {  // C.ADDI16SP, which has its immediate in pieces.
        half(static_cast<std::uint16_t>(0x6101 | 1U << 12 | (-frame >> 7 & 3) << 3 |
                                        (-frame >> 6 & 1) << 5 | (-frame >> 5 & 1) << 2 |
                                        (-frame >> 4 & 1) << 6));
      } else {
        addi(2, 2, -frame);
      }
      if (pick(3) == 0) {  // Down further, by a sum with a constant, and back.
        addi(7, 0, -32U);
        word(7U << 20 | 2U << 15 | 2U << 7 | 0x33);
        addi(2, 2, 32);
      }
      store(1, 2, 12);
      if (depth != 0 && pick(5) != 0) call(functions[pick(depth)]);
      if (pick(4) == 0) {  // By what a block cannot know.
        addi(8, 2, 0);
        addi(2, 8, 0);
      }
      load(1, 2, 12);
      addi(2, 2, frame);
      word(0x0000'8067);  // RET
    }
    start = at_;
    addi(9, 9, 1);
    for (unsigned i = 0; i < 4; ++i) call(functions[2 + pick(4)]);
    jump(0, start);
  }
  std::vector<std::uint8_t> image;
  Addr start = 0;

 private:
  std::uint32_t pick(std::uint32_t n) { return static_cast<std::uint32_t>(random_() % n); }
  void half(std::uint32_t value) {
    image.push_back(static_cast<std::uint8_t>(value));
    image.push_back(static_cast<std::uint8_t>(value >> 8));
    at_ += 2;
  }
  void word(std::uint32_t value) {
    half(value & 0xFFFF);
    half(value >> 16);
  }
  void addi(std::uint32_t rd, std::uint32_t from, std::uint32_t by) {
    word((by & 0xFFF) << 20 | from << 15 | rd << 7 | 0x13);
  }
  void store(std::uint32_t what, std::uint32_t base, std::uint32_t at) {
    word(what << 20 | base << 15 | 2U << 12 | (at & 31) << 7 | 0x23);
  }
  void load(std::uint32_t rd, std::uint32_t base, std::uint32_t at) {
    word(at << 20 | base << 15 | 2U << 12 | rd << 7 | 0x03);
  }
  void jump(std::uint32_t rd, Addr to) {
    const std::uint32_t by = to - at_;
    word((by >> 20 & 1) << 31 | (by >> 1 & 0x3FF) << 21 | (by >> 11 & 1) << 20 |
         (by >> 12 & 0xFF) << 12 | rd << 7 | 0x6F);
  }
  void call(Addr to) { jump(1, to); }

  std::mt19937_64 random_;
  Addr at_ = 0;
};

TEST(RiscvStack, LeavesItsBoundsWhereTheBusDoes) {
  constexpr std::uint32_t kTop = kAlias + 0xF00;
  std::size_t left = 0;
  for (unsigned seed = 0; seed < 12; ++seed) {
    const Shape setup{.extensions = kM | kA | kC,
                      .profile = seed % 2 == 0 ? Profile::Generic : Profile::Esp32C6Hp};
    const StackProgram program(seed);
    Machine direct(setup, true);
    Machine bus(setup, false);
    struct Exit {
      Cycle at;
      Addr pc;
      std::uint32_t sp;
      bool operator==(const Exit&) const = default;
    };
    std::array<std::vector<Exit>, 2> exits;
    std::array<std::mt19937_64, 2> randoms{std::mt19937_64{seed}, std::mt19937_64{seed}};
    std::size_t n = 0;
    for (Machine* m : {&direct, &bus}) {
      ASSERT_TRUE(m->ram->debug_write(0, program.image));
      Hart& hart = *m->harts[0];
      hart.set_reg(2, kTop);
      hart.set_pc(kCode + program.start);
      auto& random = randoms[n];
      auto& log = exits[n++];
      const auto choose = [&hart, &random] {
        const auto lowest = static_cast<std::uint32_t>(kTop - 8 * (random() % 60));
        // Now and then sp is outside already, above or below.
        const auto highest = static_cast<std::uint32_t>(lowest + 16 * (random() % 40));
        hart.set_stack_bounds(lowest, highest);
      };
      hart.on_stack_left([&log, &hart, m, choose](Addr pc) {
        log.push_back({m->system.now(), pc, hart.reg(2)});
        // Leaves it be for a while at times, so that blocks are made and linked.
        if (log.size() % 4 != 0) choose();
      });
      hart.set_stack_bounds(kTop - 64, kTop);
    }
    for (unsigned stop = 0; stop < 100; ++stop) {
      const Cycle until = direct.system.now() + 1 + randoms[0]() % 900;
      randoms[1]();
      ASSERT_EQ(direct.system.run(until), bus.system.run(until));
      ASSERT_EQ(exits[0], exits[1]) << "seed " << seed << " stop " << stop;
      const Hart& a = *direct.harts[0];
      const Hart& b = *bus.harts[0];
      ASSERT_EQ(a.pc(), b.pc()) << "seed " << seed << " stop " << stop;
      ASSERT_EQ(a.instructions(), b.instructions()) << "seed " << seed << " stop " << stop;
      ASSERT_EQ(a.reg(2), b.reg(2)) << "seed " << seed << " stop " << stop;
      ASSERT_FALSE(a.last_trap()) << seed << " pc " << std::hex << a.last_trap()->pc;
      // Bounds that hold the whole stack for a while, or a frame too few.
      if (stop % 8 == 0) {
        const auto lowest = static_cast<std::uint32_t>(
            stop % 16 == 0 ? kTop - 0x400 : kTop - 16 * (stop % 20));
        direct.harts[0]->set_stack_bounds(lowest, kTop);
        bus.harts[0]->set_stack_bounds(lowest, kTop);
      }
    }
    left += exits[0].size();
#ifdef FLUFFY_DBT
    EXPECT_GT(direct.harts[0]->translated_instructions() * 4, direct.harts[0]->instructions())
        << seed;
#endif
  }
  EXPECT_GT(left, 100U);
}

TEST(RiscvLoops, WaitForTheCycleCounterWithoutTheBus) {
  for (const auto& [setup, counter] :
       {std::pair{Shape{}, 0xB00U}, std::pair{Shape{}, 0xC00U},
        std::pair{Shape{.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp}, 0x7E2U},
        std::pair{Shape{.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp}, 0x802U}}) {
    Machine direct(setup, true);
    Machine bus(setup, false);
    for (Machine* m : {&direct, &bus}) {
      write_words(*m->ram, {
                               counter << 20 | 0x2373,  // CSRR x6,counter
                               counter << 20 | 0x23F3,  // CSRR x7,counter
                               0x4063'83B3,             // SUB x7,x7,x6
                               0xFE83'ECE3,             // BLTU x7,x8,-8
                               0x0000'006F,             // J .
                           });
      count(*m->harts[0], setup, 1);
      m->harts[0]->set_reg(8, 20'000);
      m->harts[0]->set_pc(kCode);
    }
    for (Cycle until = 997; until < 25'000; until += 997) {
      ASSERT_EQ(direct.system.run(until), bus.system.run(until));
      for (unsigned r = 6; r < 8; ++r) ASSERT_EQ(direct.harts[0]->reg(r), bus.harts[0]->reg(r));
      ASSERT_EQ(direct.harts[0]->instructions(), bus.harts[0]->instructions());
    }
    EXPECT_EQ(direct.harts[0]->pc(), kCode + 16);
    EXPECT_GE(direct.harts[0]->reg(7), 20'000U);
    EXPECT_LT(direct.system.bus_accesses() * 20, bus.system.bus_accesses());
  }
}

// A loop that stores an instruction of a function on another page, a new one every 64 turns, and
// calls it. No FENCE.I: every path fetches what memory holds.
TEST(RiscvLoops, CallWhatTheyHaveJustChanged) {
  constexpr std::array<std::uint32_t, 2> kFunction{0x0013'0313, 0x0000'8067};  // ADDI x6,x6,1; RET
  constexpr std::array<std::uint32_t, 8> kLoop{
      0x0013'8393,  // ADDI x7,x7,1
      0x0063'D413,  // SRLI x8,x7,6
      0x0144'1413,  // SLLI x8,x8,20
      0x0094'0433,  // ADD x8,x8,x9
      0x0082'A023,  // SW x8,0(x5)
      0x0000'0013,  // NOP
      0xBE9F'F0EF,  // JAL ra,kCode
      0xFE5F'F06F,  // J to the start
  };
  for (const Shape setup : {Shape{.extensions = kM | kC},
                            Shape{.extensions = kM | kA | kC, .profile = Profile::Esp32C6Hp}}) {
    Machine direct(setup, true);
    Machine bus(setup, false);
    for (Machine* m : {&direct, &bus}) {
      const auto write = [&](std::uint32_t at, std::span<const std::uint32_t> words) {
        std::vector<std::uint8_t> bytes;
        for (const std::uint32_t word : words) {
          for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
        }
        ASSERT_TRUE(m->ram->debug_write(at, bytes));
      };
      write(0, kFunction);
      write(0x400, kLoop);
      m->harts[0]->set_reg(5, kCode);
      m->harts[0]->set_reg(9, kFunction[0] - (1U << 20));
      m->harts[0]->set_pc(kCode + 0x400);
    }
    for (unsigned stop = 1; stop <= 40; ++stop) {
      const Cycle until = stop * 997;
      ASSERT_EQ(direct.system.run(until), bus.system.run(until));
      const Hart& a = *direct.harts[0];
      const Hart& b = *bus.harts[0];
      ASSERT_EQ(a.pc(), b.pc()) << stop;
      ASSERT_EQ(a.instructions(), b.instructions()) << stop;
      ASSERT_EQ(a.reg(6), b.reg(6)) << stop;
    }
    EXPECT_GT(direct.harts[0]->reg(7), 64U * 16);
    EXPECT_GT(direct.harts[0]->reg(6), direct.harts[0]->reg(7) * 2);
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, RiscvDirect,
                         testing::Combine(testing::Range(0, 10), testing::Range(1U, 9U)),
                         [](const testing::TestParamInfo<Case>& test) {
                           return "setup" + std::to_string(std::get<0>(test.param)) + "_seed" +
                                  std::to_string(std::get<1>(test.param));
                         });

}  // namespace
}  // namespace fluffy::riscv
