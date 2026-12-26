// SPDX-License-Identifier: Apache-2.0
#include "core/dbt.hpp"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstring>
#include <random>
#include <span>
#include <tuple>
#include <vector>

#include "core/cpu.hpp"
#include "system/callback_device.hpp"
#include "system/system.hpp"

namespace fluffy {
namespace {

TEST(Dbt, ArithmeticFlagsAndAliasedOperands) {
  using K = OpKind;
  std::mt19937 random(707);
  constexpr std::array<std::uint32_t, 6> edges{0, 1, 2, 0x7fffffff, 0x80000000, 0xffffffff};
  unsigned budget = 1;
  for (auto kind : {K::AddReg, K::SubReg, K::CmpReg}) {
    dbt::Page page(budget);
    dbt::Page::Ops ops{};
    ops[0] = {kind, 0, 0, 1};
    ops[1] = {K::BCond, 0, 0, 0, 6};  // BEQ
    const dbt::Block* block = nullptr;
    for (int i = 0; i < 16; ++i) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr);
    EXPECT_EQ(budget, 0u);
    for (unsigned i = 0; i < 1024; ++i) {
      const std::uint32_t a = i < 36 ? edges[i / 6] : static_cast<std::uint32_t>(random());
      const std::uint32_t b = i < 36 ? edges[i % 6] : static_cast<std::uint32_t>(random());
      const bool add = kind == K::AddReg;
      const auto result = add ? a + b : a - b;
      const auto sa = static_cast<std::int64_t>(static_cast<std::int32_t>(a));
      const auto sb = static_cast<std::int64_t>(static_cast<std::int32_t>(b));
      const auto wide = add ? sa + sb : sa - sb;
      std::array<std::uint32_t, 15> regs{a, b};
      dbt::Results flags{};
      EXPECT_EQ(block->run(regs.data(), flags, nullptr), result == 0);
      EXPECT_EQ(regs[0], kind == K::CmpReg ? a : result);
      EXPECT_EQ(regs[1], b);
      EXPECT_EQ(flags.n(), result);
      EXPECT_EQ(flags.z(), result);
      EXPECT_EQ(flags.carry, add ? result < a : a >= b);
      EXPECT_EQ(flags.overflow, wide < INT32_MIN || wide > INT32_MAX);
    }
  }
  EXPECT_EQ(budget, 1u);
}

TEST(Dbt, BranchUsesLastZeroResultAndRetainsArithmeticOverflow) {
  // ADDS sets overflow. EORS consumes the ADD result as its second
  // operand and replaces NZ. A later ADD without S must leave both alone.
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::AddImm, 0, 0, 0, 1};
  ops[1] = {OpKind::Eor, 1, 1, 0};
  ops[2] = {OpKind::AddHigh, 2, 2, 1};
  ops[3] = {OpKind::BCond, 0, 0, 0, 6};
  unsigned budget = 1;
  dbt::Page page(budget);
  const dbt::Block* block = nullptr;
  for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  for (unsigned bit : {0u, 1u}) {
    std::array<std::uint32_t, 15> regs{0x7fffffff, 0x80000000u + bit, 42};
    dbt::Results flags{};
    EXPECT_EQ(block->run(regs.data(), flags, nullptr), bit == 0);
    EXPECT_EQ(regs[1], bit);
    EXPECT_EQ(regs[2], 42 + bit);
    EXPECT_EQ(flags.n(), bit);
    EXPECT_EQ(flags.z(), bit);
    EXPECT_EQ(flags.carry, 0);
    EXPECT_EQ(flags.overflow, 1);
  }
}

TEST(Dbt, BranchTestsEveryConditionOnEntryFlags) {
  // ADD on high registers leaves the flags alone, so the branch sees the caller's.
  for (std::uint8_t cond = 0; cond < 14; ++cond) {
    dbt::Page::Ops ops{};
    ops[0] = {OpKind::AddHigh, 2, 2, 1};
    ops[1] = {OpKind::BCond, cond, 0, 0, 6};
    unsigned budget = 1;
    dbt::Page page(budget);
    const dbt::Block* block = nullptr;
    for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr);
    for (unsigned nzcv = 0; nzcv < 16; ++nzcv) {
      const bool n = nzcv & 8, z = nzcv & 4, c = nzcv & 2, v = nzcv & 1;
      const bool tests[]{z, c, n, v, c && !z, n == v, !z && n == v};
      std::array<std::uint32_t, 15> regs{};
      dbt::Results flags{dbt::Results::pack(n ? 0x80000000u : 0u, z ? 0u : 1u), c, v, 0};
      EXPECT_EQ(block->run(regs.data(), flags, nullptr), tests[cond / 2] != ((cond & 1) != 0))
          << "condition " << unsigned{cond} << " flags " << nzcv;
      EXPECT_EQ(flags.n(), n ? 0x80000000u : 0u);
      EXPECT_EQ(flags.z(), z ? 0u : 1u);
      EXPECT_EQ(flags.carry, c);
      EXPECT_EQ(flags.overflow, v);
    }
  }
}

TEST(Dbt, MultipliesAndShiftsMatchScalarResults) {
  // r0 = r1 + (r2 << 3); r3 = r0 ror 5; r4 = r3 * r1 + r0 (MLA);
  // r5 = r4 * r4 (MUL); then SMLAxy r6 = half(r4) * half(r5) + r6 for
  // each choice of halves, and SMULBT r7 = low(r4) * top(r5).
  for (std::uint32_t halves = 0; halves < 4; ++halves) {
    dbt::Page::Ops ops{};
    ops[0] = {OpKind::AddShift, 0, 1, 0, 2 | 0 << 8 | 3 << 16};
    ops[2] = {OpKind::MovShift, 3, 0, 0, 0 | 3 << 8 | 5 << 16};
    ops[4] = {OpKind::Mla, 4, 3, 1, 0};
    ops[6] = {OpKind::MulW, 5, 4, 4, 0};
    ops[8] = {OpKind::DspMul, 6, 4, 5, 6 | halves << 16};
    ops[10] = {OpKind::DspMul, 7, 4, 5, 15 | 2 << 16};
    unsigned budget = 1;
    dbt::Page page(budget);
    const dbt::Block* block = nullptr;
    for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr);
    ASSERT_EQ(block->count, 6u);
    std::mt19937 random(halves + 99);
    for (unsigned trial = 0; trial < 512; ++trial) {
      std::array<std::uint32_t, 15> regs{};
      for (auto& r : regs) r = static_cast<std::uint32_t>(random());
      // Half of the trials start near the limits so that the sum overflows.
      if (trial & 1) regs[6] = trial & 2 ? 0x7fffff00u : 0x80000100u;
      const auto half = [](std::uint32_t v, bool top) {
        return std::int64_t{static_cast<std::int16_t>(top ? v >> 16 : v)};
      };
      auto expected = regs;
      expected[0] = regs[1] + (regs[2] << 3);
      expected[3] = std::rotr(expected[0], 5);
      expected[4] = expected[3] * regs[1] + expected[0];
      expected[5] = expected[4] * expected[4];
      const std::int64_t sum = half(expected[4], halves & 1) * half(expected[5], halves & 2) +
                               static_cast<std::int32_t>(regs[6]);
      expected[6] = static_cast<std::uint32_t>(sum);
      expected[7] = static_cast<std::uint32_t>(half(expected[4], false) * half(expected[5], true));
      dbt::Results flags{dbt::Results::pack(1, 1), 1, 1, 0};
      EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
      ASSERT_EQ(regs, expected) << "halves " << halves << " trial " << trial;
      EXPECT_EQ(flags.q != 0, sum > INT32_MAX || sum < INT32_MIN);
      EXPECT_EQ(flags.n(), 1u);
      EXPECT_EQ(flags.carry, 1);
    }
  }
}

TEST(Dbt, RegisterPressureAndSpills) {
  // Six values remain live across other definitions. The last two
  // cannot fit in R8-R11 and must be read from the guest register file.
  dbt::Page::Ops ops{};
  for (std::uint8_t r = 0; r < 6; ++r) {
    ops[r] = {OpKind::AddImm, r, r, 0, 1};
    ops[6 + r] = {OpKind::AddReg, 6, 6, r, 0};
  }
  for (std::uint8_t r = 0; r < 4; ++r)
    ops[12 + r] = {OpKind::SubReg, r, 6, static_cast<std::uint8_t>(r + 2), 0};
  unsigned budget = 1;
  dbt::Page page(budget);
  const dbt::Block* block = nullptr;
  for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  ASSERT_EQ(block->count, 16u);
  std::array<std::uint32_t, 15> regs{0, 1, 2, 3, 4, 5, 6};
  dbt::Results flags{};
  EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
  const std::array<std::uint32_t, 15> expected{24, 23, 22, 21, 5, 6, 27};
  EXPECT_EQ(regs, expected);
  EXPECT_EQ(flags.z(), 21u);
  EXPECT_EQ(flags.carry, 1);
  EXPECT_EQ(flags.overflow, 0);
}

TEST(Dbt, RegisterAllocationMatchesStraightLineArithmetic) {
  using K = OpKind;
  constexpr std::array kinds{K::AddReg, K::SubReg, K::And, K::Orr, K::Eor, K::EorShift};
  std::mt19937 random(812);
  for (unsigned trial = 0; trial < 256; ++trial) {
    dbt::Page::Ops ops{};
    std::array<std::uint32_t, 15> regs{};
    for (auto& value : regs) value = static_cast<std::uint32_t>(random());
    auto expected = regs;
    unsigned count = 0;
    unsigned half = 0;
    std::uint32_t nz = 0;
    const auto reg = [&] { return static_cast<std::uint8_t>(random() % 8); };
    for (; count < 16; ++count) {
      const auto kind = count == 0 ? K::AddReg : kinds[random() % kinds.size()];
      const auto a = reg(), b = reg(), c = reg();
      const auto x = expected[b], y = expected[c];
      ops[half++] = {kind, a, b, c, 0};
      switch (kind) {
        case K::AddReg:
          nz = x + y;
          break;
        case K::SubReg:
          nz = x - y;
          break;
        case K::And:
          nz = x & y;
          break;
        case K::Orr:
          nz = x | y;
          break;
        case K::Eor:
          nz = x ^ y;
          break;
        case K::EorShift:
          ops[half - 1] = {kind, a, b, 0, static_cast<unsigned>(c) | (3U << 16)};
          ++half;
          expected[a] = x ^ (y << 3);
          continue;
        default:
          FAIL();
      }
      expected[a] = nz;
    }
    unsigned budget = 1;
    dbt::Page page(budget);
    const dbt::Block* block = nullptr;
    for (unsigned n = 0; n < 16; ++n) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr);
    ASSERT_EQ(block->count, count);
    dbt::Results flags{};
    EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
    ASSERT_EQ(regs, expected) << "trial " << trial;
    ASSERT_EQ(flags.z(), nz) << "trial " << trial;
  }
}

TEST(Dbt, EndsAtThePageAndRejectsUnsupportedOperations) {
  unsigned budget = 1;
  dbt::Page page(budget);
  dbt::Page::Ops ops{};
  ops.back() = {OpKind::AddImm, 0, 0, 0, 1};
  ops[1] = {OpKind::LoadW};
  ops[2] = {OpKind::MovHigh, 0, 0, 15};
  ops[3] = ops.back();
  const dbt::Block* last = nullptr;
  for (int n = 0; n < 16; ++n) {
    EXPECT_EQ(page.lookup(ops, 1), nullptr);
    EXPECT_EQ(page.lookup(ops, 2), nullptr);
    if (n == 7) {
      EXPECT_EQ(budget, 1u);
    }
    last = page.lookup(ops, static_cast<unsigned>(ops.size() - 1));
  }
  ASSERT_NE(last, nullptr);
  EXPECT_EQ(last->count, 1u);
  EXPECT_EQ(budget, 0u);
}

TEST(Dbt, ClearedPageTranslatesAgain) {
  unsigned budget = 1;
  dbt::Page page(budget);
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::AddImm, 0, 0, 0, 1};
  ops[1] = {OpKind::BCond, 0, 0, 0, 6};
  ops[4] = ops[0];
  ops[5] = ops[1];
  const dbt::Block* block = nullptr;
  for (int n = 0; n < 16; ++n) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  EXPECT_EQ(budget, 0u);
  // With the budget spent, another start fails, and stays failed.
  for (int n = 0; n < 16; ++n) EXPECT_EQ(page.lookup(ops, 4), nullptr);
  page.clear();
  EXPECT_EQ(budget, 1u);
  // Its visits are counted from nothing again.
  for (int n = 0; n < 7; ++n) EXPECT_EQ(page.lookup(ops, 4), nullptr);
  block = page.lookup(ops, 4);
  ASSERT_NE(block, nullptr);
  std::array<std::uint32_t, 15> regs{41};
  dbt::Results flags{};
  EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
  EXPECT_EQ(regs[0], 42u);
  EXPECT_EQ(budget, 0u);
}

TEST(Dbt, CodeMemoryPacksCodeIntoMappings) {
  dbt::CodeMemory memory;
  std::uint8_t* first = memory.allocate(100);
  std::uint8_t* second = memory.allocate(200);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(second, first + 100);
  EXPECT_EQ(memory.mappings(), 1u);
  first[0] = 0xc3;
  EXPECT_FALSE(memory.sealed());
  EXPECT_TRUE(memory.seal());
  EXPECT_TRUE(memory.sealed());
  // What does not fit in the mapping starts another, and what fits in none is refused.
  std::uint8_t* third = memory.allocate(dbt::CodeMemory::kChunk - 200);
  ASSERT_NE(third, nullptr);
  EXPECT_EQ(memory.mappings(), 2u);
  third[0] = 0xc3;
  EXPECT_EQ(memory.allocate(dbt::CodeMemory::kChunk + 1), nullptr);
  EXPECT_TRUE(memory.seal());
  // Code already there is changed in its own mapping, and only memory of this object's.
  ASSERT_TRUE(memory.open(first + 50));
  EXPECT_FALSE(memory.sealed());
  first[50] = 0x90;
  EXPECT_TRUE(memory.seal());
  EXPECT_EQ(first[0], 0xc3);
  EXPECT_EQ(first[50], 0x90);
  const std::uint8_t elsewhere = 0;
  EXPECT_FALSE(memory.open(&elsewhere));
  memory.clear();
  EXPECT_EQ(memory.mappings(), 0u);
}

TEST(Dbt, SplitBlockEndsBeforeTheAccess) {
  unsigned budget = 4;
  dbt::Page page(budget, dbt::Core::M0Plus);
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::AddImm, 0, 0, 0, 1};
  ops[1] = {OpKind::LoadImm, 1, 2, 4, 0};
  ops[2] = ops[0];
  ops[3] = {OpKind::BCond, 0, 0, 0, 6};
  const auto made = [&](unsigned at) {
    const dbt::Block* block = nullptr;
    for (int n = 0; n < 8; ++n) block = page.lookup(ops, at);
    return block;
  };
  const dbt::Block* whole = made(0);
  ASSERT_NE(whole, nullptr);
  EXPECT_EQ(whole->count, 4u);
  page.split(*whole, 0);
  const dbt::Block* before = page.lookup(ops, 0);
  ASSERT_NE(before, nullptr);
  EXPECT_EQ(before->count, 1u);
  EXPECT_EQ(budget, 2u);  // The first is kept, for blocks linked to it.
  // Where the block starts with the access, the interpreter has it.
  const dbt::Block* from = made(1);
  ASSERT_NE(from, nullptr);
  page.split(*from, 0);
  EXPECT_EQ(made(1), nullptr);
  const dbt::Block* after = made(2);
  ASSERT_NE(after, nullptr);
  EXPECT_EQ(after->count, 2u);
}

// A loop that reads a device's register between its loads and stores: the blocks that hold
// that read are refused each time and then split before it, and the run is the interpreter's at
// every limit.
TEST(Dbt, LoopWithDeviceRegisterMatchesTracedInterpreterAtEveryLimit) {
  constexpr Addr base = 0x2000'0000, device = 0x4000'0000;
  constexpr std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  // LDR r5,=data; LDR r4,=device; MOVS r0,#0; MOVS r1,#40
  // loop: ADDS r0,#1; LDR r2,[r5]; ADDS r2,r2,r0; STR r2,[r5]; LDR r3,[r4]; ADDS r2,r2,r3;
  // STR r2,[r5,#4]; CMP r0,r1; BNE loop; WFI
  constexpr std::array<std::uint16_t, 14> code{0x4d06, 0x4c07, 0x2000, 0x2128, 0x3001,
                                               0x682a, 0x1812, 0x602a, 0x6823, 0x18d2,
                                               0x606a, 0x4288, 0xd1f6, 0xbf30};
  constexpr std::array<std::uint32_t, 2> literals{base + 0x800, device};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + sizeof code, literals.data(), sizeof literals);
  struct State {
    StopReason reason;
    Cycle cycle;
    std::uint32_t xpsr;
    std::array<std::uint32_t, 13> regs;
    std::vector<std::uint8_t> data;
    std::uint64_t reads, translated;
    bool operator==(const State& other) const {
      return reason == other.reason && cycle == other.cycle && xpsr == other.xpsr &&
             regs == other.regs && data == other.data && reads == other.reads;
    }
  };
  const auto run = [&](bool trace, Cycle limit) {
    std::uint64_t reads = 0;
    Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    system.map(port, device, 4096,
               system.add_device<CallbackDevice>(
                   [&](std::uint64_t, unsigned) { return 3 * ++reads; }, nullptr));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    State state{system.run(limit), cpu.cycle(), cpu.xpsr(), {}, std::vector<std::uint8_t>(8),
                0, cpu.translated_instructions()};
    state.reads = reads;
    for (unsigned r = 0; r < state.regs.size(); ++r) state.regs[r] = cpu.reg(r);
    EXPECT_TRUE(system.debug_read(port, base + 0x800, state.data));
    return state;
  };
  const State whole = run(true, 100000);
  ASSERT_EQ(whole.reason, StopReason::Asleep);
  EXPECT_EQ(whole.regs[0], 40u);
  EXPECT_EQ(whole.reads, 40u);
  EXPECT_EQ(whole.translated, 0u);
  const State native = run(false, 100000);
  EXPECT_TRUE(native == whole);
  // The four instructions after the register's read, in each turn from the eighth.
  EXPECT_GE(native.translated, 4u * 32);
  for (Cycle limit = 1; limit < whole.cycle; ++limit) {
    const State expected = run(true, limit);
    const State actual = run(false, limit);
    ASSERT_TRUE(actual == expected) << "limit " << limit << " cycles " << expected.cycle << ' '
                                    << actual.cycle;
  }
}

// A loop that copies a table from memory that may only be read, and looks up in it what it made.
TEST(Dbt, TablesInCodeMemoryMatchTracedInterpreterAtEveryLimit) {
  constexpr Addr ram = 0x2000'0000;
  constexpr std::array<std::uint32_t, 2> vectors{ram + 4096, 257};
  // MOVS r3,#0; LDR r5,=ram; LDR r6,=table; MOVS r1,#40
  // loop: LDRB r2,[r6,r1]; STRB r2,[r5,r1]; EORS r3,r2; UXTB r4,r3; LDRB r4,[r6,r4];
  // ADDS r3,r3,r4; SUBS r1,#1; BNE loop; WFI
  constexpr std::array<std::uint16_t, 14> code{0x2300, 0x4d06, 0x4e06, 0x2128, 0x5c72,
                                               0x546a, 0x4053, 0xb2dc, 0x5d34, 0x191b,
                                               0x3901, 0xd1f7, 0xbf30, 0xbf00};
  constexpr std::array<std::uint32_t, 2> literals{ram, 0x400};
  std::vector<std::uint8_t> image(4096);
  std::mt19937 random(3);
  for (auto& byte : image) byte = static_cast<std::uint8_t>(random());
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + sizeof code, literals.data(), sizeof literals);
  for (const CoreType type : {CoreType::CortexM0Plus, CoreType::CortexM4, CoreType::CortexM33}) {
    std::uint64_t translated = 0;
    const auto run = [&](bool trace, Cycle limit) {
      Cpu cpu({.type = type, .dsp = type != CoreType::CortexM0Plus});
      System system;
      const auto port = system.add_master(cpu);
      system.map(port, 0, 4096, system.add_device<Memory>(4096), 0, kPermitRead | kPermitExecute);
      system.map(port, ram, 4096, system.add_device<Memory>(4096));
      EXPECT_TRUE(system.debug_write(port, 0, image));
      cpu.use_direct_memory(system.direct_memory(port));
      if (trace) cpu.trace_instructions([](Cycle, Addr) {});
      const StopReason reason = system.run(limit);
      std::array<std::uint32_t, 16> regs{};
      for (unsigned r = 0; r < regs.size(); ++r) regs[r] = cpu.reg(r);
      std::vector<std::uint8_t> data(64);
      EXPECT_TRUE(system.debug_read(port, ram, data));
      translated = cpu.translated_instructions();
      return std::tuple(reason, cpu.cycle(), cpu.xpsr(), cpu.instructions(), regs, data);
    };
    const auto whole = run(true, 100000);
    ASSERT_EQ(std::get<0>(whole), StopReason::Asleep);
    EXPECT_EQ(translated, 0u);
    ASSERT_TRUE(run(false, 100000) == whole);
    EXPECT_GT(translated, 250u);  // Of 325, 60 of them in the turns before there are blocks.
    for (Cycle limit = 1; limit < std::get<1>(whole); ++limit)
      ASSERT_TRUE(run(false, limit) == run(true, limit)) << limit;
  }
}

