// SPDX-License-Identifier: Apache-2.0
// One RV32 hardware thread, in machine mode and, on profiles that have it, user mode. It
// fetches and accesses data over the bus only, one instruction at a time.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "core/bus.hpp"
#include "core/riscv/config.hpp"

namespace fluffy::riscv {

// Trap causes, as mcause holds them without the interrupt bit.
enum Cause : std::uint32_t {
  kFetchMisaligned = 0,
  kFetchFault = 1,
  kIllegalInstruction = 2,
  kBreakpoint = 3,
  kLoadMisaligned = 4,
  kLoadFault = 5,
  kStoreMisaligned = 6,
  kStoreFault = 7,
  kUserCall = 8,
  kMachineCall = 11,
};
inline constexpr std::uint32_t kInterruptBit = 0x8000'0000;

enum class Privilege : std::uint8_t { User = 0, Machine = 3 };

// A trap as the hart took it.
struct Trap {
  std::uint32_t cause = 0;  // With kInterruptBit for an interrupt.
  Addr pc = 0;              // mepc.
  std::uint32_t value = 0;  // mtval.
};

class Hart final : public Master {
 public:
  // Throws std::invalid_argument if validate() finds a problem.
  explicit Hart(const Config& config);

  struct Hooks {
    // Asks the system to call advance() again: an enabled interrupt arrived during WFI.
    std::function<void()> wake = [] {};
    // Offered each EBREAK before it traps. Returning true means the host handled it, and the
    // hart goes on after it, as for semihosting. Null to always trap.
    std::function<bool()> ebreak = {};
    // For an interrupt controller with priorities. Called as the hart takes an interrupt, to
    // choose from the enabled lines that are pending: at least one bit of `pending` is set, and
    // the result is the number of one that is. Null for the profile's own order.
    std::function<unsigned(std::uint32_t pending)> take_interrupt = {};
  };
  void connect(Hooks hooks) { hooks_ = std::move(hooks); }

  void reset(Cycle at) override;
  Action advance(Cycle now, Cycle horizon) override;
  void complete(const BusResult& result) override;

  [[nodiscard]] const Config& config() const { return config_; }
  // Where this and later resets start, such as an ELF's entry.
  void set_reset_pc(Addr pc) { config_.reset_pc = pc; }

  // x0 always reads as zero, and writes to it are ignored.
  [[nodiscard]] std::uint32_t reg(unsigned index) const { return x_.at(index); }
  void set_reg(unsigned index, std::uint32_t value) {
    if (index != 0) x_.at(index) = value;
  }
  // The address of the next instruction. Setting it between instructions starts there.
  [[nodiscard]] Addr pc() const { return pc_; }
  void set_pc(Addr pc) { pc_ = pc; }
  // The address of the instruction executing, or last executed.
  [[nodiscard]] Addr current_instruction() const { return instruction_pc_; }
  [[nodiscard]] Privilege privilege() const { return privilege_; }
  // Instructions retired since reset.
  [[nodiscard]] std::uint64_t instructions() const { return retired_; }
  // The CSR's value as an instruction would read it, without side effects, or nothing if
  // the hart has no such CSR.
  [[nodiscard]] std::optional<std::uint32_t> csr(unsigned number) const;
  // Writes a CSR as an instruction would. False if there is no such CSR or it is read-only.
  bool set_csr(unsigned number, std::uint32_t value);
  // The last trap taken, if any since reset.
  [[nodiscard]] const std::optional<Trap>& last_trap() const { return last_trap_; }

  // Drives one interrupt input: bit `line` of mip. Lines 3, 7 and 11 are the standard
  // software, timer and external interrupts; others depend on the profile.
  void set_interrupt(unsigned line, bool level);

  // The hart halts for a debugger before fetching from any of these addresses. Running again
  // executes the instruction there.
  void add_breakpoint(Addr addr);
  void remove_breakpoint(Addr addr);

 private:
  enum class Phase : std::uint8_t { Boundary, FetchHigh, Execute, Data, Asleep, Waiting };

