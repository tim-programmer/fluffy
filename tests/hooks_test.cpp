// SPDX-License-Identifier: Apache-2.0
//
// Changes to the memory map during a run, problem accesses, hooks and instruction limits.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "board/board.hpp"
#include "system/callback_device.hpp"

namespace fluffy {
namespace {

constexpr Addr kCounter = 0x2000'0100;
constexpr Addr kLoop = 0x44;
constexpr Addr kEnd = 0x4E;
constexpr std::uint64_t kLoopInstructions = 2 + 10 * 5;  // Up to the end of the loop.

// Counts to 10 in r1, storing each count at kCounter and reading it back into r2, then waits
// at kEnd. HardFault and SVC go to 0x60, which waits too.
std::vector<std::uint8_t> program(std::uint16_t first = 0x2100) {
  std::vector<std::uint16_t> code(0x34);
  const auto words = [&](std::size_t at, std::uint32_t value) {
    code[at / 2] = static_cast<std::uint16_t>(value);
    code[at / 2 + 1] = static_cast<std::uint16_t>(value >> 16);
  };
  words(0x00, 0x2000'1000);
  words(0x04, 0x41);
  words(0x0C, 0x61);  // HardFault.
  words(0x2C, 0x61);  // SVCall.
  const std::array<std::uint16_t, 8> loop{
      0x4803,  // 40: ldr r0, =kCounter
      first,   // 42: movs r1, #0, or another instruction
      0x3101,  // 44: adds r1, #1
      0x6001,  // 46: str r1, [r0]
      0x6802,  // 48: ldr r2, [r0]
      0x290A,  // 4a: cmp r1, #10
      0xD1FA,  // 4c: bne 44
      0xE7FE,  // 4e: b 4e
  };
  std::copy(loop.begin(), loop.end(), code.begin() + 0x40 / 2);
  words(0x50, kCounter);
  code[0x60 / 2] = 0xE7FE;  // 60: b 60
  std::vector<std::uint8_t> bytes;
  for (const std::uint16_t half : code) {
    bytes.push_back(static_cast<std::uint8_t>(half));
    bytes.push_back(static_cast<std::uint8_t>(half >> 8));
  }
  return bytes;
}

class Hooks : public testing::Test {
 protected:
  explicit Hooks(Cpu::Direct path = Cpu::Direct::CodeAndData) : board_({.direct_memory = path}) {
    load(program());
  }

  void load(const std::vector<std::uint8_t>& bytes) {
    EXPECT_TRUE(system().debug_write(board_.port(), 0, bytes));
    board_.reset();
  }

  // Runs up to the end of the loop.
  StopReason run_loop() {
    cpu().set_instruction_limit(cpu().instructions() + kLoopInstructions);
    return system().run(100'000);
  }

  System& system() { return board_.system(); }
  Cpu& cpu() { return board_.cpu(); }

  GenericBoard board_;
};

TEST_F(Hooks, InstructionLimit) {
  EXPECT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(cpu().halt_reason(), Cpu::HaltReason::InstructionLimit);
  EXPECT_EQ(cpu().instructions(), kLoopInstructions);
  EXPECT_EQ(cpu().reg(15), kEnd);
  EXPECT_EQ(cpu().reg(1), 10U);
  // Without a limit, it runs to the cycle limit.
  cpu().resume();
  EXPECT_EQ(system().run(system().now() + 1000), StopReason::Limit);
}

TEST_F(Hooks, AccessHookSeesEveryAccessWithoutChangingTiming) {
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  const Cycle unhooked = cpu().cycle();

  GenericBoard board({});
  ASSERT_TRUE(board.system().debug_write(board.port(), 0, program()));
  board.reset();
  std::vector<std::pair<bool, std::uint32_t>> seen;
  board.system().add_access_hook(kCounter, kCounter + 4, kPermitRead | kPermitWrite,
                                 [&](const HookedAccess& access) {
                                   EXPECT_EQ(access.addr, kCounter);
                                   EXPECT_FALSE(access.fault);
                                   EXPECT_EQ(access.at, board.system().now());
                                   seen.emplace_back(access.write, access.data);
                                 });
  board.cpu().set_instruction_limit(kLoopInstructions);
  ASSERT_EQ(board.system().run(100'000), StopReason::Stopped);
  EXPECT_EQ(board.cpu().cycle(), unhooked);
  ASSERT_EQ(seen.size(), 20U);
  for (std::uint32_t i = 0; i < 10; ++i) {
    EXPECT_EQ(seen[2 * i], std::make_pair(true, i + 1));
    EXPECT_EQ(seen[2 * i + 1], std::make_pair(false, i + 1));
  }
}

// A private access waits for the system if there is a hook, and starts again. How long it took
// decides whether an IT after it folds. The second run also stops where one overlaps another.
TEST(SystemHook, DoesNotChangeTiming) {
  // MOVW r5,#0xED00; MOVT r5,#0xE000; MOVS r1,#60; loop: LDR r0,[r5,#16]; LDR r0,[r5,#16];
  // IT NE; ADDNE r2,#1; STR r3,[r5,#16]; LDR r0,[r5,#16]; BNE.N over; ADDS r2,#1;
  // over: SUBS r1,#1; BNE loop; B .
  constexpr std::array<std::uint16_t, 16> code{0xf64e, 0x5500, 0xf2ce, 0x0500, 0x213c, 0x6928,
                                               0x6928, 0xbf18, 0x3201, 0x612b, 0x6928, 0xd100,
                                               0x3201, 0x3901, 0xd1f5, 0xe7fe};
  constexpr std::array<std::uint32_t, 2> vectors{0x2000'1000, 0x41};
  const auto run = [&](bool hooked, Cycle step) {
    Cpu cpu({.type = CoreType::CortexM4, .dsp = true});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, 0, 4096, system.add_device<Memory>(4096));
    system.map(port, 0x2000'0000, 4096, system.add_device<Memory>(4096));
    std::vector<std::uint8_t> image(0x40 + sizeof code);
    std::memcpy(image.data(), vectors.data(), sizeof vectors);
    std::memcpy(image.data() + 0x40, code.data(), sizeof code);
    EXPECT_TRUE(system.debug_write(port, 0, image));
    cpu.use_direct_memory(system.direct_memory(port));
    int calls = 0;
    if (hooked) {
      cpu.on_system_access(
          [&](Addr, std::uint32_t, bool, std::uint32_t, bool, Addr, Cycle) { ++calls; });
    }
    for (Cycle until = step; until <= 5000; until += step) system.run(until);
    EXPECT_EQ(calls, hooked ? 240 : 0);
    return std::pair(cpu.instructions(), cpu.cycle());
  };
  EXPECT_EQ(run(true, 5000), run(false, 5000));
  EXPECT_EQ(run(true, 1), run(false, 5000));
}

// The same on the Cortex-M7, whose pipeline has to know each instruction once however often it
// waits, and with SysTick's interrupts coming at any point in it.
TEST(SystemHook, DoesNotChangeCortexM7Timing) {
  // Sets r5 to SCB, r4 to memory and r6 to SysTick, which gives an interrupt every 62 cycles, then
  // loop: LDR r0,[r5,#16]; STR r3,[r4]; LDR r0,[r5,#16]; LDR r2,[r5,#16]; ADDS r2,#1; IT EQ;
  // LDREQ r0,[r5,#16]; STR r3,[r5,#16]; LDR r0,[r4]; LDR r0,[r5,#16]; STR r0,[r4,#4];
  // STR r0,[r4,#8]; SEV; LDR.W r2,[r5,#16]; STR.W r2,[r4,#12]; SUBS r1,#1; BNE loop; B .
  // At 0x90, ADDS r7,#1; BX LR
  constexpr std::array<std::uint16_t, 42> code{
      0xf64e, 0x5500, 0xf2ce, 0x0500, 0xf240, 0x1400, 0xf2c2, 0x0400, 0xf24e, 0x0610, 0xf2ce,
      0x0600, 0x2300, 0x2700, 0x203d, 0x6070, 0x60b0, 0x2007, 0x6030, 0x213c, 0x6928, 0x6023,
      0x6928, 0x692a, 0x3201, 0xbf08, 0x6928, 0x612b, 0x6820, 0x6928, 0x6060, 0x60a0, 0xbf40,
      0xf8d5, 0x2010, 0xf8c4, 0x200c, 0x3901, 0xd1ec, 0xe7fe, 0x3701, 0x4770};
  struct Result {
    std::uint64_t instructions;
    Cycle cycle;
    std::uint32_t passes_left, interrupts;
    bool operator==(const Result&) const = default;
  };
  const auto run = [&](bool hooked, Cycle step) {
    Cpu cpu({.type = CoreType::CortexM7, .dsp = true});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, 0, 4096, system.add_device<Memory>(4096));
    system.map(port, 0x2000'0000, 4096, system.add_device<Memory>(4096));
    std::array<std::uint32_t, 16> vectors{0x2000'1000, 0x41};
    vectors[15] = 0x91;
    std::vector<std::uint8_t> image(0x40 + sizeof code);
    std::memcpy(image.data(), vectors.data(), sizeof vectors);
    std::memcpy(image.data() + 0x40, code.data(), sizeof code);
    EXPECT_TRUE(system.debug_write(port, 0, image));
    cpu.use_direct_memory(system.direct_memory(port));
    int calls = 0;
    if (hooked) {
      cpu.on_system_access(
          [&](Addr, std::uint32_t, bool, std::uint32_t, bool, Addr, Cycle) { ++calls; });
    }
    for (Cycle until = step; until <= 6000; until += step) system.run(until);
    EXPECT_EQ(calls != 0, hooked);
    return Result{cpu.instructions(), cpu.cycle(), cpu.reg(1), cpu.reg(7)};
  };
  const Result plain = run(false, 6000);
  EXPECT_EQ(plain.passes_left, 0U);
  EXPECT_GT(plain.interrupts, 20U);
  for (const bool hooked : {false, true}) {
    for (const Cycle step : {Cycle{1}, Cycle{8}, Cycle{6000}}) {
      const Result r = run(hooked, step);
      EXPECT_EQ(r, plain) << hooked << " " << step << ": " << r.instructions << " "
                          << plain.instructions << ", " << r.cycle << " " << plain.cycle << ", "
                          << r.passes_left << ", " << r.interrupts << " " << plain.interrupts;
    }
  }
}

TEST_F(Hooks, SystemHookSeesItsRangeOnly) {
  // LDR r0,=SCB; LDR r1,[r0]; LDR r1,[r0,#8]; LDR r1,[r0,#12]; B .; then the word
  constexpr std::array<std::uint16_t, 8> code{0x4802, 0x6801, 0x6881, 0x68c1,
                                              0xe7fe, 0x0000, 0xed00, 0xe000};
  std::vector<std::uint8_t> image = program();
  std::memcpy(image.data() + 0x40, code.data(), sizeof code);
  ASSERT_TRUE(system().debug_write(board_.port(), 0, image));
  std::vector<Addr> seen;
  cpu().on_system_access(
      [&](Addr addr, std::uint32_t, bool, std::uint32_t, bool, Addr, Cycle at) {
        EXPECT_EQ(at, system().now() + 2);  // Its end.
        seen.push_back(addr);
      },
      0xE000'ED08, 0xE000'ED0C);
  board_.reset();
  EXPECT_EQ(system().run(system().now() + 100), StopReason::Limit);
  EXPECT_EQ(seen, std::vector<Addr>{0xE000'ED08});
}

TEST_F(Hooks, HookElsewhereKeepsDirectAccess) {
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  const std::uint64_t accesses = system().bus_accesses();
  board_.reset();
  int calls = 0;
  // Another page of the same RAM.
  system().add_access_hook(kCounter + 0x1000, kCounter + 0x1004, kPermitRead | kPermitWrite,
                           [&](const HookedAccess&) { ++calls; });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(system().bus_accesses() - accesses, accesses);
}

TEST_F(Hooks, RemovedHookSeesNothing) {
  int calls = 0;
  const HookId id = system().add_access_hook(kCounter, kCounter + 4, kPermitWrite,
                                             [&](const HookedAccess&) { ++calls; });
  // A hook may remove itself.
  system().add_access_hook(kCounter, kCounter + 4, kPermitWrite,
                           [&](const HookedAccess&) { system().remove_access_hook(id); });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(calls, 1);
}

TEST_F(Hooks, CodeHookRunsBeforeEachInstruction) {
  std::vector<std::uint32_t> counts;
  std::vector<Cycle> cycles;
  cpu().add_code_hook(kLoop, kLoop + 2, [&](Addr addr) {
    EXPECT_EQ(addr, kLoop);
    EXPECT_EQ(cpu().reg(15), kLoop);
    counts.push_back(cpu().reg(1));
    cycles.push_back(system().now());
  });
  int waits = 0;
  cpu().add_code_hook(kEnd, kEnd + 2, [&](Addr) { ++waits; });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  ASSERT_EQ(counts.size(), 10U);
  for (std::uint32_t i = 0; i < 10; ++i) EXPECT_EQ(counts[i], i);
  EXPECT_EQ(cycles[1] - cycles[0], 8U);  // adds, str, ldr, cmp and a taken bne.
  EXPECT_EQ(waits, 0);
  // A branch to itself runs its hook every time.
  cpu().resume();
  cpu().set_instruction_limit(cpu().instructions() + 3);
  ASSERT_EQ(system().run(100'000), StopReason::Stopped);
  EXPECT_EQ(waits, 3);
}

TEST_F(Hooks, CodeHooksDoNotChangeTiming) {
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  const Cycle unhooked = cpu().cycle();
  board_.reset();
  const Cycle start = system().now();
  cpu().add_code_hook(0, 0x100, [](Addr) {});
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(cpu().cycle() - start, unhooked);
}

TEST_F(Hooks, CodeHookCanSkipAnInstruction) {
  cpu().add_code_hook(0x46, 0x48, [&](Addr) { cpu().set_reg(15, 0x48); });
  ASSERT_EQ(system().run(100'000), StopReason::Limit);
  EXPECT_EQ(cpu().reg(15), kEnd);
  std::array<std::uint8_t, 4> stored{};
  ASSERT_TRUE(system().debug_read(board_.port(), kCounter, stored));
  EXPECT_EQ(stored, (std::array<std::uint8_t, 4>{}));
}

// Hooks that add and remove hooks while being called, including themselves.
TEST_F(Hooks, CodeHooksCanChangeHooks) {
  int added_calls = 0;
  int self_calls = 0;
  std::uint64_t self = 0;
  self = cpu().add_code_hook(0x48, 0x4A, [&](Addr) {
    ++self_calls;
    // Enough to make a vector move its contents.
    for (int i = 0; i < 64; ++i) cpu().add_code_hook(0x4A, 0x4C, [&](Addr) { ++added_calls; });
    cpu().remove_code_hook(self);
  });
  int access_calls = 0;
  HookId access = 0;
  access = system().add_access_hook(kCounter, kCounter + 4, kPermitWrite, [&](const HookedAccess&) {
    ++access_calls;
    for (int i = 0; i < 64; ++i) {
      system().add_access_hook(0x3000'0000, 0x3000'0004, kPermitRead, [](const HookedAccess&) {});
    }
    system().remove_access_hook(access);
  });
  system().run(100'000);
  EXPECT_EQ(self_calls, 1);
  EXPECT_EQ(added_calls, 64 * 10);  // Once per hook for each of the ten passes.
  EXPECT_EQ(access_calls, 1);
  EXPECT_EQ(cpu().reg(2), 10U);
}

TEST_F(Hooks, CodeHookCanStopTheSystem) {
  cpu().add_code_hook(0x48, 0x4A, [&](Addr) {
    if (cpu().reg(1) == 3) system().stop();
  });
  ASSERT_EQ(system().run(100'000), StopReason::Stopped);
  EXPECT_EQ(cpu().reg(15), 0x4AU);  // After the hooked instruction.
  EXPECT_EQ(cpu().reg(2), 3U);
}

TEST_F(Hooks, ExceptionHook) {
  load(program(0xDF00));  // svc #0 in place of movs.
  std::vector<unsigned> taken;
  cpu().on_exception([&](unsigned number, Cycle) { taken.push_back(number); });
  system().run(1000);
  EXPECT_EQ(taken, std::vector<unsigned>{11});
  EXPECT_EQ(cpu().reg(15), 0x60U);
}

TEST_F(Hooks, UnmappedAccessCanBeMappedAndRetried) {
  system().unmap_all(kCounter & ~0xFFFU, 0x1000);
  std::vector<AccessProblem::Kind> problems;
  Memory* added = nullptr;
  system().on_problem([&](const AccessProblem& problem) {
    problems.push_back(problem.kind);
    EXPECT_EQ(problem.addr, kCounter);
    EXPECT_TRUE(problem.write);
    EXPECT_EQ(problem.data, 1U);
    added = &system().add_device<Memory>(std::uint32_t{0x1000});
    system().map_all(kCounter & ~0xFFFU, 0x1000, *added);
    return Resolution::Retry;
  });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(problems, std::vector{AccessProblem::Kind::Unmapped});
  EXPECT_EQ(cpu().reg(2), 10U);  // Read back from the new memory, directly after the first.
}

TEST_F(Hooks, ForbiddenWriteCanBeIgnored) {
  system().protect_all(kCounter & ~0xFFFU, 0x1000, kPermitRead);
  int problems = 0;
  system().on_problem([&](const AccessProblem& problem) {
    EXPECT_EQ(problem.kind, AccessProblem::Kind::Forbidden);
    ++problems;
    return Resolution::Ignore;
  });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(problems, 10);
  EXPECT_EQ(cpu().reg(2), 0U);
}

TEST_F(Hooks, ForbiddenWriteFaults) {
  system().protect_all(kCounter & ~0xFFFU, 0x1000, kPermitRead);
  std::vector<unsigned> taken;
  cpu().on_exception([&](unsigned number, Cycle) { taken.push_back(number); });
  system().run(1000);
  EXPECT_EQ(taken, std::vector<unsigned>{3});
  EXPECT_EQ(cpu().reg(15), 0x60U);
  EXPECT_EQ(cpu().reg(1), 1U);
}

TEST_F(Hooks, ProtectSplitsRegions) {
  system().protect(board_.port(), 0x2000'0800, 0x400, kPermitRead);
  EXPECT_TRUE(system().mapped(board_.port(), 0x2000'0000, 0x800));
  // Unmap the middle, then the edges remain.
  system().unmap(board_.port(), 0x2000'0400, 0x800);
  EXPECT_FALSE(system().mapped(board_.port(), 0x2000'0400, 0x800));
  EXPECT_TRUE(system().mapped(board_.port(), 0x2000'0000, 0x400));
  EXPECT_TRUE(system().mapped(board_.port(), 0x2000'0C00, 4));
  std::array<std::uint8_t, 4> bytes{1, 2, 3, 4};
  EXPECT_TRUE(system().debug_write(board_.port(), 0x2000'0C00, bytes));
  EXPECT_FALSE(system().debug_write(board_.port(), 0x2000'0800, bytes));
}

TEST_F(Hooks, MapChangeDuringARun) {
  // After the fifth store, the counter's page is replaced by a device that reads as 99.
  system().add_access_hook(kCounter, kCounter + 4, kPermitWrite, [&](const HookedAccess& a) {
    if (a.data != 5) return;
    system().unmap_all(kCounter & ~0xFFFU, 0x1000);
    system().map_all(
        kCounter & ~0xFFFU, 0x1000,
        system().add_device<CallbackDevice>([](std::uint64_t, unsigned) { return 99; }, nullptr));
  });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_EQ(cpu().reg(2), 99U);
}

TEST(HostMemory, IsSharedWithTheHost) {
  GenericBoard board({});
  std::vector<std::uint8_t> host(0x1000);
  auto& memory = board.system().add_device<Memory>(std::span(host), Memory::Options{});
  board.system().unmap_all(kCounter & ~0xFFFU, 0x1000);
  board.system().map_all(kCounter & ~0xFFFU, 0x1000, memory);
  ASSERT_TRUE(board.system().debug_write(board.port(), 0, program()));
  board.reset();
  board.cpu().set_instruction_limit(kLoopInstructions);
  ASSERT_EQ(board.system().run(100'000), StopReason::Stopped);
  EXPECT_EQ(host[0x100], 10);
  EXPECT_THROW(Memory(std::span<std::uint8_t>(host.data(), 6), {}), std::invalid_argument);
}

TEST_F(Hooks, NonExecutablePageFaultsUnderDirectMemory) {
  // Remove execute permission from the page holding the code while keeping read permission.
  system().protect_all(0, 0x400, kPermitRead);
  std::vector<unsigned> taken;
  cpu().on_exception([&](unsigned number, Cycle) { taken.push_back(number); });
  system().run(200);
  // Vector fetch or instruction fetch from NX memory must fault rather than executing directly.
  EXPECT_TRUE(cpu().locked_up() || !taken.empty());
}

TEST_F(Hooks, FetchAccessHookFiresOnDirectMemory) {
  unsigned fetches = 0;
  system().add_access_hook(0x40, 0x80, kPermitExecute, [&](const HookedAccess& a) {
    if (a.instruction) ++fetches;
  });
  ASSERT_EQ(run_loop(), StopReason::Stopped);
  EXPECT_GT(fetches, 0U);
}

TEST_F(Hooks, CodeHookAndBreakpointWorkWithoutDirectMemory) {
  cpu().use_direct_memory(system().direct_memory(board_.port()), Cpu::Direct::None);
  unsigned hits = 0;
  cpu().add_code_hook(0x40, 0x44, [&](Addr) { ++hits; });
  cpu().add_breakpoint(kEnd);
  ASSERT_EQ(system().run(100'000), StopReason::Stopped);
  EXPECT_EQ(cpu().halt_reason(), Cpu::HaltReason::Breakpoint);
  EXPECT_EQ(cpu().reg(15), kEnd);
  EXPECT_GT(hits, 0U);
}

// Without direct memory the hooked instruction is fetched over the bus after its hooks run,
// and they must still run again each time the loop comes back to it.
TEST_F(Hooks, CodeHookRunsOnEveryPassWithoutDirectMemory) {
  for (const auto path : {Cpu::Direct::None, Cpu::Direct::Code, Cpu::Direct::CodeAndData}) {
    cpu().use_direct_memory(system().direct_memory(board_.port()), path);
    board_.reset();
    unsigned hits = 0;
    const auto id = cpu().add_code_hook(kLoop, kLoop + 2, [&](Addr) { ++hits; });
    EXPECT_EQ(run_loop(), StopReason::Stopped);
    EXPECT_EQ(hits, 10U) << static_cast<int>(path);
    cpu().remove_code_hook(id);
  }
}

TEST_F(Hooks, UnmappingCodeInsideHookFaultsInsteadOfRunningZero) {
  std::vector<unsigned> taken;
  cpu().on_exception([&](unsigned number, Cycle) { taken.push_back(number); });
  cpu().add_code_hook(0x42, 0x44, [&](Addr) { system().unmap_all(0, 0x400); });
  system().run(500);
  EXPECT_TRUE(cpu().locked_up() || !taken.empty());
}

}  // namespace
}  // namespace fluffy
