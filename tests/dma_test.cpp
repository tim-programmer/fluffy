// SPDX-License-Identifier: Apache-2.0
//
// The STM32 DMA controller, and what is found of firmware that does not maintain a Cortex-M7's
// data cache around it.
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "board/board.hpp"
#include "board/stm32_dma.hpp"
#include "core/m7_stale.hpp"

namespace fluffy {
namespace {

constexpr std::string_view kDmaBoard = R"(
[core]
type = "cortex-m7"
irqs = 64
vector-table = 0x24000000
data-cache = 0x8000
[[memory]]
name = "AXI SRAM"
base = 0x24000000
size = 0x20000
[[memory]]
name = "DTCM"
base = 0x20000000
size = 0x20000
[[peripheral]]
name = "dma1"
type = "stm32-dma"
base = 0x40020000
size = 0x400
irqs = [11, 12, 13, 14, 15, 16, 17, 47]
)";

constexpr std::uint32_t kEnable = 1;
constexpr std::uint32_t kCopy = 2U << 6 | 1U << 9 | 1U << 10;  // DIR, PINC and MINC.
constexpr std::uint32_t kComplete = 1U << 5;
constexpr std::uint32_t kHalf = 1U << 4;
constexpr std::uint32_t kError = 1U << 3;
constexpr std::uint32_t kFifoError = 1U << 0;

constexpr std::uint32_t sizes(unsigned source, unsigned target) {
  return source << 11 | target << 13;
}

class Dma : public testing::Test {
 protected:
  Dma()
      : board(parse_board(kDmaBoard),
              {.log = [this](const std::string& m) { logged.push_back(m); }}),
        dma(dynamic_cast<Stm32Dma&>(*board.device("dma1"))) {
    board.on_stale = [this](const m7::StaleData& s) { found.push_back(s); };
    // The core sleeps at once.
    const std::vector<std::uint32_t> image{0x2002'0000, 0x2400'0101};
    store(0x2400'0000, image);
    store(0x2400'0100, std::vector<std::uint32_t>{0xE7FD'BF30});  // WFI; B back to it.
    board.reset();
    board.system().run(100);
  }

  void store(Addr addr, const std::vector<std::uint32_t>& words) {
    std::vector<std::uint8_t> bytes(words.size() * 4);
    std::memcpy(bytes.data(), words.data(), bytes.size());
    ASSERT_TRUE(board.system().debug_write(board.port(), addr, bytes));
  }
  std::vector<std::uint8_t> bytes(Addr addr, std::size_t count) {
    std::vector<std::uint8_t> read(count);
    EXPECT_TRUE(board.system().debug_read(board.port(), addr, read));
    return read;
  }
  void write(std::uint32_t offset, std::uint32_t value) {
    EXPECT_FALSE(dma.access({.addr = offset, .data = value, .write = true}).fault);
  }
  std::uint32_t read(std::uint32_t offset) { return dma.access({.addr = offset}).data; }
  void run(Cycle cycles = 10000) { board.system().run(board.system().now() + cycles); }
  static constexpr std::uint32_t stream(unsigned n) { return 0x10 + 0x18 * n; }
  void start(unsigned n, Addr from, Addr to, std::uint32_t items, std::uint32_t control,
             std::uint32_t fifo = 3) {
    write(stream(n) + 0x4, items);
    write(stream(n) + 0x8, from);
    write(stream(n) + 0xC, to);
    write(stream(n) + 0x14, fifo);
    write(stream(n), control | kEnable);
  }

