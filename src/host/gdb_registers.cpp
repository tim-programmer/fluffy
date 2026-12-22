// SPDX-License-Identifier: Apache-2.0
//
// Follows "Target Descriptions" in the GDB manual.
#include "host/gdb_registers.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace fluffy {
namespace {

// Registers as GDB numbers them for M-profile, then the ones from the m-system feature.
constexpr unsigned kXpsr = 16;
constexpr std::array<std::uint32_t, 4> kSpecials{8, 9, 16, 20};  // msp, psp, primask, control.
constexpr unsigned kRegisters = kXpsr + 1 + static_cast<unsigned>(kSpecials.size());
// Then, with an FPU, D0 to D15 and FPSCR. GDB makes S0 to S31 from the D registers.
constexpr unsigned kDoubles = 16;
constexpr unsigned kFpscr = kRegisters + kDoubles;

constexpr std::string_view kTargetDescription =
    R"(<?xml version="1.0"?><!DOCTYPE target SYSTEM "gdb-target.dtd"><target version="1.0">)"
    R"(<architecture>arm</architecture><feature name="org.gnu.gdb.arm.m-profile">)"
    R"(<reg name="r0" bitsize="32"/><reg name="r1" bitsize="32"/><reg name="r2" bitsize="32"/>)"
    R"(<reg name="r3" bitsize="32"/><reg name="r4" bitsize="32"/><reg name="r5" bitsize="32"/>)"
    R"(<reg name="r6" bitsize="32"/><reg name="r7" bitsize="32"/><reg name="r8" bitsize="32"/>)"
    R"(<reg name="r9" bitsize="32"/><reg name="r10" bitsize="32"/><reg name="r11" bitsize="32"/>)"
    R"(<reg name="r12" bitsize="32"/><reg name="sp" bitsize="32" type="data_ptr"/>)"
    R"(<reg name="lr" bitsize="32"/><reg name="pc" bitsize="32" type="code_ptr"/>)"
    R"(<reg name="xpsr" bitsize="32"/></feature><feature name="org.gnu.gdb.arm.m-system">)"
    R"(<reg name="msp" bitsize="32" type="data_ptr"/><reg name="psp" bitsize="32" type="data_ptr"/>)"
    R"(<reg name="primask" bitsize="32"/><reg name="control" bitsize="32"/></feature>)";
constexpr std::string_view kVfpFeature = R"(<feature name="org.gnu.gdb.arm.vfp">)";
constexpr std::string_view kTargetEnd = "</target>";

class ArmRegisters final : public GdbRegisters {
 public:
  explicit ArmRegisters(bool fpu) : fpu_(fpu) {
    description_ = kTargetDescription;
    if (fpu_) {
      description_ += kVfpFeature;
      for (unsigned d = 0; d < kDoubles; ++d) {
        description_ +=
            "<reg name=\"d" + std::to_string(d) + "\" bitsize=\"64\" type=\"ieee_double\"/>";
      }
      description_ += R"(<reg name="fpscr" bitsize="32" group="float"/></feature>)";
    }
    description_ += kTargetEnd;
  }

  // With an FPU, D0 to D15 and FPSCR follow the core's registers.
  [[nodiscard]] unsigned general() const override { return fpu_ ? kFpscr + 1 : kRegisters; }

  [[nodiscard]] std::size_t size(unsigned number) const override {
    if (number >= general()) return 0;
    return number >= kRegisters && number < kFpscr ? 8 : 4;
  }

  [[nodiscard]] std::optional<std::uint64_t> read(const CoreView& core, unsigned n,
                                                  Cycle) const override {
    if (n >= general()) return std::nullopt;
    const Cpu& cpu = *core.arm();
    if (n == 15) return cpu.current_instruction();
    if (n < 15) return cpu.reg(n);
    if (n == kXpsr) return cpu.current_xpsr();
    if (n < kRegisters) return cpu.special(kSpecials[n - kXpsr - 1]);
    if (!cpu.has_fpu()) return 0;
    if (n == kFpscr) return cpu.fpscr();
    const unsigned s = (n - kRegisters) * 2;  // The low half is the lower S register.
    return cpu.fp_reg(s) | std::uint64_t{cpu.fp_reg(s + 1)} << 32;
  }

  bool write(const CoreView& core, unsigned n, std::uint64_t value, Cycle) const override {
    if (n >= general()) return false;
    Cpu& cpu = *core.arm();
    const auto low = static_cast<std::uint32_t>(value);
    if (n < 16) {
      cpu.set_reg(n, low);
    } else if (n == kXpsr) {
      cpu.set_xpsr_flags(low);
    } else if (n < kRegisters) {
      cpu.set_special(kSpecials[n - kXpsr - 1], low);
    } else if (!cpu.has_fpu()) {
      return true;
    } else if (n == kFpscr) {
      cpu.set_fpscr(low);
    } else {
      const unsigned s = (n - kRegisters) * 2;
      cpu.set_fp_reg(s, low);
      cpu.set_fp_reg(s + 1, static_cast<std::uint32_t>(value >> 32));
    }
    return true;
  }

  // Control decides which stack pointer is in use, so it goes first, and sp last.
  [[nodiscard]] std::vector<unsigned> write_order() const override {
    std::vector<unsigned> order{kRegisters - 1};
    for (unsigned n = kRegisters; n < general(); ++n) order.push_back(n);
    for (unsigned n = kRegisters - 1; n-- > 0;) order.push_back(n);
    return order;
  }

