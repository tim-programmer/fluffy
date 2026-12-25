// SPDX-License-Identifier: Apache-2.0
// Masters whose clock is not the system's, against the same ones on the system's clock.
#include "system/clocked_master.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <tuple>
#include <vector>

#include "core/riscv/hart.hpp"
#include "scripted_master.hpp"
#include "system/peripheral.hpp"
#include "system/system.hpp"

namespace fluffy {
namespace {

using riscv::Hart;
using test::Delay;
using test::ScriptedMaster;
using test::Sleep;

TEST(ClockedMaster, GivesTheMasterCyclesOfItsOwn) {
  // Four of the system's cycles to one of the master's.
  ScriptedMaster master({test::read(0), Delay{3}, test::write(4, 7), test::read(0x100), Sleep{}});
  System system;
  ClockedMaster clocked(master, 1, 4);
  const PortId port = system.add_master(clocked);
  clocked.attach(system, port);
  auto& memory = system.add_device<Memory>(0x100, Memory::Options{.wait_states = 2});
  system.map_all(0, 0x100, memory);
  std::vector<Cycle> at;
  system.add_access_hook(0, 0x100, kPermitAll, [&](const HookedAccess& a) { at.push_back(a.at); });
  EXPECT_EQ(system.run(), StopReason::Asleep);
  ASSERT_EQ(master.results.size(), 3U);
  EXPECT_EQ(master.results[0].granted, 0U);
  EXPECT_EQ(master.results[0].done, 3U);  // One cycle and two wait states.
  EXPECT_EQ(master.results[1].granted, 6U);
  EXPECT_EQ(master.results[1].done, 9U);
  EXPECT_EQ(master.results[2].granted, 9U);  // Unmapped, which takes two.
  EXPECT_EQ(master.results[2].done, 11U);
  EXPECT_EQ(at, (std::vector<Cycle>{0, 24}));
  EXPECT_EQ(system.now(), 44U);
}

TEST(ClockedMaster, ConvertsBetweenTheClocks) {
  ScriptedMaster master({});
  ClockedMaster clocked(master, 3, 7);  // The master's cycles begin at 0, 7, 14, 21, 28...
  const std::array<Cycle, 7> begins{0, 3, 5, 7, 10, 12, 14};
  for (Cycle own = 0; own < begins.size(); ++own) {
    EXPECT_EQ(clocked.system_cycle(own), begins[own]) << own;
    EXPECT_EQ(clocked.own_cycle(begins[own]), own) << own;
  }
  EXPECT_EQ(clocked.own_cycle(2), 0U);  // At 6.
  EXPECT_EQ(clocked.own_cycle(9), 3U);  // At 27.
  EXPECT_EQ(clocked.system_cycle(kNever), kNever);
  EXPECT_THROW(ClockedMaster(master, 0, 1), std::invalid_argument);
  EXPECT_THROW(clocked.set_periods(1, 0), std::invalid_argument);
}

TEST(ClockedMaster, FollowsAChangeOfEitherClock) {
  // It starts a cycle at 0, 4, 8... The change comes at 10, two cycles into its third.
  struct Case {
    std::uint64_t system, own;
    Cycle fifth;  // When its cycle 5 begins.
  };
  // Its third cycle ends at 12, or if the system has slowed down, at 11.
  for (const Case c : {Case{1, 8, 28}, Case{1, 2, 16}, Case{2, 4, 15}, Case{1, 4, 20}}) {
    ScriptedMaster master({Delay{5}, test::read(0), Sleep{}});
    System system;
    ClockedMaster clocked(master, 1, 4);
    clocked.attach(system, system.add_master(clocked));
    auto& memory = system.add_device<Memory>(0x100);
    system.map_all(0, 0x100, memory);
    Cycle at = 0;
    system.add_access_hook(0, 4, kPermitRead, [&](const HookedAccess& a) { at = a.at; });
    Event change([&] { clocked.set_periods(c.system, c.own); });
    system.schedule(change, 10);
    EXPECT_EQ(system.run(), StopReason::Asleep);
    EXPECT_EQ(master.results.at(0).granted, 5U);
    EXPECT_EQ(at, c.fifth) << c.system << "/" << c.own;
  }
}

TEST(ClockedMaster, GoesOnWhereItsClockStopped) {
  // Its cycles begin at 0, 4, 8... The clock stops at 10 and goes on at 1000, with cycle 3.
  for (const bool waiting : {false, true}) {
    // Either it is busy with itself, or it waits for the bus.
    ScriptedMaster master(waiting ? std::vector<test::Step>{test::read(0), test::read(4), Sleep{}}
                                  : std::vector<test::Step>{Delay{5}, test::read(4), Sleep{}});
    System system;
    ClockedMaster clocked(master, 1, 4);
    clocked.attach(system, system.add_master(clocked));
    auto& memory = system.add_device<Memory>(0x100, Memory::Options{.wait_states = 4});
    system.map_all(0, 0x100, memory);
    Cycle at = 0;
    system.add_access_hook(4, 8, kPermitRead, [&](const HookedAccess& a) { at = a.at; });
    Event stop([&] { clocked.pause(); });
    Event go([&] { clocked.resume(); });
    system.schedule(stop, 10);
    system.schedule(go, 1000);
    EXPECT_EQ(system.run(900), StopReason::Limit);
    EXPECT_EQ(clocked.own_cycle(system.now()), 3U);
    EXPECT_EQ(at, 0U);
    EXPECT_EQ(system.run(), StopReason::Asleep);
    EXPECT_EQ(at, 1008U);  // Two cycles later, as cycle 5.
    EXPECT_EQ(master.results.back().granted, 5U);
  }
}

// --- Random programs ---

constexpr Addr kCode = 0x8000'0000;
constexpr Addr kSlow = 0x2000'0000;
constexpr Addr kDevice = 0x4000'0000;
constexpr Addr kHandler = 0x7000'0000;
constexpr std::uint32_t kSize = 0x1000;

class Counter final : public Peripheral {
 public:
  Counter() : Peripheral(3) {
    add_register({.name = "COUNT", .offset = 0})
        .on_read([this](std::uint32_t) {
          at.push_back(system().now());
          return static_cast<std::uint32_t>(at.size());
        })
        .on_write([this](std::uint32_t, std::uint32_t) { at.push_back(system().now()); });
  }
  std::vector<Cycle> at;
};

std::vector<std::uint8_t> bytes_of(const std::vector<std::uint32_t>& words) {
  std::vector<std::uint8_t> bytes;
  for (const std::uint32_t word : words) {
    for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
  }
  return bytes;
}

class Random {
 public:
  explicit Random(unsigned seed) : random_(seed) {}
  std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>(random_() % n); }

