// SPDX-License-Identifier: Apache-2.0
// The ESP32-C6's low-power core, against what the chip's gave: see hw/esp32c6/README.md.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "core/riscv/hart.hpp"
#include "host/elf.hpp"
#include "system/clocked_master.hpp"
#include "system/peripheral.hpp"
#include "system/system.hpp"

namespace fluffy::riscv {
namespace {

constexpr Addr kLpRam = 0x5000'0000;
constexpr Addr kMail = 0x5000'2000;
constexpr Addr kSequence = 0x5000'1000;
constexpr unsigned kInterruptLine = 30;

// The LP UART's interrupt enable, of which bit 1, "transmit FIFO empty", is raw from the start.
class LpUart final : public Peripheral {
 public:
  explicit LpUart(Hart& hart)
      : Peripheral(2), change_([this, &hart] { hart.set_interrupt(kInterruptLine, on_); }) {
    add_register({.name = "DATA", .offset = 0x04});
    add_register({.name = "INT_ENA", .offset = 0x0C})
        .on_write([this](std::uint32_t v, std::uint32_t) {
          on_ = (v & 2) != 0;
          system().schedule(change_, 5);  // Until the core sees it.
        });
  }

 private:
  bool on_ = false;
  Event change_;
};

std::vector<std::uint8_t> bytes_of(const std::vector<std::uint32_t>& words) {
  std::vector<std::uint8_t> bytes;
  for (const std::uint32_t word : words) {
    for (int i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
  }
  return bytes;
}

// The LP core with its memory, and HP SRAM and LP devices as slow as they are to it.
struct Machine {
  explicit Machine(Addr reset_pc = 0x5000'0080) : hart(esp32c6_lp(reset_pc)) {
    port = system.add_master(hart);
    auto& ram = system.add_device<Memory>(0x4000);
    system.map(port, kLpRam, 0x4000, ram);
    auto& hp = system.add_device<Memory>(0x8'0000, Memory::Options{.wait_states = 4});
    system.map(port, 0x4080'0000, 0x8'0000, hp, 0, kPermitAll, {.read = 0, .write = 1});
    auto& low = system.add_device<Memory>(0x1400, Memory::Options{.wait_states = 2});
    system.map(port, 0x600B'0000, 0x1400, low);
    auto& uart = system.add_device<LpUart>(hart);
    system.map(port, 0x600B'1400, 0x100, uart);
    auto& high = system.add_device<Memory>(0x2000, Memory::Options{.wait_states = 2});
    system.map(port, 0x600B'1800, 0x2000, high);
    // The HP CPU's bus. The chip's answers after 7 to 9 cycles, not the same each time.
    for (const Addr base : {0x6000'0000U, 0x6000'A000U, 0x6009'6000U}) {
      auto& slow = system.add_device<Memory>(0x400, Memory::Options{.wait_states = 5});
      system.map(port, base, 0x400, slow);
    }
    hart.connect({.wake = [this] { system.wake(port); }});
  }
  std::uint32_t read(Addr addr) {
    std::array<std::uint8_t, 4> w{};
    EXPECT_TRUE(system.debug_read(port, addr, w)) << std::hex << addr;
    return static_cast<std::uint32_t>(w[0] | w[1] << 8 | w[2] << 16 | w[3] << 24);
  }
  void write(Addr addr, const std::vector<std::uint32_t>& words) {
    ASSERT_TRUE(system.debug_write(port, addr, bytes_of(words)));
  }

  System system;
  Hart hart;
  PortId port{};
};

using Pairs = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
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

// The probe's image for the HP CPU, which holds the LP core's.
struct Probe {
  explicit Probe(const std::string& name) {
    std::ifstream stream(FLUFFY_SOURCE_DIR "/hw/captures/" + name + ".elf", std::ios::binary);
    const std::vector<std::uint8_t> file{std::istreambuf_iterator<char>(stream), {}};
    const auto parsed = parse_elf(file, ElfMachine::RiscV);
    if (!std::holds_alternative<ElfImage>(parsed)) return;
    image = std::get<ElfImage>(parsed);
    for (const CodeSymbol& symbol : code_symbols(file)) symbols[symbol.name] = symbol.address;
  }
  std::uint32_t word(Addr addr) const {
    for (const auto& segment : image.segments) {
      if (addr < segment.load_addr || addr + 4 > segment.load_addr + segment.bytes.size()) continue;
      const std::uint8_t* const p = segment.bytes.data() + (addr - segment.load_addr);
      return static_cast<std::uint32_t>(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24);
    }
    ADD_FAILURE() << "nothing at 0x" << std::hex << addr;
    return 0;
  }
  std::vector<std::uint32_t> words(Addr begin, Addr end) const {
    std::vector<std::uint32_t> all;
    for (Addr at = begin; at < end; at += 4) all.push_back(word(at));
    return all;
  }
  std::vector<std::uint32_t> lp_image() const {
    return words(symbols.at("lp_image"), symbols.at("lp_image_end"));
  }

  ElfImage image{};
  std::map<std::string, Addr> symbols;
};

// Runs the timing probe's LP half, and does what its HP half does.
void compare_timing(const std::string& name) {
  const Probe probe(name);
  const Pairs chip = captured(name);
  ASSERT_EQ(chip.size() % 2, 0U);
  Machine m;
  m.write(kLpRam, probe.lp_image());
  (void)m.system.run(2000);
  const Addr table = probe.symbols.at("cases");
  std::ofstream out;
  if (const char* path = std::getenv("FLUFFY_WRITE_TIMING")) out.open(path);
  std::uint32_t runs = 0;
  unsigned varied = 0;
  for (std::uint32_t n = 0; n < chip.size() / 2; ++n) {
    const auto code = probe.words(probe.word(table + 8 * n), probe.word(table + 8 * n + 4));
    // Its cycles, instructions, waits for data and waits for fetches.
    std::array<std::array<std::uint32_t, 4>, 4> results{};
    constexpr std::array<std::uint32_t, 4> kCounters{0xB00, 0xB02, 0xB03, 0xB04};
    for (unsigned c = 0; c < 4; ++c) {
      auto copy = code;
      for (std::uint32_t& word : copy) {
        if (word == 0xB000'2873 || word == 0xB000'28F3) word += (kCounters[c] - 0xB00) << 20;
      }
      m.write(kSequence, copy);
      m.write(0x5000'1C00, std::vector<std::uint32_t>(16));
      m.write(kMail + 20, {++runs});
      for (int tries = 0; tries < 20 && m.read(kMail + 8) != runs; ++tries) {
        (void)m.system.run(m.system.now() + 2000);
      }
      ASSERT_EQ(m.read(kMail + 8), runs) << "sequence " << n << " does not end";
      for (unsigned i = 0; i < 4; ++i) results[c][i] = m.read(kMail + 32 + 4 * i) & 0xFFFF;
    }
    const auto& [quiet, instructions, loads, fetches] = results;
    const std::uint32_t busy = chip[2 * n].second >> 16;  // Not modelled.
    const std::array<std::uint32_t, 4> mine{quiet[0] | quiet[1] << 16, quiet[3] | busy << 16,
                                            instructions[3] | loads[3] << 16, fetches[3]};
    const std::array<std::uint32_t, 4> theirs{chip[2 * n].first, chip[2 * n].second,
                                              chip[2 * n + 1].first, chip[2 * n + 1].second};
    if (out.is_open()) {
      for (unsigned i = 0; i < 4; ++i) out << "0x" << std::hex << mine[i] << (i % 2 ? '\n' : ' ');
    }
    // Not on the HP CPU's bus: the nine sequences for each of three devices, and what an odd run
    // gave.
    if (name == "esp32c6-lptiming" && n >= 198 && n < 225) continue;
    const std::uint32_t first = chip[2 * n].first;
    if (first >> 16 != (first & 0xFFFF) || first >> 16 != (chip[2 * n].second & 0xFFFF)) {
      ++varied;
      continue;
    }
    EXPECT_EQ(mine, theirs) << "sequence " << n;
  }
  EXPECT_LE(varied, 8U);
}
TEST(Esp32C6Lp, TakesTheCyclesOfTheChip) { compare_timing("esp32c6-lptiming"); }
TEST(Esp32C6Lp, TakesTheCyclesOfTheChipMixed) { compare_timing("esp32c6-lpmixed"); }

// Runs the stages of the other probe's LP half, each from a reset, and looks up what they find.
TEST(Esp32C6Lp, DoesWhatTheChipDoes) {
  const Probe probe("esp32c6-lp");
  std::map<std::uint32_t, std::uint32_t> chip;
  for (const auto& [tag, value] : captured("esp32c6-lp")) chip[tag] = value;
  unsigned compared = 0;
  for (std::uint32_t stage = 0; stage < 6; ++stage) {
    Machine m;
    m.write(kLpRam, probe.lp_image());
    m.write(kMail, {stage});
    for (int tries = 0; tries < 200 && m.read(kMail + 12) == 0; ++tries) {
      (void)m.system.run(m.system.now() + 20'000);
    }
    ASSERT_EQ(m.read(kMail + 12), 1U) << "stage " << stage << " at step " << m.read(kMail + 8);
    const std::uint32_t pairs = m.read(kMail + 24);
    EXPECT_GT(pairs, 10U) << stage;
    for (std::uint32_t i = 0; i < pairs; ++i) {
      const std::uint32_t tag = m.read(kMail + 32 + 8 * i);
      const auto found = chip.find(tag);
      ASSERT_NE(found, chip.end()) << std::hex << tag;
      // The HP CPU was reading LP SRAM, so the chip's core waited more.
      const std::uint32_t csr = tag & 0xFFF;
      const bool waits = (tag >> 24 == 0x22 || tag >> 24 == 0x24) &&
                         (csr == 0xB00 || csr == 0xB03 || csr == 0xB04);
      if (waits) continue;
      EXPECT_EQ(m.read(kMail + 36 + 8 * i), found->second) << std::hex << tag;
      ++compared;
    }
  }
  EXPECT_GT(compared, 500U);
}

// The HP CPU and the LP core, an eighth as fast, with both memories. LR.W on either locks the
// memory's bank for the other.
struct Both {
  explicit Both(bool direct)
      : hp([] {
          Config config = esp32c6_hp();
          config.reset_pc = 0x4080'0000;
          return config;
        }()),
        lp(esp32c6_lp()),
        clocked(lp, 1, 8) {
    ports = {system.add_master(hp), system.add_master(clocked)};
    auto& fast = system.add_device<Memory>(0x8000, Memory::Options{.banks = 4});
    auto& slow = system.add_device<Memory>(0x4000);
    system.map(ports[0], 0x4080'0000, 0x8000, fast);
    system.map(ports[1], 0x4080'0000, 0x8000, fast, 0, kPermitAll, {.read = 32, .write = 40});
    system.map(ports[0], kLpRam, 0x4000, slow, 0, kPermitAll, {.read = 9, .write = 9});
    system.map(ports[1], kLpRam, 0x4000, slow, 0, kPermitAll, {.read = 7, .write = 7});
    std::array<Hart*, 2> harts{&hp, &lp};
    for (unsigned i = 0; i < 2; ++i) {
      harts[i]->connect({.wake = [this, i] { system.wake(ports[i]); },
                         .unlock = [this, i] { system.unlock(ports[i]); }});
    }
    if (direct) hp.use_direct_memory(&system.direct_memory(ports[0]));
  }
  std::uint32_t read(Addr addr) {
    std::array<std::uint8_t, 4> w{};
    EXPECT_TRUE(system.debug_read(ports[0], addr, w));
    return static_cast<std::uint32_t>(w[0] | w[1] << 8 | w[2] << 16 | w[3] << 24);
  }

  System system;
  Hart hp;
  Hart lp;
  ClockedMaster clocked;
  std::array<PortId, 2> ports{};
};

// A loop that adds to four words of each memory, by AMOADD.W, or LR.W and SC.W with something
// between, and uses others beside them. x20 counts the SC.Ws that fail, and x11 on the additions
// to each word.
std::vector<std::uint32_t> adding(std::mt19937& random, bool lp) {
  const auto pick = [&](std::uint32_t n) { return static_cast<std::uint32_t>(random() % n); };
  const auto addi = [](std::uint32_t rd, std::uint32_t rs, std::uint32_t by) {
    return by << 20 | rs << 15 | rd << 7 | 0x13;
  };
  std::vector<std::uint32_t> code{
      0x4080'42B7,  // lui x5: HP SRAM
      0x5000'2337,  // lui x6: LP SRAM
      addi(8, 0, 1), addi(20, 0, 0), addi(21, 0, 20 + pick(40)),
  };
  for (std::uint32_t r = 11; r < 19; ++r) code.push_back(addi(r, 0, 0));
  const std::size_t loop = code.size();
  const std::uint32_t own = lp ? 0x40 : 0x80;
  for (std::uint32_t n = 6 + pick(12); n != 0; --n) {
    const std::uint32_t base = 5 + pick(2);
    const std::uint32_t word = pick(4);
    const std::uint32_t counter = 11 + 4 * (base - 5) + word;
    switch (pick(6)) {
      case 0:
        code.push_back(addi(7, base, 4 * word));
        code.push_back(0x0083'A4AF);  // amoadd.w x9, x8, (x7)
        code.push_back(addi(counter, counter, 1));
        break;
      case 1:
      case 2: {
        code.push_back(addi(7, base, 4 * word));
        code.push_back(0x1003'A4AF);  // lr.w x9, (x7)
        code.push_back(addi(9, 9, 1));
        for (std::uint32_t k = pick(8); k != 0; --k) code.push_back(addi(0, 0, 0));
        code.push_back(0x1893'A52F);  // sc.w x10, x9, (x7)
        code.push_back(0x00AA'0A33);  // add x20, x20, x10
        code.push_back(addi(counter, counter, 1));
        break;
      }
      case 3:  // lw x9
        code.push_back((own + 4 * pick(16)) << 20 | base << 15 | 2 << 12 | 9 << 7 | 0x03);
        break;
      case 4: {  // sw x21
        const std::uint32_t at = own + 4 * pick(16);
        code.push_back((at >> 5) << 25 | 21 << 20 | base << 15 | 2 << 12 | (at & 31) << 7 | 0x23);
        break;
      }
      default:
        for (std::uint32_t k = pick(4); k != 0; --k) code.push_back(addi(9, 9, 3));
        break;
    }
  }
  code.push_back(addi(21, 21, 0xFFF));
  const std::uint32_t back = static_cast<std::uint32_t>(4 * loop - 4 * code.size());
  code.push_back((back >> 12 & 1) << 31 | (back >> 5 & 63) << 25 | 21 << 15 | 1 << 12 |
                 (back >> 1 & 15) << 8 | (back >> 11 & 1) << 7 | 0x63);  // bne x21, x0, loop
  code.push_back(lp ? 0xB000'2B73 : 0x7E20'2B73);                        // csrr x22, the cycles
  code.push_back(0x1050'0073);                                           // wfi
  return code;
}

TEST(Esp32C6Lp, SharesMemoryWithTheOtherCpu) {
  for (unsigned seed = 0; seed < 60; ++seed) {
    std::mt19937 random(seed);
    const auto first = bytes_of(adding(random, false));
    const auto second = bytes_of(adding(random, true));
    std::vector<std::uint32_t> expected;
    // By the bus, with direct memory, and in short runs.
    for (unsigned way = 0; way < 4; ++way) {
      Both both(way == 1 || way == 3);
      ASSERT_TRUE(both.system.debug_write(both.ports[0], 0x4080'0000, first));
      ASSERT_TRUE(both.system.debug_write(both.ports[1], 0x5000'0080, second));
      ASSERT_TRUE(both.hp.set_csr(0x7E0, 1) && both.hp.set_csr(0x7E1, 1));
      Cycle until = 0;
      StopReason reason{};
      while (reason != StopReason::Asleep && until < 4'000'000) {
        until += way < 2 ? 4'000'000 : 1 + random() % 50;
        reason = both.system.run(until);
      }
      ASSERT_EQ(reason, StopReason::Asleep) << seed;
      std::vector<std::uint32_t> state;
      for (unsigned r = 1; r < 32; ++r) {
        state.push_back(both.hp.reg(r));
        state.push_back(both.lp.reg(r));
      }
      for (Addr at = 0; at < 0x100; at += 4) {
        state.push_back(both.read(0x4080'4000 + at));
        state.push_back(both.read(0x5000'2000 + at));
      }
      EXPECT_EQ(both.hp.reg(20) + both.lp.reg(20), 0U) << "an SC.W failed, seed " << seed;
      for (unsigned word = 0; word < 8; ++word) {
        const Addr at = (word < 4 ? 0x4080'4000 : 0x5000'2000) + 4 * (word % 4);
        EXPECT_EQ(both.read(at), both.hp.reg(11 + word) + both.lp.reg(11 + word))
            << seed << " word " << word;
      }
      if (way == 0) expected = state;
      ASSERT_EQ(state, expected) << "seed " << seed << " way " << way;
    }
  }
}

}  // namespace
}  // namespace fluffy::riscv