 private:
  bool fpu_;  // Whether any of the cores has one.
};

// x0 to x31 and pc, then CSRs, numbered from 65 as in GDB itself.
class RiscvRegisters final : public GdbRegisters {
 public:
  explicit RiscvRegisters(const riscv::Hart& hart) {
    constexpr std::array<std::string_view, 32> kNames{
        "zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "fp", "s1", "a0",
        "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
        "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
    description_ =
        R"(<?xml version="1.0"?><!DOCTYPE target SYSTEM "gdb-target.dtd"><target version="1.0">)"
        R"(<architecture>riscv:rv32</architecture><feature name="org.gnu.gdb.riscv.cpu">)";
    for (unsigned n = 0; n < kNames.size(); ++n) {
      const std::string_view type = n == 1 ? "code_ptr" : n >= 2 && n <= 4 ? "data_ptr" : "int";
      add(kNames[n], n, type);
    }
    add("pc", kPc, "code_ptr");
    description_ += R"(</feature><feature name="org.gnu.gdb.riscv.csr">)";
    for (const auto& [number, name] : csr_names()) {
      if (hart.csr(number)) add(name, kFirstCsr + number, "int");
    }
    description_ += "</feature></target>";
  }

  [[nodiscard]] unsigned general() const override { return kPc + 1; }

  [[nodiscard]] std::size_t size(unsigned number) const override {
    return number <= kPc || (number >= kFirstCsr && number < kFirstCsr + 0x1000) ? 4 : 0;
  }

  [[nodiscard]] std::optional<std::uint64_t> read(const CoreView& core, unsigned n,
                                                  Cycle now) const override {
    const riscv::Hart& hart = *core.riscv();
    if (n < kPc) return hart.reg(n);
    if (n == kPc) return hart.running_or_next();
    if (size(n) == 0) return std::nullopt;
    return hart.csr(n - kFirstCsr, now);
  }

  bool write(const CoreView& core, unsigned n, std::uint64_t value, Cycle now) const override {
    riscv::Hart& hart = *core.riscv();
    const auto word = static_cast<std::uint32_t>(value);
    if (n < kPc) {
      hart.set_reg(n, word);  // Those to x0 are ignored.
      return true;
    }
    if (n == kPc) {
      if ((word & ((hart.config().extensions & riscv::kC) != 0 ? 1U : 3U)) != 0) return false;
      hart.set_pc(word);
      return true;
    }
    return size(n) != 0 && hart.set_csr(n - kFirstCsr, word, now);
  }

  [[nodiscard]] std::vector<unsigned> write_order() const override {
    std::vector<unsigned> order;
    for (unsigned n = 0; n <= kPc; ++n) order.push_back(n);
    return order;
  }

 private:
  static constexpr unsigned kPc = 32;
  static constexpr unsigned kFirstCsr = 65;

  void add(std::string_view name, unsigned number, std::string_view type) {
    description_ += "<reg name=\"" + std::string(name) + "\" bitsize=\"32\" regnum=\"" +
                    std::to_string(number) + "\" type=\"" + std::string(type) + "\"/>";
  }

  // Every CSR that a profile may have.
  static std::vector<std::pair<unsigned, std::string>> csr_names() {
    std::vector<std::pair<unsigned, std::string>> names{
        {0x300, "mstatus"}, {0x301, "misa"},      {0x302, "medeleg"},   {0x303, "mideleg"},
        {0x304, "mie"},     {0x305, "mtvec"},     {0x310, "mstatush"},  {0x340, "mscratch"},
        {0x341, "mepc"},    {0x342, "mcause"},    {0x343, "mtval"},     {0x344, "mip"},
        {0x7A0, "tselect"}, {0x7A1, "tdata1"},    {0x7A2, "tdata2"},    {0x7E0, "mpcer"},
        {0x7E1, "mpcmr"},   {0x7E2, "mpccr"},     {0xB00, "mcycle"},    {0xB02, "minstret"},
        {0xB80, "mcycleh"}, {0xB82, "minstreth"}, {0xC00, "cycle"},     {0xC02, "instret"},
        {0xC80, "cycleh"},  {0xC82, "instreth"},  {0xF11, "mvendorid"}, {0xF12, "marchid"},
        {0xF13, "mimpid"},  {0xF14, "mhartid"},   {0xF15, "mconfigptr"}};
    for (unsigned n = 0; n < 4; ++n) names.emplace_back(0x3A0 + n, "pmpcfg" + std::to_string(n));
    for (unsigned n = 0; n < 16; ++n) names.emplace_back(0x3B0 + n, "pmpaddr" + std::to_string(n));
    for (unsigned n = 3; n < 32; ++n) {
      names.emplace_back(0x320 + n, "mhpmevent" + std::to_string(n));
      names.emplace_back(0xB00 + n, "mhpmcounter" + std::to_string(n));
      names.emplace_back(0xB80 + n, "mhpmcounter" + std::to_string(n) + "h");
    }
    std::sort(names.begin(), names.end());
    return names;
  }
};

}  // namespace

std::unique_ptr<GdbRegisters> gdb_registers(const std::vector<CoreView>& cores) {
  if (const riscv::Hart* hart = cores.front().riscv()) {
    return std::make_unique<RiscvRegisters>(*hart);
  }
  return std::make_unique<ArmRegisters>(std::any_of(
      cores.begin(), cores.end(), [](const CoreView& core) { return core.arm()->has_fpu(); }));
}

}  // namespace fluffy