  // A load, store or atomic operation in progress. A misaligned access that the profile
  // completes is made a byte at a time.
  struct MemoryOp {
    enum class Kind : std::uint8_t { Load, Store, LoadReserved, StoreConditional, Atomic };
    Kind kind = Kind::Load;
    unsigned rd = 0;
    Addr addr = 0;
    unsigned bytes = 4;
    bool sign = false;
    std::uint32_t store = 0;   // Value to store, or the AMO's operand.
    std::uint32_t funct5 = 0;  // The AMO's operation.
    unsigned done = 0;         // Bytes transferred so far.
    std::uint32_t value = 0;   // Bytes loaded so far.
    bool writing = false;      // An AMO has read, and is writing.
  };

  [[nodiscard]] bool has(std::uint32_t extension) const {
    return (config_.extensions & extension) != 0;
  }
  [[nodiscard]] bool esp32c6() const { return config_.profile == Profile::Esp32C6Hp; }
  // Lines that mideleg delegates never interrupt machine mode, or show in mip. On the ESP32-C6
  // user mode would take them, which is not modelled.
  [[nodiscard]] std::uint32_t pending() const { return mip_ & mie_ & ~mideleg_; }
  [[nodiscard]] Cycle cycles(Cycle now) const { return now - reset_at_; }

  bool take_interrupt();
  void trap(std::uint32_t cause, std::uint32_t value);
  void retire(Addr next);
  // Executes the fetched instruction. Returns false if it waits for the bus or sleeps.
  bool execute(Cycle now);
  bool execute32(std::uint32_t insn, Cycle now);
  bool start_memory(const MemoryOp& op);
  BusRequest next_request() const;
  void finish_memory();
  bool jump(Addr target, unsigned rd);
  bool csr_instruction(std::uint32_t insn, Cycle now);
  [[nodiscard]] std::optional<std::uint32_t> read_csr(unsigned number, Cycle now) const;
  bool write_csr(unsigned number, std::uint32_t value, Cycle now);
  void fold_esp_counter(Cycle now);
  [[nodiscard]] std::uint32_t esp_counter(Cycle now) const;

  Config config_;
  Hooks hooks_;

  std::array<std::uint32_t, 32> x_{};
  Addr pc_ = 0;
  Addr instruction_pc_ = 0;
  Privilege privilege_ = Privilege::Machine;
  std::uint32_t instruction_ = 0;  // As fetched: 16 or 32 bits.
  unsigned length_ = 0;

  Phase phase_ = Phase::Boundary;
  Cycle at_ = 0;  // When the hart next acts.
  Cycle reset_at_ = 0;
  Cycle now_ = 0;  // Of the last advance(), for CSR reads from the host.
  MemoryOp memory_{};
  bool resuming_ = false;  // Halted at a breakpoint, and now going on past it.
  std::vector<Addr> breakpoints_;

  std::optional<Addr> reservation_;
  std::uint64_t retired_ = 0;
  std::optional<Trap> last_trap_;

  // CSRs.
  std::uint32_t mstatus_ = 0;
  std::uint32_t mie_ = 0;
  std::uint32_t mip_ = 0;
  std::uint32_t mtvec_ = 0;
  std::uint32_t mscratch_ = 0;
  std::uint32_t mepc_ = 0;
  std::uint32_t mcause_ = 0;
  std::uint32_t mtval_ = 0;
  std::uint32_t mideleg_ = 0;
  std::uint64_t cycle_offset_ = 0;    // mcycle minus cycles since reset.
  std::uint64_t instret_offset_ = 0;  // minstret minus instructions retired.
  // ESP32-C6: PMP registers, stored but not enforced, the trigger select and its data, and
  // the performance counter with its event and mode registers.
  std::array<std::uint32_t, 4> pmpcfg_{};
  std::array<std::uint32_t, 16> pmpaddr_{};
  std::uint32_t tdata2_ = 0;
  std::uint32_t mpcer_ = 0;
  std::uint32_t mpcmr_ = 0;
  std::uint32_t mpccr_ = 0;  // As of the last change to any of the three.
  Cycle mpccr_cycles_ = 0;   // Cycles since reset at that change.
  std::uint64_t mpccr_retired_ = 0;
};

}  // namespace fluffy::riscv
