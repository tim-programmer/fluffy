// SPDX-License-Identifier: Apache-2.0
#include "core/cpu.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <memory>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/systick.hpp"
#include "system/system.hpp"

namespace fluffy {
namespace {

constexpr Addr kRam = 0x2000'0000;

TEST(Cpu, RejectsUnsupportedConfigurations) {
  EXPECT_THROW(Cpu({.type = CoreType::CortexM33}), std::invalid_argument);
  EXPECT_THROW(Cpu({.type = CoreType::CortexM0Plus, .fpu = true}), std::invalid_argument);
  EXPECT_THROW(Cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true}), std::invalid_argument);
  EXPECT_NO_THROW(Cpu({.type = CoreType::CortexM4, .dsp = true}));
}

TEST(Decoder, UndefinedEncodings) {
  for (const std::uint32_t op : {0xDE00U, 0xB100U, 0xB900U, 0xBA80U, 0xBF01U, 0xB400U, 0xBC00U}) {
    EXPECT_EQ(decode_v6m(op, 0).kind, OpKind::Undefined) << std::hex << op;
  }
  EXPECT_EQ(decode_v6m(0xF7F0, 0xA000).kind, OpKind::Undefined);  // UDF.W
  EXPECT_EQ(decode_v6m(0xF8D0, 0x0000).kind, OpKind::Undefined);  // LDR.W, Armv7-M only.
}

// Armv7-M runs every Armv6-M instruction the same way, but CPS, which can change FAULTMASK.
TEST(Decoder, V7mExtendsV6m) {
  for (std::uint32_t op = 0; op < 0xE800; ++op) {
    const Op v6 = decode_v6m(op, 0);
    if (v6.kind == OpKind::Undefined || (op & 0xFFE0) == 0xB660) continue;
    const Op v7 = decode_v7m(op, 0, true);
    EXPECT_EQ(std::memcmp(&v6, &v7, sizeof v6), 0) << std::hex << op;
  }
  for (const std::uint32_t op : {0xF000F800U, 0xF3EF8008U, 0xF3808808U, 0xF3BF8F4FU}) {
    const Op v6 = decode_v6m(op >> 16, op & 0xFFFF);
    const Op v7 = decode_v7m(op >> 16, op & 0xFFFF, true);
    EXPECT_EQ(v6.kind, v7.kind) << std::hex << op;
  }
}

TEST(Decoder, V7mEncodings) {
  const auto kind = [](std::uint32_t op, bool dsp = true) {
    return op > 0xFFFF ? decode_v7m(op >> 16, op & 0xFFFF, dsp).kind : decode_v7m(op, 0, dsp).kind;
  };
  EXPECT_EQ(kind(0xB100), OpKind::Cbz);
  EXPECT_EQ(kind(0xBF08), OpKind::It);
  EXPECT_EQ(kind(0xBFE4), OpKind::It);   // ITT AL
  EXPECT_EQ(kind(0xBFEC), OpKind::Udf);  // ITE AL would make an instruction NV.
  EXPECT_EQ(kind(0xBFF8), OpKind::Udf);  // IT NV
  EXPECT_EQ(kind(0xB671), OpKind::CpsV7);
  EXPECT_EQ(kind(0xF8D00000), OpKind::LoadW);     // ldr.w r0, [r0]
  EXPECT_EQ(kind(0xE9D0E100), OpKind::LoadDual);  // ldrd lr, r1, [r0]
  EXPECT_EQ(kind(0xE8D0F000), OpKind::Tbb);
  EXPECT_EQ(kind(0xFB90F0F1), OpKind::Sdiv);
  EXPECT_EQ(kind(0xEE000A10), OpKind::NoCoprocessor);  // vmov s0, r0
  EXPECT_EQ(kind(0xF7F0A000), OpKind::Udf);
  EXPECT_EQ(decode_v7m(0xF7F0, 0xA000, true).imm, 4U);
  EXPECT_EQ(decode_v7m(0xDE00, 0, true).imm, 2U);
  // DSP instructions need the DSP extension.
  EXPECT_EQ(kind(0xFA90F000), OpKind::Parallel);  // sadd8 r0, r0, r0
  EXPECT_EQ(kind(0xFA90F000, false), OpKind::Udf);
  EXPECT_EQ(kind(0xFB10F000), OpKind::DspMul);  // smulbb r0, r0, r0
  EXPECT_EQ(kind(0xFB10F000, false), OpKind::Udf);
  // UNPREDICTABLE uses of the PC are undefined. LR is fine, and SP in data processing is
  // used as written.
  EXPECT_EQ(kind(0xFB00FF01), OpKind::Udf);       // mul pc, r0, r1
  EXPECT_EQ(kind(0xFB00FE01), OpKind::MulW);      // mul lr, r0, r1
  EXPECT_EQ(kind(0xEA4F0F00), OpKind::Udf);       // mov.w pc, r0
  EXPECT_EQ(kind(0xEA4F0D00), OpKind::MovShift);  // mov.w sp, r0
  EXPECT_EQ(kind(0xF1AD0D08), OpKind::SubImmW);   // sub.w sp, sp, #8
}