  std::vector<m7::StaleData> found;
  std::vector<std::string> logged;
  Board board;
  Stm32Dma& dma;
};

constexpr Addr kFrom = 0x2400'1000;
constexpr Addr kTo = 0x2400'2000;

TEST_F(Dma, CopiesAnyWidth) {
  for (unsigned source = 0; source < 3; ++source) {
    for (unsigned target = 0; target < 3; ++target) {
      for (std::uint32_t threshold = 0; threshold < 4; ++threshold) {
        std::vector<std::uint32_t> words(26);
        for (std::uint32_t i = 0; i < 24; ++i) words[i] = 0x03020100U + i * 0x04040404U + source;
        store(kFrom, words);
        store(kTo, std::vector<std::uint32_t>(26, 0xEEEE'EEEE));
        start(1, kFrom, kTo, 96U >> source, kCopy | sizes(source, target), threshold);
        run();
        EXPECT_EQ(bytes(kTo, 96), bytes(kFrom, 96));
        EXPECT_EQ(bytes(kTo + 96, 4), std::vector<std::uint8_t>(4, 0xEE));
        EXPECT_EQ(read(0) >> 6 & 0x3F, kComplete | kHalf);
        EXPECT_EQ(read(stream(1)) & kEnable, 0U);
        EXPECT_EQ(read(stream(1) + 4), 0U);
        write(8, 0x3FU << 6);
        EXPECT_EQ(read(0), 0U);
      }
    }
  }
  EXPECT_TRUE(found.empty());
}

TEST_F(Dma, KeepsAnAddressOrStepsByWords) {
  store(kFrom, {0x0302'0100, 0x0706'0504, 0x0B0A'0908, 0x0F0E'0D0C});
  store(kTo, {0, 0, 0, 0});
  start(0, kFrom, kTo, 4, kCopy | 1U << 15);  // PINCOS: a byte of each word.
  run();
  EXPECT_EQ(bytes(kTo, 5), (std::vector<std::uint8_t>{0, 4, 8, 12, 0}));
  start(4, kFrom + 1, kTo, 4, 2U << 6 | 1U << 10);  // Only the target moves on.
  run();
  EXPECT_EQ(bytes(kTo, 5), (std::vector<std::uint8_t>{1, 1, 1, 1, 0}));
  EXPECT_EQ(read(4) & 0x3F, kComplete | kHalf);
}

TEST_F(Dma, HighestPriorityFirst) {
  store(kFrom, {1, 2, 3, 4, 5, 6, 7, 8});
  std::vector<unsigned> order;
  for (unsigned n = 0; n < 3; ++n)
    dma.interrupts[n].connect([&order, n](bool on) {
      if (on) order.push_back(n);
    });
  constexpr std::uint32_t kTells = 1U << 4;  // TCIE
  start(0, kFrom, kTo, 8, kCopy | sizes(2, 2) | kTells);
  start(1, kFrom, kTo + 0x100, 8, kCopy | sizes(2, 2) | kTells);
  start(2, kFrom, kTo + 0x200, 8, kCopy | sizes(2, 2) | kTells | 1U << 16);
  run();
  EXPECT_EQ(order, (std::vector<unsigned>{2, 0, 1}));
  EXPECT_TRUE(dma.interrupts[2].level());
  write(8, kComplete << 16);
  EXPECT_FALSE(dma.interrupts[2].level());
  EXPECT_TRUE(dma.interrupts[1].level());
}

TEST_F(Dma, StopsEarly) {
  store(kFrom, std::vector<std::uint32_t>(256, 0x1234'5678));
  start(3, kFrom, kTo, 256, kCopy | sizes(2, 2));
  run(50);
  write(stream(3) + 8, 0x1111'1110);  // Protected meanwhile, as is what CR sets up.
  EXPECT_EQ(read(stream(3) + 8), kFrom);
  write(stream(3), kEnable);
  EXPECT_EQ(read(stream(3)), kCopy | sizes(2, 2) | kEnable);
  write(stream(3), kCopy | sizes(2, 2));
  run();
  EXPECT_EQ(read(stream(3)) & kEnable, 0U);
  EXPECT_NE(read(0) >> 22 & kComplete, 0U);
  const std::uint32_t done = 256 - read(stream(3) + 4);
  EXPECT_GT(done, 0U);
  EXPECT_LT(done, 256U);
  EXPECT_EQ(bytes(kTo, done * 4), bytes(kFrom, done * 4));
  EXPECT_EQ(bytes(kTo + done * 4, 4), std::vector<std::uint8_t>(4, 0));
}

TEST_F(Dma, GoesRound) {
  store(kFrom, {1, 2});
  start(0, kFrom + 1, kTo + 2, 2, kCopy | sizes(2, 2) | 1U << 8);  // The low bits do not count.
  run(200);
  EXPECT_EQ(read(0), kComplete | kHalf);
  EXPECT_EQ(read(stream(0)) & kEnable, kEnable);
  EXPECT_EQ(bytes(kTo, 8), bytes(kFrom, 8));
  store(kFrom, {3, 4});
  run(200);
  EXPECT_EQ(bytes(kTo, 8), bytes(kFrom, 8));
  write(stream(0), 0);
  run(200);
  EXPECT_EQ(read(stream(0)) & kEnable, 0U);
}

TEST_F(Dma, Errors) {
  // Nothing is there, and DTCM cannot be reached.
  for (const Addr nowhere : {0x3000'0000U, 0x2000'0000U}) {
    start(0, nowhere, kTo, 4, kCopy);
    run();
    EXPECT_EQ(read(0), kError);
    EXPECT_EQ(read(stream(0)) & kEnable, 0U);
    EXPECT_EQ(read(stream(0) + 4), 3U);
    write(8, 0x3F);
  }
  // Bursts of 4 words do not fit half a FIFO.
  start(0, kFrom, kTo, 4, kCopy | sizes(2, 2) | 1U << 23, 1);
  EXPECT_EQ(read(0), kFifoError);
  EXPECT_EQ(read(stream(0)) & kEnable, 0U);
  write(8, 0x3F);
  start(0, kFrom, kTo, 4, kCopy | sizes(2, 2) | 1U << 23, 3);
  run();
  EXPECT_EQ(read(0), kComplete | kHalf);
  // Requests of peripherals are not modelled.
  EXPECT_TRUE(logged.empty());
  start(5, kFrom, kTo, 4, 1U << 6);
  run();
  EXPECT_EQ(read(stream(5)) & kEnable, kEnable);
  EXPECT_EQ(logged.size(), 1U);
  board.reset();
  EXPECT_EQ(read(0), 0U);
  EXPECT_EQ(read(stream(5)), 0U);
  EXPECT_EQ(read(stream(5) + 0x14), 0x21U);
}

using Kind = m7::StaleData::Kind;

class Stale : public testing::Test {
 protected:
  Stale() {
    lines.report = [this](const m7::StaleData& s) { found.push_back(s); };
  }
  void load(Addr addr, std::uint32_t size = 4) { lines.core(addr, size, false, false, kBack, 1); }
  void store(Addr addr, std::uint32_t size = 4) { lines.core(addr, size, true, false, kBack, 2); }
  void dma_reads(Addr addr, std::uint32_t size = 4) { lines.other(addr, size, false, "dma"); }
  void dma_writes(Addr addr, std::uint32_t size = 4) { lines.other(addr, size, true, "dma"); }
  void clean(Addr addr) { lines.maintain(addr, true, false); }
  void invalidate(Addr addr) { lines.maintain(addr, false, true); }
  // What was found since the last call, with the addresses.
  std::vector<std::pair<Kind, Addr>> news() {
    std::vector<std::pair<Kind, Addr>> all;
    for (const auto& s : found) all.emplace_back(s.kind, s.addr);
    found.clear();
    return all;
  }
  using News = std::vector<std::pair<Kind, Addr>>;

  static constexpr m7::Cacheable kBack{.reads = true, .writes = true, .back = true};
  static constexpr m7::Cacheable kThrough{.reads = true, .writes = false, .back = false};
  m7::StaleLines lines{0x8000};
  std::vector<m7::StaleData> found;
};

constexpr Addr kLine = 0x2400'0040;

TEST_F(Stale, CoreReadsWhatDmaWrote) {
  dma_writes(kLine);
  load(kLine);  // Not cached before.
  dma_writes(kLine + 8, 2);
  load(kLine);  // Not those bytes.
  EXPECT_EQ(news(), News{});
  load(kLine + 4, 8);
  load(kLine + 4, 8);  // Only told once.
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].by, "dma");
  EXPECT_EQ(found[0].pc, 1U);
  EXPECT_EQ(news(), (News{{Kind::CoreReads, kLine + 8}}));
  dma_writes(kLine + 8);
  invalidate(kLine + 31);
  load(kLine + 8);
  EXPECT_EQ(news(), News{});
  // A clean does not help if the line is clean.
  dma_writes(kLine);
  clean(kLine);
  load(kLine);
  EXPECT_EQ(news(), (News{{Kind::CoreReads, kLine}}));
  // A preload caches it too.
  invalidate(kLine);
  lines.core(kLine, 1, false, true, kBack, 1);
  dma_writes(kLine);
  EXPECT_EQ(news(), News{});
  load(kLine);
  EXPECT_EQ(news(), (News{{Kind::CoreReads, kLine}}));
}

TEST_F(Stale, DmaReadsWhatTheCoreWrote) {
  store(kLine + 4);
  dma_reads(kLine);
  EXPECT_EQ(news(), News{});
  dma_reads(kLine + 4);
  dma_reads(kLine + 4);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].pc, 2U);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, kLine + 4}}));
  store(kLine + 4);
  dma_reads(kLine + 4);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, kLine + 4}}));
  store(kLine + 4);
  clean(kLine);
  dma_reads(kLine, 32);
  EXPECT_EQ(news(), News{});
  // Written through.
  load(kLine);
  lines.core(kLine, 4, true, false, kThrough, 2);
  lines.core(kLine + 32, 4, true, false, kThrough, 2);
  dma_reads(kLine, 4);
  dma_reads(kLine + 32, 4);
  EXPECT_EQ(news(), News{});
}

