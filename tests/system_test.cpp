// SPDX-License-Identifier: Apache-2.0
#include "system/system.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <tuple>

#include "sample_timer.hpp"
#include "scripted_master.hpp"
#include "system/callback_device.hpp"

namespace fluffy {
namespace {

using test::Delay;
using test::read;
using test::SampleTimer;
using test::ScriptedMaster;
using test::Sleep;
using test::Step;
using test::write;

constexpr Addr kRam = 0x2000'0000;
constexpr Addr kDevice = 0x4000'0000;

std::vector<Cycle> grants(const ScriptedMaster& master) {
  std::vector<Cycle> cycles;
  for (const BusResult& result : master.results) cycles.push_back(result.granted);
  return cycles;
}

// Lets a test run code from a bus write.
class Trigger final : public Device {
 public:
  explicit Trigger(std::function<void()> action) : action_(std::move(action)) {}
  DeviceResponse access(const BusRequest&) override {
    action_();
    return {};
  }

 private:
  std::function<void()> action_;
};

TEST(System, TransfersDataOfEverySize) {
  ScriptedMaster m({write(kRam, 0x44332211), write(kRam + 1, 0xFFFFFFAA, AccessSize::Byte),
                    read(kRam), read(kRam + 2, AccessSize::Half),
                    read(kRam + 3, AccessSize::Byte)});
  System system;
  system.add_master(m);
  system.map_all(kRam, 16, system.add_device<Memory>(16));
  EXPECT_EQ(system.run(), StopReason::Asleep);
  ASSERT_EQ(m.results.size(), 5U);
  EXPECT_EQ(m.results[2].data, 0x4433AA11U);
  EXPECT_EQ(m.results[3].data, 0x4433U);
  EXPECT_EQ(m.results[4].data, 0x44U);
  EXPECT_EQ(grants(m), (std::vector<Cycle>{0, 1, 2, 3, 4}));
}

TEST(System, FaultsOnBadAccesses) {
  ScriptedMaster m({read(0x100), read(kRam + 2), read(kRam + 16), write(0, 1), read(0)});
  System system;
  const PortId port = system.add_master(m);
  system.map(port, kRam, 16, system.add_device<Memory>(16));
  Memory& rom = system.add_device<Memory>(4, Memory::Options{.writable = false, .fill = 0xFF});
  system.map(port, 0, 4, rom);
  system.run();
  ASSERT_EQ(m.results.size(), 5U);
  EXPECT_TRUE(m.results[0].fault);  // Unmapped.
  EXPECT_TRUE(m.results[1].fault);  // Misaligned.
  EXPECT_TRUE(m.results[2].fault);  // Just past the end.
  EXPECT_TRUE(m.results[3].fault);  // Read-only.
  EXPECT_FALSE(m.results[4].fault);
  EXPECT_EQ(m.results[4].data, 0xFFFFFFFFU);
}

TEST(System, EachMasterHasItsOwnMap) {
  ScriptedMaster a({read(kRam)});
  ScriptedMaster b({read(kRam)});
  System system;
  const PortId pa = system.add_master(a);
  const PortId pb = system.add_master(b);
  Memory& shared = system.add_device<Memory>(8);
  system.map(pa, kRam, 4, shared);
  system.map(pb, kRam, 4, shared, 4);
  const std::array<std::uint8_t, 4> one{1, 0, 0, 0};
  const std::array<std::uint8_t, 4> two{2, 0, 0, 0};
  ASSERT_TRUE(system.debug_write(pa, kRam, one));
  ASSERT_TRUE(system.debug_write(pb, kRam, two));
  EXPECT_FALSE(system.debug_write(pa, kRam + 4, one));
  system.run();
  EXPECT_EQ(a.results.at(0).data, 1U);
  EXPECT_EQ(b.results.at(0).data, 2U);
}

TEST(System, RejectsBadMaps) {
  ScriptedMaster m({});
  System system;
  const PortId port = system.add_master(m);
  Memory& ram = system.add_device<Memory>(16);
  system.map(port, 0x100, 16, ram);
  EXPECT_THROW(system.map(port, 0x0FC, 8, ram), std::invalid_argument);
  EXPECT_THROW(system.map(port, 0x10C, 4, ram), std::invalid_argument);
  EXPECT_THROW(system.map(port, 0x202, 4, ram), std::invalid_argument);
  EXPECT_THROW(system.map(port, 0x200, 0, ram), std::invalid_argument);
  EXPECT_THROW(system.map(port, 0xFFFF'FFFC, 8, ram), std::invalid_argument);
  EXPECT_NO_THROW(system.map(port, 0x0FC, 4, ram));
  EXPECT_NO_THROW(system.map(port, 0xFFFF'FFFC, 4, ram));
}

TEST(System, EqualPrioritiesTakeTurns) {
  const std::vector<Step> script(3, read(kRam));
  ScriptedMaster a(script);
  ScriptedMaster b(script);
  System system;
  system.add_master(a);
  system.add_master(b);
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  system.run();
  EXPECT_EQ(grants(a), (std::vector<Cycle>{0, 2, 4}));
  EXPECT_EQ(grants(b), (std::vector<Cycle>{1, 3, 5}));
}

TEST(System, HigherPriorityNeverWaits) {
  const std::vector<Step> script(3, read(kRam));
  ScriptedMaster low(script);
  ScriptedMaster high(script);
  System system;
  system.add_master(low);
  system.add_master(high, {.priority = 1});
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  system.run();
  EXPECT_EQ(grants(high), (std::vector<Cycle>{0, 1, 2}));
  EXPECT_EQ(grants(low), (std::vector<Cycle>{3, 4, 5}));
}

TEST(System, DifferentMemoriesDoNotContend) {
  const std::vector<Step> script_a(3, read(0x0));
  const std::vector<Step> script_b(3, read(0x100));
  ScriptedMaster a(script_a);
  ScriptedMaster b(script_b);
  System system;
  system.add_master(a);
  system.add_master(b);
  system.map_all(0x0, 4, system.add_device<Memory>(4));
  system.map_all(0x100, 4, system.add_device<Memory>(4));
  system.run();
  EXPECT_EQ(grants(a), (std::vector<Cycle>{0, 1, 2}));
  EXPECT_EQ(grants(b), grants(a));
}

TEST(System, WaitStatesDelayBothMasters) {
  ScriptedMaster a({read(kRam), read(kRam)});
  ScriptedMaster b({Delay{1}, read(kRam)});
  System system;
  system.add_master(a);
  system.add_master(b);
  system.map_all(kRam, 4, system.add_device<Memory>(4, Memory::Options{.wait_states = 2}));
  system.run();
  EXPECT_EQ(grants(a), (std::vector<Cycle>{0, 6}));
  EXPECT_EQ(grants(b), (std::vector<Cycle>{3}));
  EXPECT_EQ(a.results[1].done, 9U);
}

TEST(System, WaitsOnOneMastersWayLeaveTheMemoryFree) {
  // The first waits 10 cycles more than the memory's 2, and the second only for the memory itself.
  ScriptedMaster far({test::read(0)});
  ScriptedMaster near({test::read(0), test::read(0)});
  System system;
  const PortId a = system.add_master(far);
  const PortId b = system.add_master(near);
  auto& memory = system.add_device<Memory>(0x1000, Memory::Options{.wait_states = 2});
  system.map(a, 0, 0x1000, memory, 0, kPermitAll, {.read = 10, .write = 10});
  system.map(b, 0, 0x1000, memory);
  EXPECT_EQ(system.run(), StopReason::Asleep);
  EXPECT_EQ(far.results.at(0).done, 13U);
  EXPECT_EQ(near.results.at(0).granted, 3U);
  EXPECT_EQ(near.results.at(1).granted, 6U);
  // A direct access would keep it busy to its end, so there is none.
  EXPECT_EQ(system.direct_memory(a).window(0).data, nullptr);
  EXPECT_NE(system.direct_memory(b).window(0).data, nullptr);
}

TEST(System, RunsPrivatelyUpToTheHorizon) {
  ScriptedMaster m({Delay{1'000'000}});
  System system;
  system.add_master(m);
  system.run();
  EXPECT_EQ(system.now(), 1'000'000U);
  EXPECT_EQ(m.advances, 1);
}

TEST(System, LastSleeperDeterminesClock) {
  for (const Cycle slice : {Cycle{0}, Cycle{100}}) {
    ScriptedMaster a({Delay{40}, Sleep{}, read(kRam)});
    ScriptedMaster b({Delay{10}});
    System system;
    const PortId pa = system.add_master(a);
    system.add_master(b);
    system.set_slice(slice);
    system.map_all(kRam, 4, system.add_device<Memory>(4));
    EXPECT_EQ(system.run(100), StopReason::Asleep);
    EXPECT_EQ(system.now(), 40U);
    EXPECT_EQ(system.run(200), StopReason::Asleep);
    EXPECT_EQ(system.now(), 40U);
    system.wake(pa);
    EXPECT_EQ(system.run(), StopReason::Asleep);
    EXPECT_EQ(grants(a), (std::vector<Cycle>{41}));
    EXPECT_EQ(system.now(), 42U);
  }
}

TEST(System, SleepPreservesEarlierEventAndCycleLimit) {
  ScriptedMaster m({Delay{40}});
  System system;
  system.add_master(m);
  Cycle event_at = kNever;
  Event event([&] { event_at = system.now(); });
  system.schedule(event, 20);
  EXPECT_EQ(system.run(30), StopReason::Limit);
  EXPECT_EQ(system.now(), 30U);
  EXPECT_EQ(event_at, 20U);
  EXPECT_EQ(system.run(100), StopReason::Asleep);
  EXPECT_EQ(system.now(), 40U);
}

TEST(System, PendingSleepRespectsLimitAfterEarlyStop) {
  ScriptedMaster a({Delay{40}});
  ScriptedMaster b({Delay{10}, write(kDevice, 0)});
  System system;
  system.add_master(a);
  system.add_master(b);
  system.set_slice(100);
  system.map_all(kDevice, 4, system.add_device<Trigger>([&] { system.stop(); }));
  EXPECT_EQ(system.run(100), StopReason::Stopped);
  EXPECT_EQ(system.now(), 10U);
  EXPECT_EQ(system.run(30), StopReason::Limit);
  EXPECT_EQ(system.now(), 30U);
  EXPECT_EQ(system.run(100), StopReason::Asleep);
  EXPECT_EQ(system.now(), 40U);
}

TEST(System, TimerInterruptWakesMaster) {
  using T = SampleTimer;
  ScriptedMaster m({write(kDevice + T::kLoad, 100), Delay{9}, read(kDevice + T::kCount), Sleep{},
                    read(kDevice + T::kStatus), write(kDevice + T::kStatus, 1),
                    read(kDevice + T::kStatus)});
  System system;
  const PortId port = system.add_master(m);
  auto& timer = system.add_device<SampleTimer>();
  system.map(port, kDevice, 0x10, timer);
  timer.irq.connect([&](bool level) {
    if (level) system.wake(port);
  });
  system.run();
  ASSERT_EQ(m.results.size(), 5U);
  EXPECT_EQ(m.results[1].granted, 10U);
  EXPECT_EQ(m.results[1].data, 90U);
  EXPECT_EQ(m.results[2].granted, 101U);  // Expires in 100, seen in 101.
  EXPECT_EQ(m.results[2].data, 1U);
  EXPECT_EQ(m.results[4].data, 0U);
  EXPECT_FALSE(timer.irq.level());
}

TEST(System, BusWriteWakesMasterFallingAsleepInTheSameCycle) {
  // Both orders of visiting the masters within the racing cycle.
  for (const bool sleeper_first : {true, false}) {
    ScriptedMaster sleeper({Delay{5}, Sleep{}, read(kRam)});
    ScriptedMaster waker({Delay{5}, write(kDevice, 0)});
    System system;
    PortId port{};
    if (sleeper_first) port = system.add_master(sleeper);
    system.add_master(waker);
    if (!sleeper_first) port = system.add_master(sleeper);
    system.map_all(kRam, 4, system.add_device<Memory>(4));
    system.map_all(kDevice, 4, system.add_device<Trigger>([&] { system.wake(port); }));
    system.run();
    EXPECT_EQ(grants(sleeper), (std::vector<Cycle>{6}));
  }
}

// Events come first in a cycle, so the wake arrives while the master is still running.
TEST(System, EventWakesMasterFallingAsleepInTheSameCycle) {
  ScriptedMaster sleeper({Delay{5}, Sleep{}, read(kRam)});
  System system;
  const PortId port = system.add_master(sleeper);
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  Event event([&] { system.wake(port); });
  system.schedule(event, 5);
  system.run();
  EXPECT_EQ(grants(sleeper), (std::vector<Cycle>{6}));
}

TEST(System, WakeBeforeSleepingIsNotRemembered) {
  ScriptedMaster sleeper({Delay{5}, Sleep{}, read(kRam)});
  System system;
  const PortId port = system.add_master(sleeper);
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  Event event([&] { system.wake(port); });
  system.schedule(event, 2);
  EXPECT_EQ(system.run(), StopReason::Asleep);
  EXPECT_TRUE(sleeper.results.empty());
}

TEST(System, HeldMasterStartsWhenReleased) {
  ScriptedMaster first({Delay{20}, write(kDevice, 0)});
  ScriptedMaster second({read(kRam)});
  System system;
  system.add_master(first);
  const PortId port = system.add_master(second, {.held = true});
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  system.map_all(kDevice, 4, system.add_device<Trigger>([&] { system.release(port); }));
  system.run();
  EXPECT_EQ(second.resets, (std::vector<Cycle>{21}));
  EXPECT_EQ(grants(second), (std::vector<Cycle>{21}));
}

TEST(System, MasterThatResetsItselfNeverSeesTheResult) {
  ScriptedMaster m({read(kRam), write(kDevice, 0), read(kRam)});
  System system;
  const PortId port = system.add_master(m);
  int times = 0;
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  system.map_all(kDevice, 4, system.add_device<Trigger>([&] {
    if (times++ > 0) return;
    system.hold(port);
    system.release(port);
  }));
  system.run();
  EXPECT_EQ(m.resets, (std::vector<Cycle>{0, 2}));
  // One read, then after the reset the whole script again.
  EXPECT_EQ(grants(m), (std::vector<Cycle>{0, 2, 3, 4}));
}

// Where there is no window, the answer says how far that holds: over the devices that offer
// none and the gaps between them, as far as the memory on each side.
TEST(System, NoWindowReachesToTheMemoryOnEachSide) {
  ScriptedMaster m({});
  System system;
  const auto port = system.add_master(m);
  system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
  system.map(port, kDevice, 0x100, system.add_device<CallbackDevice>(nullptr, nullptr));
  system.map(port, kDevice + 0x2000, 0x100, system.add_device<CallbackDevice>(nullptr, nullptr));
  system.map(port, 0x5000'0000, 0x1000, system.add_device<Memory>(0x1000));
  DirectMemory& memory = system.direct_memory(port);
  for (const Addr addr : {kDevice, kDevice + 0xff, kDevice + 0x1000, kDevice + 0x2004,
                          kRam + 0x1000, Addr{0x4fff'ffff}}) {
    const DirectWindow none = memory.window(addr);
    EXPECT_EQ(none.data, nullptr) << addr;
    EXPECT_EQ(none.base, kRam + 0x1000) << addr;
    EXPECT_EQ(none.size, 0x5000'0000U - (kRam + 0x1000)) << addr;
  }
  const DirectWindow below = memory.window(0x1000);
  EXPECT_EQ(below.data, nullptr);
  EXPECT_EQ(below.base, 0U);
  EXPECT_EQ(below.size, kRam);
  const DirectWindow above = memory.window(0xe000'e000);
  EXPECT_EQ(above.data, nullptr);
  EXPECT_EQ(above.base, 0x5000'1000U);
  EXPECT_EQ(above.size, (std::uint64_t{1} << 32) - 0x5000'1000U);
  for (const Addr addr : {kRam, kRam + 0xfff, Addr{0x5000'0000}}) {
    const DirectWindow window = memory.window(addr);
    EXPECT_NE(window.data, nullptr) << addr;
    EXPECT_EQ(window.size, 0x1000U) << addr;
  }
}

TEST(CallbackDevice, PassesOffsetsSizesAndValues) {
  ScriptedMaster m({read(kDevice + 4), read(kDevice + 6, AccessSize::Half),
                    write(kDevice + 9, 0x1234, AccessSize::Byte), read(0x100), write(0x100, 1)});
  std::vector<std::tuple<std::uint64_t, unsigned, std::uint64_t>> writes;
  System system;
  system.add_master(m);
  auto& device = system.add_device<CallbackDevice>(
      [](std::uint64_t offset, unsigned) { return 0xFFFF'FFFF'ABCD'0000U | offset; },
      [&](std::uint64_t offset, unsigned size, std::uint64_t value) {
        writes.emplace_back(offset, size, value);
      },
      3);
  system.map_all(kDevice, 0x10, device);
  system.map_all(0x100, 4, system.add_device<CallbackDevice>(nullptr, nullptr));
  system.run();
  ASSERT_EQ(m.results.size(), 5U);
  EXPECT_EQ(m.results[0].data, 0xABCD'0004U);
  EXPECT_EQ(m.results[0].done, 4U);
  EXPECT_EQ(m.results[1].data, 0x0006U);  // Cut to the access size.
  EXPECT_EQ(m.results[3].data, 0U);
  EXPECT_FALSE(m.results[4].fault);
  ASSERT_EQ(writes.size(), 1U);
  EXPECT_EQ(writes[0], std::make_tuple(9U, 1U, 0x34U));
}

TEST(System, StopEndsTheRunAndCanResume) {
  ScriptedMaster m({write(kDevice, 0), read(kRam)});
  System system;
  system.add_master(m);
  system.map_all(kRam, 4, system.add_device<Memory>(4));
  system.map_all(kDevice, 4, system.add_device<Trigger>([&] { system.stop(); }));
  EXPECT_EQ(system.run(), StopReason::Stopped);
  EXPECT_EQ(m.results.size(), 1U);
  EXPECT_EQ(system.run(), StopReason::Asleep);
  EXPECT_EQ(m.results.size(), 2U);
}

TEST(EventQueue, MatchesASortedList) {
  EventQueue queue;
  std::mt19937 random(1);
  std::vector<int> fired;
  std::vector<std::unique_ptr<Event>> events;
  std::vector<std::tuple<Cycle, int, int>> expected;  // When, order scheduled, which.
  for (int i = 0; i < 200; ++i) {
    events.push_back(std::make_unique<Event>([&fired, i] { fired.push_back(i); }));
  }
  for (int order = 0; order < 2000; ++order) {
    const auto which = static_cast<int>(random() % events.size());
    Event& event = *events[static_cast<std::size_t>(which)];
    std::erase_if(expected, [&](const auto& e) { return std::get<2>(e) == which; });
    if (random() % 4 == 0) {
      queue.cancel(event);
    } else {
      const Cycle when = random() % 50;
      queue.schedule(event, when);
      expected.emplace_back(when, order, which);
    }
  }
  std::sort(expected.begin(), expected.end());
  std::vector<int> wanted;
  for (const auto& e : expected) wanted.push_back(std::get<2>(e));
  while (queue.next() != kNever) queue.run_next();
  EXPECT_EQ(fired, wanted);
}

// Runs random scripts on several contending masters and returns everything observed.
std::vector<std::tuple<std::uint32_t, bool, Cycle, Cycle>> random_run(unsigned seed, Cycle slice) {
  std::mt19937 random(seed);
  const auto pick = [&](std::uint32_t count) {
    return static_cast<std::uint32_t>(random()) % count;
  };
  std::vector<std::unique_ptr<ScriptedMaster>> masters;
  System system;
  auto& timer = system.add_device<SampleTimer>();
  // Wakes everyone now and then, so that no script is left asleep for good.
  std::vector<PortId> ports;
  Event heartbeat([&] {
    for (const PortId port : ports) system.wake(port);
    if (system.now() < 15'000) system.schedule(heartbeat, 40);
  });
  system.schedule(heartbeat, 40);
  for (int i = 0; i < 4; ++i) {
    std::vector<Step> script;
    for (int n = 0; n < 200; ++n) {
      const Addr addr = kRam + pick(4) * 4;
      switch (pick(8)) {
        case 0:
          script.push_back(Delay{pick(20)});
          break;
        case 1:
          script.push_back(Sleep{});
          break;
        case 2:
          script.push_back(write(kDevice, 1 + pick(30)));
          break;
        case 3:
          script.push_back(write(kDevice + SampleTimer::kStatus, 1));
          break;
        case 4:
          script.push_back(read(kDevice + SampleTimer::kCount));
          break;
        case 5:
          script.push_back(write(addr, static_cast<std::uint32_t>(random())));
          break;
        default:
          script.push_back(read(addr));
          break;
      }
    }
    masters.push_back(std::make_unique<ScriptedMaster>(std::move(script)));
    const PortId port = system.add_master(*masters.back(), {.priority = pick(2)});
    ports.push_back(port);
    timer.irq.connect([&system, port](bool) { system.wake(port); });
  }
  system.map_all(kRam, 8, system.add_device<Memory>(8));
  system.map_all(kRam + 8, 8, system.add_device<Memory>(8, Memory::Options{.wait_states = 2}));
  system.map_all(kDevice, 0x10, timer);
  if (slice == 0) {
    system.run();
  } else {
    for (Cycle at = slice; at < 20'000; at += slice) system.run(at);
    system.run();
  }
  std::vector<std::tuple<std::uint32_t, bool, Cycle, Cycle>> seen;
  for (const auto& master : masters) {
    for (const BusResult& r : master->results) {
      seen.emplace_back(r.data, r.fault, r.granted, r.done);
    }
  }
  return seen;
}

TEST(System, ContendingMastersAreRepeatable) {
  for (unsigned seed = 0; seed < 50; ++seed) {
    const auto reference = random_run(seed, 0);
    EXPECT_GT(reference.size(), 500U);
    EXPECT_EQ(random_run(seed, 0), reference) << "seed " << seed;
    // Where the host chooses to pause must not matter either.
    EXPECT_EQ(random_run(seed, 1), reference) << "seed " << seed;
    EXPECT_EQ(random_run(seed, 7), reference) << "seed " << seed;
  }
}

TEST(System, RejectsWrapped64BitRanges) {
  System system;
  ScriptedMaster master({});
  const PortId port = system.add_master(master);
  auto& ram = system.add_device<Memory>(0x1000);
  system.map_all(0x2000'0000, 0x1000, ram);

  constexpr std::uint64_t kWrapSize = 0xFFFF'FFFF'FFFF'F000ULL;
  EXPECT_THROW(system.map(port, 0x1000, kWrapSize, ram), std::invalid_argument);
  EXPECT_THROW(system.unmap(port, 0x1000, kWrapSize), std::invalid_argument);
  EXPECT_THROW(system.protect(port, 0x1000, kWrapSize, kPermitRead), std::invalid_argument);
  EXPECT_TRUE(system.mapped(port, 0x2000'0000, 0x1000));
  EXPECT_FALSE(system.mapped(port, 0x2000'0100, 0));
  EXPECT_TRUE(system.mapped(port, 0x1000, kWrapSize));

  std::array<std::uint8_t, 4> buf{};
  EXPECT_FALSE(system.debug_read(port, 0x2000'1000, std::span<std::uint8_t>{}));
  EXPECT_TRUE(system.debug_read(port, 0x2000'0000, buf));
}

TEST(System, FiniteRunReturnsAsleepWhenIdleAndDebugSpansSplitRegions) {
  System system;
  ScriptedMaster master({Sleep{}});
  const PortId port = system.add_master(master);
  auto& ram = system.add_device<Memory>(0x2000);
  system.map_all(0x2000'0000, 0x2000, ram);
  EXPECT_EQ(system.run(1'000'000), StopReason::Asleep);
  EXPECT_LT(system.now(), 100U);

  // Split RAM with protect() and verify debug_read/write still span the boundary.
  system.protect(port, 0x2000'0000, 0x1000, kPermitRead);
  std::array<std::uint8_t, 16> out{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  std::array<std::uint8_t, 16> in{};
  EXPECT_TRUE(system.debug_write(port, 0x2000'0FF8, out));
  EXPECT_TRUE(system.debug_read(port, 0x2000'0FF8, in));
  EXPECT_EQ(in, out);
}

TEST(System, SubWordHookTriggersOnWideAccessAndWindowStaysClamped) {
  System system;
  ScriptedMaster master({write(0x2000'0000, 0x1122'3344), read(0x2000'0000)});
  const PortId port = system.add_master(master);
  auto& ram = system.add_device<Memory>(0x4000);
  system.map_all(0x2000'0000, 0x4000, ram);

  unsigned hits = 0;
  system.add_access_hook(0x2000'0002, 0x2000'0004, kPermitWrite, [&](const HookedAccess&) {
    ++hits;
  });
  // Direct window on page 0 must be clamped to page 0 (0x400 bytes), leaving page 1+ writable.
  const DirectWindow w0 = system.direct_memory(port).window(0x2000'0000);
  EXPECT_EQ(w0.base, 0x2000'0000U);
  EXPECT_EQ(w0.size, DirectWindow::kPageSize);
  EXPECT_FALSE(w0.writable);
  const DirectWindow w1 = system.direct_memory(port).window(0x2000'0400);
  EXPECT_TRUE(w1.writable);

  system.run(100);
  EXPECT_EQ(hits, 1U);
}

TEST(System, SlicedMultiCoreIsDeterministicAndCutsTurns) {
  const auto run_once = [](Cycle slice) {
    System system;
    std::vector<Step> s0;
    std::vector<Step> s1;
    for (int i = 0; i < 20; ++i) {
      s0.push_back(Delay{20});
      s0.push_back(write(kRam, static_cast<std::uint32_t>(i + 1)));
      s1.push_back(Delay{25});
      s1.push_back(read(kRam));
    }
    ScriptedMaster m0(std::move(s0));
    ScriptedMaster m1(std::move(s1));
    system.add_master(m0);
    system.add_master(m1);
    system.map_all(kRam, 0x100, system.add_device<Memory>(0x100));
    system.set_slice(slice);
    system.run(2000);
    std::vector<std::uint32_t> values;
    for (const BusResult& r : m1.results) values.push_back(r.data);
    return std::pair{values, system.now()};
  };
  const auto a = run_once(100);
  const auto b = run_once(100);
  EXPECT_EQ(a, b);
  EXPECT_EQ(a.first.size(), 20U);
}

}  // namespace
}  // namespace fluffy