TEST(Decoder, BranchOffsets) {
  EXPECT_EQ(decode_v6m(0xE7FE, 0).imm, 0xFFFF'FFFCU);       // b .
  EXPECT_EQ(decode_v6m(0xF7FF, 0xFFFE).imm, 0xFFFF'FFFCU);  // bl .
  EXPECT_EQ(decode_v6m(0xF3FF, 0xD7FF).imm, 0x00FF'FFFEU);  // Furthest forward.
  EXPECT_EQ(decode_v6m(0xF400, 0xD000).imm, 0xFF00'0000U);  // Furthest back.
}

// The obvious implementation, stepped one cycle at a time.
struct TickingTimer {
  bool enabled = false, interrupt = false, flag = false, fired = false;
  std::uint32_t reload = 0, value = 0;
  void tick() {
    if (!enabled) return;
    if (value == 0) {
      value = reload;
    } else if (--value == 0) {
      flag = true;
      fired = fired || interrupt;
    }
  }
};

TEST(SysTick, MatchesATickingTimer) {
  std::mt19937 random(1);
  for (int run = 0; run < 200; ++run) {
    SysTick timer;
    timer.reset(0);
    TickingTimer model;
    bool fired = false;
    for (Cycle now = 0; now < 300; ++now) {
      if (now != 0) model.tick();
      if (random() % 4 != 0) continue;  // Only looked at now and then.
      fired = timer.update(now) || fired;
      ASSERT_EQ(fired, model.fired) << "run " << run << " cycle " << now;
      ASSERT_EQ(timer.current(now), model.value) << "run " << run << " cycle " << now;
      const auto value = static_cast<std::uint32_t>(random());
      switch (random() % 12) {
        case 0:
          timer.write_control(now, value & 3);
          model.enabled = (value & 1) != 0;
          model.interrupt = (value & 2) != 0;
          break;
        case 1:
          timer.write_reload(now, value % 20);
          model.reload = value % 20;
          break;
        case 2:
          timer.clear_current(now);
          model.value = 0;
          model.flag = false;
          break;
        case 3:
          ASSERT_EQ((timer.read_control() >> 16) != 0, model.flag);
          model.flag = false;
          break;
        default:
          break;
      }
    }
  }
}

struct Outcome {
  std::vector<std::uint8_t> ram;
  std::vector<std::uint32_t> registers;
  std::vector<Cycle> cycles;
  bool operator==(const Outcome&) const = default;
};

// Cores running random code from shared, contended RAM. They overwrite each other's data and
// sometimes code, and take SysTick interrupts and faults.
Outcome run_cores(unsigned seed, std::size_t count, bool direct, Cycle slice,
                  CoreType type = CoreType::CortexM0Plus) {
  constexpr std::uint32_t kSize = 8192;
  std::mt19937 random(seed);
  std::vector<std::uint8_t> image(kSize);
  for (std::uint8_t& byte : image) byte = static_cast<std::uint8_t>(random());
  const auto put = [&](std::uint32_t at, const auto& words) {
    std::memcpy(image.data() + at, words.data(), words.size() * sizeof words[0]);
  };
  std::vector<std::unique_ptr<Cpu>> cpus;
  System system;
  for (std::size_t i = 0; i < count; ++i) {
    const auto base = static_cast<std::uint32_t>(i) * 2048;
    const std::uint32_t code = kRam + base + 0x100;
    std::array<std::uint32_t, 16> vectors{};
    vectors.fill(code | 1);  // Every exception starts the code again.
    vectors[0] = kRam + kSize - base;
    put(base, vectors);
    std::vector<std::uint16_t> ops{
        0x4E03, 0x4D03,  // ldr r6, [pc, #12]; ldr r5, [pc, #12]
        0x2407, 0x612C,  // movs r4, #7; str r4, [r5, #16]: starts SysTick.
        0x616C, 0x61AC,  // str r4, [r5, #20]; str r4, [r5, #24]
        0x466F, 0xE003,  // mov r7, sp; b past the literals.
    };
    const std::array<std::uint32_t, 2> literals{kRam + 4096, 0xE000'E000};
    for (const std::uint32_t literal : literals) {
      ops.push_back(static_cast<std::uint16_t>(literal));
      ops.push_back(static_cast<std::uint16_t>(literal >> 16));
    }
    ops.push_back(0xBF00);
    for (int n = 0; n < 60; ++n) {
      const std::uint32_t pick = static_cast<std::uint32_t>(random());
      const std::uint32_t offset = pick >> 8 & 31;
      const std::uint32_t reg = pick >> 16 & 3;
      switch (pick % 10) {
        // Slow on some cores, which leaves the others time to run ahead.
        case 8:
        case 9:
          ops.push_back(static_cast<std::uint16_t>(0x4340 | reg << 3 | (reg ^ 1)));
          break;
        case 0:
          ops.push_back(static_cast<std::uint16_t>(0x6030 | offset << 6 | reg));
          break;
        case 1:
          ops.push_back(static_cast<std::uint16_t>(0x6830 | offset << 6 | reg));
          break;
        case 2:
          ops.push_back(static_cast<std::uint16_t>(0x7030 | offset << 6 | reg));
          break;
        case 3:
          ops.push_back(static_cast<std::uint16_t>(0x1800 | reg << 6 | reg << 3 | (reg ^ 1)));
          break;
        case 4:
          ops.push_back(0xB40F);
          ops.push_back(0xBC0F);
          break;  // push, then pop.
        case 5:
          ops.push_back(static_cast<std::uint16_t>(0xD000 | offset << 4 | 1));
          break;
        case 6:
          ops.push_back(static_cast<std::uint16_t>(0x3000 | reg << 8 | offset));
          break;
        default:
          ops.push_back(static_cast<std::uint16_t>(pick % 64 == 7 ? 0xDE00 : 0xC60F));
          break;
      }
    }
    // Back to the start, now and then through a different alignment.
    ops.push_back(static_cast<std::uint16_t>(0xE000 | ((0x800 - ops.size() - 2) & 0x7FF)));
    put(base + 0x100, ops);
    const bool m0plus = type == CoreType::CortexM0Plus;
    cpus.push_back(std::make_unique<Cpu>(CoreConfig{.type = type,
                                                    .dsp = !m0plus,
                                                    .slow_multiplier = m0plus && i % 2 == 1,
                                                    .vector_table = kRam + base}));
    const PortId port =
        system.add_master(*cpus.back(), {.priority = seed % 3 == 0 ? unsigned(i) : 0});
    cpus.back()->connect({.wake = [&system, port] { system.wake(port); },
                          .breakpoint = {},
                          .system_reset = {},
                          .send_event = {}});
    cpus.back()->use_direct_memory(system.direct_memory(port),
                                   direct ? Cpu::Direct::CodeAndData : Cpu::Direct::Code);
  }
  system.map_all(kRam, kSize,
                 system.add_device<Memory>(kSize, Memory::Options{.wait_states = seed % 3}));
  EXPECT_TRUE(system.debug_write(PortId{0}, kRam, image));
  // Random code soon locks up, so reset everything now and then.
  Event restart([&] {
    for (std::size_t i = 0; i < count; ++i) {
      system.hold(PortId{i});
      system.release(PortId{i});
    }
    system.schedule(restart, 700);
  });
  system.schedule(restart, 700);
  constexpr Cycle kEnd = 20'000;
  for (Cycle at = slice; slice != 0 && at < kEnd; at += slice) system.run(at);
  system.run(kEnd);

  Outcome outcome{.ram = std::vector<std::uint8_t>(kSize), .registers = {}, .cycles = {}};
  EXPECT_TRUE(system.debug_read(PortId{0}, kRam, outcome.ram));
  for (const auto& cpu : cpus) {
    for (unsigned r = 0; r < 16; ++r) outcome.registers.push_back(cpu->reg(r));
    outcome.registers.push_back(cpu->xpsr());
    outcome.cycles.push_back(cpu->instructions());
  }
  return outcome;
}

// An instruction fetched over the bus must be dropped if an interrupt is taken first. The
// loop counts in r4 and r5, since returning from the handler would restore r0 to r3.
TEST(Cpu, InterruptBetweenFetchAndExecution) {
  for (std::uint32_t period = 60; period < 260; ++period) {
    const std::array<std::uint16_t, 16> code{
        0x4905, 0x2207,  // ldr r1, [pc, #20]; movs r2, #7
        0x614B, 0x618B,  // str r3, [r1, #20]; str r3, [r1, #24]. r3 is the period.
        0x610A, 0x2400,  // str r2, [r1, #16]; movs r4, #0
        0x25C8, 0x3401,  // movs r5, #200; loop: adds r4, #1
        0x3D01, 0xD1FC,  // subs r5, #1; bne loop
        0xE7FE, 0xBF00,  // b .
        0xE000, 0xE000,  // The base address of SysTick's page.
        0x3701, 0x4770,  // The handler: adds r7, #1; bx lr
    };
    std::array<std::uint32_t, 16> vectors{};
    vectors[0] = kRam + 0x1000;
    vectors[1] = kRam + 0x101;
    vectors[15] = kRam + 0x100 + 28 + 1;
    std::vector<std::uint8_t> image(0x1000);
    std::memcpy(image.data(), vectors.data(), sizeof vectors);
    std::memcpy(image.data() + 0x100, code.data(), sizeof code);

    Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = kRam});
    System system;
    const PortId port = system.add_master(cpu);
    system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
    ASSERT_TRUE(system.debug_write(port, kRam, image));
    cpu.set_reg(3, period);
    system.run(10'000);
    EXPECT_EQ(cpu.reg(4), 200U) << "period " << period;
    EXPECT_GT(cpu.reg(7), 10U) << "period " << period;
  }
}

// Raises an interrupt line in cycle `at`. Returns how long the handler takes to start, and
// the value of r4 when it does.
std::pair<Cycle, std::uint32_t> interrupt_at(Cycle at, const std::vector<std::uint16_t>& code,
                                             Cpu::Direct path) {
  std::array<std::uint32_t, 17> vectors{};
  vectors[0] = kRam + 0x1000;
  vectors[1] = kRam + 0x101;
  vectors[16] = kRam + 0x201;
  const std::uint16_t handler = 0xBE00;  // bkpt #0
  std::vector<std::uint8_t> image(0x1000);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 0x100, code.data(), code.size() * 2);
  std::memcpy(image.data() + 0x200, &handler, sizeof handler);

  Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = kRam});
  System system;
  const PortId port = system.add_master(cpu);
  system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
  EXPECT_TRUE(system.debug_write(port, kRam, image));
  cpu.use_direct_memory(system.direct_memory(port), path);
  Cycle entered = 0;
  cpu.connect({.wake = [&] { system.wake(port); },
               .breakpoint =
                   [&](std::uint32_t) {
                     entered = system.now();
                     system.stop();
                     return true;
                   },
               .system_reset = {},
               .send_event = {}});
  Event raise([&] { cpu.set_irq(0, true, system.now()); });
  system.schedule(raise, at);
  EXPECT_EQ(system.run(10'000), StopReason::Stopped);
  return {entered - at, cpu.reg(4)};
}

// The RP2040 takes the same time whatever it was running.
TEST(Cpu, InterruptLatencyIsConstant) {
  const std::vector<std::uint16_t> code{
      0x21E1, 0x0609,  // movs r1, #0xE1; lsls r1, r1, #24
      0x2201, 0x4668,  // movs r2, #1; mov r0, sp
      0x3840, 0x4B04,  // subs r0, #64; ldr r3, [pc, #16]: 0xE000E100
      0x601A, 0xB41F,  // str r2, [r3]: enables IRQ 0. loop: push {r0-r4}
      0xBC1F, 0x6805,  // pop {r0-r4}; ldr r5, [r0]
      0xF3EF, 0x8608,  // mrs r6, msp
      0x4355, 0xE7F8,  // muls r5, r2; b loop
      0xE100, 0xE000,
  };
  for (const auto path : {Cpu::Direct::Code, Cpu::Direct::CodeAndData}) {
    const Cycle latency = interrupt_at(200, code, path).first;
    for (Cycle at = 201; at < 280; ++at) {
      EXPECT_EQ(interrupt_at(at, code, path).first, latency) << "at " << at;
    }
  }
}

// A core that wakes must run the handler before the instruction after WFI.
TEST(Cpu, InterruptIsTakenBeforeLeavingSleep) {
  const std::vector<std::uint16_t> code{
      0x2201, 0x4B02,  // movs r2, #1; ldr r3, [pc, #8]: 0xE000E100
      0x601A, 0x2400,  // str r2, [r3]; movs r4, #0
      0xBF30, 0x3401,  // wfi; adds r4, #1
      0xE100, 0xE000,
  };
  for (const auto path : {Cpu::Direct::None, Cpu::Direct::Code, Cpu::Direct::CodeAndData}) {
    EXPECT_EQ(interrupt_at(200, code, path).second, 0U);
  }
}

TEST(Cpu, DirectMemoryGivesTheSameResultsAsTheBus) {
  for (unsigned seed = 0; seed < 60; ++seed) {
    for (const std::size_t cores : {1U, 2U, 3U}) {
      const Outcome reference = run_cores(seed, cores, false, 0);
      EXPECT_GT(reference.cycles[0], 100U);
      EXPECT_TRUE(run_cores(seed, cores, true, 0) == reference) << seed << " on " << cores;
      EXPECT_TRUE(run_cores(seed, cores, true, 13) == reference) << seed << " on " << cores;
      EXPECT_TRUE(run_cores(seed, cores, false, 13) == reference) << seed << " on " << cores;
    }
  }
}

TEST(Cpu, DirectMemoryGivesTheSameResultsAsTheBusOnM4) {
  constexpr CoreType kM4 = CoreType::CortexM4;
  for (unsigned seed = 0; seed < 30; ++seed) {
    for (const std::size_t cores : {1U, 2U}) {
      const Outcome reference = run_cores(seed, cores, false, 0, kM4);
      EXPECT_GT(reference.cycles[0], 100U);
      EXPECT_TRUE(run_cores(seed, cores, true, 0, kM4) == reference) << seed << " on " << cores;
      EXPECT_TRUE(run_cores(seed, cores, true, 13, kM4) == reference) << seed << " on " << cores;
    }
  }
}

}  // namespace
}  // namespace fluffy
