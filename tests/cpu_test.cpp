// SPDX-License-Identifier: Apache-2.0
#include "core/cpu.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/coprocessor.hpp"
#include "core/mpu.hpp"
#include "core/nvic.hpp"
#include "core/systick.hpp"
#include "host/semihosting.hpp"
#include "system/callback_device.hpp"
#include "system/system.hpp"

namespace fluffy {
namespace {

constexpr Addr kRam = 0x2000'0000;

TEST(Cpu, RejectsUnsupportedConfigurations) {
  EXPECT_THROW(Cpu({.type = CoreType::CortexM4, .dsp = true, .coprocessors = 1}),
               std::invalid_argument);
  EXPECT_NO_THROW(Cpu({.type = CoreType::CortexM33, .mpu = true, .fpu = true, .dsp = true}));
  EXPECT_THROW(Cpu({.type = CoreType::CortexM0Plus, .fpu = true}), std::invalid_argument);
  EXPECT_NO_THROW(Cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true}));
  EXPECT_NO_THROW(Cpu({.type = CoreType::CortexM4, .dsp = true}));
}

TEST(Decoder, M7HasFpv5WithoutArmv8M) {
  // VSELEQ.F32 s0, s0, s0 and SG distinguish the three profiles.
  EXPECT_EQ(decode_v7m(0xFE00, 0x0A00, true, true).kind, OpKind::VUdf);
  EXPECT_EQ(decode_v7m(0xFE00, 0x0A00, true, true, false, true).kind, OpKind::VSel);
  EXPECT_EQ(decode_v7m(0xFE00, 0x0A00, true, true, true).kind, OpKind::VSel);
  EXPECT_NE(decode_v7m(0xE97F, 0xE97F, true, true, false, true).kind, OpKind::Sg);
  EXPECT_EQ(decode_v7m(0xE97F, 0xE97F, true, true, true).kind, OpKind::Sg);
}