// More hot loops than the budget of translations: once it is spent every page's blocks are
// released, so the later loops are translated too, and the run is the interpreter's.
TEST(Dbt, MoreLoopsThanTheBudgetMatchTracedInterpreter) {
  constexpr Addr base = 0x20000000;
  constexpr unsigned kLoops = Cpu::kNativeBudget * 3 / 2, kTurns = 16, kPasses = 1;
  constexpr std::uint32_t kSize = 1U << 20, kStart = 260;
  static_assert(kStart + kLoops * 6 + 16 <= kSize && (kStart + kLoops * 6) % 4 == 0);
  std::vector<std::uint8_t> image(kSize);
  std::vector<std::uint16_t> code;
  // MOVS r7,#kPasses; NOP; then each loop: MOVS r1,#kTurns; SUBS r1,#1; BNE -6.
  code.insert(code.end(), {0x2700 | kPasses, 0xbf00});
  for (unsigned i = 0; i < kLoops; ++i) code.insert(code.end(), {0x2100 | kTurns, 0x3901, 0xd1fd});
  // SUBS r7,#1; BEQ done; LDR r0,=start; BX r0; done: WFI; .word start.
  code.insert(code.end(), {0x3f01, 0xd001, 0x4801, 0x4700, 0xbf30, 0x0000});
  const std::array<std::uint32_t, 2> vectors{base + kSize, base + 257};
  const std::uint32_t start = base + kStart + 1;
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), code.size() * 2);
  std::memcpy(image.data() + 256 + code.size() * 2, &start, 4);
  Cycle elapsed = 0;
  std::uint64_t instructions = 0;
  std::uint32_t xpsr = 0;
  for (bool trace : {true, false}) {
    Cpu cpu({.type = CoreType::CortexM4, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, kSize, system.add_device<Memory>(kSize));
    ASSERT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    ASSERT_EQ(system.run(100'000'000), StopReason::Asleep);
    EXPECT_EQ(cpu.reg(1), 0u);
    EXPECT_EQ(cpu.reg(7), 0u);
    if (trace) {
      elapsed = cpu.cycle();
      instructions = cpu.instructions();
      xpsr = cpu.xpsr();
      EXPECT_EQ(instructions, 2u + kPasses * (kLoops * (1 + 2 * kTurns) + 4) - 2 + 1);
    } else {
      EXPECT_EQ(cpu.cycle(), elapsed);
      EXPECT_EQ(cpu.instructions(), instructions);
      EXPECT_EQ(cpu.xpsr(), xpsr);
      // More than the budget's blocks could run, were they kept: each is one turn of a
      // loop, from its eighth.
      EXPECT_GT(cpu.translated_instructions(),
                std::uint64_t{Cpu::kNativeBudget} * kPasses * (kTurns - 7) * 2);
    }
  }
}

TEST(Dbt, HotLoopMatchesTracedInterpreter) {
  constexpr Addr base = 0x20000000;
  constexpr std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  // MOVS r0,#0; MOVS r1,#32; ADDS r0,#3; SUBS r1,#1; BNE -8; WFI.
  constexpr std::array<std::uint16_t, 6> code{0x2000, 0x2120, 0x3003, 0x3901, 0xd1fc, 0xbf30};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  Cycle elapsed = 0;
  std::uint32_t xpsr = 0;
  for (bool trace : {true, false}) {
    Cpu cpu({.type = CoreType::CortexM4, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    ASSERT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    ASSERT_EQ(system.run(1000), StopReason::Asleep);
    EXPECT_EQ(cpu.reg(0), 96u);
    EXPECT_EQ(cpu.reg(1), 0u);
    EXPECT_EQ(cpu.instructions(), 99u);
    EXPECT_EQ(system.now(), cpu.cycle());
    if (trace) {
      elapsed = cpu.cycle();
      xpsr = cpu.xpsr();
      EXPECT_EQ(cpu.translated_instructions(), 0u);
    } else {
      EXPECT_EQ(cpu.cycle(), elapsed);
      EXPECT_EQ(cpu.xpsr(), xpsr);
      EXPECT_GT(cpu.translated_instructions(), 60u);
    }
  }
}

TEST(Dbt, MemoryLoopMatchesTracedInterpreter) {
  constexpr Addr base = 0x20000000;
  constexpr std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  // Loads and stores of each size at base + 0x800, with sign extension, a
  // register index, both writebacks, and one after another or after an
  // ALU operation:
  //   LDR r5,=data; ADD r8,r5,#128; ADD r9,r5,#128; MOVS r1,#32; MOVS r7,#255;
  //   MOV r10,#0
  //   loop: LDR r3,[r5]; LDRH r2,[r5,r10,LSL #1]; LDRSB r12,[r8],#1;
  //   ADDS r3,r3,r2; ADD r3,r12; ADD r3,r7; STRB r3,[r9,#1]!; STRH r3,[r5,#6];
  //   ADD r10,r10,#1; STR r3,[r5]; LDR r2,[r5,#4]; EORS r3,r2;
  //   LDRSH r12,[r5,#6]; STR r3,[r5,#8]; ADD r3,r12; STR r3,[r5];
  //   SUBS r1,#1; BNE loop; WFI
  constexpr std::array<std::uint16_t, 36> code{
      0x4d10, 0xf105, 0x0880, 0xf105, 0x0980, 0x2120, 0x27ff, 0xf04f, 0x0a00,
      0x682b, 0xf835, 0x201a, 0xf918, 0xcb01, 0x189b, 0x4463, 0x443b, 0xf809,
      0x3f01, 0x80eb, 0xf10a, 0x0a01, 0x602b, 0x686a, 0x4053, 0xf9b5, 0xc006,
      0x60ab, 0x4463, 0x602b, 0x3901, 0xd1e8, 0xbf30, 0xbf00, 0x0800, 0x2000};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  Cycle elapsed = 0;
  std::uint32_t xpsr = 0;
  std::array<std::uint32_t, 13> regs{};
  std::vector<std::uint8_t> data(256), expected(256);
  for (bool trace : {true, false}) {
    Cpu cpu({.type = CoreType::CortexM4, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    ASSERT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    ASSERT_EQ(system.run(10000), StopReason::Asleep);
    ASSERT_TRUE(system.debug_read(port, base + 0x800, data));
    if (trace) {
      elapsed = cpu.cycle();
      xpsr = cpu.xpsr();
      for (unsigned r = 0; r < regs.size(); ++r) regs[r] = cpu.reg(r);
      expected = data;
      EXPECT_NE(cpu.reg(3), 0u);
      EXPECT_EQ(cpu.translated_instructions(), 0u);
    } else {
      EXPECT_EQ(cpu.cycle(), elapsed);
      EXPECT_EQ(cpu.xpsr(), xpsr);
      for (unsigned r = 0; r < regs.size(); ++r) EXPECT_EQ(cpu.reg(r), regs[r]) << "r" << r;
      EXPECT_EQ(data, expected);
      EXPECT_GT(cpu.translated_instructions(), 400u);
      EXPECT_GT(cpu.translated_words(), 200u);
    }
  }
}

TEST(Dbt, ItBlocksAndShiftFlagsMatchTracedInterpreter) {
  constexpr Addr base = 0x20000000;
  constexpr std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  // IT blocks of one and two instructions, on flags from shifts, a wide TST
  // and earlier blocks, after 16-bit and 32-bit instructions:
  //   MOVS r0,#0; MOVS r1,#40; MOVS r4,#0; MOVS r5,#0; MOVS r7,#0
  //   loop: ADDS r0,#3; LSRS r2,r0,#1; ITE CS; ADDCS r4,r4,r2; SUBCC r4,r4,r0;
  //   TST r0,#4; IT NE; EORNE r5,r5,r4,LSL #3; AND r6,r0,#255; ASRS r6,r6,#2;
  //   ITT EQ; MOVEQ r7,#5; ADDEQ r7,r6; LSLS r3,r4,#28; IT MI; ADDMI r7,#1;
  //   ORR r5,r5,#1; SUBS r1,#1; BNE loop; WFI
  constexpr std::array<std::uint16_t, 29> code{
      0x2000, 0x2128, 0x2400, 0x2500, 0x2700, 0x3003, 0x0842, 0xbf2c, 0x18a4, 0x1a24,
      0xf010, 0x0f04, 0xbf18, 0xea85, 0x05c4, 0xf000, 0x06ff, 0x10b6, 0xbf04, 0x2705,
      0x19bf, 0x0723, 0xbf48, 0x3701, 0xf045, 0x0501, 0x3901, 0xd1e8, 0xbf30};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  Cycle elapsed = 0;
  std::uint32_t xpsr = 0;
  std::array<std::uint32_t, 8> regs{};
  for (bool trace : {true, false}) {
    Cpu cpu({.type = CoreType::CortexM4, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    ASSERT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    ASSERT_EQ(system.run(10000), StopReason::Asleep);
    if (trace) {
      elapsed = cpu.cycle();
      xpsr = cpu.xpsr();
      for (unsigned r = 0; r < regs.size(); ++r) regs[r] = cpu.reg(r);
      EXPECT_EQ(cpu.reg(4), 0xfffffd62u);
      EXPECT_EQ(cpu.reg(7), 0x18u);
      EXPECT_EQ(cpu.translated_instructions(), 0u);
    } else {
      EXPECT_EQ(cpu.cycle(), elapsed);
      EXPECT_EQ(cpu.xpsr(), xpsr);
      for (unsigned r = 0; r < regs.size(); ++r) EXPECT_EQ(cpu.reg(r), regs[r]) << "r" << r;
      EXPECT_GT(cpu.translated_instructions(), 600u);
    }
  }
}

class DbtWord : public ::testing::Test {
 protected:
  static constexpr Addr base = 0x20000000;
  static constexpr Addr data = base + 0x800;
  Cpu cpu{CoreConfig{.type = CoreType::CortexM4, .dsp = true, .vector_table = base}};
  System system;
  PortId port = system.add_master(cpu);

  void SetUp() override {
    auto& ram = system.add_device<Memory>(4096);
    system.map(port, base, 4096, ram);
    system.map(port, base + 4096, 4096, ram);
    system.map(port, base + 12288, 4096, system.add_device<Memory>(4096), 0, kPermitRead);
    // LDR r1,=data; MOVS r0,#32; loop: LDR r2,[r1]; ADDS r2,#3;
    // STR r2,[r1]; SUBS r0,#1; BNE loop; WFI.
    constexpr std::array<std::uint16_t, 8> code{0x4904, 0x2020, 0x680a, 0x3203,
                                                0x600a, 0x3801, 0xd1fa, 0xbf30};
    constexpr std::array<std::uint32_t, 4> vectors{base + 4096, base + 257, 0, base + 0x181};
    std::vector<std::uint8_t> image(4096);
    std::memcpy(image.data(), vectors.data(), sizeof vectors);
    std::memcpy(image.data() + 0x100, code.data(), sizeof code);
    std::memcpy(image.data() + 0x114, &data, sizeof data);
    image[0x180] = 0x30;  // HardFault: WFI
    image[0x181] = 0xbf;
    ASSERT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
  }

  void warm() {
    ASSERT_EQ(system.run(110), StopReason::Limit);
    while (system.now() < 130 && cpu.reg(15) != base + 0x104)
      ASSERT_EQ(system.run(system.now() + 1), StopReason::Limit);
    ASSERT_EQ(cpu.reg(15), base + 0x104);
    ASSERT_GT(cpu.translated_words(), 0u);
  }

  std::uint32_t word(Addr addr) {
    std::array<std::uint8_t, 4> bytes{};
    EXPECT_TRUE(system.debug_read(port, addr, bytes));
    std::uint32_t value;
    std::memcpy(&value, bytes.data(), sizeof value);
    return value;
  }
};

TEST_F(DbtWord, NativeLoadStoreAndVersion) {
  auto window = system.direct_memory(port).window(data);
  const auto version = window.versions[2];
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(cpu.translated_words(), 50u);
  EXPECT_EQ(word(data), 96u);
  EXPECT_EQ(window.versions[2], version + 32);
  EXPECT_EQ(cpu.instructions(), 163u);
}

TEST_F(DbtWord, WatchpointAfterWarmup) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  const auto value = word(data);
  cpu.add_watchpoint(data, 4, Cpu::Watch::Write);
  EXPECT_EQ(system.run(1000), StopReason::Stopped);
  EXPECT_EQ(cpu.halt_reason(), Cpu::HaltReason::Watchpoint);
  EXPECT_EQ(cpu.watched_address(), data);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(data), value + 3);
}

TEST_F(DbtWord, UnalignedAddressAfterWarmup) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  const auto remaining = cpu.reg(0);
  cpu.set_reg(1, data + 9);
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(data + 9), remaining * 3);
}

TEST_F(DbtWord, WaitStatesAfterWarmup) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  const auto remaining = cpu.reg(0);
  system.map(port, base + 8192, 4096,
             system.add_device<Memory>(4096, Memory::Options{.wait_states = 2}));
  cpu.set_reg(1, base + 8192);
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(base + 8192), remaining * 3);
}

TEST_F(DbtWord, ReadOnlyStoreFaultsAfterWarmup) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  cpu.set_reg(1, base + 12288);
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(cpu.xpsr() & 511, 3u);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(base + 12288), 0u);
}

TEST_F(DbtWord, BusyBankDelaysLoad) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  const auto value = word(data);
  auto window = system.direct_memory(port).window(data);
  window.arbiter(data - window.base).free_at = system.now() + 12;
  ASSERT_EQ(system.run(system.now() + 9), StopReason::Limit);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(data), value);
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(word(data), 96u);
}

TEST_F(DbtWord, StoreChangesBranchThroughAlias) {
  ASSERT_NO_FATAL_FAILURE(warm());
  const auto before = cpu.translated_words();
  // Increment BNE's offset by three halfwords through a second mapping.
  // The next fetch must see a branch to SUBS, skipping all later stores.
  // The store is inside the block that holds the branch, so the block
  // must leave it to the interpreter.
  cpu.set_reg(1, base + 4096 + 0x10c);
  ASSERT_EQ(system.run(1000), StopReason::Asleep);
  EXPECT_EQ(cpu.translated_words(), before);
  EXPECT_EQ(word(base + 0x10c), 0xbf30d1fdu);
  EXPECT_EQ(cpu.reg(0), 0u);
}