TEST_F(Stale, BothWriteToALine) {
  store(kLine);
  dma_writes(kLine + 16);
  dma_writes(kLine + 20);
  store(kLine);
  EXPECT_EQ(news(), (News{{Kind::BothWrote, kLine + 16}}));
  invalidate(kLine);
  load(kLine + 16);
  EXPECT_EQ(news(), News{});
  // And the other way round.
  dma_writes(kLine + 16);
  store(kLine);
  EXPECT_EQ(news(), (News{{Kind::BothWrote, kLine + 16}}));
  // All that DMA wrote is written over.
  invalidate(kLine + 32);
  load(kLine + 32);
  dma_writes(kLine + 32);
  store(kLine + 32);
  EXPECT_EQ(news(), News{});
}

TEST_F(Stale, InvalidatedWithoutAClean) {
  store(kLine);
  store(kLine + 4);
  invalidate(kLine);
  dma_writes(kLine);
  load(kLine);
  EXPECT_EQ(news(), News{});
  load(kLine + 4);
  EXPECT_EQ(news(), (News{{Kind::Dropped, kLine + 4}}));
  store(kLine);
  invalidate(kLine);
  store(kLine);  // Again, so nothing is missing.
  load(kLine);
  EXPECT_EQ(news(), News{});
  invalidate(kLine);
  dma_reads(kLine);
  EXPECT_EQ(news(), (News{{Kind::Dropped, kLine}}));
}

TEST_F(Stale, BySetAndWay) {
  constexpr std::uint32_t kSet = kLine & 0x1FE0;
  store(kLine);
  store(kLine + 0x2000);  // The same set,
  store(kLine + 0x20);    // and another.
  for (std::uint32_t way = 0; way < 3; ++way) lines.maintain_way(way << 30 | kSet, true, false);
  lines.maintain_way(kSet, true, false);
  dma_reads(kLine);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, kLine}}));
  lines.maintain_way(3U << 30 | kSet, true, false);
  dma_reads(kLine);
  dma_reads(kLine + 0x2000);
  EXPECT_EQ(news(), News{});
  dma_reads(kLine + 0x20);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, kLine + 0x20}}));
}

TEST_F(Stale, AcrossLines) {
  store(kLine + 28, 8);
  dma_reads(kLine + 28, 4);
  dma_reads(kLine + 32, 4);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, kLine + 28}, {Kind::OtherReads, kLine + 32}}));
  store(0xFFFF'FFE0, 32);  // The last line there is.
  dma_reads(0xFFFF'FFFC, 4);
  EXPECT_EQ(news(), (News{{Kind::OtherReads, 0xFFFF'FFFC}}));
}

}  // namespace
}  // namespace fluffy