  // Registers 1 to 4 hold addresses, which nothing else writes.
  std::uint32_t instruction() {
    const std::uint32_t rd = 5 + below(11);
    const std::uint32_t rs = 5 + below(11);
    const std::uint32_t base = 1 + below(4);
    switch (below(12)) {
      case 0:
      case 1:
        return below(64) * 4 << 20 | base << 15 | 2 << 12 | rd << 7 | 0x03;  // LW
      case 2:
      case 3: {
        const std::uint32_t imm = below(64) * 4;
        return (imm >> 5) << 25 | rs << 20 | base << 15 | 2 << 12 | (imm & 31) << 7 | 0x23;  // SW
      }
      case 4:
        return rs << 20 | base << 15 | 2 << 12 | rd << 7 | 0x2F;  // AMOADD.W
      case 5:
        return 2 << 27 | base << 15 | 2 << 12 | rd << 7 | 0x2F;  // LR.W
      case 6:
        return 3 << 27 | rs << 20 | base << 15 | 2 << 12 | rd << 7 | 0x2F;  // SC.W
      case 7:  // A branch, near, forwards or back
        return (below(3) == 0 ? 0xFE00'0080U : 0U) | rs << 20 | rd << 15 | below(2) << 12 |
               (below(8) << 2) << 7 | 0x63;
      case 8:
        return below(3) == 0 ? 0x1050'0073 : 0xB000'2073 | rd << 7;  // WFI, or mcycle
      case 9:
        return 1U << 25 | rs << 20 | rd << 15 | below(8) << 12 | rd << 7 | 0x33;  // M
      default:
        return below(4096) << 20 | rs << 15 | rd << 7 | 0x13;  // ADDI
    }
  }
  std::vector<std::uint8_t> code() {
    std::vector<std::uint32_t> words(kSize / 4);
    for (std::uint32_t& word : words) word = instruction();
    words.back() = 0x8010'006F;  // j kCode + 0x7FC, about
    return bytes_of(words);
  }

 private:
  std::mt19937_64 random_;
};

struct Machine {
  // A hart for each pair of periods. {0, 0} puts it straight on the system.
  using Periods = std::pair<std::uint64_t, std::uint64_t>;
  explicit Machine(const std::vector<Periods>& clocks) {
    for (const auto& [system_period, period] : clocks) {
      const auto id = static_cast<std::uint32_t>(harts.size());
      harts.push_back(std::make_unique<Hart>(
          riscv::Config{.extensions = riscv::kM | riscv::kA, .reset_pc = kCode, .hart_id = id}));
      Master* master = harts.back().get();
      clocked.push_back(
          period == 0 ? nullptr : std::make_unique<ClockedMaster>(*master, system_period, period));
      if (clocked.back()) master = clocked.back().get();
      const PortId port = system.add_master(*master);
      if (clocked.back()) clocked.back()->attach(system, port);
      harts.back()->connect({.wake = [this, port] { system.wake(port); }});
    }
    ram = &system.add_device<Memory>(kSize);
    system.map_all(kCode, kSize, *ram);
    slow = &system.add_device<Memory>(kSize, Memory::Options{.wait_states = 2});
    system.map_all(kSlow, kSize, *slow);
    auto& handler = system.add_device<Memory>(kSize);
    system.map_all(kHandler, kSize, handler);
    // csrw mie, x0; addi x16, x16, 1; mret. Without interrupts until the test allows them again.
    EXPECT_TRUE(handler.debug_write(0, bytes_of({0x3040'1073, 0x0018'0813, 0x3020'0073})));
    device = &system.add_device<Counter>();
    system.map_all(kDevice, 0x100, *device);
  }
  // Also when all harts are asleep, at which System::run() would end early.
  void run_to(Cycle until) {
    Event end([] {});
    system.schedule(end, until);
    EXPECT_EQ(system.run(until), StopReason::Limit);
  }
  void start(unsigned i, const std::array<std::uint32_t, 32>& values) {
    Hart& hart = *harts[i];
    for (unsigned r = 1; r < 32; ++r) hart.set_reg(r, values[r]);
    EXPECT_TRUE(hart.set_csr(0x305, kHandler));
    EXPECT_TRUE(hart.set_csr(0x300, 0x1888));
  }

  System system;
  std::vector<std::unique_ptr<Hart>> harts;
  std::vector<std::unique_ptr<ClockedMaster>> clocked;
  Memory* ram = nullptr;
  Memory* slow = nullptr;
  Counter* device = nullptr;
};

std::array<std::uint32_t, 32> registers(Random& random) {
  std::array<std::uint32_t, 32> values{};
  for (auto& v : values) v = random.below(~0U);
  values[1] = kCode + 0x400 + random.below(64) * 4;
  values[2] = kSlow + random.below(256) * 4;
  values[3] = kDevice;
  values[4] = kCode + random.below(64) * 4;
  values[16] = 0;
  return values;
}

void expect_same(const Hart& a, const Hart& b, int step) {
  ASSERT_EQ(a.pc(), b.pc()) << step;
  ASSERT_EQ(a.instructions(), b.instructions()) << step;
  ASSERT_EQ(a.between_instructions(), b.between_instructions()) << step;
  for (unsigned r = 0; r < 32; ++r) ASSERT_EQ(a.reg(r), b.reg(r)) << step << " x" << r;
}

class ClockedHart : public testing::TestWithParam<unsigned> {};

// A hart alone does the same in each of its cycles whatever its clock, also with interrupts, and
// when the clocks change on the way.
TEST_P(ClockedHart, DoesTheSameInEachOfItsCycles) {
  constexpr std::array<Machine::Periods, 8> kPeriods{
      {{1, 1}, {1, 4}, {6, 24}, {3, 24}, {3, 7}, {5, 6}, {12, 24}, {1, 1000}}};
  Random random(GetParam());
  const auto pick = [&] { return kPeriods[random.below(kPeriods.size())]; };
  const bool changes = GetParam() % 2 != 0;
  Machine plain({{0, 0}});
  Machine own({changes ? pick() : kPeriods[GetParam() / 2 % kPeriods.size()]});
  const ClockedMaster& clock = *own.clocked[0];
  const auto code = random.code();
  const auto values = registers(random);
  for (Machine* m : {&plain, &own}) {
    ASSERT_TRUE(m->ram->debug_write(0, code));
    ASSERT_TRUE(m->slow->debug_write(0, code));
    m->start(0, values);
  }
  std::vector<Cycle> expected;
  std::size_t seen = 0;
  Cycle cycle = 0;
  bool level = false;
  for (int step = 0; step < 4000; ++step) {
    cycle += 1 + random.below(step % 4 == 0 ? 200 : 9);
    plain.run_to(cycle);
    own.run_to(clock.system_cycle(cycle));
    ASSERT_EQ(own.system.now(), clock.system_cycle(cycle)) << step;
    ASSERT_EQ(clock.own_cycle(own.system.now()), cycle) << step;
    ASSERT_NO_FATAL_FAILURE(expect_same(*plain.harts[0], *own.harts[0], step));
    for (; seen < plain.device->at.size(); ++seen) {
      ASSERT_LT(seen, own.device->at.size()) << step;
      if (!changes) {
        ASSERT_EQ(clock.system_cycle(plain.device->at[seen]), own.device->at[seen]) << step;
      }
    }
    ASSERT_EQ(plain.device->at.size(), own.device->at.size()) << step;
    if (random.below(4) == 0) level = !level;
    const bool allow = random.below(3) == 0;
    for (Machine* m : {&plain, &own}) {
      if (allow) {
        EXPECT_TRUE(m->harts[0]->set_csr(0x304, 1U << 11));
      }
      m->harts[0]->set_interrupt(11, level);
    }
    if (changes && random.below(5) == 0) {
      const auto [system_period, period] = pick();
      own.clocked[0]->set_periods(system_period, period);
    }
  }
  EXPECT_GT(plain.harts[0]->instructions(), 5'000U);
  EXPECT_GT(plain.harts[0]->reg(16), 20U);  // Interrupts.
}

// Where runs end changes nothing for harts that share memory on different clocks, and a second
// machine does the same.
TEST_P(ClockedHart, SharesMemoryTheSameEachTime) {
  Random random(GetParam() + 1000);
  const std::vector<Machine::Periods> clocks{{0, 0}, {1, 1 + random.below(9)}, {3, 7}, {5, 2}};
  Machine whole(clocks);
  Machine pieces(clocks);
  const auto code = random.code();
  for (unsigned i = 0; i < clocks.size(); ++i) {
    const auto values = registers(random);
    for (Machine* m : {&whole, &pieces}) m->start(i, values);
  }
  for (Machine* m : {&whole, &pieces}) ASSERT_TRUE(m->ram->debug_write(0, code));
  for (int step = 0; step < 20; ++step) {
    const Cycle until = whole.system.now() + 1000;
    whole.run_to(until);
    while (pieces.system.now() < until) {
      pieces.run_to(std::min<Cycle>(until, pieces.system.now() + 1 + random.below(20)));
    }
    for (unsigned i = 0; i < clocks.size(); ++i) {
      ASSERT_NO_FATAL_FAILURE(expect_same(*whole.harts[i], *pieces.harts[i], step)) << i;
      for (Machine* m : {&whole, &pieces}) {
        EXPECT_TRUE(m->harts[i]->set_csr(0x304, 1U << 11));
        m->harts[i]->set_interrupt(11, step % 2 == 0);
      }
    }
    ASSERT_EQ(whole.device->at, pieces.device->at) << step;
    std::vector<std::uint8_t> a(kSize), b(kSize);
    ASSERT_TRUE(whole.ram->debug_read(0, a));
    ASSERT_TRUE(pieces.ram->debug_read(0, b));
    ASSERT_EQ(a, b) << step;
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, ClockedHart, testing::Range(0U, 64U));

// Harts on three clocks count in one word, and none of their additions is lost.
TEST(ClockedHarts, CountTogether) {
  Machine m({{0, 0}, {1, 4}, {3, 7}});
  // 1: amoadd.w x0, x7, (x1); addi x5, x5, -1; bnez x5, 1b; wfi; j .-4
  ASSERT_TRUE(m.ram->debug_write(
      0, bytes_of({0x0070'A02F, 0xFFF2'8293, 0xFE02'9CE3, 0x1050'0073, 0xFFDF'F06F})));
  for (unsigned i = 0; i < 3; ++i) {
    std::array<std::uint32_t, 32> values{};
    values[1] = kCode + 0x800;
    values[5] = 1000 + 100 * i;
    values[7] = 1;
    m.start(i, values);
  }
  EXPECT_EQ(m.system.run(1'000'000), StopReason::Asleep);
  std::array<std::uint8_t, 4> word{};
  ASSERT_TRUE(m.ram->debug_read(0x800, word));
  EXPECT_EQ(word[0] | word[1] << 8, 3300);
}

}  // namespace
}  // namespace fluffy