// The Cortex-M33 runs the same code, with only its register operations translated. The
// Cortex-M0+ runs it from RAM below 0x2000'0000 too, as a Kinetis has it, with its loads
// and stores translated there as well.
class DbtNarrowLoop : public testing::TestWithParam<std::pair<CoreType, Addr>> {};
INSTANTIATE_TEST_SUITE_P(Cores, DbtNarrowLoop,
                         testing::Values(std::pair{CoreType::CortexM0Plus, Addr{0x2000'0000}},
                                         std::pair{CoreType::CortexM33, Addr{0x2000'0000}},
                                         std::pair{CoreType::CortexM0Plus, Addr{0x1fff'f000}},
                                         std::pair{CoreType::CortexM4, Addr{0x2000'0000}}));

TEST_P(DbtNarrowLoop, MatchesTracedInterpreterAtEveryLimit) {
  const auto [core, base] = GetParam();
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  const std::uint32_t data = base + 0x800;
  // LDR r5,=data; MOVS r0,#0; MOVS r1,#60; MOVS r4,#0; MOVS r7,#255
  // loop: ADDS r0,#3; LSRS r2,r0,#1; LDR r3,[r5]; ADDS r3,r3,r2; STR r3,[r5,#4];
  // LDRB r6,[r5,#5]; EORS r4,r6; LSLS r2,r4,#3; ASRS r2,r2,#2; BCC skip;
  // ADDS r4,r4,r7; skip: STRH r4,[r5,#2]; MOVS r2,#2; LDRSH r6,[r5,r2]; ANDS r6,r7;
  // NEGS r2,r6; MULS r2,r0; EORS r4,r2; STR r6,[r5]; CMP r0,r1; BNE loop; WFI
  constexpr std::array<std::uint16_t, 30> code{
      0x4d0d, 0x2000, 0x213c, 0x2400, 0x27ff, 0x3003, 0x0842, 0x682b, 0x189b, 0x606b,
      0x796e, 0x4074, 0x00e2, 0x1092, 0xd300, 0x19e4, 0x806c, 0x2202, 0x5eae, 0x403e,
      0x4272, 0x4342, 0x4054, 0x602e, 0x4288, 0xd1ea, 0xbf30, 0x46c0, 0x0000, 0x0000};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + sizeof code - 4, &data, 4);
  struct State {
    StopReason reason;
    Cycle cycle;
    std::uint32_t xpsr;
    std::array<std::uint32_t, 13> regs;
    std::vector<std::uint8_t> data;
    std::uint64_t translated, words;
    bool operator==(const State& other) const {
      return reason == other.reason && cycle == other.cycle && xpsr == other.xpsr &&
             regs == other.regs && data == other.data;
    }
  };
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = core, .dsp = core == CoreType::CortexM4, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    State state{system.run(limit), cpu.cycle(), cpu.xpsr(), {}, std::vector<std::uint8_t>(16),
                cpu.translated_instructions(), cpu.translated_words()};
    for (unsigned r = 0; r < state.regs.size(); ++r) state.regs[r] = cpu.reg(r);
    EXPECT_TRUE(system.debug_read(port, base + 0x800, state.data));
    return state;
  };
  const State whole = run(true, 100000);
  ASSERT_EQ(whole.reason, StopReason::Asleep);
  EXPECT_EQ(whole.regs[0], 60u);
  EXPECT_EQ(whole.translated, 0u);
  const State native = run(false, 100000);
  EXPECT_TRUE(native == whole);
  EXPECT_GT(native.translated, core == CoreType::CortexM0Plus ? 150u : 40u);
  if (core != CoreType::CortexM33) {
    EXPECT_GT(native.words, 40u);
  }
  for (Cycle limit = 1; limit < whole.cycle; ++limit) {
    const State expected = run(true, limit);
    const State actual = run(false, limit);
    ASSERT_TRUE(actual == expected) << "limit " << limit << " cycles " << expected.cycle << ' '
                                    << actual.cycle;
  }
}

// Runs a Cortex-M4 program from RAM until it sleeps, with its literal `data`, 24 bytes of
// RAM, as the last word of `code`: translated and interpreted with a trace, whole and to
// every limit of cycles, which must leave the same state. Returns the instructions and the
// loads and stores that the translated run did natively.
std::pair<std::uint64_t, std::uint64_t> m4_matches_traced_interpreter(
    std::span<const std::uint16_t> code, std::uint32_t r0) {
  constexpr Addr base = 0x2000'0000;
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  const std::uint32_t data = base + 0x800;
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), code.size_bytes());
  std::memcpy(image.data() + 256 + code.size_bytes() - 4, &data, 4);
  for (unsigned i = 0; i < 24; ++i) image[0x800 + i] = static_cast<std::uint8_t>(i * 37 + 1);
  struct State {
    StopReason reason;
    Cycle cycle;
    std::uint32_t xpsr;
    std::array<std::uint32_t, 13> regs;
    std::vector<std::uint8_t> data;
    std::uint64_t translated, words;
    bool operator==(const State& other) const {
      return reason == other.reason && cycle == other.cycle && xpsr == other.xpsr &&
             regs == other.regs && data == other.data;
    }
  };
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    State state{system.run(limit), cpu.cycle(), cpu.xpsr(), {}, std::vector<std::uint8_t>(24),
                cpu.translated_instructions(), cpu.translated_words()};
    for (unsigned r = 0; r < state.regs.size(); ++r) state.regs[r] = cpu.reg(r);
    EXPECT_TRUE(system.debug_read(port, base + 0x800, state.data));
    return state;
  };
  const State whole = run(true, 100000);
  EXPECT_EQ(whole.reason, StopReason::Asleep);
  EXPECT_EQ(whole.regs[0], r0);
  const State native = run(false, 100000);
  EXPECT_TRUE(native == whole);
  for (Cycle limit = 1; limit < whole.cycle; ++limit) {
    const State expected = run(true, limit);
    const State actual = run(false, limit);
    if (!(actual == expected)) {
      ADD_FAILURE() << "limit " << limit << " cycles " << expected.cycle << ' ' << actual.cycle;
      break;
    }
  }
  return {native.translated, native.words};
}

// More loads and stores in a row than a block holds, so that a block starts with one whose
// address phase is in the data phase of the last one of the block before.
TEST(Dbt, CortexM4LoadsAndStoresInARowMatchTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVS r0,#0
  // loop: LDR r1,[r5]; LDR r2,[r5,#4]; LDR r3,[r5,#8]; LDR r4,[r5,#12]; LDR r6,[r5,#16];
  // LDR r7,[r5,#20]; ADDS r1,r1,r2; STR r1,[r5]; STR r3,[r5,#4]; STR r4,[r5,#8];
  // STR r6,[r5,#12]; STR r7,[r5,#16]; STR r1,[r5,#20]; ADDS r0,#1; CMP r0,#40; BNE loop; WFI
  constexpr std::array<std::uint16_t, 22> code{
      0x4d09, 0x2000, 0x6829, 0x686a, 0x68ab, 0x68ec, 0x692e, 0x696f, 0x1889, 0x6029, 0x606b,
      0x60ac, 0x60ee, 0x612f, 0x6169, 0x3001, 0x2828, 0xd1ef, 0xbf30, 0x46c0, 0x0000, 0x0000};
  // Twelve a turn of the loop, once its blocks are made: without this, eight or fewer.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).second, 12u * 28);
}

// CBZ and CBNZ, taken and not: after a store, on what the instruction before loaded, and
// to a 32-bit instruction at an odd halfword.
TEST(Dbt, CortexM4CbzMatchesTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVS r0,#0; MOVS r4,#0
  // loop: ADDS r0,#1; MOVS r2,#1; ANDS r2,r0; CBZ r2,even; ADDS r4,#3; STR r4,[r5];
  // CBNZ r4,join; ADDS r4,#1
  // even: LDR r3,[r5,#4]; CBNZ r3,join; ADD.W r4,r4,#0x10001; STR r0,[r5,#4]; MOVS r6,#7
  // join: ADD.W r4,r4,r0; CMP r0,#40; BNE loop; WFI
  constexpr std::array<std::uint16_t, 24> code{
      0x4d0a, 0x2000, 0x2400, 0x3001, 0x2201, 0x4002, 0xb11a, 0x3403,
      0x602c, 0xb934, 0x3401, 0x686b, 0xb91b, 0xf104, 0x1401, 0x6068,
      0x2607, 0xeb04, 0x0400, 0x2828, 0xd1ed, 0xbf30, 0x0000, 0x0000};
  // 306 with these translated, and 224 if they ended their blocks untranslated.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).first, 270u);
}

// LDR pc,[sp],#4, as a compiler returns with after PUSH {lr}: to an even halfword and to an
// odd one, to a 32-bit instruction, a branch and an IT.
TEST(Dbt, CortexM4LoadOfPcMatchesTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVS r0,#0; MOVS r4,#0; B loop
  // f: PUSH {lr}; ADDS r4,#1; LDR pc,[sp],#4
  // loop: BL f; ADD.W r4,r4,r0; NOP; BL f; ADD.W r4,r4,#3; BL f; BNE over; ADDS r4,#1
  // over: BL f; IT NE; ADDNE r4,#1; ADDS r0,#1; CMP r0,#40; BNE loop; WFI
  constexpr std::array<std::uint16_t, 32> code{
      0x4d0e, 0x2000, 0x2400, 0xe003, 0xb500, 0x3401, 0xf85d, 0xfb04, 0xf7ff, 0xfffa, 0xeb04,
      0x0400, 0xbf00, 0xf7ff, 0xfff5, 0xf104, 0x0403, 0xf7ff, 0xfff1, 0xd100, 0x3401, 0xf7ff,
      0xffed, 0xbf18, 0x3401, 0x3001, 0x2828, 0xd1eb, 0xbf30, 0x46c0, 0x0000, 0x0000};
  // 878, and 695 with it untranslated.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).first, 800u);
}

// DSB, DMB and ISB, after a store and not, and before a branch and an IT.
TEST(Dbt, CortexM4BarriersMatchTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVS r0,#0; MOVS r4,#0
  // loop: ADDS r0,#1; STR r0,[r5]; DSB; ISB; ADDS r4,r4,r0; DMB; IT NE; ADDNE r4,#1; ISB;
  // BNE over; ADDS r4,#1
  // over: STR r4,[r5,#4]; ISB; CMP r0,#40; DSB; BNE loop; WFI
  constexpr std::array<std::uint16_t, 28> code{
      0x4d0c, 0x2000, 0x2400, 0x3001, 0x6028, 0xf3bf, 0x8f4f, 0xf3bf, 0x8f6f, 0x1824,
      0xf3bf, 0x8f5f, 0xbf18, 0x3401, 0xf3bf, 0x8f6f, 0xd100, 0x3401, 0x606c, 0xf3bf,
      0x8f6f, 0x2828, 0xf3bf, 0x8f4f, 0xd1e9, 0xbf30, 0x0000, 0x0000};
  // 495, and 290 with them untranslated.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).first, 400u);
}

// Comparisons in IT blocks, run and skipped, and what then reads the flags: the rest of the
// IT block, another, a branch and an addition with carry.
TEST(Dbt, CortexM4ComparisonsInItBlocksMatchTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVS r0,#0; MOVS r4,#0; MOVS r2,#20
  // loop: ADDS r0,#1; MOVS r3,#3; ANDS r3,r0; ITT EQ; CMPEQ r2,r0; ADDEQ r4,#1; ADCS r4,r0;
  // CMP r3,#1; ITET NE; CMPNE r3,#2; TSTEQ r0,r2; ADDNE r4,#5; BHI over; ADDS r4,#1
  // over: CMP r0,r2; IT CS; CMP.W CS r4,r2,LSL #2; IT CC; ADDCC r4,#1; CMP r0,#40; BNE loop; WFI
  constexpr std::array<std::uint16_t, 30> code{
      0x4d0d, 0x2000, 0x2400, 0x2214, 0x3001, 0x2303, 0x4003, 0xbf04, 0x4282, 0x3401,
      0x4144, 0x2b01, 0xbf16, 0x2b02, 0x4210, 0x3405, 0xd800, 0x3401, 0x4290, 0xbf28,
      0xebb4, 0x0f82, 0xbf38, 0x3401, 0x2828, 0xd1e9, 0xbf30, 0x46c0, 0x0000, 0x0000};
  // 605, and 365 with them untranslated.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).first, 500u);
}

// VMRS to a core register: the flags of a comparison in its block and in the one before, a
// quotient's inexact, and a flag that was set before.
TEST(Dbt, CortexM4StatusToCoreRegisterMatchesTracedInterpreterAtEveryLimit) {
  // LDR r5,=data; MOVW r6,#0xed88; MOVT r6,#0xe000; MOV.W r3,#0xf00000; STR r3,[r6]; DSB; ISB;
  // MOVS r0,#0; MOVS r4,#0; MOVS r7,#2; VMOV s1,#20; VMOV s3,#3
  // loop: VMSR FPSCR,r7; ADDS r0,#1; VMOV s0,r0; VCVT.F32.U32 s0,s0; VCMP s0,s1;
  // VMRS r3,FPSCR; ADD.W r4,r3,r4,ROR #7; VDIV s2,s0,s3; BCC over; ADDS r4,#1
  // over: VMRS r3,FPSCR; ADD.W r4,r3,r4,ROR #7; VCMP s0,s3; VMRS r3,FPSCR; EORS r4,r3;
  // CMP r0,#40; BNE loop; WFI
  constexpr std::array<std::uint16_t, 50> code{
      0x4d17, 0xf64e, 0x5688, 0xf2ce, 0x0600, 0xf44f, 0x0370, 0x6033, 0xf3bf, 0x8f4f,
      0xf3bf, 0x8f6f, 0x2000, 0x2400, 0x2702, 0xeef3, 0x0a04, 0xeef0, 0x1a08, 0xeee1,
      0x7a10, 0x3001, 0xee00, 0x0a10, 0xeeb8, 0x0a40, 0xeeb4, 0x0a60, 0xeef1, 0x3a10,
      0xeb03, 0x14f4, 0xee80, 0x1a21, 0xd300, 0x3401, 0xeef1, 0x3a10, 0xeb03, 0x14f4,
      0xeeb4, 0x0a61, 0xeef1, 0x3a10, 0x405c, 0x2828, 0xd1e3, 0xbf30, 0x0000, 0x0000};
  // 494, and 396 with it untranslated.
  EXPECT_GT(m4_matches_traced_interpreter(code, 40).first, 450u);
}

// Random programs of 16-bit instructions with loads and stores of one register and several,
// stack frames, calls, returns, conditional branches and a device's register, over several
// pages, with an interrupt now and then and SysTick's at an odd period, which comes inside
// instructions too. Translated and traced, they stop at the same random
// cycles and must agree at each.
class RandomProgram {
 public:
  static constexpr Addr kCode = 0x100, kDevice = 0x4000'0000;

  // With `mpu`, it sets regions now and then and may drop to user mode. What they forbid goes to
  // HardFault, which turns the MPU off and goes back to privileged mode, to try again.
  //
  // With `fpu`, much of it is single-precision arithmetic, some on values that generated code
  // leaves to the interpreter, in the handler too. With `loops` as well, main is short loops of
  // it, some with a call.
  //
  // With `wide`, much of it is 32-bit instructions, what reads their flags, and blocks that end
  // where timing carries over to the next.
  struct Options {
    CoreType core = CoreType::CortexM0Plus;
    bool mpu = false, fpu = false, loops = false;
    bool trustzone = false;
    bool non_secure = false;  // Run in Non-secure state, by kSecureBoot.
    bool wide = false;
    [[nodiscard]] unsigned programs() const { return loops || wide ? 96 : 24; }
  };
  RandomProgram(unsigned seed, Addr ram, const Options& options)
      : random_(seed),
        ram_(ram),
        fpu_(options.fpu),
        loops_(options.loops),
        wide_(options.wide),
        v7_(options.core != CoreType::CortexM0Plus),
        v8_(options.core == CoreType::CortexM33) {
    const auto [core, mpu, fpu, loops, trustzone, non_secure, much_wide] = options;
    const std::array<std::uint32_t, 2> start{ram + 0x2000, kCode | 1};
    std::memcpy(image.data(), start.data(), sizeof start);
    at_ = kCode;
    const unsigned entry = at_;
    // Functions first, so that calls know them; the start jumps over them.
    at_ += 4;
    std::array<unsigned, 5> functions{};
    for (unsigned n = 0; n < functions.size(); ++n) {
      while (at_ % 4) put(0xbf00);
      functions[n] = at_;
      const bool frame = n % 2 == 0, wide_frame = frame && v7_ && pick(2);
      if (wide_frame) put(0xe92d);
      if (frame) put((wide_frame ? 0x4100 : 0xb500) | (list() & 0x30));  // PUSH {..,lr}
      const std::uint32_t saved = halfword(at_ - 2) & 0xff;
      for (unsigned i = 0; i < 4 + pick(20); ++i) piece(nullptr);
      patched_[n] = at_;
      put(0x2000 | low() << 8 | pick(256));  // MOVS, which main changes.
      if (wide_frame) put(0xe8bd);
      if (frame && !wide_frame && v7_ && pick(2)) {
        if (saved != 0) put(0xbc00 | saved);  // POP, and LDR pc,[sp],#4
        load_pc();
      } else {  // POP {..,pc} or BX lr
        put(wide_frame ? 0x8100 | saved : frame ? 0xbd00 | saved : 0x4770);
      }
    }
    const unsigned handler = at_;
    const bool leaf = seed % 2 != 0;
    put(leaf ? 0xb470 : 0xb570);  // PUSH {r4-r6} or {r4-r6,lr}: main may be about to use them.
    for (unsigned i = 0; i < 6; ++i) piece(nullptr);
    const bool loads = !leaf && v7_ && seed % 4 == 0;
    // POP {r4-r6}, then BX lr or LDR pc,[sp],#4; or POP {r4-r6,pc}
    put(leaf || loads ? 0xbc70 : 0xbd70);
    if (leaf) put(0x4770);
    if (loads) load_pc();
    const std::uint32_t vector = handler | 1;
    std::memcpy(image.data() + 60, &vector, 4);  // SysTick's.
    std::memcpy(image.data() + 64, &vector, 4);
    if (mpu) {
      while (at_ % 4) put(0xbf00);
      const std::uint32_t fault = at_ | 1;
      std::memcpy(image.data() + 12, &fault, 4);
      literal(0, 0xe000'ed94);
      put(0x2100);  // MOVS r1,#0
      put(0x6001);  // STR r1,[r0]
      put(0xf381);  // MSR CONTROL,r1
      put(0x8814);
      put(0x4770);
    }
    while (at_ % 4) put(0xbf00);
    const unsigned main = at_;
    at_ = entry;
    branch_link(main);
    at_ = main;
    literal(7, ram + 0x7b0);  // Near a page's end.
    if (mpu && v8_) {         // User mode may use everything until regions replace these.
      for (unsigned part = 0; part < 4; ++part) region_v8(part, part_v8(part), 0x800, 1, false);
      region_v8(4, ram + 0x1000, 0x2000, 1, false);  // The stack.
      region_v8(5, kDevice, 0x1000, 1, false);
    } else if (mpu) {
      region(0, 0, 32, 3, false);  // User mode may use everything else.
    }
    if (fpu) {
      literal(5, 0xe000'ed88);
      literal(4, 0x00f0'0000);
      put(0x602c);          // STR r4,[r5]: CPACR
      if (seed % 4 == 3) {  // No lazy stacking, or no stacking.
        literal(5, 0xe000'ef34);
        literal(4, seed % 8 == 3 ? 0x8000'0000 : 0);
        put(0x602c);  // FPCCR
      }
      put(0xf3bf);  // ISB
      put(0x8f6f);
      for (unsigned s = 0; s < 32; ++s) float_constant(s);
    }
    literal(5, 0xe000'e100);
    put(0x2001);                 // MOVS r0,#1
    put(0x6028);                 // STR r0,[r5]: interrupt 0 enabled
    literal(5, 0xe000'e010);
    literal(0, 300 + pick(700));
    put(0x6068);                 // STR r0,[r5,#4]
    put(0x2007);
    put(0x6028);                 // STR r0,[r5]: SysTick on, with its interrupt
    const unsigned loop = at_;
    while (loops && at_ - loop < 1500) short_loop(functions);
    while (at_ - loop < 1500) {
      piece(&functions);
      if (mpu && pick(12) == 0) protect();
      if (seed % 3 == 0 && pick(300) == 0) {  // Another MOVS in place of a function's.
        literal(4, 0x2000 | low() << 8 | pick(256));
        literal(5, patched_[pick(5)]);
        put(0x802c);  // STRH r4,[r5]
      }
    }
    put(0xe000 | (((loop - (at_ + 4)) / 2) & 0x7ff));
    EXPECT_LT(at_, 0x1000u);
  }

  std::vector<std::uint8_t> image = std::vector<std::uint8_t>(0x1000);

 private:
  unsigned pick(unsigned n) { return std::uniform_int_distribution<unsigned>(0, n - 1)(random_); }
  unsigned low() { return pick(6); }                 // r6 and r7 point to data.
  unsigned list() { return 1 + pick(63); }           // Of r0 to r5.
  std::uint16_t halfword(unsigned at) {
    std::uint16_t value = 0;
    std::memcpy(&value, image.data() + at, 2);
    return value;
  }
  void put(unsigned halfword) {
    const auto value = static_cast<std::uint16_t>(halfword);
    std::memcpy(image.data() + at_, &value, 2);
    at_ += 2;
  }
  void branch_link(unsigned to) {
    const std::uint32_t offset = to - (at_ + 4);
    const std::uint32_t s = offset >> 24 & 1, i1 = offset >> 23 & 1, i2 = offset >> 22 & 1;
    put(0xf000 | s << 10 | (offset >> 12 & 0x3ff));
    put(0xd000 | ((i1 ^ s) ^ 1) << 13 | ((i2 ^ s) ^ 1) << 11 | (offset >> 1 & 0x7ff));
  }
  void load_pc() {  // LDR pc,[sp],#4
    put(0xf85d);
    put(0xfb04);
  }
  // LDR rt,[pc,#0 or 2]; B over the word.
  void literal(unsigned rt, std::uint32_t value) {
    if (at_ % 4) put(0xbf00);
    put(0x4800 | rt << 8);
    put(0xe001);
    put(value & 0xffff);
    put(value >> 16);
  }
  void simple() {
    const unsigned d = low(), n = low(), m = low();
    switch (pick(16)) {
      case 0: put(0x0000 | pick(32) << 6 | m << 3 | d); break;
      case 1: put(0x0800 | pick(32) << 6 | m << 3 | d); break;
      case 2: put(0x1000 | pick(32) << 6 | m << 3 | d); break;
      case 3: put((pick(2) ? 0x1800 : 0x1a00) | m << 6 | n << 3 | d); break;
      case 4: put((pick(2) ? 0x1c00 : 0x1e00) | pick(8) << 6 | n << 3 | d); break;
      case 5: put(0x2000 | pick(4) << 11 | d << 8 | pick(256)); break;
      case 6:
      case 7:
      case 8:
      case 9: put(0x4000 | pick(16) << 6 | m << 3 | d); break;
      case 10:  // MOV, some to r8-r12: SP must stay where the stack is.
        put(0x4600 | (d < 5 ? pick(2) : 0U) << 7 | (pick(3) ? m : 13) << 3 | d);
        break;
      case 11: put(0x4400 | (pick(4) ? 8 + pick(4) : 13) << 3 | d); break;       // ADD d,r8-r11 or SP
      case 12: put(0xb200 | pick(4) << 6 | m << 3 | d); break;
      case 13: put(0xa000 | pick(2) << 11 | d << 8 | pick(256)); break;  // ADR, ADD d,sp
      case 14: put(0xba00 | (pick(2) ? 0U : 1U) << 6 | m << 3 | d); break;
      default: put(0x4280 | m << 3 | d); break;
    }
  }
  // One 32-bit instruction, half of them with a result that the Cortex-M33 has late.
  void wide() {
    const unsigned d = low(), n = low(), m = low(), a = low();
    if (pick(2)) {
      wide_too(d, n, m);
      return;
    }
    if (wide_ && pick(4) == 0) {  // SMULL, UMULL, SMLAL, UMLAL, SMLALxy and UMAAL
      constexpr std::array<unsigned, 9> kFirst{0xfb80, 0xfba0, 0xfbc0, 0xfbe0, 0xfbc0,
                                               0xfbc0, 0xfbc0, 0xfbc0, 0xfbe0};
      constexpr std::array<unsigned, 9> kSecond{0, 0, 0, 0, 0x80, 0x90, 0xa0, 0xb0, 0x60};
      const unsigned which = pick(9);
      put(kFirst[which] | n);
      put(d << 12 | (d + 1 + pick(5)) % 6 << 8 | kSecond[which] | m);
      return;
    }
    switch (pick(10)) {
      case 0:
      case 1:  // MUL.W
        put(0xfb00 | n);
        put(0xf000 | d << 8 | m);
        break;
      case 2:
      case 3:  // MLA
        put(0xfb00 | n);
        put(a << 12 | d << 8 | m);
        break;
      case 4:  // UXTAB, UXTB.W
        put(0xfa50 | (pick(2) ? n : 15));
        put(0xf080 | d << 8 | m);
        break;
      case 5:  // ADD.W d,n or SP,m,LSL #n
        put(0xeb00 | (pick(3) ? n : 13));
        put(pick(4) << 12 | d << 8 | pick(4) << 6 | m);
        break;
      case 6:  // MOVW
        put(0xf240 | pick(16));
        put(pick(8) << 12 | d << 8 | pick(256));
        break;
      case 7:  // SUBS.W d,n,#n
        put(0xf1b0 | n);
        put(d << 8 | pick(256));
        break;
      default:  // LDR.W or STR.W
        put(0xf8c7 | pick(2) << 4);
        put(m << 12 | pick(32) * 4);
        break;
    }
  }
  void wide_too(unsigned d, unsigned n, unsigned m) {
    const unsigned shift = pick(3) ? pick(8) << 12 | pick(4) << 6 : 0, type = pick(4) << 4;
    const unsigned sets = pick(2) << 4;
    switch (pick(12)) {
      case 0:
      case 1:
      case 2:
      case 3: {  // Data processing with a shifted register, some of it MOV and MVN, or to compare.
        constexpr std::array<unsigned, 10> kOperations{0, 1, 2, 3, 4, 8, 10, 11, 13, 14};
        const unsigned operation = kOperations[pick(10)];
        const bool moves = (operation == 2 || operation == 3) && pick(3) == 0;
        const bool compares =
            (operation == 0 || operation == 4 || operation == 8 || operation == 13) && pick(3) == 0;
        put(0xea00 | operation << 5 | (compares ? 16 : sets) | (moves ? 15 : n));
        put(shift | (compares ? 15 : d) << 8 | type | m);
        break;
      }
      case 4:  // MOVT, by itself
        put(0xf2c0 | pick(16));
        put(pick(8) << 12 | d << 8 | pick(256));
        break;
      case 5:  // MOVW and MOVT
        put(0xf240 | pick(16));
        put(pick(8) << 12 | d << 8 | pick(256));
        put(0xf2c0 | pick(16));
        put(pick(8) << 12 | d << 8 | pick(256));
        break;
      case 6:  // RSB and MVN of a constant
        put((pick(2) ? 0xf1c0 | n : 0xf06f) | sets);
        put(pick(8) << 12 | d << 8 | (pick(4) ? pick(256) : 0));
        break;
      case 7:  // CLZ
        put(0xfab0 | m);
        put(0xf080 | d << 8 | m);
        break;
      case 8:  // SXTH, UXTH, SXTB and UXTB of a rotated register
        put(0xfa0f | pick(2) << 4 | pick(2) << 6);
        put(0xf080 | d << 8 | pick(4) << 4 | m);
        break;
      case 9:  // ADDW and SUBW, some of SP
        put((pick(2) ? 0xf200 : 0xf2a0) | (pick(3) ? n : 13));
        put(pick(8) << 12 | d << 8 | pick(256));
        break;
      case 10:  // ADD.W and SUB.W, the same
        put((pick(2) ? 0xf100 : 0xf1a0) | sets | (pick(3) ? n : 13));
        put(d << 8 | pick(256));
        break;
      default:  // LDRD or STRD, up or down, through r7
        put(0xe9c7 | pick(2) << 4 | (pick(4) || in_it_ ? 0 : 0x20));
        put(d << 12 | (d + 1 + pick(5)) % 6 << 8 | pick(64));
        if (halfword(at_ - 4) & 0x20) {  // Back again, if it moved r7.
          put(0xf1a7);
          put(0x0700 | (halfword(at_ - 4) & 0xff) * 4 % 256);
          if ((halfword(at_ - 6) & 0xff) * 4 >= 256) {
            put(0xf5a7);
            put(0x7780);
          }
        }
        break;
    }
  }
  // Of several registers, up or down, moving the base or not.
  void wide_multiple() {
    put(0x463e);                        // MOV r6,r7
    put(0x3600 | (16 + pick(48)) * 4);  // ADDS r6,#n
    const unsigned mode = pick(2) ? 0xe880 : 0xe900;
    const bool loads = pick(2) != 0;
    put(mode | pick(2) << 5 | (loads ? 16U : 0U) | 6);
    unsigned registers = list() | list();
    if (std::popcount(registers) < 2) registers = 0x15;
    put(registers | (pick(3) ? 0 : 0x1000 | (loads ? 0 : 0x4000)));  // r12, and LR to store
  }
  void it_block() {
    const unsigned length = 1 + pick(4);
    // Each after the first has that one's condition or the opposite. Then a 1.
    put(0xbf00 | pick(14) << 4 | pick(1U << (length - 1)) << (5 - length) | 1U << (4 - length));
    in_it_ = true;
    for (unsigned i = 0; i < length; ++i) {
      if (pick(5) == 0) {
        wide();
      } else if (pick(8) == 0) {
        put(0x6000 | pick(2) << 11 | pick(32) << 6 | 7 << 3 | low());
      } else {
        simple();
      }
    }
    in_it_ = false;
  }
  // LDR.W, LDRSB.W and the like of SP, some of what is below it, and stores as memory() has them.
  void wide_stack() {
    const unsigned size = pick(3), t = pick(3) ? low() : 8 + pick(4);
    if (pick(4) == 0) {
      put(0xf81d | size << 5);
      put(t << 12 | 0xc00 | (4 + pick(8)) * 4);
    } else {
      const bool stores = room_ && pick(2);
      put(stores ? 0xf88d | size << 5 : 0xf89d | size << 5 | (size < 2 ? pick(2) << 8 : 0U));
      put(t << 12 | pick(4) * 4);
    }
  }
  void memory() {
    const unsigned t = low();
    if (wide_ && pick(6) == 0) {
      wide_stack();
      return;
    }
    if (wide_ && pick(6) == 0) {  // Of the vectors and the code after them.
      put(0x2600 | pick(64) * 4);                       // MOVS r6,#n
      put(0x6800 | pick(32) << 6 | 6 << 3 | t);         // LDR t,[r6,#n]
      if (pick(2)) put(0x6038 | pick(32) << 6 | t);     // STR t,[r7,#n]
      return;
    }
    if (v7_ && pick(5) == 0) {
      wide_multiple();
      return;
    }
    switch (pick(8)) {
      case 0:
      case 1: put(0x6000 | pick(2) << 11 | pick(32) << 6 | 7 << 3 | t); break;
      case 2: put(0x7000 | pick(2) << 11 | pick(32) << 6 | 7 << 3 | t); break;
      case 3: put(0x8000 | pick(2) << 11 | pick(32) << 6 | 7 << 3 | t); break;
      case 4:  // SP's: a store only where there is room, not over what a function has saved.
        put((room_ && pick(2) ? 0x9000 : 0x9800) | t << 8 | pick(4));
        break;
      case 5: {  // By a register, of any size.
        const unsigned index = low();
        put(0x2000 | index << 8 | pick(32) * 4);
        put(0x5000 | pick(8) << 9 | index << 6 | 7 << 3 | t);
        break;
      }
      default:
        put(0x463e);                 // MOV r6,r7
        put(0x3600 | pick(64) * 4);  // ADDS r6,#n: over the end of a page, some of them.
        if (pick(2)) {
          put(0xc000 | 6 << 8 | list());  // STM r6!
        } else {
          put(0xc800 | 6 << 8 | list() | pick(2) << 6);  // LDM, with its base loaded or not.
        }
        break;
    }
  }
  // Sets a region of 1 << log2 bytes and turns the MPU on.
  void region(unsigned number, Addr at, unsigned log2, unsigned permission, bool never_execute,
              unsigned without = 0) {
    literal(5, 0xe000'ed9c);
    literal(4, at | 0x10 | number);
    put(0x602c);  // STR r4,[r5]
    literal(
        4, (never_execute ? 1U << 28 : 0U) | permission << 24 | without << 8 | (log2 - 1) << 1 | 1);
    put(0x606c);  // STR r4,[r5,#4]
    put(0x3d08);  // SUBS r5,#8
    put(0x2405);  // MOVS r4,#5
    put(0x602c);
  }
  // Armv8-M's regions may not overlap, so each has 2 KiB of code or data of its own. Privileged
  // code may use what is in none, and user mode may not.
  Addr part_v8(unsigned number) const { return (number < 2 ? 0 : ram_ - 0x1000) + number * 0x800; }
  void region_v8(unsigned number, Addr at, unsigned size, unsigned permission, bool never_execute) {
    literal(5, 0xe000'ed98);
    put(0x2400 | number);
    put(0x602c);  // STR r4,[r5]: RNR
    literal(4, at | permission << 1 | (never_execute ? 1U : 0U));
    put(0x606c);  // STR r4,[r5,#4]: RBAR
    literal(4, (at + size - 32) | 1);
    put(0x60ac);  // STR r4,[r5,#8]: RLAR
    put(0x3d04);  // SUBS r5,#4
    put(0x2405);  // MOVS r4,#5: on, with the default map for what is in no region
    put(0x602c);
  }
  // Not where the stack is, since a fault's frame goes there.
  void protect() {
    if (v8_) {
      const unsigned number = pick(4), size = 0x100U << pick(4);
      constexpr std::array<unsigned, 8> kPermissions{1, 1, 1, 3, 3, 0, 1, 2};
      region_v8(number, part_v8(number) + pick(0x800 / size) * size, size, kPermissions[pick(8)],
                pick(6) == 0);
      user_mode();
      return;
    }
    const bool code = pick(2) == 0;
    const unsigned log2 = 8 + pick(5), size = 1U << log2;
    const Addr at = (code ? 0 : ram_) + pick(0x1000 / size) * size;
    constexpr std::array<unsigned, 8> kPermissions{3, 3, 3, 6, 6, 2, 1, 0};
    region(1 + pick(6), at, log2, kPermissions[pick(8)], pick(6) == 0,
           pick(3) == 0 ? pick(256) : 0);
    user_mode();
  }
  void user_mode() {
    if (pick(4) == 0) {
      put(0x2401);
      put(0xf384);  // MSR CONTROL,r4
      put(0x8814);
    }
  }
  // Most of them low, so that they depend on each other.
  unsigned single() { return pick(6) ? pick(loops_ ? 3 : 8) : pick(32); }
  void float_constant(unsigned s) {
    constexpr std::array<std::uint32_t, 20> kValues{
        0x3f80'0000, 0x3f00'0000, 0x3dcc'cccd, 0xc02c'cccd, 0x4049'0fdb, 0x3f7f'be77, 0xbf40'0000,
        0x42f6'e979, 0x0000'0000, 0x8000'0000, 0x0da2'4260, 0x9e3c'e508, 0x0080'0000, 0x0080'0001,
        0x0000'0001, 0x7f61'b1e6, 0xff7f'ffff, 0x7f80'0000, 0x7fc0'1234, 0x7fa0'0000};
    const std::uint32_t value = kValues[pick(30) ? pick(10) : pick(20)];
    if (at_ % 4) put(0xbf00);
    put(0xed9f | (s & 1) << 6);  // VLDR s,[pc,#4]; B over the word; NOP
    put(0x0a01 | s >> 1 << 12);
    put(0xe002);
    put(0xbf00);
    put(value & 0xffff);
    put(value >> 16);
  }
  void floating() {
    const unsigned d = single(), n = single(), m = single();
    const auto three = [&](unsigned first, unsigned second) {
      put(first | (d & 1) << 6 | n >> 1);
      put(0x0a00 | second | d >> 1 << 12 | (n & 1) << 7 | (m & 1) << 5 | m >> 1);
    };
    const auto two = [&](unsigned first, unsigned second) {
      put(first | (d & 1) << 6);
      put(0x0a40 | second | d >> 1 << 12 | (m & 1) << 5 | m >> 1);
    };
    const unsigned r = low(), subtract = pick(2) << 6;
    switch (pick(32)) {
      case 0:
      case 1:
      case 2:
      case 3:
        three(0xee20, pick(4) ? 0 : 0x40);
        break;  // VMUL, VNMUL
      case 4:
      case 5:
      case 6:
      case 7:
        three(0xee30, subtract);
        break;  // VADD, VSUB
      case 8:
        three(0xee00, subtract);
        break;  // VMLA, VMLS
      case 9:
        three(0xee10, subtract);
        break;  // VNMLS, VNMLA
      case 10:
        three(0xeea0, subtract);
        break;  // VFMA, VFMS
      case 11:
        three(0xee90, subtract);
        break;  // VFNMS, VFNMA
      case 12:
        two(0xeeb0, 0);
        break;  // VMOV
      case 13:
        two(0xeeb0, 0x80);
        break;  // VABS
      case 14:
        two(0xeeb1, 0);
        break;  // VNEG
      case 15:  // VMOV of a constant
        put(0xeeb0 | (d & 1) << 6 | pick(16));
        put(0x0a00 | d >> 1 << 12 | pick(16));
        break;
      case 16:
      case 17:  // VMOV with a core register
        put(0xee00 | pick(2) << 4 | n >> 1);
        put(0x0a10 | r << 12 | (n & 1) << 7);
        break;
      case 18:
      case 19:
      case 20:  // VLDR or VSTR, of an S or D register: where the integer code stores nothing.
        put(0xed87 | pick(2) << 4 | (d & 1) << 6);
        put(0x0a00 | d >> 1 << 12 | (128 + pick(16)));
        break;
      case 21:
        put(0xed87 | pick(2) << 4);
        put(0x0b00 | pick(8) << 12 | (128 + pick(16)));
        break;
      case 24: {  // MOV r6,r7; ADDS r6,#n; VLDM or VSTM of a few, S or D, up or down.
        const unsigned count = 1 + pick(4), doubles = pick(3) == 0 ? 1 : 0;
        put(0x463e);
        put(0x3600 | (192 + 4 * pick(16)));  // Over the end of a page, some of them.
        constexpr std::array<unsigned, 3> kModes{0xec80, 0xeca0, 0xed20};
        put(kModes[pick(3)] | pick(2) << 4 | 6);
        put(0x0a00 | doubles << 8 | pick(8) << 12 | count * (1 + doubles));
        break;
      }
      case 25:
        if (pick(2)) {  // VPUSH, then VPOP of others.
          const unsigned count = 1 + pick(4);
          put(0xed2d);
          put(0x0a00 | pick(8) << 12 | count);
          put(0xecbd);
          put(0x0a00 | pick(8) << 12 | count);
        }
        break;
      case 22:
        if (pick(4) == 0) {
          if (pick(2)) {
            three(0xee80, 0);  // VDIV
          } else {
            two(0xeeb1, 0x80);  // VSQRT
          }
        } else if (pick(4)) {
          const unsigned signals = pick(2) << 7;
          if (pick(4)) {
            two(0xeeb4, signals);  // VCMP or VCMPE
          } else {                 // With zero
            put(0xeeb5 | (d & 1) << 6);
            put(0x0a40 | signals | d >> 1 << 12);
          }
          if (pick(3) == 0) floating();
          put(0xeef1);  // VMRS APSR_nzcv,FPSCR
          put(0xfa10);
          if (pick(3) == 0) {  // IT, or ITE, and VMOV.
            const unsigned condition = pick(14), both = pick(2);
            put(0xbf00 | condition << 4 | (both ? (condition & 1 ? 4 : 12) : 8));
            for (unsigned i = 0; i <= both; ++i) two(0xeeb0, 0);
          } else if (pick(2)) {  // B<cond> over one.
            put(0xd001 | pick(14) << 8);
            two(0xeeb0, 0);
          }
        } else {
          put(0xeef1);  // VMRS r,FPSCR
          put(0x0a10 | r << 12);
        }
        break;
      case 23:
        if (pick(4) == 0) {  // FPSCR: cleared, or for a while with other modes.
          put(0x2400 | (pick(3) ? 0 : pick(16) << 2));  // MOVS r4,#n; LSLS r4,r4,#20
          put(0x0524);
          put(0xeee1);  // VMSR
          put(0x4a10);
          // Then cleared, now and then not until this comes again.
          if (pick(4) != 0) {
            for (unsigned i = 0; i < pick(3); ++i) three(0xee20, 0);
            put(0x2400);
            put(0xeee1);
            put(0x4a10);
          }
        }
        break;
      case 26:
      case 27:
        if (v8_ && pick(2)) {
          if (pick(2)) {
            three(0xfe80, subtract);  // VMAXNM, VMINNM
          } else {
            three(0xfe00 | pick(4) << 4, 0);  // VSEL
          }
        } else if (pick(2)) {
          two(0xeeb8, pick(2) << 7);  // VCVT.F32 from U32 or S32
        } else {
          two(0xeebc | pick(2), pick(4) ? 0x80 : 0);  // VCVT or VCVTR to U32 or S32
        }
        break;
      case 28: {  // IT and VMOV with the FPU busy or just done.
        if (pick(3) == 0) {
          three(0xee80, 0);  // VDIV
        } else {
          product();
        }
        for (unsigned i = 0; i < pick(4); ++i) simple();
        put(0xbf08 | pick(14) << 4);
        two(0xeeb0, 0);
        break;
      }
      case 29: {  // Through an address that is not known at the start, straight after another.
        if (pick(2)) product();
        put(0x2000 | r << 8 | pick(16) * 4);
        put(0x1800 | r << 6 | 7 << 3 | 6);  // ADDS r6,r7,r
        put(0x6838 | low());                // LDR r,[r7]
        put(0xed86 | pick(2) << 4 | (d & 1) << 6);
        put(0x0a00 | d >> 1 << 12 | (112 + pick(16)));  // VSTR or VLDR
        break;
      }
      default:
        float_constant(d);
        break;
    }
  }
  // Of short loops and what they call, which leave r12 alone.
  void loop_piece() {
    switch (pick(6)) {
      case 0:
        put(0x4000 | pick(16) << 6 | low() << 3 | low());
        break;
      case 1:  // B<cond> over one, which makes short blocks.
        put(0xd001 | pick(14) << 8);
        product();
        break;
      case 2: {  // A result that a store waits for, though it overlaps the LDR or STR before.
        product();
        put(0x6000 | pick(2) << 11 | pick(32) << 6 | 7 << 3 | low());
        const unsigned d = single();
        put(0xed87 | (d & 1) << 6);
        put(0x0a00 | d >> 1 << 12 | (128 + pick(16)));
        break;
      }
      default:
        floating();
        break;
    }
  }
  void product() {  // VMLA or VMUL
    const unsigned d = single(), n = single(), m = single();
    put((pick(2) ? 0xee00 : 0xee20) | (d & 1) << 6 | n >> 1);
    put(0x0a00 | d >> 1 << 12 | (n & 1) << 7 | (m & 1) << 5 | m >> 1);
  }
  void short_loop(const std::array<unsigned, 5>& functions) {
    float_constant(pick(8));
    float_constant(pick(8));
    put(0x2000 | (2 + pick(16)));  // MOVS r0,#n; MOV r12,r0
    put(0x4684);
    const unsigned loop = at_;
    for (unsigned i = 0; i < 1 + pick(4); ++i) loop_piece();
    if (pick(4) == 0) branch_link(functions[pick(5)]);
    put(0xf1bc);  // SUBS.W r12,r12,#1
    put(0x0c01);
    for (unsigned i = 0; i < pick(3); ++i) product();
    put(0xd100 | (((loop - (at_ + 4)) / 2) & 0xff));  // BNE
  }
  void barrier() {  // DSB, DMB or ISB
    put(0xf3bf);
    put(0x8f4f + (pick(3) << 4));
  }
  // One that no block holds, so that one ends before it and another starts after.
  void interpreted() {
    const unsigned d = low(), m = low();
    if (pick(2)) {
      put(0xba00 | m << 3 | d);  // REV
    } else if (pick(2)) {
      put(0xfbb0 | low());  // UDIV, of several cycles
      put(0xf0f0 | d << 8 | m);
    } else {
      put(0xfa90 | m);  // RBIT
      put(0xf0a0 | d << 8 | m);
    }
  }
  void lone_branch() {
    const unsigned over = at_ % 4 ? 1 : 2;
    put(pick(3) ? 0xd000 | pick(14) << 8 | (over - 1) : 0xe000 | (over - 1));
    for (unsigned i = 0; i < over; ++i) simple();
    wide_too(low(), low(), low());
  }
  void wide_piece(const std::array<unsigned, 5>* functions) {
    const auto branch = [&] {  // B<cond> over one.
      put(0xd000 | pick(14) << 8);
      simple();
    };
    switch (pick(14)) {
      case 0:
      case 1:
      case 2:
      case 3:
        wide_too(low(), low(), low());
        switch (pick(5)) {
          case 0:
            put(0x4140 | low() << 3 | low());
            break;  // ADCS
          case 1:
          case 2:
            branch();
            break;
          case 3:
            it_block();
            break;
          default:
            break;
        }
        break;
      case 4:
        for (unsigned i = 0; i < 1 + pick(3); ++i) wide_multiple();
        if (pick(2)) interpreted();
        break;
      case 5:
        if (pick(2)) put(0x6038 | pick(32) << 6 | low());  // STR
        for (unsigned i = 0; i < 1 + pick(3); ++i) barrier();
        if (pick(2)) interpreted();
        break;
      case 6:  // As a block fills up, or at its start, what can issue with the one before.
        interpreted();
        if (pick(3)) {
          for (unsigned i = 0; i < 14 + pick(2); ++i) put(0x3000 | low() << 8 | pick(256));
          if (pick(2)) put(0x6038 | pick(2) << 11 | pick(32) << 6 | low());
        }
        switch (pick(3)) {
          case 0:
            put(0xbf00);
            break;
          case 1:
            branch();
            break;
          default:
            it_block();
            break;
        }
        break;
      case 7: {  // What the branch leaves for the instruction after it: a late result.
        const unsigned d = low();
        put(0xbf08 | pick(14) << 4);   // IT
        put(0x4340 | low() << 3 | d);  // MUL
        branch();
        put(0x1c40 | d << 3 | low());  // ADDS r,d,#1
        break;
      }
      case 8:  // Or a call's return, before one at an odd halfword.
        if (functions == nullptr) break;
        if (at_ % 4) put(0xbf00);
        branch_link((*functions)[pick(5)]);
        put(0xbf00);
        wide_too(low(), low(), low());
        break;
      case 9:  // Branches alone in their blocks, the last to a 32-bit one at an odd halfword.
        if (functions != nullptr && pick(2)) {
          branch_link((*functions)[pick(5)]);
        } else {
          interpreted();
        }
        lone_branch();
        break;
      case 11: {  // B<cond>.W at an odd halfword, reached by a branch, then others.
        if (at_ % 4) put(0xbf00);
        put(0xd000 | pick(14) << 8);
        simple();
        simple();
        put(0xf000 | pick(14) << 6);  // Over one.
        put(0x8001);
        put(0xd000 | pick(14) << 8);
        simple();
        lone_branch();
        break;
      }
      case 12: {  // A load or store that starts a block and overlaps the one that ends the last.
        const unsigned r = low();
        put(0x2000 | r << 8 | pick(32) * 4);
        put(0x1800 | r << 6 | 7 << 3 | 6);                    // ADDS r6,r7,r
        put(0x6838 | pick(32) << 6 | low());                  // LDR
        put(0x6030 | pick(2) << 11 | pick(32) << 6 | low());  // STR or LDR, by r6
        if (pick(4)) {
          it_block();
        } else {
          lone_branch();
        }
        break;
      }
      case 10:  // IT as a block's first or second.
        interpreted();
        if (pick(3) == 0) put(0x6038 | pick(2) << 11 | pick(32) << 6 | low());  // STR or LDR
        if (pick(2)) simple();
        it_block();
        break;
      default:
        interpreted();
        if (pick(2)) simple();
        branch();
        break;
    }
  }
  void piece(const std::array<unsigned, 5>* functions) {
    if (wide_ && pick(2)) {
      wide_piece(functions);
      return;
    }
    if (loops_) {
      loop_piece();
      return;
    }
    if (fpu_ && pick(2) == 0) {
      for (unsigned i = 0; i < 1 + pick(6); ++i) floating();
      return;
    }
    if (v7_ && pick(4) == 0) {
      const unsigned kind = pick(12);
      if (kind == 11) {  // DSB, DMB or ISB
        barrier();
      } else if (kind == 10) {  // B<cond>.W, or B.W, over a few.
        const unsigned branch = at_;
        at_ += 4;
        for (unsigned i = 0; i < 1 + pick(4); ++i) pick(3) ? simple() : wide();
        const unsigned end = at_;
        at_ = branch;
        const bool always = pick(4) == 0;
        put(0xf000 | (always ? 0 : pick(14) << 6));
        put((always ? 0xb800 : 0x8000) | (end - branch - 4) / 2);
        at_ = end;
      } else if (kind == 9) {  // Compared, then a branch over one: often at an odd halfword.
        put(0x4280 | low() << 3 | low());
        put(0xd000 | pick(14) << 8);
        simple();
      } else if (kind == 8) {  // A pointer, stored and loaded, then used at once.
        const unsigned at = pick(4) << 6;
        put(0x463e);
        put(0x3600 | pick(64) * 4);  // MOV r6,r7; ADDS r6,#n
        put(0x603e | at);            // STR r6,[r7,#at]
        put(0x683e | at);            // LDR r6,[r7,#at]
        put(0x6030 | pick(2) << 11 | pick(4) << 6 | low());
        put(0x6038 | pick(2) << 11 | pick(4) << 6 | low());
      } else if (kind < 3) {
        wide();
      } else if (kind < 5) {
        it_block();
      } else if (kind == 5) {
        put(0xbf00);
      } else {  // CBZ or CBNZ over a few.
        const unsigned branch = at_;
        put(0);
        for (unsigned i = 0; i < 1 + pick(4); ++i) pick(3) ? simple() : wide();
        const unsigned end = at_;
        at_ = branch;
        put(0xb100 | pick(2) << 11 | (end - branch - 4) / 2 << 3 | low());
        at_ = end;
      }
      return;
    }
    const unsigned kind = pick(20);
    if (kind < 9) {
      simple();
    } else if (kind < 13) {
      memory();
    } else if (kind < 15) {  // B<cond> over a few.
      const unsigned branch = at_;
      put(0);
      for (unsigned i = 0; i < 1 + pick(4); ++i) simple();
      const unsigned end = at_;
      at_ = branch;
      put(0xd000 | pick(14) << 8 | (end - branch - 4) / 2);
      at_ = end;
    } else if (kind < 17) {  // A frame.
      const unsigned saved = list();
      unsigned taken = 0;
      while (std::popcount(taken) != std::popcount(saved)) taken = list();
      put(0xb400 | saved);
      put(0xb084);  // SUB sp,#16
      room_ = true;
      for (unsigned i = 0; i < pick(5); ++i) pick(2) ? simple() : memory();
      room_ = false;
      put(0xb004);
      put(0xbc00 | taken);
    } else if (kind == 17) {
      literal(5, kDevice + pick(4) * 4);
      put(0x6800 | pick(2) << 11 | 5 << 3 | pick(5));  // LDR or STR
    } else if (functions != nullptr) {
      const unsigned to = (*functions)[pick(5)];
      if (kind == 18) {
        branch_link(to);
      } else {
        literal(4, to | 1);
        put(0x47a0);  // BLX r4
      }
    }
  }

  std::mt19937 random_;
  Addr ram_;
  bool fpu_, loops_, wide_, v7_, v8_;
  bool room_ = false, in_it_ = false;
  std::array<unsigned, 5> patched_{};
  unsigned at_ = 0;
};

// Each address of a span has the answer that it gives, and those beside it another.
TEST(Mpu, SpansAreAsLongAsTheirAnswerHolds) {
  std::mt19937 random(5);
  const auto pick = [&](unsigned n) {
    return std::uniform_int_distribution<unsigned>(0, n - 1)(random);
  };
  using Kind = std::pair<Mpu::Pmsa, unsigned>;  // And how many regions.
  for (const auto& [pmsa, regions] : {Kind{Mpu::Pmsa::V6, 8}, Kind{Mpu::Pmsa::V7, 8},
                                      Kind{Mpu::Pmsa::V7, 16}, Kind{Mpu::Pmsa::V8, 8}}) {
    const bool v8 = pmsa == Mpu::Pmsa::V8;
    for (unsigned round = 0; round < 60; ++round) {
      Mpu mpu(pmsa, regions);
      const Addr base = pick(3) == 0 ? 0xffff'c000 : pick(2) != 0 ? 0 : 0x2000'0000;
      for (unsigned n = 0; n < 1 + pick(regions); ++n) {
        mpu.write(8, n);
        if (v8) {
          const Addr first = base + pick(0x200) * 32;
          mpu.write(0xc, first | pick(4) << 1 | pick(2));
          mpu.write(0x10, std::min(base + 0x3fff, first + pick(0x80) * 32) | (pick(8) != 0));
        } else {
          const unsigned log2 = pick(12) == 0 ? 32 : 5 + pick(9);
          const Addr at = log2 == 32 ? 0 : base + (pick(0x4000) >> log2 << log2);
          mpu.write(0xc, at);
          mpu.write(0x10, pick(2) << 28 | pick(8) << 24 | (pick(2) ? pick(256) << 8 : 0) |
                              (log2 - 1) << 1 | (pick(8) != 0));
        }
      }
      mpu.write(4, 1 | pick(2) << 2);
      for (const auto access : {Mpu::Access::Read, Mpu::Access::Write, Mpu::Access::Execute}) {
        for (const bool privileged : {false, true}) {
          for (Addr offset = 0; offset < 0x4000; offset += 32) {
            const Addr addr = base + offset + pick(32);
            const Mpu::Span span = mpu.span(addr, access, privileged);
            ASSERT_TRUE(span.holds(addr));
            ASSERT_EQ(span.allowed, mpu.allows(addr, access, privileged));
            if (span.first != 0) {
              ASSERT_NE(span.allowed, mpu.allows(span.first - 1, access, privileged));
            }
            if (span.last != ~Addr{0}) {
              ASSERT_NE(span.allowed, mpu.allows(span.last + 1, access, privileged));
            }
            for (std::uint64_t a = std::max(span.first, base);
                 a <= std::min<std::uint64_t>(span.last, std::uint64_t{base} + 0x3fff); a += 32) {
              ASSERT_EQ(span.allowed, mpu.allows(static_cast<Addr>(a), access, privileged));
            }
          }
        }
      }
    }
  }
}

// Secure code at 0x1000'5000 for a Cortex-M33 with the Security extension. It makes the
// program's memory Non-secure with the SAU, but for 32 bytes near the start of the data's second
// page, gives Non-secure state interrupt 0 and the FPU, and starts the program there with BXNS. An
// instruction that then uses those 32 bytes is a SecureFault, which it steps over: they are all of
// 16 bits. For any other fault it turns Non-secure state's MPU off and makes it privileged.
constexpr std::array<std::uint32_t, 53> kSecureBoot{
    0x1000'5400, 0x1000'5041, 0x0000'0000, 0x1000'5083, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x1000'5083, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x0000'0000, 0x0000'0000, 0xa117'481f, 0xc918'2200, 0x60c3'6082, 0x3201'6104, 0xd1f8'2a04,
    0x6003'2301, 0x6003'481a, 0xf640'481a, 0x6003'4300, 0x8f4f'f3bf, 0x8f6f'f3bf, 0x6803'2000,
    0x8888'f383, 0xf023'6843, 0x2100'0301, 0x2400'2200, 0x4a12'471c, 0x6011'6811, 0xf3ef'b129,
    0x6981'8088, 0x6181'3102, 0x4a0e'4770, 0xf381'6011, 0x4770'8894, 0x0000'0000, 0x0000'0fe1,
    0x2000'0000, 0x2000'0801, 0x2000'0840, 0x2000'2fe1, 0x4000'0000, 0x4fff'ffe1, 0xe000'edd0,
    0xe000'e380, 0xe000'ed8c, 0xe000'ede4, 0xe002'ed94};
// The same, but it calls the program's start 100 times with BLXNS.
constexpr std::array<std::uint32_t, 54> kSecureCalls{
    0x1000'5400, 0x1000'5041, 0x0000'0000, 0x1000'5087, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x1000'5087, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x0000'0000, 0x0000'0000, 0xa118'4820, 0xc918'2200, 0x60c3'6082, 0x3201'6104, 0xd1f8'2a04,
    0x6003'2301, 0x6003'481b, 0xf640'481b, 0x6003'4300, 0x8f4f'f3bf, 0x8f6f'f3bf, 0x6803'2000,
    0x8888'f383, 0xf023'6843, 0x2100'0301, 0x479c'2464, 0xd1fc'3c01, 0x4a12'e7fe, 0x6011'6811,
    0xf3ef'b129, 0x6981'8088, 0x6181'3102, 0x4a0e'4770, 0xf381'6011, 0x4770'8894, 0x0000'0000,
    0x0000'0fe1, 0x2000'0000, 0x2000'0801, 0x2000'0840, 0x2000'2fe1, 0x4000'0000, 0x4fff'ffe1,
    0xe000'edd0, 0xe000'e380, 0xe000'ed8c, 0xe000'ede4, 0xe002'ed94};
// The same, but it uses the FPU before each of 200 calls, takes it from Non-secure state for the
// last 60, and works FPSCR and FPCCR into r6. It clears CONTROL.SFPA too, for a new context. It
// steps over 16 bits at any fault.
constexpr std::array<std::uint32_t, 82> kSecureFloatCalls{
    0x1000'6000, 0x1000'5041, 0x0000'0000, 0x1000'50eb, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x1000'50eb, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000, 0x0000'0000,
    0x0000'0000, 0x0000'0000, 0xa131'4839, 0xc918'2200, 0x60c3'6082, 0x3201'6104, 0xd1f8'2a04,
    0x6003'2301, 0x6003'4834, 0xf640'4834, 0x6003'4300, 0x8f4f'f3bf, 0x8f6f'f3bf, 0x6803'2000,
    0x8888'f383, 0xf023'6843, 0x482e'0301, 0x0170'f44f, 0x482d'6001, 0xf3bf'6001, 0xf3bf'8f4f,
    0xeeb7'8f6f, 0xeef5'0a08, 0xeec0'0a0c, 0xeeb7'0a80, 0xeef0'2a00, 0x24c8'2a60, 0x2600'4d25,
    0x46b0'4f21, 0x1a20'ee20, 0x1a00'ee71, 0x2a10'eef1, 0xf3ef'4056, 0xf022'8214, 0xf382'0208,
    0xee60'8814, 0xeef1'1aa0, 0xea82'2a10, 0x479c'06f6, 0xea82'682a, 0x3c01'0676, 0xbf08'2c3c,
    0x8000'f8c7, 0xd1e1'2c00, 0x4a15'e7fe, 0x6011'6811, 0x8088'f3ef, 0x3102'6981, 0x4770'6181,
    0x6011'4a11, 0x8894'f381, 0xbf00'4770, 0x0000'0000, 0x0000'0fe1, 0x2000'0000, 0x2000'0801,
    0x2000'0840, 0x2000'2fe1, 0x4000'0000, 0x4fff'ffe1, 0xe000'edd0, 0xe000'e380, 0xe000'ed8c,
    0xe000'ed88, 0xe002'ed88, 0xe000'ef34, 0xe000'ede4, 0xe002'ed94};
constexpr Addr kSecureBootAt = 0x1000'5000;  // In no other page's place among those cached.

// One of two that run a program and are compared, the other with every instruction interpreted.
struct Machine {
  Machine(const RandomProgram::Options& options, std::span<const std::uint8_t> program, Addr memory,
          bool trace, std::span<const std::uint32_t> secure = kSecureBoot)
      : ram(memory), cpu(config(options)) {
    port = system.add_master(cpu);
    system.map(port, 0, 0x1000, system.add_device<Memory>(0x1000));
    system.map(port, ram, 0x3000, system.add_device<Memory>(0x3000));
    system.map(port, RandomProgram::kDevice, 0x1000,
               system.add_device<CallbackDevice>(
                   [this](std::uint64_t offset, unsigned) {
                     ++accesses;
                     return system.now() * 0x9e3779b1U + offset;
                   },
                   [this](std::uint64_t, unsigned, std::uint64_t value) {
                     ++accesses;
                     written = written * 31 + value;
                   }));
    EXPECT_TRUE(system.debug_write(port, 0, program));
    if (options.non_secure) {
      system.map(port, kSecureBootAt, 0x1000, system.add_device<Memory>(0x1000));
      std::vector<std::uint8_t> boot(secure.size_bytes());
      std::memcpy(boot.data(), secure.data(), boot.size());
      EXPECT_TRUE(system.debug_write(port, kSecureBootAt, boot));
    }
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
  }
  static CoreConfig config(const RandomProgram::Options& options) {
    CoreConfig config;
    config.fpu = options.fpu;
    config.type = options.core;
    config.trustzone = options.trustzone;
    if (options.non_secure) config.vector_table = kSecureBootAt;
    config.dsp = options.core != CoreType::CortexM0Plus;
    config.irq_count = 1;
    config.mpu = true;
    return config;
  }
  bool agrees(Machine& other) {
    for (unsigned r = 0; r < 16; ++r)
      if (cpu.reg(r) != other.cpu.reg(r)) return false;
    for (unsigned s = 0; s < 32; ++s)
      if (cpu.fp_reg(s) != other.cpu.fp_reg(s)) return false;
    if (cpu.fpscr() != other.cpu.fpscr()) return false;
    std::vector<std::uint8_t> mine(0x3000), theirs(0x3000);
    EXPECT_TRUE(system.debug_read(port, ram, mine));
    EXPECT_TRUE(other.system.debug_read(port, ram, theirs));
    return cpu.cycle() == other.cpu.cycle() && cpu.xpsr() == other.cpu.xpsr() &&
           cpu.instructions() == other.cpu.instructions() && accesses == other.accesses &&
           written == other.written && mine == theirs;
  }
  Addr ram;
  Cpu cpu;
  System system;
  PortId port{};
  std::uint64_t accesses = 0, written = 0;
};

class DbtRandomPrograms : public testing::TestWithParam<RandomProgram::Options> {};
INSTANTIATE_TEST_SUITE_P(
    Cores, DbtRandomPrograms,
    testing::Values(
        RandomProgram::Options{.core = CoreType::CortexM0Plus},
        RandomProgram::Options{.core = CoreType::CortexM0Plus, .mpu = true},
        RandomProgram::Options{.core = CoreType::CortexM4},
        RandomProgram::Options{.core = CoreType::CortexM4, .mpu = true},
        RandomProgram::Options{.core = CoreType::CortexM4, .fpu = true},
        RandomProgram::Options{.core = CoreType::CortexM4, .mpu = true, .fpu = true},
        RandomProgram::Options{.core = CoreType::CortexM4, .fpu = true, .loops = true},
        RandomProgram::Options{.core = CoreType::CortexM33},
        RandomProgram::Options{.core = CoreType::CortexM33, .mpu = true},
        RandomProgram::Options{.core = CoreType::CortexM33, .mpu = true, .trustzone = true},
        RandomProgram::Options{.core = CoreType::CortexM33, .trustzone = true, .non_secure = true},
        RandomProgram::Options{
            .core = CoreType::CortexM33, .mpu = true, .trustzone = true, .non_secure = true},
        RandomProgram::Options{.core = CoreType::CortexM33, .fpu = true},
        RandomProgram::Options{.core = CoreType::CortexM33, .fpu = true, .loops = true},
        RandomProgram::Options{
            .core = CoreType::CortexM33, .mpu = true, .fpu = true, .trustzone = true},
        RandomProgram::Options{
            .core = CoreType::CortexM33, .fpu = true, .trustzone = true, .non_secure = true},
        RandomProgram::Options{.core = CoreType::CortexM4, .wide = true},
        RandomProgram::Options{.core = CoreType::CortexM33, .wide = true}));

TEST_P(DbtRandomPrograms, MatchTracedInterpreterAtRandomStops) {
  const RandomProgram::Options options = GetParam();
  const CoreType type = options.core;
  std::uint64_t translated = 0, instructions = 0, accesses = 0;
  for (unsigned seed = 0; seed < options.programs(); ++seed) {
    // Where a Kinetis has it, and in the one region that the Cortex-M4's blocks may use.
    const Addr ram = type == CoreType::CortexM0Plus             ? 0x1fff'f000
                     : options.trustzone && !options.non_secure ? 0x3000'0000
                                                                : 0x2000'0000;
    const RandomProgram program(seed, ram, options);
    Machine traced(options, program.image, ram, true), native(options, program.image, ram, false);
    std::mt19937 random(seed + 1000);
    const auto pick = [&](unsigned n) {
      return std::uniform_int_distribution<unsigned>(0, n - 1)(random);
    };
    Cycle until = 0;
    bool level = false;
    std::uint64_t hook = 0, hooked = 0;
    for (unsigned stop = 0; stop < 150; ++stop) {
      // Most stops are far apart, so that linked blocks run on; the rest are anywhere.
      until += pick(3) ? 200 + pick(2000) : 1 + pick(40);
      if (level || pick(4) == 0) {
        level = !level;
        traced.cpu.set_irq(0, level, traced.system.now());
        native.cpu.set_irq(0, level, native.system.now());
      }
      // A hook that does nothing, on some code for a while. It changes no timing.
      if (hook != 0) {
        native.cpu.remove_code_hook(std::exchange(hook, 0));
      } else if (pick(25) == 0) {
        const Addr from = 0x100 + 2 * pick(800);
        hook = native.cpu.add_code_hook(from, from + 64, [&](Addr) { ++hooked; });
        // A hooked Cortex-M4 or M33 instruction that overlaps the one before does not start in the
        // cycle that a run ends in, as it would without, so there it goes at once: what was
        // decoded is still forgotten.
        if (type != CoreType::CortexM0Plus) native.cpu.remove_code_hook(std::exchange(hook, 0));
      }
      const StopReason expected = traced.system.run(until);
      ASSERT_EQ(native.system.run(until), expected);
      ASSERT_TRUE(native.agrees(traced))
          << "seed " << seed << " stop " << stop << " at " << until << " pc " << std::hex
          << native.cpu.reg(15) << " expected " << traced.cpu.reg(15);
    }
    EXPECT_EQ(traced.cpu.translated_instructions(), 0u);
    translated += native.cpu.translated_instructions();
    instructions += native.cpu.instructions();
    accesses += native.accesses;
  }
  if (!options.loops) {
    EXPECT_GT(accesses, 24u * 100);  // None stopped in a fault.
  }
  RecordProperty("instructions", static_cast<int>(instructions));
  RecordProperty("accesses", static_cast<int>(accesses));
  RecordProperty("translated_percent", static_cast<int>(100 * translated / instructions));
  // More instructions end a block on the Cortex-M33.
  EXPECT_GT(translated * 100, instructions * (type == CoreType::CortexM33 ? 10 : 25));
}

// A loop of two blocks. The first loads from `load`. The second, linked to it, uses `good` until
// both have been translated and then `bad`, which faults. HardFault's handler steps over it.
struct LinkedFault {
  const char* name;
  RandomProgram::Options options;
  Addr load, good, bad;
  std::vector<std::uint16_t> access;  // By r6.
  std::vector<std::pair<Addr, std::uint32_t>> setup;
  Addr stack_limit = 0;  // For MSPLIM. Reached, the fault's frame has no room either.
};
class DbtLinkedFaults : public testing::TestWithParam<LinkedFault> {};
constexpr Addr kRbar = 0xe000'ed9c, kRlar = 0xe000'eda0, kMpuCtrl = 0xe000'ed94;
INSTANTIATE_TEST_SUITE_P(
    Cores, DbtLinkedFaults,
    testing::Values(
        // Into the Secure 32 bytes from the memory before them, and from that after.
        LinkedFault{"SecureAbove",
                    {.core = CoreType::CortexM33, .trustzone = true, .non_secure = true},
                    0x2000'0400,
                    0x2000'0500,
                    0x2000'0820,
                    {0x6032},
                    {}},
        LinkedFault{"SecureBelow",
                    {.core = CoreType::CortexM33, .trustzone = true, .non_secure = true},
                    0x2000'1400,
                    0x2000'1500,
                    0x2000'0820,
                    {0x6032},
                    {}},
        // From memory that may only be read, to it.
        LinkedFault{"ReadOnlyM33",
                    {.core = CoreType::CortexM33, .mpu = true, .trustzone = true},
                    0x3000'0400,
                    0x3000'0100,
                    0x3000'0440,
                    {0x6032},
                    {{kRbar, 0x3000'0404}, {kRlar, 0x3000'04e1}, {kMpuCtrl, 5}}},
        LinkedFault{"ReadOnlyM4",
                    {.core = CoreType::CortexM4, .mpu = true},
                    0x2000'0400,
                    0x2000'0100,
                    0x2000'0440,
                    {0x6032},
                    {{kRbar, 0x2000'0410}, {kRlar, 0x0500'000f}, {kMpuCtrl, 5}}},
        // SUB sp,#8 and PUSH {r0,r1}, to the limit the 70th time.
        LinkedFault{"StackLimit",
                    {.core = CoreType::CortexM33},
                    0x2000'0100,
                    0x2000'0100,
                    0x2000'0100,
                    {0xb082},
                    {},
                    0x2000'2000 - 69 * 8},
        LinkedFault{"StackLimitPush",
                    {.core = CoreType::CortexM33},
                    0x2000'0100,
                    0x2000'0100,
                    0x2000'0100,
                    {0xb403},
                    {},
                    0x2000'2000 - 69 * 8},
        // VLDM r6,{s0-s7}, of which the last 4 words are in memory that may not be read.
        LinkedFault{"PartOfVldmM4",
                    {.core = CoreType::CortexM4, .mpu = true, .fpu = true},
                    0x2000'0100,
                    0x2000'0200,
                    0x2000'04f0,
                    {0xec96, 0x0a08},
                    {{0xe000'ed88, 0x00f0'0000},
                     {kRbar, 0x2000'0510},
                     {kRlar, 0x0000'000f},
                     {kMpuCtrl, 5}}}),
    [](const auto& test) { return std::string(test.param.name); });

// BX to FNC_RETURN from a block, which goes back to Secure state.
TEST(Dbt, FunctionReturnMatchesTracedInterpreter) {
  const RandomProgram::Options options{
      .core = CoreType::CortexM33, .trustzone = true, .non_secure = true};
  std::vector<std::uint8_t> image(0x400);
  const std::array<std::uint32_t, 2> start{0x2000'2000, 0x101};
  const std::array<std::uint16_t, 3> code{0x1889, 0x3101,
                                          0x4770};  // ADDS r1,r1,r2; ADDS r1,#1; BX lr
  std::memcpy(image.data(), start.data(), sizeof start);
  std::memcpy(image.data() + 0x100, code.data(), sizeof code);
  Machine traced(options, image, 0x2000'0000, true, kSecureCalls);
  Machine native(options, image, 0x2000'0000, false, kSecureCalls);
  for (Cycle until = 7; until <= 4000; until += 7) {
    traced.system.run(until);
    native.system.run(until);
    ASSERT_TRUE(native.agrees(traced)) << "at " << until;
  }
  EXPECT_EQ(native.cpu.reg(4), 0u);
  EXPECT_GT(native.cpu.translated_instructions(), 200u);
}

// The FPU's context goes from one security state to the other and back, and is then refused.
TEST(Dbt, FloatInBothStatesMatchesTracedInterpreter) {
  const RandomProgram::Options options{
      .core = CoreType::CortexM33, .fpu = true, .trustzone = true, .non_secure = true};
  std::vector<std::uint8_t> image(0x400);
  const std::array<std::uint32_t, 2> start{0x2000'2000, 0x101};
  const std::array<std::uint16_t, 6> code{0xee22, 0x2a22, 0xee32, 0x2a00,  // VMUL s4,s4,s5; VADD
                                          0x3101, 0x4770};  // s4,s4,s0; ADDS r1,#1; BX lr
  std::memcpy(image.data(), start.data(), sizeof start);
  std::memcpy(image.data() + 0x100, code.data(), sizeof code);
  Machine traced(options, image, 0x2000'0000, true, kSecureFloatCalls);
  Machine native(options, image, 0x2000'0000, false, kSecureFloatCalls);
  for (Cycle until = 11; until <= 20000; until += 11) {
    traced.system.run(until);
    native.system.run(until);
    ASSERT_TRUE(native.agrees(traced)) << "at " << until;
  }
  EXPECT_EQ(native.cpu.reg(4), 0u);
  EXPECT_NE(native.cpu.reg(6), 0u);
  EXPECT_GT(native.cpu.translated_instructions(), 200u);
}

// Each instruction in a block of its own, on every pair of 20 values that round, overflow,
// underflow, do not fit or are special, with its result and FPSCR worked into r7.
// Then a loop that reads VCMP's flags, sets others and always overflows.
TEST(Dbt, FloatValuesMatchTracedInterpreter) {
  std::array<std::uint16_t, 314> code{
      0x4887, 0xf44f, 0x0170, 0x6001, 0xf3bf, 0x8f4f, 0xf3bf, 0x8f6f, 0x2700, 0x46b8, 0x2514,
      0xa483, 0xeb04, 0x0485, 0xed14, 0x0a01, 0x2614, 0xa480, 0xeb04, 0x0486, 0xed54, 0x0a01,
      0xeee1, 0x8a10, 0xee80, 0x1a20, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10,
      0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xeeb1, 0x1ae0, 0xee11, 0x0a10, 0xea80, 0x07f7,
      0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xeebd, 0x1ae0, 0xee11,
      0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff,
      0xeebc, 0x1ae0, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777,
      0xeee1, 0x8a10, 0xe7ff, 0xeebd, 0x1a60, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1,
      0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xeebc, 0x1a60, 0xee11, 0x0a10, 0xea80,
      0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xeeb8, 0x1ae0,
      0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10,
      0xe7ff, 0xeeb8, 0x1a60, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80,
      0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xeeb4, 0x0a60, 0xeef1, 0xfa10, 0xbfcc, 0xeeb0, 0x1a40,
      0xeeb0, 0x1a60, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777,
      0xeee1, 0x8a10, 0xe7ff, 0xeeb4, 0x0ae0, 0xeef1, 0xfa10, 0xf3ef, 0x8000, 0x4047, 0xee11,
      0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff,
      0xeef5, 0x0a40, 0xeef1, 0xfa10, 0xbf48, 0xeeb0, 0x1a40, 0xee11, 0x0a10, 0xea80, 0x07f7,
      0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0xfe80, 0x1a20, 0xee11,
      0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff,
      0xfe80, 0x1a60, 0xee11, 0x0a10, 0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777,
      0xeee1, 0x8a10, 0xe7ff, 0xeeb4, 0x0a60, 0xeef1, 0xfa10, 0xfe20, 0x1a20, 0xee11, 0x0a10,
      0xea80, 0x07f7, 0xe7ff, 0xeef1, 0x0a10, 0xea80, 0x1777, 0xeee1, 0x8a10, 0xe7ff, 0x3e01,
      0xf47f, 0xaf1d, 0x3d01, 0xf47f, 0xaf14, 0x2564, 0xeeb7, 0x0a00, 0xa40b, 0xedd4, 0x1a10,
      0xbf00, 0xeef1, 0xfa10, 0xf05f, 0x0001, 0xeef1, 0xfa10, 0xbf48, 0x3701, 0xeeb1, 0x0a40,
      0xeeb5, 0x0a40, 0xee21, 0x1aa1, 0x3d01, 0xd1ef, 0xe7fe, 0x0000, 0xed88, 0xe000, 0x0000,
      0x3f80, 0x0001, 0x4b00, 0xcccd, 0xc02c, 0x0000, 0x4f00, 0x0000, 0xcf00, 0xffff, 0x4f7f,
      0x0000, 0x4f80, 0x0000, 0xbf00, 0x0000, 0x3f00, 0xe979, 0x42f6, 0x0000, 0x0000, 0x0000,
      0x8000, 0x4260, 0x0da2, 0xe508, 0x9e3c, 0x0000, 0x0080, 0x0001, 0x0000, 0xb1e6, 0x7f61,
      0x0000, 0x7f80, 0x1234, 0x7fc0, 0x0000, 0x7fa0};
  for (const CoreType core : {CoreType::CortexM33, CoreType::CortexM4}) {
    // The Cortex-M4 has no VMAXNM, VMINNM or VSEL.
    if (core == CoreType::CortexM4)
      std::fill(code.begin() + 0x186 / 2, code.begin() + 0x1e2 / 2, 0xbf00);
    std::vector<std::uint8_t> image(0x400);
    const std::array<std::uint32_t, 2> start{0x2000'2000, 0x101};
    std::memcpy(image.data(), start.data(), sizeof start);
    std::memcpy(image.data() + 0x100, code.data(), sizeof code);
    const RandomProgram::Options options{.core = core, .fpu = true};
    Machine traced(options, image, 0x2000'0000, true), native(options, image, 0x2000'0000, false);
    for (Cycle until = 1000; until <= 200'000; until += 1000) {
      traced.system.run(until);
      native.system.run(until);
      ASSERT_TRUE(native.agrees(traced)) << "at " << until << " pc " << native.cpu.reg(15);
    }
    EXPECT_EQ(native.cpu.reg(5), 0u);
    EXPECT_GT(native.cpu.translated_instructions(), 10'000u);
  }
}

// An instruction in an IT block runs in the load's last cycle, so a run that ends with that
// cycle stops before it, and a translated block must not include it.
TEST(Dbt, RunEndsBetweenLoadAndItBlock) {
  const RandomProgram::Options options{.core = CoreType::CortexM33};
  std::vector<std::uint8_t> image(0x400);
  const std::array<std::uint32_t, 2> start{0x2000'2000, 0x101};
  const std::array<std::uint16_t, 10> code{
      0x4903, 0x3201, 0x6808,          // LDR r1,=0x20000100; ADDS r2,#1; LDR r0,[r1]
      0xbf18, 0x4613, 0xf3bf, 0x8f5f,  // IT NE; MOVNE r3,r2; DMB
      0xe7f8, 0x0100, 0x2000};         // B to the ADDS; the address
  std::memcpy(image.data(), start.data(), sizeof start);
  std::memcpy(image.data() + 0x100, code.data(), sizeof code);
  Machine traced(options, image, 0x2000'0000, true), native(options, image, 0x2000'0000, false);
  for (Cycle until = 11; until <= 4000; until += 11) {
    traced.system.run(until);
    native.system.run(until);
    ASSERT_TRUE(native.agrees(traced)) << "at " << until;
  }
  EXPECT_GT(native.cpu.reg(2), 300u);
  EXPECT_GT(native.cpu.translated_instructions(), 800u);
}

// A store to the branch straight after it, which issues with it, once both have been
// translated: the new one runs.
TEST(Dbt, StoreToThePairedBranchAfterItMatchesTracedInterpreter) {
  for (const CoreType core : {CoreType::CortexM4, CoreType::CortexM33}) {
    const RandomProgram::Options options{.core = core};
    const std::array<std::uint32_t, 2> start{0x2000'2000, 0x2000'0101};
    std::array<std::uint16_t, 20> code{
        0x4b06, 0x4c07, 0x4d07, 0x2200,  // LDR r3-r5: B ., good and bad less good; MOVS r2,#0
        0x3201, 0x0996, 0x4276, 0x402e,  // r6 = r4, plus r5 from the 64th time
        0x1936, 0x2a64, 0x8033, 0xd1f7,  // CMP r2,#100; STRH r3,[r6]; BNE
        0xe7fe, 0xbf00, 0xbf00, 0xbf00};
    const std::array<std::uint32_t, 3> words{0xe7fe, 0x2000'0900, 0x2000'0116U - 0x2000'0900U};
    std::memcpy(code.data() + 14, words.data(), sizeof words);
    std::array<std::uint8_t, sizeof start> vectors;
    std::memcpy(vectors.data(), start.data(), sizeof start);
    std::array<std::uint8_t, sizeof code> bytes;
    std::memcpy(bytes.data(), code.data(), sizeof code);
    Machine traced(options, vectors, 0x2000'0000, true);
    Machine native(options, vectors, 0x2000'0000, false);
    for (Machine* machine : {&traced, &native})
      ASSERT_TRUE(machine->system.debug_write(machine->port, 0x2000'0100, bytes));
    for (Cycle until = 50; until <= 3000; until += 50) {
      traced.system.run(until);
      native.system.run(until);
      ASSERT_TRUE(native.agrees(traced)) << "at " << until;
    }
    EXPECT_EQ(native.cpu.reg(2), 64u);
    EXPECT_EQ(native.cpu.reg(15), 0x2000'0116u);
    EXPECT_GT(native.cpu.translated_instructions(), 200u);
  }
}

TEST_P(DbtLinkedFaults, MatchTracedInterpreter) {
  const LinkedFault& test = GetParam();
  const Addr ram = test.options.trustzone && !test.options.non_secure ? 0x3000'0000 : 0x2000'0000;
  std::vector<std::uint16_t> code(0x200);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    code[at / 2] = static_cast<std::uint16_t>(value);
    code[at / 2 + 1] = static_cast<std::uint16_t>(value >> 16);
  };
  word(0, ram + 0x2000);
  word(4, 0x101);
  word(12, 0x81);
  std::size_t at = 0x80 / 2;
  const auto put = [&](std::initializer_list<unsigned> halves) {
    for (const unsigned half : halves) code[at++] = static_cast<std::uint16_t>(half);
  };
  // MOVW and MOVT
  const auto set = [&](unsigned rd, std::uint32_t value) {
    for (const auto& [op, half] : {std::pair{0xf240U, value & 0xffff}, {0xf2c0U, value >> 16}})
      put({op | half >> 12 | (half >> 11 & 1) << 10,
           (half >> 8 & 7) << 12 | rd << 8 | (half & 255)});
  };
  put({0x9806, 0x3000 | static_cast<unsigned>(2 * test.access.size()), 0x9006, 0x4770});
  at = 0x100 / 2;
  for (const auto& [address, value] : test.setup) {
    set(5, address);
    set(4, value);
    put({0x602c});
  }
  if (test.stack_limit != 0) {
    set(5, test.stack_limit);
    put({0xf385, 0x880a});  // MSR MSPLIM,r5
  }
  put({0xf3bf, 0x8f4f, 0xf3bf, 0x8f6f, 0x2200});  // DSB, ISB, MOVS r2,#0
  set(1, test.load);
  set(4, test.good);
  set(5, test.bad - test.good);
  if (at % 2 != 0) put({0xbf00});
  const std::size_t loop = at;
  // r6 = r4, plus r5 from the 64th time: only instructions that the Cortex-M33's blocks have.
  put({0x3201, 0x0996, 0x4276, 0x402e, 0x1936});
  put({0x6808, 0x2a00, 0xd100, 0xbf00});  // LDR r0,[r1]; CMP r2,#0; BNE over a NOP
  for (const std::uint16_t half : test.access) put({half});
  put({0x1880, 0x2a64});  // ADDS r0,r0,r2; CMP r2,#100
  put({0xd100 | (static_cast<unsigned>(loop - at - 2) & 0xff), 0xe7fe});  // BNE loop; B .
  std::vector<std::uint8_t> image(2 * code.size());
  std::memcpy(image.data(), code.data(), image.size());

  Machine traced(test.options, image, ram, true), native(test.options, image, ram, false);
  bool faulted = false;
  std::uint32_t rounds = 0;
  for (Cycle until = 50; until <= 6000; until += 50) {
    traced.system.run(until);
    native.system.run(until);
    ASSERT_TRUE(native.agrees(traced)) << "at " << until << " pc " << std::hex << native.cpu.reg(15)
                                       << " expected " << traced.cpu.reg(15);
    faulted = faulted || (traced.cpu.xpsr() & 511) == 3;
    rounds = std::max(rounds, traced.cpu.reg(2));
  }
  if (test.stack_limit != 0) {
    EXPECT_GE(rounds, 65u);
  } else {
    EXPECT_EQ(native.cpu.reg(2), 100u);
  }
  EXPECT_TRUE(faulted);
  EXPECT_GT(native.cpu.translated_instructions(), 300u);
}

// SysTick's interrupt at each cycle of a POP that ends its block, and of what is about it: one
// in the POP's last cycle undoes it. With POP.W, an LDM.W, on the cores that have it.
TEST(Dbt, InterruptInPopMatchesTracedInterpreter) {
  constexpr Addr base = 0x2000'0000;
  const std::array<std::uint32_t, 2> start{base + 4096, base + 257};
  // LDR r5,=SysTick; LDR r0,=period; STR r0,[r5,#4]; MOVS r0,#7; STR r0,[r5]
  // loop: SUB sp,#16; ADDS r1,#1; POP {r0,r2,r3,r4}; REV r1,r1; ADDS r6,r0; B loop
  // The handler: ADDS r7,#1; BX lr
  constexpr std::array<std::uint16_t, 14> narrow{0x4d06, 0x4807, 0x6068, 0x2007, 0x6028,
                                                 0xb084, 0x3101, 0xbc1d, 0xba09, 0x1836,
                                                 0xe7f9, 0x46c0, 0x3701, 0x4770};
  constexpr std::array<std::uint16_t, 14> wide{0x4d06, 0x4807, 0x6068, 0x2007, 0x6028,
                                               0xb084, 0x3101, 0xe8bd, 0x001d, 0xba09,
                                               0x1836, 0xe7f8, 0x3701, 0x4770};
  for (const auto type : {CoreType::CortexM0Plus, CoreType::CortexM4, CoreType::CortexM33}) {
    const auto& code = type == CoreType::CortexM0Plus ? narrow : wide;
    for (std::uint32_t period = 40; period < 80; ++period) {
      std::vector<std::uint8_t> image(4096);
      std::memcpy(image.data(), start.data(), sizeof start);
      const std::uint32_t handler = base + 256 + 24 + 1;
      std::memcpy(image.data() + 60, &handler, 4);
      std::memcpy(image.data() + 256, code.data(), sizeof code);
      const std::array<std::uint32_t, 2> literals{0xe000'e010, period};
      std::memcpy(image.data() + 256 + 28, literals.data(), sizeof literals);
      const auto run = [&](bool trace) {
        Cpu cpu({.type = type, .dsp = type != CoreType::CortexM0Plus, .vector_table = base});
        System system;
        const auto port = system.add_master(cpu);
        system.map(port, base, 4096, system.add_device<Memory>(4096));
        EXPECT_TRUE(system.debug_write(port, base, image));
        cpu.use_direct_memory(system.direct_memory(port));
        if (trace) cpu.trace_instructions([](Cycle, Addr) {});
        system.run(5000);
        EXPECT_GT(cpu.reg(7), 50u);
        EXPECT_TRUE(trace || cpu.translated_instructions() > cpu.instructions() / 4);
        return std::tuple{cpu.cycle(), cpu.instructions(), cpu.reg(1),
                          cpu.reg(7),  cpu.reg(13),        cpu.reg(15)};
      };
      ASSERT_TRUE(run(false) == run(true)) << period;
    }
  }
}

// The same for a BL that runs in the data phase of a store: one within its three cycles, as
// they would be without the store, is taken before it. And for a VLDR and a VLDM that end
// their blocks, which one in their last cycle does not undo.
TEST(Dbt, InterruptAtBranchLinkOrFloatLoadMatchesTracedInterpreter) {
  constexpr Addr base = 0x2000'0000;
  const std::array<std::uint32_t, 2> start{base + 4096, base + 257};
  // LDR r5,=CPACR; MOV.W r0,#0xf00000; STR r0,[r5]; ISB; LDR r5,=SysTick; LDR r0,=period;
  // STR r0,[r5,#4]; MOVS r0,#7; STR r0,[r5]; LDR r4,=data
  // loop: ADDS r1,#1; STR r1,[r4]; BL function; ADDS r1,#1; VLDR s0,[r4]; MRS r2,PRIMASK;
  // ADDS r1,#1; VLDM r4,{s1,s2}; MRS r2,PRIMASK; VMOV r6,s2; B loop. function: BX lr;
  // handler: ADDS r7,#1; BX lr. No block holds MRS.
  constexpr std::array<std::uint16_t, 38> code{
      0x4d0f, 0xf44f, 0x0070, 0x6028, 0xf3bf, 0x8f6f, 0x4d0d, 0x480f, 0x6068, 0x2007,
      0x6028, 0x4c0c, 0x3101, 0x6021, 0xf000, 0xf80d, 0x3101, 0xed94, 0x0a00, 0xf3ef,
      0x8210, 0x3101, 0xecd4, 0x0a02, 0xf3ef, 0x8210, 0xee11, 0x6a10, 0xe7ee, 0x4770,
      0x3701, 0x4770, 0xed88, 0xe000, 0xe010, 0xe000, 0x0800, 0x2000};
  for (std::uint32_t period = 60; period < 130; ++period) {
    std::vector<std::uint8_t> image(4096);
    std::memcpy(image.data(), start.data(), sizeof start);
    const std::uint32_t handler = base + 256 + 60 + 1;
    std::memcpy(image.data() + 60, &handler, 4);
    std::memcpy(image.data() + 256, code.data(), sizeof code);
    std::memcpy(image.data() + 256 + sizeof code, &period, 4);
    const auto run = [&](bool trace) {
      Cpu cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true, .vector_table = base});
      System system;
      const auto port = system.add_master(cpu);
      system.map(port, base, 4096, system.add_device<Memory>(4096));
      EXPECT_TRUE(system.debug_write(port, base, image));
      cpu.use_direct_memory(system.direct_memory(port));
      if (trace) cpu.trace_instructions([](Cycle, Addr) {});
      system.run(9000);
      EXPECT_GT(cpu.reg(7), 50u);
      EXPECT_TRUE(trace || cpu.translated_instructions() > cpu.instructions() / 4);
      return std::tuple{cpu.cycle(), cpu.instructions(), cpu.reg(1),
                        cpu.reg(7),  cpu.reg(13),        cpu.reg(15)};
    };
    ASSERT_TRUE(run(false) == run(true)) << period;
  }
}

// Loops in which what one block leaves the FPU doing shows two blocks later, or in how the next
// branch goes, and one with a block that is always undone.
TEST(Dbt, FloatLinksKeepWhatTheNextBlockSees) {
  constexpr Addr base = 0x2000'0000;
  const std::array<std::uint32_t, 2> start{base + 4096, base + 257};
  // Enables the FPU, sets s0 to s2, s5 to a subnormal, r0 to 0 and r1 to 200, and goes to a loop.
  // First: 15 of ADDS r0,#1; VMLA s0,s1,s2, at a block's limit; ADDS r0,#1; BEQ end;
  // VMUL s3,s0,s1, for which s0 is still not ready; SUBS r1,#1; BNE first.
  // Second, at an odd halfword: VADD s4,s1,s2; SUBS r1,#1; VMLA s0,s1,s2; BMI end;
  // MOV r2,r0; VMUL s3,s0,s1, which waits, so that the target is fetched meanwhile; BNE second.
  // Third: SUBS r1,#1; B over one; ADD.W r0,r0,#1, a cycle late; B over one; VMUL s3,s5,s1,
  // which generated code undoes; CMP r1,#0; BNE third.
  constexpr std::array<std::uint16_t, 76> code{
      0x4d08, 0xf44f, 0x0070, 0x6028, 0xf3bf, 0x8f6f, 0xeef6, 0x0a00, 0xeeb0, 0x1a60, 0xeeb7,
      0x0a00, 0xeddf, 0x2a03, 0x2000, 0x21c8, 0x4e02, 0x4730, 0xed88, 0xe000, 0x0001, 0x0000,
      0x3344, 0x1122, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001,
      0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0x3001, 0xee00, 0x0a81, 0x3001, 0xd003, 0xee60,
      0x1a20, 0x3901, 0xd1e8, 0xbf30, 0xbf00, 0xbf00, 0xbf00, 0xee30, 0x2a81, 0x3901, 0xee00,
      0x0a81, 0xd403, 0x4602, 0xee60, 0x1a20, 0xd1f5, 0xbf30, 0xbf00, 0xbf00, 0x3901, 0xe000,
      0xbf00, 0xf100, 0x0001, 0xe000, 0xbf00, 0xee62, 0x1aa0, 0x2900, 0xd1f4, 0xbf30};
  constexpr unsigned kEntry = 0x2c;
  for (const std::uint32_t loop : {0x30u, 0x66u, 0x80u}) {
    std::vector<std::uint8_t> image(4096);
    std::memcpy(image.data(), start.data(), sizeof start);
    std::memcpy(image.data() + 256, code.data(), sizeof code);
    const std::uint32_t entry = base + 256 + loop + 1;
    std::memcpy(image.data() + 256 + kEntry, &entry, 4);
    const auto run = [&](bool trace, Cycle limit) {
      Cpu cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true, .vector_table = base});
      System system;
      const auto port = system.add_master(cpu);
      system.map(port, base, 4096, system.add_device<Memory>(4096));
      EXPECT_TRUE(system.debug_write(port, base, image));
      cpu.use_direct_memory(system.direct_memory(port));
      if (trace) cpu.trace_instructions([](Cycle, Addr) {});
      system.run(limit);
      EXPECT_TRUE(trace || limit < 2000 || cpu.translated_instructions() > cpu.instructions() / 3);
      return std::tuple{cpu.cycle(), cpu.instructions(), cpu.reg(0),   cpu.reg(1),
                        cpu.reg(15), cpu.fp_reg(0),      cpu.fp_reg(3)};
    };
    for (Cycle limit = 1000; limit < 1060; ++limit) {
      ASSERT_TRUE(run(false, limit) == run(true, limit)) << loop << ' ' << limit;
    }
    ASSERT_TRUE(run(false, 100000) == run(true, 100000)) << loop;
  }
}

// A loop on one page that calls a function on another, by way of Dispatch once both are
// translated, with what may come between: the function's code changed by the loop, or by
// itself, or from outside; and a hook put on it, and taken off.
class DbtDispatch : public testing::TestWithParam<std::tuple<CoreType, unsigned>> {};
INSTANTIATE_TEST_SUITE_P(Variants, DbtDispatch,
                         testing::Combine(testing::Values(CoreType::CortexM0Plus, CoreType::CortexM4),
                                          testing::Range(0U, 8U)));

TEST_P(DbtDispatch, MatchesTracedInterpreterAtEveryLimit) {
  constexpr Addr base = 0x2000'0000, device = 0x4000'0000;
  const auto [core, variant] = GetParam();
  const bool reads = (variant & 1) != 0;   // A device's register before the loop's store.
  const bool itself = (variant & 2) != 0;  // The function stores, not the loop.
  const bool wide = (variant & 4) != 0 && core == CoreType::CortexM4;  // It returns to an ADD.W.
  const auto either = [](bool first, std::uint16_t yes, std::uint16_t no) { return first ? yes : no; };
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  // LDR r5,=function + 2 or + 14; LDR r7,=device; MOVS r0,#0; MOVS r6,#0
  // loop: ADDS r0,#1; LSLS r1,r0,#28; BNE skip; NOP or LDR r2,[r7]; LDRH r4,[r5]; ADDS r4,#1;
  // STRH r4,[r5] or NOP
  // skip: BL function; ADDS r6,r6,r3 twice or ADD.W r6,r6,r3; ADDS r6,r6,r0; MOVS r1,#160;
  // CMP r0,r1; BNE loop; WFI
  std::vector<std::uint16_t> code{0x4d0b, 0x4f0c, 0x2000, 0x2600, 0x3001, 0x0701, 0xd103,
                                  either(reads, 0x683a, 0xbf00), 0x882c, 0x3401,
                                  either(itself, 0xbf00, 0x802c)};
  const auto call = 0x400 - (0x100 + 2 * static_cast<unsigned>(code.size()) + 4);
  code.push_back(0xf000);
  code.push_back(static_cast<std::uint16_t>(0xf800 | call / 2));
  if (wide) {
    code.insert(code.end(), {0xeb06, 0x0603});
  } else {
    code.insert(code.end(), {0x18f6, 0x18f6});
  }
  const std::size_t after = code.size();
  code.insert(code.end(), {0x1836, 0x21a0, 0x4288, 0, 0xbf30});
  code[after + 3] = static_cast<std::uint16_t>(0xd100 | ((4 - static_cast<int>(after + 3) - 2) & 0xff));
  while (code.size() < 24) code.push_back(0);
  const std::array<std::uint32_t, 2> literals{base + (itself ? 0x40e : 0x402), device};
  std::memcpy(image.data() + 256, code.data(), code.size() * 2);
  std::memcpy(image.data() + 256 + 48, literals.data(), sizeof literals);
  // function: PUSH {r4,lr}; MOVS r3,#0; LSLS r1,r0,#28; BNE out; LDRH r4,[r5]; ADDS r4,#1;
  // STRH r4,[r5] or NOP; out: MOVS r3,#0, which that changes, or ADDS r3,r3,r3; POP {r4,pc}
  const std::array<std::uint16_t, 9> function{
      0xb510, 0x2300, 0x0701, 0xd102, 0x882c, 0x3401, either(itself, 0x802c, 0xbf00),
      either(itself, 0x2300, 0x18db), 0xbd10};
  std::memcpy(image.data() + 0x400, function.data(), sizeof function);
  struct Result {
    Cycle cycle;
    std::uint64_t instructions, hooked;
    std::array<std::uint32_t, 16> regs;
    bool operator==(const Result&) const = default;
  };
  std::uint64_t translated = 0;
  // `between` is done in place of nothing at half the limit.
  const auto run = [&](bool trace, Cycle limit, unsigned between) {
    CoreConfig config;
    config.type = core;
    config.dsp = core == CoreType::CortexM4;
    config.vector_table = base;
    Cpu cpu(config);
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    system.map(port, device, 4096,
               system.add_device<CallbackDevice>([](std::uint64_t, unsigned) { return 1; }, nullptr));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    Result result{};
    system.run(limit / 2);
    if (between == 1) {
      cpu.add_code_hook(base + 0x400, base + 0x402, [&](Addr) { ++result.hooked; });
    } else if (between == 2) {
      cpu.remove_code_hook(cpu.add_code_hook(base, base + 2, [](Addr) {}));
    } else if (between == 3) {
      EXPECT_TRUE(system.debug_write(port, base + 0x40e, std::span(image).subspan(0x40e, 2)));
    }
    system.run(limit);
    result.cycle = cpu.cycle();
    result.instructions = cpu.instructions();
    for (unsigned r = 0; r < 16; ++r) result.regs[r] = cpu.reg(r);
    translated = cpu.translated_instructions();
    return result;
  };
  const Result whole = run(true, 100000, 0);
  EXPECT_EQ(whole.regs[0], 160u);
  EXPECT_TRUE(run(false, 100000, 0) == whole);
  EXPECT_GT(translated, itself || !reads ? 500u : 400u);
  for (Cycle limit = 1; limit < whole.cycle; limit += limit < 600 ? 1 : 7)
    ASSERT_TRUE(run(false, limit, 0) == run(true, limit, 0)) << limit;
  for (unsigned between = 1; between < 4; ++between) {
    // Where a run ends on a hooked Cortex-M4 instruction is not the same: so only whole ones.
    for (Cycle limit = 2 * whole.cycle - 1500; limit < 2 * whole.cycle - 1400; limit += 3)
      ASSERT_TRUE(run(false, limit, between) == run(true, limit, between)) << between << ' ' << limit;
  }
}

// A loop calls a function on another page until it forbids running that page.
TEST(Dbt, PageThatMayNoLongerBeRunMatchesTracedInterpreterAtEveryLimit) {
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 4> vectors{0x1000, 0x101, 0, 0x301};
  // LDR r5,=MPU_TYPE; LDR r4,=RBAR; LDR r6,=RASR; LDR r3,=RASR with XN; STR r4,[r5,#12];
  // STR r6,[r5,#16]; MOVS r7,#5; STR r7,[r5,#4]; MOVS r0,#0
  // loop: ADDS r0,#1; CMP r0,#200; BNE skip; STR r3,[r5,#16]; skip: BL function; B loop
  constexpr std::array<std::uint16_t, 16> code{0x4d0f, 0x4c10, 0x4e10, 0x4b11, 0x60ec, 0x612e,
                                               0x2705, 0x606f, 0x2000, 0x3001, 0x28c8, 0xd100,
                                               0x612b, 0xf000, 0xf971, 0xe7f8};
  constexpr std::uint32_t kAllowed = 3U << 24 | 9 << 1 | 1;
  constexpr std::array<std::uint32_t, 4> literals{0xe000'ed90, 0x411, kAllowed,
                                                  kAllowed | 1U << 28};
  constexpr std::array<std::uint16_t, 2> handler{0xbf30, 0xe7fd};   // WFI, for ever
  constexpr std::array<std::uint16_t, 2> function{0x3201, 0x4770};  // ADDS r2,#1; BX lr
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 0x100, code.data(), sizeof code);
  std::memcpy(image.data() + 0x140, literals.data(), sizeof literals);
  std::memcpy(image.data() + 0x300, handler.data(), sizeof handler);
  std::memcpy(image.data() + 0x400, function.data(), sizeof function);
  using State = std::tuple<StopReason, Cycle, std::uint64_t, std::array<std::uint32_t, 16>>;
  std::uint64_t translated = 0;
  for (const auto core : {CoreType::CortexM0Plus, CoreType::CortexM4}) {
    const auto run = [&](bool trace, Cycle limit) {
      CoreConfig config;
      config.type = core;
      config.mpu = true;
      config.dsp = core == CoreType::CortexM4;
      Cpu cpu(config);
      System system;
      const auto port = system.add_master(cpu);
      system.map(port, 0, 4096, system.add_device<Memory>(4096));
      EXPECT_TRUE(system.debug_write(port, 0, image));
      cpu.use_direct_memory(system.direct_memory(port));
      if (trace) cpu.trace_instructions([](Cycle, Addr) {});
      const StopReason reason = system.run(limit);
      std::array<std::uint32_t, 16> regs{};
      for (unsigned r = 0; r < 16; ++r) regs[r] = cpu.reg(r);
      translated = cpu.translated_instructions();
      return State{reason, cpu.cycle(), cpu.instructions(), regs};
    };
    const State whole = run(true, 100000);
    ASSERT_EQ(std::get<0>(whole), StopReason::Asleep);
    EXPECT_EQ(std::get<3>(whole)[0], 200u);
    EXPECT_EQ(std::get<3>(whole)[2], 199u);
    EXPECT_TRUE(run(false, 100000) == whole);
    EXPECT_GT(translated, 900u);
    for (Cycle limit = 1; limit < std::get<1>(whole); ++limit)
      ASSERT_TRUE(run(false, limit) == run(true, limit)) << limit;
  }
}

// A function called through a register each 32nd turn of a loop, so that the loop is translated
// again between a hook put on the function and its next call.
TEST(Dbt, HookOnAFunctionRarelyCalledIsCalled) {
  constexpr Addr base = 0x2000'0000;
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  // LDR r5,=often; LDR r7,=rarely; MOVS r0,#0; NOP
  // loop: ADDS r0,#1; MOV r4,r5; LSLS r1,r0,#27; BNE call; MOV r4,r7; call: BLX r4; B loop
  constexpr std::array<std::uint16_t, 11> code{0x4d05, 0x4f06, 0x2000, 0xbf00, 0x3001, 0x462c,
                                               0x06c1, 0xd100, 0x463c, 0x47a0, 0xe7f8};
  constexpr std::array<std::uint32_t, 2> literals{base + 0x401, base + 0x801};
  constexpr std::array<std::uint16_t, 2> often{0x3201, 0x4770}, rarely{0x3301, 0x4770};
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + 24, literals.data(), sizeof literals);
  std::memcpy(image.data() + 0x400, often.data(), sizeof often);
  std::memcpy(image.data() + 0x800, rarely.data(), sizeof rarely);
  Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = base});
  System system;
  const auto port = system.add_master(cpu);
  system.map(port, base, 4096, system.add_device<Memory>(4096));
  EXPECT_TRUE(system.debug_write(port, base, image));
  cpu.use_direct_memory(system.direct_memory(port));
  // Just after a call, whatever has been decoded since.
  while (cpu.reg(3) < 20) system.run(cpu.cycle() + 40);
  EXPECT_GT(cpu.translated_instructions(), cpu.instructions() / 2);
  unsigned calls = 0;
  const std::uint32_t before = cpu.reg(3);
  cpu.add_code_hook(base + 0x800, base + 0x802, [&](Addr) { ++calls; });
  system.run(cpu.cycle() + 5000);
  EXPECT_GT(calls, 5u);
  EXPECT_EQ(calls, cpu.reg(3) - before);
}

// A block that loads from RAM below 0x20000000, with nothing there, and is linked to one that
// uses no memory.
TEST(Dbt, LinkFromABlockOutsideTheSramWindow) {
  constexpr Addr base = 0x1fff'f000;
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  // MOVS r0,#0; LDR r5,=data
  // loop: LDR r1,[r5]; ADDS r2,r2,r1; B next; next: ADDS r0,#1; CMP r0,#200; BNE loop; WFI
  constexpr std::array<std::uint16_t, 10> code{0x2000, 0x4d04, 0x6829, 0x1852, 0xe7ff,
                                               0x3001, 0x28c8, 0xd1f9, 0xbf30, 0};
  constexpr std::array<std::uint32_t, 1> literals{base + 0x800};
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + 20, literals.data(), sizeof literals);
  image[0x800] = 3;
  Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = base});
  System system;
  const auto port = system.add_master(cpu);
  system.map(port, base, 4096, system.add_device<Memory>(4096));
  EXPECT_TRUE(system.debug_write(port, base, image));
  cpu.use_direct_memory(system.direct_memory(port));
  EXPECT_EQ(system.run(100000), StopReason::Asleep);
  EXPECT_EQ(cpu.reg(2), 600u);
  EXPECT_GT(cpu.translated_instructions(), 1000u);
}

// A function whose VMUL's result is doubtful, so that the block is undone and interpreted, and
// which returns to a store: that must not have run.
TEST(Dbt, FloatBlockThatReturnsMatchesTracedInterpreter) {
  constexpr Addr base = 0x2000'0000;
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  // LDR r5,=CPACR; LDR r0,=enable; STR r0,[r5]; DSB; ISB; LDR r5,=data; MOVS r0,#0
  // loop: ADDS r0,#1; VMOV s1,r0; BL function; LDR r1,[r5]; ADDS r1,#1; STR r1,[r5]; B loop
  constexpr std::array<std::uint16_t, 20> code{
      0x4d09, 0x480a, 0x6028, 0xf3bf, 0x8f4f, 0xf3bf, 0x8f6f, 0x4d08, 0x2000, 0x3001,
      0xee00, 0x0a90, 0xf000, 0xf972, 0x6829, 0x3101, 0x6029, 0xe7f6, 0xbf00, 0xbf00};
  constexpr std::array<std::uint32_t, 3> literals{0xe000'ed88, 0x00f0'0000, base + 0x800};
  // function: VMUL.F32 s0,s1,s1; ADDS r3,#1; BX lr
  constexpr std::array<std::uint16_t, 4> function{0xee20, 0x0aa0, 0x3301, 0x4770};
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + 40, literals.data(), sizeof literals);
  std::memcpy(image.data() + 0x400, function.data(), sizeof function);
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    system.run(limit);
    std::vector<std::uint8_t> count(4);
    EXPECT_TRUE(system.debug_read(port, base + 0x800, count));
    return std::tuple{cpu.cycle(), cpu.instructions(), cpu.reg(0), cpu.reg(1), cpu.reg(15), count};
  };
  EXPECT_GT(std::get<2>(run(true, 3000)), 50u);
  for (Cycle limit = 1; limit < 3000; limit += 7)
    ASSERT_TRUE(run(false, limit) == run(true, limit)) << limit;
}

// A function reached from another page that stores to data, and each 32nd time to the
// instruction after the store.
TEST(Dbt, FunctionThatChangesItsNextInstructionMatchesTracedInterpreter) {
  constexpr Addr base = 0x2000'0000;
  std::vector<std::uint8_t> image(4096);
  const std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  // LDR r7,=function; MOVS r0,#0
  // loop: ADDS r0,#1; LDR r5,=data; LSLS r1,r0,#27; BNE call; LDR r5,=function + 6;
  // call: BLX r7; B loop
  constexpr std::array<std::uint16_t, 10> code{0x4f04, 0x2000, 0x3001, 0x4d04, 0x06c1,
                                               0xd100, 0x4d03, 0x47b8, 0xe7f8, 0};
  constexpr std::array<std::uint32_t, 3> literals{base + 0x401, base + 0x800, base + 0x406};
  // function: LDRH r4,[r5]; ADDS r4,#1; STRH r4,[r5]; MOVS r3,#0; ADDS r6,r6,r3; BX lr
  constexpr std::array<std::uint16_t, 6> function{0x882c, 0x3401, 0x802c, 0x2300, 0x18f6, 0x4770};
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  std::memcpy(image.data() + 256 + 20, literals.data(), sizeof literals);
  std::memcpy(image.data() + 0x400, function.data(), sizeof function);
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    system.run(limit);
    EXPECT_TRUE(trace || limit < 10000 || cpu.translated_instructions() > cpu.instructions() / 3);
    return std::tuple{cpu.cycle(), cpu.instructions(), cpu.reg(0), cpu.reg(3), cpu.reg(6), cpu.reg(15)};
  };
  EXPECT_GT(std::get<4>(run(true, 10000)), 0u);
  for (Cycle limit = 1000; limit < 10000; limit += 331)
    ASSERT_TRUE(run(false, limit) == run(true, limit)) << limit;
}

// STM goes on past the end of memory in a loop of one linked block, and faults.
TEST(Dbt, SeveralWordsPastTheEndOfMemoryMatchTracedInterpreterAtEveryLimit) {
  constexpr Addr base = 0x2000'0000;
  const std::array<std::uint32_t, 4> vectors{base + 512, base + 257, 0, base + 321};
  // LDR r6,=end - 0x1b0; loop: ADDS r0,#1; STM r6!,{r0-r4}; CMP r0,#99; BNE loop. The fault: WFI
  constexpr std::array<std::uint16_t, 8> code{0x4e01, 0xe003, 0, 0, 0, 0, 0, 0};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  const std::uint32_t from = base + 4096 - 0x1b0;
  std::memcpy(image.data() + 264, &from, 4);
  constexpr std::array<std::uint16_t, 5> loop{0x3001, 0xc61f, 0x2863, 0xd1fb, 0xbf30};
  std::memcpy(image.data() + 268, loop.data(), sizeof loop);
  image[320] = 0x30;
  image[321] = 0xbf;
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = CoreType::CortexM0Plus, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    const StopReason reason = system.run(limit);
    std::vector<std::uint8_t> memory(4096);
    EXPECT_TRUE(system.debug_read(port, base, memory));
    return std::tuple{reason, cpu.cycle(), cpu.reg(0), cpu.reg(6), cpu.reg(13), cpu.reg(15),
                      cpu.xpsr(), memory};
  };
  const auto whole = run(true, 100000);
  EXPECT_EQ(std::get<0>(whole), StopReason::Asleep);
  EXPECT_EQ(std::get<2>(whole), 22u);  // 21 times 20 bytes fit, and part of the next.
  for (Cycle limit = 1; limit < std::get<1>(whole) + 2; ++limit)
    ASSERT_TRUE(run(false, limit) == run(true, limit)) << limit;
}

TEST(Dbt, DualMultipliesMatchScalarResults) {
  std::mt19937 random(909);
  constexpr std::array<std::uint32_t, 6> edges{0x80008000, 0x7fff7fff, 0x80007fff,
                                               0x7fff8000, 0,          0xffffffff};
  const auto half = [](std::uint32_t value, bool top) {
    return std::int64_t{static_cast<std::int16_t>(top ? value >> 16 : value)};
  };
  for (unsigned variant = 0; variant < 8; ++variant) {
    const bool subtracts = (variant & 1) != 0;
    const bool exchange = (variant & 2) != 0;
    const bool adds = (variant & 4) != 0;
    // SMUAD, SMUSD, SMLAD or SMLSD r0, r1, r2 (, r3), with or without X.
    dbt::Page::Ops ops{};
    ops[0] = {OpKind::DspMul, 0, 1, 2,
              (adds ? 3U : 15U) |
                  static_cast<std::uint32_t>(subtracts ? DspKind::Smusd : DspKind::Smuad) << 8 |
                  (exchange ? 1U : 0U) << 16};
    ops[2] = {OpKind::AddHigh, 4, 4, 0};  // After the 32-bit instruction's two halfwords.
    unsigned budget = 1;
    dbt::Page page(budget);
    const dbt::Block* block = nullptr;
    for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr) << variant;
    ASSERT_EQ(block->count, 2u);
    for (unsigned i = 0; i < 600; ++i) {
      const std::uint32_t n = i < 36 ? edges[i / 6] : static_cast<std::uint32_t>(random());
      const std::uint32_t m = i < 36 ? edges[i % 6] : static_cast<std::uint32_t>(random());
      const std::uint32_t a = i % 3 == 0   ? 0x7fffffff
                              : i % 3 == 1 ? 0x80000000
                                           : static_cast<std::uint32_t>(random());
      const std::uint32_t swapped = exchange ? std::rotr(m, 16) : m;
      const std::int64_t low = half(n, false) * half(swapped, false);
      const std::int64_t top = half(n, true) * half(swapped, true);
      const std::int64_t result = (subtracts ? low - top : low + top) +
                                  (adds ? std::int64_t{static_cast<std::int32_t>(a)} : 0);
      std::array<std::uint32_t, 15> regs{7, n, m, a, 5};
      dbt::Results flags{};
      EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
      EXPECT_EQ(regs[0], static_cast<std::uint32_t>(result)) << variant << std::hex << ' ' << n << ' ' << m;
      EXPECT_EQ(regs[4], 5 + regs[0]);
      EXPECT_EQ(flags.q != 0, result > INT32_MAX || result < INT32_MIN) << variant;
      EXPECT_EQ(regs[1], n);
      EXPECT_EQ(regs[2], m);
      EXPECT_EQ(regs[3], a);
    }
  }
}

TEST(Dbt, CarryOfAShiftedRegisterMatchesScalarResults) {
  constexpr std::array<std::uint32_t, 6> edges{0,          1,          0x7fffffff,
                                               0x80000000, 0xffff0000, 0xffffffff};
  std::mt19937 random(5);
  for (unsigned variant = 0; variant < 16; ++variant) {
    // ADCS or SBCS r0, r1, r2, <shift> #n, with S or without; then ADDW r3, r0, #0, and ADC r4, r5,
    // r5, which takes the carry that the first leaves.
    const bool subtracts = (variant & 1) != 0, sets = (variant & 2) != 0;
    const unsigned type = variant >> 2, amount = 1 + (variant * 7) % 31;
    dbt::Page::Ops ops{};
    ops[0] = {subtracts ? OpKind::SbcShift : OpKind::AdcShift, 0, 1, sets ? kS : std::uint8_t{0},
              2 | type << 8 | amount << 16};
    ops[2] = {OpKind::AddWide, 3, 0, 0, 0};
    ops[4] = {OpKind::AdcShift, 4, 5, 0, 5};
    unsigned budget = 1;
    dbt::Page page(budget);
    const dbt::Block* block = nullptr;
    for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
    ASSERT_NE(block, nullptr) << variant;
    ASSERT_EQ(block->count, 3u);
    for (unsigned i = 0; i < 600; ++i) {
      const std::uint32_t n = i < 72 ? edges[i / 12] : static_cast<std::uint32_t>(random());
      const std::uint32_t m = i < 72 ? edges[i / 2 % 6] : static_cast<std::uint32_t>(random());
      const std::uint8_t carry = i & 1;
      const std::uint32_t shifted =
          type == 0   ? m << amount
          : type == 1 ? m >> amount
          : type == 2 ? static_cast<std::uint32_t>(static_cast<std::int32_t>(m) >> amount)
                      : std::rotr(m, static_cast<int>(amount));
      const std::uint32_t added = subtracts ? ~shifted : shifted;
      const std::uint64_t sum = std::uint64_t{n} + added + carry;
      const auto result = static_cast<std::uint32_t>(sum);
      std::array<std::uint32_t, 15> regs{7, n, m, 0, 0, 100};
      dbt::Results flags{dbt::Results::pack(1, 1), carry, 1, 0};
      EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
      const std::uint8_t after = sets ? static_cast<std::uint8_t>(sum >> 32) : carry;
      ASSERT_EQ(regs[0], result) << variant << std::hex << ' ' << n << ' ' << m;
      ASSERT_EQ(regs[3], result);
      ASSERT_EQ(regs[4], 200u + after);
      ASSERT_EQ(flags.carry, after);
      ASSERT_EQ(flags.n(), sets ? result : 1u);
      ASSERT_EQ(flags.z(), sets ? result : 1u);
      ASSERT_EQ(flags.overflow, sets ? ((n ^ result) & (added ^ result)) >> 31 : 1u);
    }
  }
}

TEST(Dbt, LongMultipliesMatchScalarResults) {
  constexpr std::array<std::uint32_t, 6> edges{0,          1,          0x7fff8000,
                                               0x80000000, 0x80008000, 0xffffffff};
  // RdLo, RdHi, Rn and Rm: all different, and each way that they can be the same.
  constexpr std::array<std::array<std::uint8_t, 4>, 8> registers{{{0, 1, 2, 3},
                                                                       {2, 1, 2, 3},
                                                                       {3, 1, 2, 3},
                                                                       {0, 2, 2, 3},
                                                                       {0, 3, 2, 3},
                                                                       {3, 2, 2, 3},
                                                                       {2, 3, 2, 3},
                                                                       {0, 1, 2, 2}}};
  std::mt19937 random(11);
  const auto top = [](std::uint32_t value) {
    return std::int64_t{static_cast<std::int16_t>(value >> 16)};
  };
  const auto low = [](std::uint32_t value) {
    return std::int64_t{static_cast<std::int16_t>(value)};
  };
  const auto whole = [](std::uint32_t value) {
    return std::int64_t{static_cast<std::int32_t>(value)};
  };
  for (unsigned variant = 0; variant < 8; ++variant) {
    // SMULL, UMULL, SMLAL and UMLAL, then SMLALxy for each choice of halves.
    const LongKind made = variant < 4 ? static_cast<LongKind>(variant) : LongKind::SmlalXY;
    for (const auto [lo, hi, rn, rm] : registers) {
      dbt::Page::Ops ops{};
      ops[0] = {OpKind::LongMul, lo, rn, rm,
                hi | static_cast<std::uint32_t>(made) << 8 | (variant & 3) << 16};
      // The next two take both halves, and one the low half again.
      ops[2] = {OpKind::EorShift, 4, lo, 0, hi};
      ops[4] = {OpKind::AddWide, 5, lo, 0, 1};
      unsigned budget = 1;
      dbt::Page page(budget);
      const dbt::Block* block = nullptr;
      for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
      ASSERT_NE(block, nullptr) << variant;
      ASSERT_EQ(block->count, 3u);
      for (unsigned i = 0; i < 400; ++i) {
        std::array<std::uint32_t, 15> regs{};
        for (unsigned r = 0; r < 6; ++r)
          regs[r] = i < 200 ? edges[random() % 6] : static_cast<std::uint32_t>(random());
        const std::uint32_t n = regs[rn], m = regs[rm];
        const std::uint64_t before = std::uint64_t{regs[hi]} << 32 | regs[lo];
        std::uint64_t result = 0;
        switch (made) {
          case LongKind::Smull:
            result = static_cast<std::uint64_t>(whole(n) * whole(m));
            break;
          case LongKind::Umull:
            result = std::uint64_t{n} * m;
            break;
          case LongKind::Smlal:
            result = before + static_cast<std::uint64_t>(whole(n) * whole(m));
            break;
          case LongKind::Umlal:
            result = before + std::uint64_t{n} * m;
            break;
          default:
            result = before + static_cast<std::uint64_t>(((variant & 1) ? top(n) : low(n)) *
                                                         ((variant & 2) ? top(m) : low(m)));
        }
        auto expected = regs;
        expected[lo] = static_cast<std::uint32_t>(result);
        expected[hi] = static_cast<std::uint32_t>(result >> 32);
        expected[4] = expected[lo] ^ expected[hi];
        expected[5] = expected[lo] + 1;
        dbt::Results flags{dbt::Results::pack(1, 1), 1, 1, 0};
        EXPECT_FALSE(block->run(regs.data(), flags, nullptr));
        ASSERT_EQ(regs, expected) << variant << std::hex << ' ' << n << ' ' << m << ' ' << before;
        ASSERT_EQ(flags.n(), 1u);
        ASSERT_EQ(flags.carry, 1);
        ASSERT_EQ(flags.q, 0);
      }
    }
  }
}

TEST(Dbt, FloatBlockReportsInexactAndDoubtfulResults) {
  // VMUL s2,s0,s1; VADD s3,s2,s0. The sum waits for the product.
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::VArith, 2, 0, 1, static_cast<std::uint32_t>(FpOp::Vmul)};
  ops[2] = {OpKind::VArith, 3, 2, 0, static_cast<std::uint32_t>(FpOp::Vadd)};
  unsigned budget = 1;
  dbt::Page page(budget);
  const dbt::Block* block = nullptr;
  for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  EXPECT_TRUE(block->fp);
  EXPECT_EQ(block->cycles, 3u);
  EXPECT_EQ(block->fp_state.free, 3u);
  EXPECT_EQ(block->fp_state.ready[2], 2u);
  EXPECT_EQ(block->fp_state.ready[3], 4u);
  EXPECT_EQ(block->fp_written, 0xcu);
  EXPECT_EQ(block->fp_state.status, 4u);
  EXPECT_NE(block->exits[0], 0u);
  struct Case {
    std::uint32_t a, b;
    bool inexact;
    bool bad;
  };
  for (const auto& c :
       {Case{0x3fc00000, 0x40100000, false, false},    // 1.5 * 2.25, exact
        Case{0x3dcccccd, 0x3e4ccccd, true, false},     // 0.1 * 0.2
        Case{0x00000000, 0x40a00000, false, false},    // Zero
        Case{0x7fc00000, 0x3f800000, false, true},     // Quiet NaN
        Case{0x7fa00000, 0x3f800000, false, true},     // Signalling NaN
        Case{0x7f800000, 0x3f800000, false, true},     // Infinity
        Case{0x00000001, 0x3f800000, false, true},     // Subnormal
        Case{0x7f61b1e6, 0x41200000, false, true},     // 3e38 * 10 overflows
        Case{0x0da24260, 0x1e3ce508, false, true},     // 1e-30 * 1e-20 underflows to zero
        Case{0x01000000, 0xbf000000, false, true}}) {  // Twice the smallest normal, less half
    std::array<std::uint32_t, 15> regs{};
    const std::array<std::uint32_t, 32> before{c.a, c.b, 7, 8};
    auto s = before;
    dbt::Results flags{};
    flags.fp = s.data();
    flags.fp_on = 0;
    flags.inexact = 0;
    flags.mxcsr = 0x1f80;
    flags.undo = nullptr;
    const unsigned mxcsr = __builtin_ia32_stmxcsr();
    EXPECT_EQ(block->run(regs.data(), flags, nullptr), c.bad ? dbt::Block::kUndone : 0u)
        << std::hex << c.a;
    __builtin_ia32_ldmxcsr(flags.host_mxcsr);
    EXPECT_EQ(flags.host_mxcsr, mxcsr);
    EXPECT_EQ(flags.fp_on, 1u);
    EXPECT_EQ(flags.inexact != 0, c.inexact) << std::hex << c.a;
    if (c.bad) {
      EXPECT_EQ(s, before);
    } else {
      float x, y, product, sum;
      std::memcpy(&x, &c.a, 4);
      std::memcpy(&y, &c.b, 4);
      std::memcpy(&product, &s[2], 4);
      std::memcpy(&sum, &s[3], 4);
      EXPECT_EQ(product, x * y);
      EXPECT_EQ(sum, x * y + x);
    }
  }
}

TEST(Dbt, FloatLoopMatchesTracedInterpreterAtEveryLimit) {
  constexpr Addr base = 0x20000000;
  constexpr std::array<std::uint32_t, 2> vectors{base + 4096, base + 257};
  // Enables the FPU, then three passes over 24 pairs of numbers:
  //   loop: VLDR s0,[r4]; VLDR s1,[r4,#4]; VMUL s2,s0,s1; VADD s3,s2,s0;
  //   VSUB s4,s3,s1; VMUL s5,s4,s4; ADDS r6,#1; VADD s6,s5,s2; VMOV r0,s6;
  //   EORS r7,r0; VMOV r0,s4; ADD r7,r0; ADDS r4,#8; SUBS r5,#1; BNE loop
  // and VMRS r3,FPSCR at the end. The pairs include NaNs, infinities,
  // subnormals, the smallest normal number, overflow, underflow and zeros,
  // which the translated block must leave to the interpreter.
  constexpr std::array<std::uint16_t, 140> code{
      0x4844, 0xf44f, 0x0170, 0x6001, 0xf3bf, 0x8f4f, 0xf3bf, 0x8f6f, 0x2700, 0x2600,
      0x2203, 0xa40f, 0x2518, 0xed94, 0x0a00, 0xedd4, 0x0a01, 0xee20, 0x1a20, 0xee71,
      0x1a00, 0xee31, 0x2ae0, 0xee62, 0x2a02, 0x3601, 0xee32, 0x3a81, 0xee13, 0x0a10,
      0x4047, 0xee12, 0x0a10, 0x4407, 0x3408, 0x3d01, 0xd1e7, 0x3a01, 0xd1e3, 0xeef1,
      0x3a10, 0xbf30, 0x0000, 0x3fc0, 0x0000, 0x4010, 0xbe77, 0x3f7f, 0x126f, 0x3a83,
      0x0000, 0x4040, 0x0000, 0xc0e0, 0x02f9, 0x5015, 0xe6ff, 0x2edb, 0xe979, 0x42f6,
      0x0000, 0x3f00, 0x0000, 0xc000, 0x0000, 0xc000, 0x0000, 0x3f80, 0x0000, 0x4040,
      0xcccd, 0x3dcc, 0xcccd, 0x3e4c, 0x4260, 0x0da2, 0xe508, 0x1e3c, 0xb1e6, 0x7f61,
      0x0000, 0x4120, 0x0000, 0x0000, 0x0000, 0x40a0, 0x0000, 0x8000, 0x0000, 0x0000,
      0x0000, 0x7fc0, 0x0000, 0x3f80, 0x0000, 0x7fa0, 0x0000, 0x4000, 0x0000, 0x7f80,
      0x0000, 0x3f80, 0x0000, 0x7f80, 0x0000, 0x0000, 0x0001, 0x0000, 0x0000, 0x3f80,
      0x0000, 0x0080, 0x0000, 0x3f00, 0x0000, 0x0080, 0x0000, 0x3f80, 0xffff, 0x00ff,
      0x0000, 0x3f00, 0x0000, 0x4080, 0x0000, 0x4080, 0xc723, 0x5f0a, 0xc723, 0x5f0a,
      0x0000, 0x3f80, 0x0000, 0xbf80, 0x0000, 0x40e0, 0x491b, 0x3e12, 0xed88, 0xe000};
  std::vector<std::uint8_t> image(4096);
  std::memcpy(image.data(), vectors.data(), sizeof vectors);
  std::memcpy(image.data() + 256, code.data(), sizeof code);
  struct State {
    StopReason reason;
    Cycle cycle;
    std::uint32_t xpsr, fpscr;
    std::array<std::uint32_t, 13> regs;
    std::array<std::uint32_t, 7> s;
    std::uint64_t translated;
    bool operator==(const State& other) const {
      return reason == other.reason && cycle == other.cycle && xpsr == other.xpsr &&
             fpscr == other.fpscr && regs == other.regs && s == other.s;
    }
  };
  const auto run = [&](bool trace, Cycle limit) {
    Cpu cpu({.type = CoreType::CortexM4, .fpu = true, .dsp = true, .vector_table = base});
    System system;
    const auto port = system.add_master(cpu);
    system.map(port, base, 4096, system.add_device<Memory>(4096));
    EXPECT_TRUE(system.debug_write(port, base, image));
    cpu.use_direct_memory(system.direct_memory(port));
    if (trace) cpu.trace_instructions([](Cycle, Addr) {});
    State state{system.run(limit), cpu.cycle(), cpu.xpsr(), cpu.fpscr(), {}, {},
                cpu.translated_instructions()};
    for (unsigned r = 0; r < state.regs.size(); ++r) state.regs[r] = cpu.reg(r);
    for (unsigned r = 0; r < state.s.size(); ++r) state.s[r] = cpu.fp_reg(r);
    return state;
  };
  const State whole = run(true, 100000);
  ASSERT_EQ(whole.reason, StopReason::Asleep);
  EXPECT_EQ(whole.regs[6], 72u);
  EXPECT_EQ(whole.fpscr & 0x11, 0x11u);  // Invalid operation and inexact, at least.
  const State native = run(false, 100000);
  EXPECT_TRUE(native == whole);
  EXPECT_GT(native.translated, 150u);
  // Whatever modes the host is in, which are its own again afterwards: here it rounds up, and
  // takes subnormals for zero.
  const unsigned mxcsr = __builtin_ia32_stmxcsr();
  __builtin_ia32_ldmxcsr(0xdfc0);
  const State other = run(false, 100000);
  const unsigned after = __builtin_ia32_stmxcsr();
  __builtin_ia32_ldmxcsr(mxcsr);
  EXPECT_EQ(after & 0xffc0, 0xdfc0u);
  EXPECT_EQ(other.translated, native.translated);
  for (Cycle limit = 1; limit < whole.cycle; limit += 3) {
    const State expected = run(true, limit);
    const State actual = run(false, limit);
    ASSERT_TRUE(actual == expected) << "limit " << limit << " cycles " << expected.cycle << ' '
                                    << actual.cycle;
  }
}

TEST(Dbt, LinkedLoopStopsAtBudgetAndChecksStores) {
  // loop: ADDS r0,#1; STR r0,[r2]; CMP r0,r1; BNE loop
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::AddImm, 0, 0, 0, 1};
  ops[1] = {OpKind::StoreImm, 0, 2, 4, 0};
  ops[2] = {OpKind::CmpReg, 0, 0, 1};
  ops[3] = {OpKind::BCond, 1, 0, 0, static_cast<std::uint32_t>(-10)};
  unsigned budget = 1;
  dbt::Page page(budget);
  const dbt::Block* block = nullptr;
  for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  ASSERT_EQ(block->count, 4u);
  ASSERT_EQ(block->words, 1u);
  page.link(ops, *block, true, *block);
  const std::int32_t edge = static_cast<std::int32_t>(block->cycles) + 1;

  alignas(4) std::array<std::uint8_t, 2048> memory{};
  std::array<std::uint32_t, 2> versions{};
  struct Run {
    std::uint32_t r0;
    bool taken;
    dbt::Results flags;
  };
  // The caller has checked the first block's store, as Cpu::run_native does.
  const auto run = [&](std::int32_t cycles, std::uint32_t address, std::uint32_t limit,
                       const std::uint32_t* code_version) {
    std::array<std::uint32_t, 15> regs{0, 10, address};
    dbt::Results flags{};
    flags.budget = cycles;
    flags.base = 0x20000000;
    flags.limit = limit;
    flags.data = memory.data();
    flags.versions = versions.data();
    flags.code_version = code_version;
    std::array<std::uint8_t*, dbt::Block::kAccesses> host{memory.data() + (address & 2047)};
    const bool taken = block->run(regs.data(), flags, host.data());
    return Run{regs[0], taken, flags};
  };
  const std::uint32_t limit = static_cast<std::uint32_t>(memory.size()) - 3;

  // Nine more passes run in generated code, each changing its page's version.
  auto result = run(1000, 0x20000400, limit, nullptr);
  EXPECT_FALSE(result.taken);
  EXPECT_EQ(result.r0, 10u);
  EXPECT_EQ(result.flags.count, 9u * 4);
  EXPECT_EQ(result.flags.words, 9u);
  EXPECT_EQ(result.flags.cycles, 9 * edge);
  EXPECT_EQ(result.flags.last, block);
  EXPECT_EQ(result.flags.delta, 0);
  EXPECT_EQ(versions[1], 9u);
  EXPECT_EQ(versions[0], 0u);
  std::uint32_t stored = 0;
  std::memcpy(&stored, memory.data() + 1024, 4);
  EXPECT_EQ(stored, 10u);

  // Three more passes fit: the fourth would end past the budget.
  result = run(3 * edge + static_cast<std::int32_t>(block->cycles), 0x20000400, limit, nullptr);
  EXPECT_TRUE(result.taken);
  EXPECT_EQ(result.r0, 4u);
  EXPECT_EQ(result.flags.count, 3u * 4);
  EXPECT_EQ(versions[1], 12u);

  // No link is followed to a store to the code being run, to an unaligned
  // address, past the window or without one.
  for (const auto& [address, size, code_version] :
       {std::tuple{0x20000400u, limit, static_cast<const std::uint32_t*>(&versions[1])},
        std::tuple{0x20000402u, limit, static_cast<const std::uint32_t*>(nullptr)},
        std::tuple{0x20000800u, limit, static_cast<const std::uint32_t*>(nullptr)},
        std::tuple{0x20000400u, 0u, static_cast<const std::uint32_t*>(nullptr)}}) {
    result = run(1000, address, size, code_version);
    EXPECT_TRUE(result.taken) << std::hex << address;
    EXPECT_EQ(result.r0, 1u);
    EXPECT_EQ(result.flags.count, 0u);
  }
  EXPECT_EQ(versions[1], 12u);
}

TEST(Dbt, StoreUsesAnAddressMadeInTheBlock) {
  dbt::Page::Ops ops{};
  ops[0] = {OpKind::AddImm, 1, 1, 0, 4};
  ops[1] = {OpKind::AddImm, 2, 2, 0, 8};
  ops[2] = {OpKind::StoreReg, 0, 1, 4, 2};
  ops[3] = {OpKind::Eor, 2, 2, 0, 0};  // No longer the register at entry plus a constant.
  ops[4] = {OpKind::StoreReg, 0, 1, 4, 2};
  unsigned budget = 1;
  dbt::Page page(budget);
  const dbt::Block* block = nullptr;
  for (unsigned i = 0; i < 16; ++i) block = page.lookup(ops, 0);
  ASSERT_NE(block, nullptr);
  // The address in terms of the registers at entry: r1 + 4 + r2 + 8.
  EXPECT_EQ(block->count, 4u);
  ASSERT_EQ(block->words, 1u);
  const std::array<std::uint32_t, 16> regs{0, 0x100, 0x20};
  EXPECT_EQ(block->accesses[0].word.address(regs.data()), 0x12cu);
}
}  // namespace
}  // namespace fluffy