TEST(Decoder, OnlyM7HasDoublePrecisionArithmetic) {
  // VADD.F64 D0,D1,D2. D16-D31 are absent in FPv5-D16.
  EXPECT_EQ(decode_v7m(0xee31, 0x0b02, true, true).kind, OpKind::VUdf);
  EXPECT_EQ(decode_v7m(0xee31, 0x0b02, true, true, true).kind, OpKind::VUdf);
  const auto op = decode_v7m(0xee31, 0x0b02, true, true, false, true);
  EXPECT_EQ(op.kind, OpKind::VArith);
  EXPECT_EQ(op.a, kDouble);
  EXPECT_EQ(op.b, 2);
  EXPECT_EQ(op.c, 4);
  EXPECT_EQ(decode_v7m(0xee71, 0x0b02, true, true, false, true).kind, OpKind::VUdf);
  EXPECT_EQ(decode_v7m(0xee31, 0x0b82, true, true, false, true).kind, OpKind::VUdf);
  EXPECT_EQ(decode_v7m(0xee31, 0x0b22, true, true, false, true).kind, OpKind::VUdf);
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

// Floating-point encodings, as the GNU assembler makes them, with what each decodes to.
TEST(Decoder, FloatingPoint) {
  struct Case {
    std::uint32_t op;
    OpKind kind;
    std::uint8_t a, b, c;
    std::uint32_t imm;
  };
  const auto arith = [](FpOp f) { return static_cast<std::uint32_t>(f); };
  const auto cvt = [](CvtKind kind, std::uint32_t flags) {
    return static_cast<std::uint32_t>(kind) | flags;
  };
  const std::uint8_t wb = kWriteback;
  const std::uint8_t wb_db = kWriteback | kDecrement;
  const Case cases[] = {
      {0xEE710A21, OpKind::VArith, 1, 2, 3, arith(FpOp::Vadd)},      // vadd.f32 s1, s2, s3
      {0xEE70FA4F, OpKind::VArith, 31, 0, 30, arith(FpOp::Vsub)},    // vsub.f32 s31, s0, s30
      {0xEE222AC3, OpKind::VArith, 4, 5, 6, arith(FpOp::Vnmul)},     // vnmul.f32 s4, s5, s6
      {0xEEC43A24, OpKind::VArith, 7, 8, 9, arith(FpOp::Vdiv)},      // vdiv.f32 s7, s8, s9
      {0xEE955A86, OpKind::VArith, 10, 11, 12, arith(FpOp::Vfnms)},  // vfnms.f32 s10, s11, s12
      {0xEEFF6A08, OpKind::VMovImm, 13, 0, 0, 0xBFC00000},           // vmov.f32 s13, #-1.5
      {0xEEB07AE7, OpKind::VUnary, 14, 0, 15, 1},                    // vabs.f32 s14, s15
      {0xEEB18AE8, OpKind::VUnary, 16, 0, 17, 3},                    // vsqrt.f32 s16, s17
      {0xEEB39AE9, OpKind::VCvt, 18, 0, 19, cvt(CvtKind::ToHalf, kCvtUnsigned)},  // vcvtt.f16.f32
      {0xEEB5AAC0, OpKind::VCmp, 20, 0, 0, 3},  // vcmpe.f32 s20, #0
      {0xEEF8AA4B, OpKind::VCvt, 21, 0, 22,
       cvt(CvtKind::FromFixed, kCvtUnsigned | kCvtFpscrRounding)},  // vcvt.f32.u32 s21, s22
      {0xEEFDBA4C, OpKind::VCvt, 23, 0, 24,
       cvt(CvtKind::ToFixed, kCvtFpscrRounding)},  // vcvtr.s32.f32 s23, s24
      {0xEEFFCA66, OpKind::VCvt, 25, 0, 25,
       cvt(CvtKind::ToFixed, kCvtUnsigned | kCvt16 | 3U << kCvtFractionShift)},  // vcvt.u16.f32 #3
      {0xEEBADAC0, OpKind::VCvt, 26, 0, 26,
       cvt(CvtKind::FromFixed, 32U << kCvtFractionShift)},  // vcvt.f32.s32 s26, s26, #32
      {0xEE1D3A90, OpKind::VMovToCore, 3, 27, 0, 0},        // vmov r3, s27
      {0xEE0EEA10, OpKind::VMovFromCore, 28, 14, 0, 0},     // vmov s28, lr
      {0xEE2F2B10, OpKind::VMovFromCore, 31, 2, 0, 0},      // vmov.32 d15[1], r2
      {0xEEF1FA10, OpKind::VMrs, 15, 0, 0, 0},              // vmrs APSR_nzcv, fpscr
      {0xEEE1CA10, OpKind::VMsr, 0, 12, 0, 0},              // vmsr fpscr, r12
      {0xEC521A1F, OpKind::VMovPair, 1, 2, 30, 1},          // vmov r1, r2, s30, s31
      {0xEC454B13, OpKind::VMovPair, 4, 5, 6, 0},           // vmov d3, r4, r5
      {0xED56EAFF, OpKind::VLdr, 29, 6, 1, 0U - 1020},      // vldr s29, [r6, #-1020]
      {0xED8DFB02, OpKind::VStr, 30, 13, 2, 8},             // vstr d15, [sp, #8]
      {0xEDDF0A01, OpKind::VLdr, 1, 15, 1, 4},              // vldr s1, [pc, #4]
      {0xED2D8A10, OpKind::VStm, 16, 13, wb_db, 16},        // vpush {s16-s31}
      {0xECB00B20, OpKind::VLdm, 0, 0, wb, 32},             // vldmia r0!, {d0-d15}
      {0xED311A02, OpKind::VLdm, 2, 1, wb_db, 2},           // vldmdb r1!, {s2-s3}
  };
  for (const Case& x : cases) {
    const Op op = decode_v7m(x.op >> 16, x.op & 0xFFFF, true, true);
    EXPECT_EQ(op.kind, x.kind) << std::hex << x.op;
    EXPECT_EQ(op.a, x.a) << std::hex << x.op;
    EXPECT_EQ(op.b, x.b) << std::hex << x.op;
    EXPECT_EQ(op.c, x.c) << std::hex << x.op;
    EXPECT_EQ(op.imm, x.imm) << std::hex << x.op;
    // Without an FPU, every one is a missing coprocessor.
    EXPECT_EQ(decode_v7m(x.op >> 16, x.op & 0xFFFF, true).kind, OpKind::NoCoprocessor);
  }
  // Undefined: double precision, a store based on the PC, a list past S31, too many fraction
  // bits, and the SP as a core register.
  for (const std::uint32_t op :
       {0xEE310B02U, 0xED8F0A00U, 0xECD0FA02U, 0xEEFFCA68U, 0xEE10DA10U, 0xEEF1DA10U}) {
    EXPECT_EQ(decode_v7m(op >> 16, op & 0xFFFF, true, true).kind, OpKind::VUdf) << std::hex << op;
  }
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
                          .lockup = {},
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

// Direct memory with the requests a core makes while it runs counted, or refused, so that each
// goes through System::run().
class CountedRequests final : public DirectMemory {
 public:
  CountedRequests(DirectMemory& memory, bool refused) : memory_(memory), refused_(refused) {}
  DirectWindow window(Addr addr) override { return memory_.window(addr); }
  bool fetches_take_time(bool contended) override { return memory_.fetches_take_time(contended); }
  std::optional<Cycle> request(const BusRequest& request, Cycle at) override {
    if (refused_) return std::nullopt;
    const std::optional<Cycle> next = memory_.request(request, at);
    granted += next.has_value() ? 1U : 0U;
    return next;
  }
  std::uint64_t granted = 0;

 private:
  DirectMemory& memory_;
  bool refused_;
};

struct DeviceRun {
  std::vector<std::uint64_t> log;  // What the device saw and when, where runs stopped, and results.
  std::uint64_t accesses = 0, granted = 0;
};

// Cores running random code that uses a device whose callbacks do all that they may.
DeviceRun run_with_device(unsigned seed, std::size_t count, CoreType type, Cycle slice,
                          bool refused) {
  constexpr std::uint32_t kSize = 8192;
  constexpr Addr kDevice = 0x4000'0000;
  std::mt19937 random(seed);
  std::vector<std::uint8_t> image(kSize);
  const auto put = [&](std::uint32_t at, const auto& words) {
    std::memcpy(image.data() + at, words.data(), words.size() * sizeof words[0]);
  };
  DeviceRun result;
  std::vector<std::unique_ptr<Cpu>> cpus;
  std::vector<std::unique_ptr<CountedRequests>> memories;
  System system;
  for (std::size_t i = 0; i < count; ++i) {
    const auto base = static_cast<std::uint32_t>(i) * 2048;
    std::array<std::uint32_t, 32> vectors{};
    vectors.fill((kRam + base + 0x100) | 1);  // Every exception starts the code again.
    vectors[0] = kRam + kSize - base;
    put(base, vectors);
    std::vector<std::uint16_t> ops{
        0x4E03, 0x4D04,  // ldr r6, [pc, #12]; ldr r5, [pc, #16]
        0x2301, 0x602B,  // movs r3, #1; str r3, [r5]: enables IRQ 0.
        0x466F, 0xE005,  // mov r7, sp; b past the literals.
        0xBF00, 0xBF00, 0x0000, 0x4000, 0xE100, 0xE000,
    };
    for (int n = 0; n < 60; ++n) {
      const auto pick = static_cast<std::uint32_t>(random());
      const std::uint32_t offset = pick >> 8 & 31;
      const std::uint32_t reg = pick >> 16 & 3;
      const std::array<std::uint32_t, 11> choices{
          0x6030 | offset << 6 | reg,  // str reg, [r6, #offset]
          0x6830 | offset << 6 | reg,  // ldr
          0x7030 | offset << 6 | reg,  // strb
          0x8830 | offset << 6 | reg,  // ldrh
          0xCE0F,                      // ldmia r6!, {r0-r3}
          0xC60F,                      // stmia r6!, {r0-r3}
          pick % 3 == 0   ? 0xBF30U
          : pick % 3 == 1 ? 0xBF40U
                          : 0x9000 | reg << 8,           // wfi, sev or str reg, [sp]
          0x1800 | reg << 6 | reg << 3 | (reg ^ 1),      // adds
          0xD000 | (pick >> 20 & 1) << 8 | offset >> 2,  // beq or bne
          0x3000 | reg << 8 | offset,                    // adds reg, #offset
          0x4770,  // bx lr, which can return from an exception
      };
      ops.push_back(static_cast<std::uint16_t>(choices[pick % choices.size()]));
    }
    ops.push_back(static_cast<std::uint16_t>(0xE000 | ((0x800 - ops.size() - 2) & 0x7FF)));
    put(base + 0x100, ops);
    cpus.push_back(std::make_unique<Cpu>(CoreConfig{
        .type = type, .dsp = type != CoreType::CortexM0Plus, .vector_table = kRam + base}));
    const PortId port = system.add_master(*cpus.back());
    cpus.back()->connect({.wake = [&system, port] { system.wake(port); },
                          .breakpoint = {},
                          .system_reset = {},
                          .lockup = {},
                          .send_event =
                              [&cpus, &system, i] {
                                for (std::size_t other = 0; other < cpus.size(); ++other) {
                                  if (other != i) cpus[other]->receive_event(system.now());
                                }
                              }});
    memories.push_back(std::make_unique<CountedRequests>(system.direct_memory(port), refused));
    cpus.back()->use_direct_memory(*memories.back());
  }
  system.map_all(kRam, kSize, system.add_device<Memory>(kSize));

  bool level = false;
  const auto raise = [&](std::size_t core) {
    level = !level;
    result.log.push_back(system.now());
    cpus[core]->set_irq(0, level, system.now());
  };
  struct Context {
    const decltype(raise)& act;
  } context{raise};
  constexpr auto alarm = +[](void* of) { static_cast<Context*>(of)->act(0); };
  Event later([&] { raise(0); });
  // A hook acts before the instruction that it is on, which then runs all the same.
  const auto hook = [&](Addr pc) {
    result.log.insert(result.log.end(), {system.now(), pc});
    const auto pick = static_cast<std::uint32_t>(random());
    switch (pick % 16) {
      case 0:
        system.stop();
        break;
      case 1:
        system.schedule(later, 1);
        break;
      case 2:
        system.set_alarm(system.now(), alarm, &context);
        break;
      case 3:  // Until all are restarted.
        system.hold(PortId{(pc - kRam) / 2048});
        break;
      default:
        break;
    }
  };
  for (std::size_t i = 0; i < count; ++i) {
    const Addr begin = kRam + static_cast<Addr>(i * 2048 + 0x118 + random() % 50 * 2);
    if (seed % 2 != 0) cpus[i]->add_code_hook(begin, begin + 20, hook);
  }
  const auto access = [&](const BusRequest& request) {
    ++result.accesses;
    result.log.insert(result.log.end(), {system.now(), request.addr, request.data, request.master,
                                         cpus[request.master]->current_instruction()});
    const auto pick = static_cast<std::uint32_t>(random());
    const std::size_t core = (pick >> 8) % count;
    const Cycle delay = 1 + (pick >> 12) % 30;
    switch (pick % 32) {
      case 0:
      case 1:
      case 2:
        raise(core);
        break;
      case 3:
      case 4:
        system.schedule(later, delay);
        break;
      case 5:
      case 6:
        system.set_alarm(system.now() + delay, alarm, &context);
        break;
      case 7:
        system.stop();
        break;
      case 8:
        cpus[core]->halt();
        break;
      case 9: {  // Something for the next pass, or for the next instruction.
        const std::array<std::uint8_t, 2> op{static_cast<std::uint8_t>(pick >> 20), 0x32};
        const std::uint32_t offset = (request.master * 2048) + 0x118 + (pick >> 12) % 60 * 2;
        EXPECT_TRUE(system.debug_write(PortId{0}, kRam + offset, op));
        break;
      }
      case 10:
        // Every core forgets what it knows of the map, and how long fetches take can change.
        system.set_slice(pick >> 31 != 0 ? slice : 0);
        break;
      case 12:
        cpus[core]->set_instruction_limit(cpus[core]->instructions() + delay);
        break;
      case 11:
        if (pick >> 28 != 0) break;
        system.hold(PortId{core});
        system.release(PortId{core});
        break;
      default:
        break;
    }
    return DeviceResponse{.data = static_cast<std::uint32_t>(random()),
                          .fault = pick >> 20 == 0,
                          .wait_states = pick >> 30 == 0 ? pick >> 24 & 15 : 0};
  };
  system.map_all(kDevice, 0x4000, system.add_device<CallbackDevice>(access));
  system.set_slice(slice);
  EXPECT_TRUE(system.debug_write(PortId{0}, kRam, image));
  // The code can sleep for good, or lock up.
  Event restart([&] {
    for (std::size_t i = 0; i < count; ++i) {
      system.hold(PortId{i});
      system.release(PortId{i});
    }
    system.schedule(restart, 3000);
  });
  system.schedule(restart, 3000);
  constexpr Cycle kEnd = 12'000;
  while (system.now() < kEnd) {
    const StopReason reason = system.run(kEnd);
    result.log.insert(result.log.end(), {system.now(), static_cast<std::uint64_t>(reason)});
  }
  for (std::size_t i = 0; i < count; ++i) {
    for (unsigned r = 0; r < 16; ++r) result.log.push_back(cpus[i]->reg(r));
    result.log.insert(result.log.end(), {cpus[i]->xpsr(), cpus[i]->instructions()});
    result.granted += memories[i]->granted;
  }
  std::vector<std::uint8_t> ram(kSize);
  EXPECT_TRUE(system.debug_read(PortId{0}, kRam, ram));
  result.log.insert(result.log.end(), ram.begin(), ram.end());
  result.log.push_back(system.bus_accesses());
  return result;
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
               .lockup = {},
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

// A core that gives up restoring registers for an interrupt goes on from where it is, even if
// the interrupt was ready long before the word that it was loading arrived.
TEST(Cpu, InterruptDuringASlowExceptionReturnDoesNotTurnTimeBack) {
  constexpr Addr kVectors = 0x4000'0000, kStack = 0x2010'0000;
  constexpr std::uint32_t kWaits = 12;
  const std::array<std::uint16_t, 10> code{
      0x2003, 0x4901, 0x6008, 0xE7FE,  // movs r0, #3; ldr r1, ISER; str r0, [r1]; b .
      0xE100, 0xE000, 0x4770, 0xBF00,  // The handler: bx lr
  };
  for (Cycle after = 1; after < 400; ++after) {
    SCOPED_TRACE(after);
    Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = kVectors});
    System system;
    const PortId port = system.add_master(cpu);
    system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
    std::array<std::uint32_t, 0x400> stack{};
    Cycle stacked = 0;  // When the last access to the stack ends.
    system.map(port, kStack, sizeof stack,
               system.add_device<CallbackDevice>(
                   [&](std::uint64_t offset, unsigned) {
                     stacked = system.now() + 1 + kWaits;
                     return stack[offset / 4];
                   },
                   [&](std::uint64_t offset, unsigned, std::uint64_t value) {
                     stacked = system.now() + 1 + kWaits;
                     stack[offset / 4] = static_cast<std::uint32_t>(value);
                   },
                   kWaits));
    unsigned vectors = 0;
    system.map(
        port, kVectors, 0x100,
        system.add_device<CallbackDevice>(
            [&](std::uint64_t offset, unsigned) -> std::uint64_t {
              ++vectors;
              EXPECT_GE(system.now(), stacked);
              return offset == 0 ? kStack + sizeof stack : offset == 4 ? kRam + 1 : kRam + 13;
            },
            nullptr));
    std::vector<std::uint8_t> image(sizeof code);
    std::memcpy(image.data(), code.data(), sizeof code);
    ASSERT_TRUE(system.debug_write(port, kRam, image));
    const auto pulse = [&](unsigned irq) {
      cpu.set_irq(irq, true, system.now());
      cpu.set_irq(irq, false, system.now());
    };
    Event first([&] { pulse(0); }), second([&] { pulse(1); });
    system.schedule(first, 100);
    system.schedule(second, 100 + after);
    system.run(2000);
    EXPECT_EQ(vectors, 4U);  // Two at reset.
  }
}

Cycle cycles_to_bkpt(CoreType type, std::vector<std::uint16_t> code) {
  code.push_back(0xBE00);  // bkpt #0
  std::array<std::uint32_t, 2> vectors{kRam + 0x1000, kRam + 0x101};
  std::vector<std::uint8_t> image(0x1000);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 0x100, code.data(), code.size() * 2);
  Cpu cpu({.type = type, .fpu = true, .dsp = true, .vector_table = kRam});
  System system;
  const PortId port = system.add_master(cpu);
  system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
  EXPECT_TRUE(system.debug_write(port, kRam, image));
  cpu.use_direct_memory(system.direct_memory(port), Cpu::Direct::CodeAndData);
  Cycle stopped = 0;
  cpu.connect({.wake = [&] { system.wake(port); },
               .breakpoint =
                   [&](std::uint32_t) {
                     stopped = system.now();
                     system.stop();
                     return true;
                   },
               .system_reset = {},
               .lockup = {},
               .send_event = {}});
  EXPECT_EQ(system.run(10'000), StopReason::Stopped);
  return stopped;
}

TEST(Cpu, M33ConditionalBranchToFallThrough) {
  // Even when both paths reach the same PC, a taken branch refills the pipeline.
  // MOVS sets Z and can pair with the narrow branch when it is not taken.
  constexpr CoreType m33 = CoreType::CortexM33;
  EXPECT_EQ(cycles_to_bkpt(m33, {0x2000, 0xD0FF}),  // movs r0,#0; beq.n next
            cycles_to_bkpt(m33, {0x2001, 0xD0FF}) + 2);
  EXPECT_EQ(cycles_to_bkpt(m33, {0x2001, 0xD1FF}),  // movs r0,#1; bne.n next
            cycles_to_bkpt(m33, {0x2000, 0xD1FF}) + 2);
  EXPECT_EQ(cycles_to_bkpt(m33, {0x2000, 0xF000, 0x8000}),  // movs r0,#0; beq.w next
            cycles_to_bkpt(m33, {0x2001, 0xF000, 0x8000}) + 1);
}

// Runs `count` copies of an instruction on a Cortex-M4 with an FPU, after code that enables
// the FPU, and returns the cycles taken until a BKPT after them.
Cycle m4f_cycles(std::uint32_t instruction, unsigned count) {
  std::vector<std::uint16_t> code{
      0xF64E, 0x5088, 0xF2CE, 0x0000,  // movw r0, #0xED88; movt r0, #0xE000: CPACR
      0xF44F, 0x0170, 0x6001,          // mov.w r1, #0x00F00000; str r1, [r0]
      0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F,  // dsb; isb
      0xF1AD, 0x0640,                  // sub.w r6, sp, #64
      0xBF00,                          // nop, so that what follows is word-aligned
  };
  for (unsigned i = 0; i < count; ++i) {
    code.push_back(static_cast<std::uint16_t>(instruction >> 16));
    code.push_back(static_cast<std::uint16_t>(instruction));
  }
  return cycles_to_bkpt(CoreType::CortexM4, std::move(code));
}

// Cycles for FPU instructions in a row with nothing to wait for, as measured on an nRF52840.
// A VDIV keeps the FPU busy for 14 cycles, so the next one waits that long.
TEST(Cpu, FloatingPointTiming) {
  const struct {
    std::uint32_t op;
    Cycle cycles;
  } cases[] = {
      {0xEE300A81, 1},   // vadd.f32 s0, s1, s2
      {0xEE000A81, 3},   // vmla.f32 s0, s1, s2
      {0xEEA00A81, 3},   // vfma.f32 s0, s1, s2
      {0xEE800A81, 14},  // vdiv.f32 s0, s1, s2
      {0xEEB10AE0, 14},  // vsqrt.f32 s0, s1
      {0xEC521A12, 2},   // vmov r1, r2, s4, s5
      {0xEE001A10, 1},   // vmov s0, r1
      {0xEDD61A00, 1},   // vldr s3, [r6]: each overlaps the last
      {0xEDC61A00, 1},   // vstr s3, [r6]
      {0xED2D0A04, 5},   // vpush {s0-s3}
  };
  // One copy against five, so that what happens once, such as the first floating-point
  // instruction starting a context, cancels out.
  for (const auto& x : cases) {
    EXPECT_EQ(m4f_cycles(x.op, 5) - m4f_cycles(x.op, 1), 4 * x.cycles) << std::hex << x.op;
  }
  // What happens once.
  EXPECT_EQ(m4f_cycles(0xEE300A81, 1) - m4f_cycles(0, 0), 1U);
}

// A coprocessor that notes what it is given. MRC reads 0x1234; CX2 gives n + imm and holds
// the core for 4 more cycles.
struct NotingCoprocessor final : Coprocessor {
  bool execute(CoprocessorCall& call) override {
    calls.push_back(call);
    if (call.kind == CoprocessorCall::Kind::Mrc) call.d = 0x1234;
    if (call.kind == CoprocessorCall::Kind::Cx2) {
      call.d = call.n + call.imm;
      call.stall = 4;
    }
    return call.kind != CoprocessorCall::Kind::Cdp;
  }
  void reset() override { ++resets; }
  std::vector<CoprocessorCall> calls;
  unsigned resets = 0;
};

TEST(Cpu, Coprocessors) {
  // Coprocessor 1 on the interface, and coprocessor 2 for custom instructions.
  Cpu cpu({.type = CoreType::CortexM33, .coprocessors = 6, .custom_instructions = 4,
           .vector_table = kRam});
  EXPECT_THROW(cpu.attach(3, nullptr), std::invalid_argument);
  NotingCoprocessor one;
  NotingCoprocessor two;
  cpu.attach(1, &one);
  cpu.attach(2, &two);
  const std::vector<std::uint16_t> code{
      0xF64E, 0x5088, 0xF2CE, 0x0000,  // movw r0, #0xED88; movt r0, #0xE000: CPACR
      0x213C, 0x6001,                  // movs r1, #0x3C; str r1, [r0]: coprocessors 1 and 2
      0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F,  // dsb; isb
      0x2205,                          // movs r2, #5
      0xEE43, 0x2134,                  // mcr p1, 2, r2, c3, c4, 1
      0xEE10, 0x3110,                  // mrc p1, 0, r3, c0, c0, 0
      0xEE42, 0x4209,                  // cx2 p2, r4, r2, #9
      0xBE00,                          // bkpt #0
  };
  std::array<std::uint32_t, 2> vectors{kRam + 0x1000, kRam + 0x101};
  std::vector<std::uint8_t> image(0x1000);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 0x100, code.data(), code.size() * 2);
  System system;
  const PortId port = system.add_master(cpu);
  system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
  ASSERT_TRUE(system.debug_write(port, kRam, image));
  cpu.connect({.wake = {},
               .breakpoint =
                   [&](std::uint32_t) {
                     system.stop();
                     return true;
                   },
               .system_reset = {},
               .lockup = {},
               .send_event = {}});
  const unsigned resets = one.resets;
  cpu.reset(0);
  EXPECT_EQ(one.resets, resets + 1);
  ASSERT_EQ(system.run(10'000), StopReason::Stopped);

  ASSERT_EQ(one.calls.size(), 2U);
  const CoprocessorCall& mcr = one.calls[0];
  EXPECT_EQ(mcr.kind, CoprocessorCall::Kind::Mcr);
  EXPECT_EQ(mcr.number, 1);
  EXPECT_EQ(mcr.opc1, 2);
  EXPECT_EQ(mcr.crn, 3);
  EXPECT_EQ(mcr.crm, 4);
  EXPECT_EQ(mcr.opc2, 1);
  EXPECT_EQ(mcr.n, 5U);
  EXPECT_TRUE(mcr.secure);
  EXPECT_TRUE(mcr.privileged);
  EXPECT_EQ(one.calls[1].kind, CoprocessorCall::Kind::Mrc);
  EXPECT_EQ(cpu.reg(3), 0x1234U);
  ASSERT_EQ(two.calls.size(), 1U);
  EXPECT_EQ(two.calls[0].kind, CoprocessorCall::Kind::Cx2);
  EXPECT_EQ(two.calls[0].imm, 9U);
  EXPECT_EQ(cpu.reg(4), 14U);
}

// Armv8-M keeps CONTROL.SPSEL written in Handler mode, as an MCXN947 does, while SP stays MSP
// until the handler returns; the return then sets SPSEL from EXC_RETURN. Armv7-M ignores it.
// The M33 here has no Security extension, so its EXC_RETURN has ES and S clear.
TEST(Cpu, SpselWrittenInHandlerMode) {
  for (const CoreType type : {CoreType::CortexM33, CoreType::CortexM4}) {
    Cpu cpu({.type = type, .dsp = type == CoreType::CortexM4, .vector_table = kRam});
    const std::vector<std::uint16_t> code{
        0xDF00,                          // svc #0
        0xF3EF, 0x8514,                  // mrs r5, control
        0xBE00,                          // bkpt #0
        0xF3EF, 0x8114,                  // handler: mrs r1, control
        0xF041, 0x0102,                  // orr r1, r1, #2
        0xF381, 0x8814,                  // msr control, r1
        0xF3BF, 0x8F6F,                  // isb
        0xF3EF, 0x8414,                  // mrs r4, control
        0x466E,                          // mov r6, sp
        0xF3EF, 0x8708,                  // mrs r7, msp
        0x4770,                          // bx lr
    };
    std::array<std::uint32_t, 12> vectors{kRam + 0x1000, kRam + 0x101};
    vectors[11] = kRam + 0x109;
    std::vector<std::uint8_t> image(0x1000);
    std::memcpy(image.data(), vectors.data(), sizeof vectors);
    std::memcpy(image.data() + 0x100, code.data(), code.size() * 2);
    System system;
    const PortId port = system.add_master(cpu);
    system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
    ASSERT_TRUE(system.debug_write(port, kRam, image));
    cpu.connect({.wake = {},
                 .breakpoint =
                     [&](std::uint32_t) {
                       system.stop();
                       return true;
                     },
                 .system_reset = {},
                 .lockup = {},
                 .send_event = {}});
    cpu.reset(0);
    ASSERT_EQ(system.run(10'000), StopReason::Stopped) << static_cast<int>(type);
    const bool v8 = type == CoreType::CortexM33;
    EXPECT_EQ(cpu.reg(4) & 2, v8 ? 2U : 0U) << "SPSEL in the handler";
    EXPECT_EQ(cpu.reg(6), cpu.reg(7)) << "SP is still MSP";
    EXPECT_EQ(cpu.reg(5) & 2, 0U) << "SPSEL in Thread mode, from EXC_RETURN";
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

TEST(Cpu, DirectMemoryGivesTheSameResultsAsTheBusOnThumb2Cores) {
  for (const auto type : {CoreType::CortexM4, CoreType::CortexM33, CoreType::CortexM7}) {
    SCOPED_TRACE(static_cast<int>(type));
    for (unsigned seed = 0; seed < 30; ++seed) {
      for (const std::size_t cores : {1U, 2U}) {
        const Outcome reference = run_cores(seed, cores, false, 0, type);
        EXPECT_GT(reference.cycles[0], 100U);
        EXPECT_TRUE(run_cores(seed, cores, true, 0, type) == reference) << seed << " on " << cores;
        EXPECT_TRUE(run_cores(seed, cores, true, 13, type) == reference) << seed << " on " << cores;
      }
    }
  }
}

// A core makes a request itself if System::run() would do nothing else first.
TEST(Cpu, RequestsMadeWhileRunningGiveTheSameResults) {
  for (const auto type :
       {CoreType::CortexM0Plus, CoreType::CortexM4, CoreType::CortexM33, CoreType::CortexM7}) {
    std::uint64_t accesses = 0, granted = 0;
    for (unsigned seed = 0; seed < 12; ++seed) {
      for (const std::size_t cores : {1U, 2U, 3U}) {
        for (const Cycle slice : {0U, 50U}) {
          SCOPED_TRACE(testing::Message() << "type " << static_cast<int>(type) << " seed " << seed
                                          << " cores " << cores << " slice " << slice);
          const DeviceRun reference = run_with_device(seed, cores, type, slice, true);
          const DeviceRun direct = run_with_device(seed, cores, type, slice, false);
          const auto [r, d] = std::ranges::mismatch(reference.log, direct.log);
          ASSERT_TRUE(r == reference.log.end() && d == direct.log.end())
              << "from entry " << r - reference.log.begin() << " of " << reference.log.size();
          accesses += direct.accesses;
          granted += direct.granted;
        }
      }
    }
    EXPECT_GT(granted * 3, accesses);
    RecordProperty("accesses", static_cast<int>(accesses));
    RecordProperty("granted", static_cast<int>(granted));
  }
}

// Whether a request is Secure is looked up again after the SAU changes.
TEST(Cpu, RequestsFollowTheSauAsItChanges) {
  const std::array<std::uint16_t, 20> code{
      0x4806, 0x4D07, 0x4907,          // ldr r0, the device; ldr r5, SAU_CTRL; ldr r1, RLAR's value
      0x6000,                          // str r0, [r0]: Secure without a region.
      0x60E8, 0x6129, 0x2201, 0x602A,  // SAU_RBAR = r0; SAU_RLAR = r1; SAU_CTRL = 1
      0x6000,                          // Non-secure.
      0x2200, 0x602A,                  // SAU_CTRL = 0
      0x6000, 0xE7FE, 0xBF00,          // Secure; b .
      0x0000, 0x4000, 0xEDD0, 0xE000, 0x0FE1, 0x4000,
  };
  const std::array<std::uint32_t, 2> vectors{kRam + 0x1000, kRam + 0x101};
  std::vector<std::uint8_t> image(0x1000);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 0x100, code.data(), sizeof code);
  Cpu cpu({.type = CoreType::CortexM33, .dsp = true, .trustzone = true, .vector_table = kRam});
  System system;
  const PortId port = system.add_master(cpu);
  cpu.use_direct_memory(system.direct_memory(port));
  std::vector<bool> secure;
  system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
  system.map(port, 0x4000'0000, 0x1000,
             system.add_device<CallbackDevice>([&](const BusRequest& request) {
               secure.push_back(request.secure);
               return DeviceResponse{};
             }));
  ASSERT_TRUE(system.debug_write(port, kRam, image));
  system.run(200);
  EXPECT_EQ(secure, (std::vector<bool>{true, false, true}));
}

TEST(Cpu, RejectsOutOfRangeDoubleAndPcThumb2Encodings) {
  // Each pair is a 32-bit Thumb-2 instruction that must decode as undefined rather than
  // indexing past Cpu::s_[32] or Cpu::regs_[15].
  const std::array<std::pair<std::uint16_t, std::uint16_t>, 4> bad_fp{{
      {0xEDDF, 0x1B00},  // VLDR D17, [PC, #0] (d_bit = 1)
      {0xED40, 0x1B00},  // VSTR D17, [R0, #0] (d_bit = 1)
      {0xEE01, 0x0B90},  // VMOV.32 D17[0], R0 (hw2 bit 7 = 1)
      {0xEC41, 0x0B31},  // VMOV D17, R0, R1 (hw2 bit 5 = 1)
  }};
  for (const auto& [hw1, hw2] : bad_fp) {
    const Op op = decode_v7m(hw1, hw2, /*dsp=*/true, /*fpu=*/true, /*v8=*/true);
    EXPECT_EQ(op.kind, OpKind::VUdf) << std::hex << hw1 << " " << hw2;
  }
  const std::array<std::pair<std::uint16_t, std::uint16_t>, 4> bad_core{{
      {0xEAC0, 0x0F00},  // PKHBT PC, R0, R0
      {0xEACF, 0x0000},  // PKHBT R0, PC, R0
      {0xF30F, 0x0007},  // SSAT R0, #8, PC
      {0xF3CF, 0x0007},  // UBFX R0, PC, #0, #8
  }};
  for (const auto& [hw1, hw2] : bad_core) {
    const Op op = decode_v7m(hw1, hw2, /*dsp=*/true, /*fpu=*/true, /*v8=*/true);
    EXPECT_EQ(op.kind, OpKind::Udf) << std::hex << hw1 << " " << hw2;
  }
}

TEST(Cpu, BitBandLoadToPcDoesNotReadPastRegs) {
  CoreConfig config{.type = CoreType::CortexM4, .dsp = true, .bitband = true};
  System system;
  Cpu cpu(config);
  const PortId port = system.add_master(cpu);
  auto& flash = system.add_device<Memory>(0x1000, Memory::Options{.writable = false});
  auto& ram = system.add_device<Memory>(0x1000);
  system.map_all(0, 0x1000, flash);
  system.map_all(0x2000'0000, 0x1000, ram);
  cpu.use_direct_memory(system.direct_memory(port), Cpu::Direct::CodeAndData);

  // Vector table: SP = 0x20001000, Reset = 0x41, HardFault = 0x61.
  // At 0x40: LDR.W R0, =0x22000000; LDR.W PC, [R0] -> reads bit-band alias (bit 0 = 1 -> 0x00000001).
  // Put a valid target at 0x00000001? No, bit-band returns 0 or 1; 0 clears T bit -> UsageFault/HardFault
  // after loading PC, which is fine as long as no OOB read of regs_[15] occurs under ASan.
  std::vector<std::uint8_t> image(0x80, 0);
  const auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(image.data() + off, &v, 4); };
  const auto put16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(image.data() + off, &v, 2); };
  put32(0x00, 0x2000'1000);
  put32(0x04, 0x41);
  put32(0x0C, 0x61);
  put16(0x40, 0x4802);  // ldr r0, [pc, #8] -> 0x4C
  put16(0x42, 0xF8D0);  // ldr.w pc, [r0, #0]
  put16(0x44, 0xF000);
  put16(0x46, 0xE7FE);  // b .
  put32(0x4C, 0x2200'0000);
  put16(0x60, 0xE7FE);  // HardFault: b .
  ASSERT_TRUE(system.debug_write(port, 0, image));
  cpu.reset(0);
  system.run(200);
  EXPECT_EQ(cpu.reg(15), 0x60U);
}

TEST(Cpu, SemihostingRespectsReadOnlyFlashAndWriteLengthCap) {
  System system;
  Cpu cpu({});
  const PortId port = system.add_master(cpu);
  auto& flash = system.add_device<Memory>(0x1000, Memory::Options{.writable = false});
  auto& ram = system.add_device<Memory>(0x1000);
  system.map_all(0, 0x1000, flash);
  system.map_all(kRam, 0x1000, ram);
  std::array<std::uint8_t, 16> sentinel{};
  sentinel.fill(0xAA);
  ASSERT_TRUE(system.debug_write(port, 0x100, sentinel));

  std::string out;
  Semihosting sh(system, [&](std::string_view s) { out.append(s); });
  // SYS_HEAPINFO pointing at read-only flash 0x100 must NOT zero flash.
  const std::uint32_t ptr = 0x100;
  ASSERT_TRUE(system.debug_write(port, kRam, {reinterpret_cast<const std::uint8_t*>(&ptr), 4}));
  cpu.set_reg(0, 0x16);  // SYS_HEAPINFO
  cpu.set_reg(1, kRam);
  EXPECT_TRUE(sh.handle(cpu, port, 0xAB));
  std::array<std::uint8_t, 16> after{};
  ASSERT_TRUE(system.debug_read(port, 0x100, after));
  EXPECT_EQ(after, sentinel);

  // SYS_WRITE with 4 GiB length must not wrap or hang.
  const std::array<std::uint32_t, 3> args{1, kRam, 0xFFFF'FFFFU};
  ASSERT_TRUE(system.debug_write(port, kRam + 0x10,
                                 {reinterpret_cast<const std::uint8_t*>(args.data()), 12}));
  cpu.set_reg(0, 0x05);  // SYS_WRITE
  cpu.set_reg(1, kRam + 0x10);
  EXPECT_TRUE(sh.handle(cpu, port, 0xAB));
  EXPECT_LE(out.size(), 0x1000U);
  EXPECT_EQ(cpu.reg(0), 0xFFFF'FFFFU - static_cast<std::uint32_t>(out.size()));
}

TEST(Cpu, PmsaV7MpuAliasesMapCorrectly) {
  Mpu mpu(Mpu::Pmsa::V7);
  // Write RBAR_A1 (0x14) with VALID=1, REGION=2, base=0x20000000, and RASR_A1 (0x18) with ENABLE=1.
  mpu.write(0x14, 0x2000'0012U);
  mpu.write(0x18, 0x0300'001FU);
  EXPECT_EQ(mpu.read(0x08), 2U);
  EXPECT_EQ(mpu.read(0x0C), 0x2000'0002U);
  EXPECT_EQ(mpu.read(0x10), 0x0300'001FU);
  EXPECT_EQ(mpu.read(0x14), 0x2000'0002U);
  EXPECT_EQ(mpu.read(0x18), 0x0300'001FU);
}

// Region 15 goes before region 7, and a core with eight regions has no region 15.
TEST(Cpu, M7MpuMayHaveSixteenRegions) {
  for (const unsigned regions : {8U, 16U}) {
    Cpu cpu({.type = CoreType::CortexM7, .mpu = true, .dsp = true, .mpu_regions = regions});
    System system;
    system.add_master(cpu);
    ASSERT_TRUE(cpu.skip_reset_vectors());
    std::uint32_t type = 0;
    EXPECT_TRUE(cpu.peek_system(0xE000'ED90, type));
    EXPECT_EQ(type, regions << 8);
    Mpu mpu(Mpu::Pmsa::V7, regions);
    mpu.write(0x4, 1);
    mpu.write(0xC, kRam | 0x17);  // Region 7: 4 KB that all may write.
    mpu.write(0x10, 0x0300'0017);
    EXPECT_TRUE(mpu.permits(kRam, Mpu::Access::Write, false));
    mpu.write(0x14, kRam | 0x1F);  // Region 15, or 7 again: 256 bytes, read-only.
    mpu.write(0x18, 0x0600'000F);
    EXPECT_EQ(mpu.read(0x8), regions - 1);
    EXPECT_EQ(mpu.read(0xC), kRam | (regions - 1));
    EXPECT_FALSE(mpu.permits(kRam, Mpu::Access::Write, true));
    EXPECT_TRUE(mpu.permits(kRam, Mpu::Access::Read, false));
    EXPECT_EQ(mpu.permits(kRam + 0x100, Mpu::Access::Write, false), regions == 16);
    mpu.reset();
    EXPECT_EQ(mpu.read(0), regions << 8);
  }
}

TEST(Cpu, MpuPermissionCacheTracksRegionChanges) {
  for (const auto pmsa : {Mpu::Pmsa::V6, Mpu::Pmsa::V7, Mpu::Pmsa::V8}) {
    Mpu mpu(pmsa);
    mpu.write(4, 1);
    mpu.write(8, 0);
    const bool v8 = pmsa == Mpu::Pmsa::V8;
    mpu.write(12, kRam | (v8 ? 2U : 0U));
    mpu.write(16, v8 ? (kRam + 0xFE0) | 1U : 0x0300'0017U);
    const auto check = [&] {
      for (Addr offset = 0; offset < 0x1100; offset += Mpu::kGranule) {
        for (auto access : {Mpu::Access::Read, Mpu::Access::Write, Mpu::Access::Execute}) {
          for (bool privileged : {false, true}) {
            EXPECT_EQ(mpu.permits(kRam + offset, access, privileged),
                      mpu.allows(kRam + offset, access, privileged));
          }
        }
      }
    };
    check();
    EXPECT_TRUE(mpu.permits(kRam + 0xFE0, Mpu::Access::Write, false));
    EXPECT_TRUE(mpu.permits(kRam + 0x20, Mpu::Access::Execute, true));
    // Shrink the region, allow only privileged reads and deny execution.
    mpu.write(12, kRam | (v8 ? 5U : 0U));
    mpu.write(16, v8 ? (kRam + 0xE0) | 1U : 0x1500'000FU);
    EXPECT_FALSE(mpu.permits(kRam + 0xFE0, Mpu::Access::Write, false));
    EXPECT_FALSE(mpu.permits(kRam + 0x20, Mpu::Access::Execute, true));
    EXPECT_TRUE(mpu.permits(kRam + 0x20, Mpu::Access::Read, true));
    EXPECT_FALSE(mpu.permits(kRam + 0x20, Mpu::Access::Read, false));
    check();
    mpu.reset();
    mpu.write(4, 1);
    check();
  }
}

// What the TRM's tables 3-5 and 3-7 give for each size, and what a core without them has.
TEST(Cpu, M7CacheRegisters) {
  struct Case {
    std::uint32_t instructions, data, clidr, ccsidr_instructions, ccsidr_data, ccr;
  };
  for (const Case& c :
       {Case{0, 0, 0, 0, 0, 0}, Case{0x1000, 0, 0x0900'0001, 0xF007'E009, 0, 0x2'0000},
        Case{0, 0x1000, 0x0900'0002, 0, 0xF003'E019, 0x1'0000},
        Case{0x2000, 0x2000, 0x0900'0003, 0xF00F'E009, 0xF007'E019, 0x3'0000},
        Case{0x4000, 0x4000, 0x0900'0003, 0xF01F'E009, 0xF00F'E019, 0x3'0000},
        Case{0x8000, 0x8000, 0x0900'0003, 0xF03F'E009, 0xF01F'E019, 0x3'0000},
        Case{0x1'0000, 0x1'0000, 0x0900'0003, 0xF07F'E009, 0xF03F'E019, 0x3'0000}}) {
    Cpu cpu({.type = CoreType::CortexM7,
             .dsp = true,
             .instruction_cache = c.instructions,
             .data_cache = c.data});
    System system;
    system.add_master(cpu);
    ASSERT_TRUE(cpu.skip_reset_vectors());
    unsigned unmodelled = 0;
    cpu.on_unmodelled_system_register(
        [&](Addr, std::uint32_t, bool, std::uint32_t&, Addr, Cycle) { ++unmodelled; });
    const auto read = [&](Addr addr) {
      std::uint32_t value = 0;
      EXPECT_TRUE(cpu.peek_system(addr, value));
      return value;
    };
    EXPECT_EQ(read(0xE000'ED78), c.clidr);
    EXPECT_EQ(read(0xE000'ED7C), 0x8303'C003U);
    EXPECT_EQ(read(0xE000'ED80), c.ccsidr_data);
    EXPECT_TRUE(cpu.poke_system(0xE000'ED84, ~0U));
    EXPECT_EQ(read(0xE000'ED84), 1U);
    EXPECT_EQ(read(0xE000'ED80), c.ccsidr_instructions);
    EXPECT_EQ(read(0xE000'ED14), 0x4'0200U);
    EXPECT_TRUE(cpu.poke_system(0xE000'ED14, ~0U));
    EXPECT_EQ(read(0xE000'ED14), 0x4'031BU | c.ccr);
    EXPECT_TRUE(cpu.poke_system(0xE000'EF9C, ~0U));
    EXPECT_EQ(read(0xE000'EF9C), c.data != 0 ? 7U : 2U);
    EXPECT_TRUE(cpu.poke_system(0xE000'EF50, 0));
    for (Addr addr = 0xE000'EF58; addr <= 0xE000'EF78; addr += 4) {
      EXPECT_TRUE(cpu.poke_system(addr, 0x2400'0000));
    }
    EXPECT_EQ(unmodelled, 0U);
    EXPECT_TRUE(cpu.poke_system(0xE000'EF54, 0));  // Reserved.
    EXPECT_EQ(unmodelled, 1U);
  }
}

TEST(Cpu, MpuChecksBothHalvesOfWideInstructionAtBoundary) {
  for (const CoreType type : {CoreType::CortexM0Plus, CoreType::CortexM4}) {
    Cpu cpu({.type = type, .mpu = true, .dsp = type == CoreType::CortexM4,
             .vector_table = kRam});
    System system;
    const PortId port = system.add_master(cpu);
    system.map(port, kRam, 0x1000, system.add_device<Memory>(0x1000));
    cpu.use_direct_memory(system.direct_memory(port), Cpu::Direct::CodeAndData);

    // Configure a full address space region, then override a 256-byte
    // region at kRam+0x200 with XN. Branch to the final halfword before it.
    const std::array<std::uint16_t, 8> setup{
        0x6001, 0x6042, 0x6083,  // RNR, RBAR, RASR for region zero.
        0x6004, 0x6045, 0x6086,  // RNR, RBAR, RASR for region one.
        0x603C,                  // str r4, [r7] (MPU CTRL)
        0xE076,                  // b kRam+0x1fe
    };
    const std::array<std::uint16_t, 2> crossing{0xF000, 0xF800};  // BL
    std::vector<std::uint8_t> image(0x1000);
    std::memcpy(image.data() + 0x100, setup.data(), sizeof setup);
    std::memcpy(image.data() + 0x1FE, crossing.data(), sizeof crossing);
    ASSERT_TRUE(system.debug_write(port, kRam, image));
    ASSERT_TRUE(cpu.skip_reset_vectors());
    cpu.set_reg(15, kRam + 0x100);
    cpu.set_reg(13, kRam + 0x1000);
    cpu.set_reg(0, 0xE000'ED98);
    cpu.set_reg(1, 0);
    cpu.set_reg(2, 0);
    cpu.set_reg(3, 0x0300'003F);
    cpu.set_reg(4, 1);
    cpu.set_reg(5, kRam + 0x200);
    cpu.set_reg(6, 0x1300'000F);
    cpu.set_reg(7, 0xE000'ED94);
    bool faulted = false;
    cpu.on_fault([&](Cpu::Fault cause, Addr, Addr pc, Cycle) {
      EXPECT_EQ(cause, Cpu::Fault::InstructionAccess);
      EXPECT_EQ(pc, kRam + 0x1FE);
      faulted = true;
      cpu.halt();
      system.stop();
    });
    EXPECT_EQ(system.run(1000), StopReason::Stopped);
    EXPECT_TRUE(faulted);
  }
}

TEST(Cpu, NvicPrisAndBankedExceptionTieBreaking) {
  Nvic nvic(32, 4, true);
  nvic.set_pris(true);
  nvic.set_priority_group(7, /*non_secure=*/true);
  // PRIMASK_NS and BASEPRI_NS must never drop below 0x80 when PRIS=1.
  EXPECT_EQ(nvic.mask_level(0, true), 0x80);
  EXPECT_EQ(nvic.mask_level(0x20, true), 0x80);
  nvic.set_non_secure(exception::kFirstIrq, true);
  nvic.set_priority(exception::kFirstIrq, 0x00, 0);
  EXPECT_EQ(nvic.group_level(exception::kFirstIrq), 0x80);
  EXPECT_EQ(nvic.level(exception::kFirstIrq), 0x80);

  // Equal priority: banked NS SysTick (visible 15) must beat NS IRQ 0 (visible 16).
  const unsigned ns_systick = exception::instance(exception::kSysTick, false);
  nvic.set_priority(ns_systick, 0x00, 0);
  nvic.set_enabled(exception::kFirstIrq, true);
  nvic.pend(exception::kFirstIrq, 0);
  nvic.pend(ns_systick, 0);
  EXPECT_EQ(nvic.next(0x100, 0), ns_systick);
}

TEST(Cpu, SysTickUpdateIsConstantTime) {
  SysTick st;
  st.write_reload(0, 1);
  st.clear_current(0);
  st.write_control(0, 1);  // Enabled, no interrupt.
  // 10^12 cycles with reload=1 (period=2) must finish in O(1).
  EXPECT_FALSE(st.update(1'000'000'000'000ULL));
  EXPECT_NE(st.read_control() & (1U << 16), 0U);
  EXPECT_EQ(st.current(1'000'000'000'000ULL), 0U);
}

TEST(Cpu, CpacrReadableWithoutFpuOnM33AndBkptUnconditionalInIt) {
  CoreConfig config{.type = CoreType::CortexM33, .coprocessors = 2};
  System system;
  Cpu cpu(config);
  const PortId port = system.add_master(cpu);
  auto& flash = system.add_device<Memory>(0x1000, Memory::Options{.writable = false});
  auto& ram = system.add_device<Memory>(0x1000);
  system.map_all(0, 0x1000, flash);
  system.map_all(kRam, 0x1000, ram);
  cpu.use_direct_memory(system.direct_memory(port), Cpu::Direct::CodeAndData);

  // Write CPACR = 0x0000000C (CP1 full access), read back into R2, set Z=1 (MOVS R0,#0),
  // IT NE (fails), BKPT #0x12 (must still fire!), B .
  std::vector<std::uint8_t> image(0x80, 0);
  const auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(image.data() + off, &v, 4); };
  const auto put16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(image.data() + off, &v, 2); };
  put32(0x00, kRam + 0x1000);
  put32(0x04, 0x41);
  put16(0x40, 0x4805);  // ldr r0, [pc, #20] -> 0x58
  put16(0x42, 0x210C);  // movs r1, #0x0C
  put16(0x44, 0x6001);  // str r1, [r0]
  put16(0x46, 0x6802);  // ldr r2, [r0]
  put16(0x48, 0x2300);  // movs r3, #0 (Z=1)
  put16(0x4A, 0xBF18);  // it ne (false)
  put16(0x4C, 0xBE12);  // bkpt #0x12
  put16(0x4E, 0xE7FE);  // b .
  put32(0x58, 0xE000'ED88U);  // CPACR
  ASSERT_TRUE(system.debug_write(port, 0, image));

  std::uint32_t seen_bkpt = 0;
  Cpu::Hooks hooks;
  hooks.breakpoint = [&](std::uint32_t comment) {
    seen_bkpt = comment;
    system.stop();
    return true;
  };
  cpu.connect(std::move(hooks));
  cpu.reset(0);
  system.run(200);
  EXPECT_EQ(cpu.reg(2), 0x0CU);
  EXPECT_EQ(seen_bkpt, 0x12U);
}

}  // namespace
}  // namespace fluffy
