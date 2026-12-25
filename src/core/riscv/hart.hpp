// SPDX-License-Identifier: Apache-2.0
// One RV32 hardware thread, in machine mode and, on profiles that have it, user mode. It
// fetches and accesses data over the bus only, one instruction at a time.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/bus.hpp"
#include "core/debug.hpp"
#include "core/riscv/config.hpp"
#include "core/riscv/decode.hpp"
#include "core/riscv/timing.hpp"
#ifdef FLUFFY_DBT
#include "core/riscv/translate.hpp"
#endif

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
    // Lets other masters at the memory that this hart's LR.W, or an LP core's AMO, locked. With
    // it, those lock memory, as they do on the ESP32-C6. Null if there are no others.
    std::function<void()> unlock = {};
    // Told of each exception, but not of interrupts. May be null.
    std::function<void()> exception = {};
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
  void set_pc(Addr pc);
  // The address of the instruction executing, or last executed.
  [[nodiscard]] Addr current_instruction() const { return instruction_pc_; }
  // Lets the hart run instructions from plain memory, and access data there, without the bus.
  // This gives the same results at the same times, only sooner. Null, as at first, uses the bus
  // for everything.
  void use_direct_memory(DirectMemory* memory);
  void map_changed() override;

  // The instruction executing if there is one, or else the next.
  [[nodiscard]] Addr running_or_next() const {
    return between_instructions() ? pc_ : instruction_pc_;
  }
  [[nodiscard]] Privilege privilege() const { return privilege_; }
  // Instructions retired since reset.
#ifdef FLUFFY_DBT
  // Of those, in translated blocks, and the loads and stores there.
  [[nodiscard]] std::uint64_t translated_instructions() const { return translated_; }
  [[nodiscard]] std::uint64_t translated_words() const { return translated_words_; }
#endif
  [[nodiscard]] std::uint64_t instructions() const { return retired_; }
  // The CSR's value as an instruction would read it, without side effects, or nothing if
  // the hart has no such CSR.
  // Counters are as of the hart's last action, or of cycle `now` if that is given.
  [[nodiscard]] std::optional<std::uint32_t> csr(unsigned number) const;
  [[nodiscard]] std::optional<std::uint32_t> csr(unsigned number, Cycle now) const;
  // Writes a CSR as an instruction would. False if there is no such CSR or it is read-only.
  bool set_csr(unsigned number, std::uint32_t value);
  // Whether it waits in WFI.
  [[nodiscard]] bool waiting() const { return phase_ == Phase::Asleep; }
  bool set_csr(unsigned number, std::uint32_t value, Cycle now);
  // The last trap taken, if any since reset.
  [[nodiscard]] const std::optional<Trap>& last_trap() const { return last_trap_; }

  // Drives one interrupt input: bit `line` of mip. Lines 3, 7 and 11 are the standard
  // software, timer and external interrupts; others depend on the profile.
  void set_interrupt(unsigned line, bool level);

  // --- For a debugger. As for Cpu, and none of these changes the timing. ---

  // The hart halts before fetching from any of these addresses.
  void add_breakpoint(Addr addr);
  void remove_breakpoint(Addr addr);
  // Halts after an instruction that accesses any of these bytes, whether or not it traps.
  void add_watchpoint(Addr addr, std::uint32_t size, Watch kind);
  void remove_watchpoint(Addr addr, std::uint32_t size, Watch kind);
  // Ends the run before the next instruction.
  void halt() { stop_next_ = true; }
  // Ends the run after one more instruction, or on entering a trap handler.
  void step() { stepping_ = true; }
  // Call before running on after a halt. A breakpoint on the next instruction does not stop the
  // hart, unless `only_after_breakpoint` is set and the last run did not end at one.
  void resume(bool only_after_breakpoint = false);
  // Ends the run with HaltReason::InstructionLimit once instructions() reaches `total`.
  // Instructions that trap count too, so that a handler that traps for ever ends. kNever
  // removes the limit.
  void set_instruction_limit(std::uint64_t total);
  // Calls `hook` with the address of each instruction in [begin, end) just before it executes.
  // The hook may read and write registers and memory, change the PC to skip the instruction, or
  // halt the hart, which then stops after it.
  using CodeHook = std::function<void(Addr)>;
  std::uint64_t add_code_hook(Addr begin, std::uint64_t end, CodeHook hook);
  void remove_code_hook(std::uint64_t id);
  // Calls `trace` with the cycle and address of each instruction as it begins to execute,
  // including those that trap. Null removes it.
  using InstructionTrace = std::function<void(Cycle, Addr)>;
  void trace_instructions(InstructionTrace trace) { trace_ = std::move(trace); }
  // Calls `hook` as each trap is taken, before any state changes. Null removes it.
  using TrapHook = std::function<void(const Trap& trap, Cycle at)>;
  void on_trap(TrapHook hook) { trap_hook_ = std::move(hook); }
  // For a device that watches the stack, as the ESP32-C6's does. After the first instruction with
  // sp (x2) below `lowest` or above `highest`, calls the hook of on_stack_left() with that
  // instruction's address, and then no more until this is called again, which the hook may do.
  // 0 and ~0U, as at first, allow everything. A reset leaves them.
  void set_stack_bounds(std::uint32_t lowest, std::uint32_t highest) {
    stack_lowest_ = lowest;
    stack_span_ = highest - lowest;
  }
  using StackHook = std::function<void(Addr)>;
  void on_stack_left(StackHook hook) { stack_hook_ = std::move(hook); }

  // Why the hart ended the run, or None if it did not.
  [[nodiscard]] HaltReason halt_reason() const { return halt_reason_; }
  [[nodiscard]] Addr watched_address() const { return watched_address_; }
  [[nodiscard]] Watch watched_kind() const { return watched_kind_; }
  // Whether registers can be changed: not once an instruction has begun to execute. One being
  // fetched has not, and changing the PC then discards it.
  [[nodiscard]] bool between_instructions() const {
    return !in_trap_hook_ && phase_ != Phase::Data && (phase_ != Phase::Waiting || length_ == 0);
  }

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
    std::uint32_t store = 0;       // Value to store, or the AMO's operand.
    Atomic atomic = Atomic::None;  // For all kinds but Load and Store.
    unsigned done = 0;             // Bytes transferred so far.
    std::uint32_t value = 0;       // Bytes loaded so far.
  };

  [[nodiscard]] bool has(std::uint32_t extension) const {
    return (config_.extensions & extension) != 0;
  }
  [[nodiscard]] bool esp32c6() const { return config_.profile == Profile::Esp32C6Hp; }
  [[nodiscard]] bool lp_core() const { return config_.profile == Profile::Esp32C6Lp; }
  // Lines that mideleg delegates never interrupt machine mode, or show in mip. On the ESP32-C6
  // user mode would take them, which is not modelled.
  [[nodiscard]] std::uint32_t pending() const { return mip_ & mie_ & ~mideleg_; }
  [[nodiscard]] Cycle cycles(Cycle now) const { return now - reset_at_; }

  // Lines that mideleg delegates and uie enables. Only user mode takes them, to its own handler.
  [[nodiscard]] std::uint32_t user_pending() const {
    return esp32c6() ? mip_ & mideleg_ & uie_ : 0U;
  }
  // Whether WFI goes on.
  [[nodiscard]] bool wakes() const { return pending() != 0 || user_pending() != 0; }
  // Whether an interrupt for machine mode, and any interrupt, would be taken before the next
  // instruction.
  [[nodiscard]] bool machine_interrupted() const;
  [[nodiscard]] bool interrupted() const;

  // Whether something that only the bus path does is on for each instruction.
  [[nodiscard]] bool watched_by_csrs() const {
    return privilege_ == Privilege::User || triggers_armed_ || counts_events();
  }
  static constexpr unsigned kSp = 2;
  [[nodiscard]] bool outside_stack(std::uint32_t sp) const {
    return sp - stack_lowest_ > stack_span_;
  }
  // Whether the PMP checks accesses made now. User mode needs a matching entry for each.
  [[nodiscard]] bool pmp_applies() const {
    return (privilege_ == Privilege::User && !lp_core()) || pmp_locked_;
  }
  // Whether the PMP allows the aligned word at `addr` to be accessed. `need` is a pmpcfg's R, W
  // and X bits.
  static constexpr std::uint32_t kPmpRead = 1U << 0;
  static constexpr std::uint32_t kPmpWrite = 1U << 1;
  static constexpr std::uint32_t kPmpExecute = 1U << 2;
  [[nodiscard]] bool pmp_allows(Addr addr, std::uint32_t need) const;
  void write_pmpcfg(unsigned index, std::uint32_t value);
  // The part of a window around `addr` that locked entries leave to machine mode, with only what
  // they allow. It has whole pages, all under the same entry. No window if the page is not.
  [[nodiscard]] DirectWindow permitted(DirectWindow window, Addr addr) const;
  // Whether a trigger of a kind, tdata1's bits for load, store or execute, matches an access.
  bool triggered(Addr addr, std::uint32_t size, std::uint32_t kinds);
  // Whether the performance counter counts more than cycles and instructions.
  [[nodiscard]] bool counts_events() const { return (mpcmr_ & 1) != 0 && (mpcer_ & ~3U) != 0; }
  void count_events(Addr next);
  void user_trap(std::uint32_t code);

  // The hart gives up its reservation, and what LR.W locked.
  void end_reservation();
  // How far past its LR.W an SC.W can start.
  [[nodiscard]] std::uint32_t reach() const;
  // Whether the next instruction is out of reach of the last LR.W.
  [[nodiscard]] bool past_reservation() const {
    return reservation_ && pc_ - reservation_pc_ > reach();
  }

  // The LP core, in lp_core.cpp. Each cycle has two halves, and what it asks of the bus comes
  // between them.
  struct LpCore;
  Action advance_lp(Cycle now, Cycle horizon);
  void reset_lp(Cycle at);
  void refetch_lp();  // From pc_, which something other than an instruction has changed.
  std::optional<Action> stop_lp(Cycle now);
  // Whether the next cycle has to wait for the system to come to it, as something outside may see
  // it.
  [[nodiscard]] bool lp_seen() const;
  bool begin_lp_cycle();  // True if it asks for something, as lp_request() has it.
  void complete_lp(const BusResult& result);
  void end_lp_cycle(const BusResult* granted);
  void execute_lp();
  void start_lp_access();
  void finish_lp_access();
  [[nodiscard]] BusRequest lp_request() const;
  [[nodiscard]] std::optional<std::uint32_t> read_lp_csr(unsigned number) const;
  bool write_lp_csr(unsigned number, std::uint32_t value);

  // A page of code in a window, decoded as it is reached.
  struct CodePage {
    Addr base = 1;            // 1 for none.
    std::uint32_t bytes = 0;  // In the window.
    const std::uint8_t* data = nullptr;
    const std::uint32_t* current = nullptr;  // The version of the memory,
    std::uint32_t version = 0;               // and the one that `ops` are from.
    Cycle cost = 1;                          // Of a fetch.
    DirectWindow window{};
    std::array<Op, DirectWindow::kPageSize / 2> ops{};
    std::array<std::uint8_t, DirectWindow::kPageSize> code{};  // What they, and blocks, are from.
#ifdef FLUFFY_DBT
    std::unique_ptr<NativePage> native;  // Null if its memory is not for blocks.
#endif
  };
#ifdef FLUFFY_DBT
  // Runs a block, and those linked to it, on page_ at `t`. False, having done nothing, if it may
  // not run now. Otherwise it has moved all of these on, and `page_` too.
  template <bool Pipelined>
  bool run_native(const Translated& block, Cycle horizon, Cycle& t, Addr& pc, Addr& last,
                  std::uint64_t& count);
#endif
  // Runs what it can without the bus. True if `action` is what comes next, or false, having done
  // nothing, if the next instruction has to be run over the bus.
  bool run_direct(Cycle now, Cycle horizon, Action& action);
  template <bool Checked, bool Pipelined>
  bool run_decoded(Cycle now, Cycle horizon, Action& action);
  CodePage* turn_page(Addr pc);
  // The page's memory has changed, there or, for refresh(), somewhere: forgets the instructions
  // that it held, and keeps those beside them.
  void forget(CodePage& page, std::uint32_t begin, std::uint32_t end);
  void refresh(CodePage& page);
  const DirectWindow* window(Addr addr);
  // Whether a breakpoint or a code hook wants the instruction at `pc`.
  [[nodiscard]] bool wanted(Addr pc) const;

  Action stop(Cycle now);
  [[nodiscard]] bool at_breakpoint() const;
  Action stop_at_breakpoint(Cycle now);
  bool take_interrupt();
  // Runs the hooks on the next instruction. False if they moved the PC.
  bool run_code_hooks();
  void watch(Addr addr, std::uint32_t size, bool write);
  // An instruction has retired or trapped, or an interrupt has been taken.
  void end_instruction(bool counts);
  void trap(std::uint32_t cause, std::uint32_t value);
  void retire(Addr next);
  // With a pipeline: how long the fetched instruction waits, and once it has ended, what it adds
  // to the time.
  Cycle begin_instruction(Cycle now);
  void add_time(Addr next);
  void leave_trap(Addr to);
  // Executes the fetched instruction. Returns false if it waits for the bus or sleeps.
  bool execute(Cycle now);
  bool execute32(std::uint32_t insn, Cycle now);
  bool start_memory(const MemoryOp& op);
  BusRequest next_request() const;
  void finish_memory();
  bool jump(Addr target, unsigned rd);
  // Runs the instruction if it is one of the vendors'.
  bool vendor_instruction();
  bool csr_instruction(std::uint32_t insn, Cycle now);
  [[nodiscard]] std::optional<std::uint32_t> read_csr(unsigned number, Cycle now) const;
  // The same once `count` more instructions have retired than retired_ has.
  [[nodiscard]] std::optional<std::uint32_t> read_csr_after(std::uint64_t count, unsigned number,
                                                            Cycle now);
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

  // With a pipeline.
  Timing timing_{};
  Pipeline pipeline_{};
  Op op_{};                    // The one executing.
  bool begun_ = false;         // Its wait is over, or has begun.
  unsigned extra_ = 0;         // Cycles that only executing it shows.
  std::uint32_t hazards_ = 0;  // Counted for mpccr, as those of `pipeline_` are.
  std::uint32_t uncounted_ = 0;
  std::array<std::uint32_t, 3> events_seen_{};

  // Direct memory.
  DirectMemory* direct_ = nullptr;
  // Whether a callback may have run in this advance(). It can stop the system or bring the
  // horizon closer, so the next fetch goes over the bus, to return to the system first.
  bool called_host_ = false;
  std::array<DirectWindow, 4> windows_{};  // Used lately, for data.
  unsigned next_window_ = 0;
  static constexpr std::size_t kPages = 256;
#ifdef FLUFFY_DBT
  std::unique_ptr<dbt::Dispatch> dispatch_;  // Must outlive pages_.
#endif
  // Of the page that holds `addr`. Memories tend to start at round addresses, so not only by the
  // low bits of the page's number.
  [[nodiscard]] static std::size_t slot_of(Addr addr) {
    const Addr page = addr / DirectWindow::kPageSize;
    return (page ^ page >> 8 ^ page >> 16) % kPages;
  }
  std::vector<std::unique_ptr<CodePage>> pages_;  // By slot_of().
  CodePage* page_ = nullptr;                      // The one run last, if still good.
#ifdef FLUFFY_DBT
  const Translated* native_last_ = nullptr;  // The block run last, and whether it branched.
  bool native_taken_ = false;
  Addr native_near_ = 0;  // An address that a block used.
  std::uint64_t translated_ = 0;
  std::uint64_t translated_words_ = 0;
#endif

  // Debugging.
  struct Watchpoint {
    Addr addr;
    std::uint32_t size;
    Watch kind;
    bool operator==(const Watchpoint&) const = default;
  };
  struct HookRange {
    std::uint64_t id;
    Addr begin;
    std::uint64_t end;
    CodeHook call;
  };
  std::vector<Addr> breakpoints_;
  std::vector<Watchpoint> watchpoints_;
  // A deque, so that a hook can add hooks without moving the one being called. Any with an
  // empty range are waiting to be removed.
  std::deque<HookRange> code_hooks_;
  int calling_code_hooks_ = 0;
  std::uint64_t next_code_hook_ = 1;
  TrapHook trap_hook_;
  InstructionTrace trace_;
  StackHook stack_hook_;
  std::uint32_t stack_lowest_ = 0;
  std::uint32_t stack_span_ = ~0U;  // From there to the highest.
  bool in_trap_hook_ = false;
  bool discard_fetch_ = false;     // The PC changed while this fetch was on the bus.
  bool hooks_ran_ = false;         // For the instruction at pc_.
  std::optional<Addr> resume_at_;  // A breakpoint to pass over once.
  bool stop_next_ = false;
  bool stepping_ = false;
  HaltReason halt_reason_ = HaltReason::None;
  HaltReason stop_reason_ = HaltReason::Requested;  // For `stop_next_`.
  std::uint64_t limit_left_ = kNever;               // Instructions until the limit.
  Addr watched_address_ = 0;
  Watch watched_kind_ = Watch::Access;

  bool taken_ = false;  // Whether the last branch was.
  struct FreeLpCore {
    void operator()(LpCore* core) const;
  };
  std::unique_ptr<LpCore, FreeLpCore> lp_;  // Null for other profiles.

  // The word that LR.W reserved, and where that LR.W was. The hart gives it up at any other
  // access, fence, trap or jump back, as the ESP32-C6 does and the standard allows. Writes by
  // others are for the bus to notice, or to keep waiting if LR.W locks the memory.
  std::optional<Addr> reservation_;
  Addr reservation_pc_ = 0;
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
  // ESP32-C6: the PMP, user mode's own trap registers, the triggers, and the performance counter
  // with its event and mode registers.
  std::array<std::uint32_t, 4> pmpcfg_{};
  std::array<std::uint32_t, 16> pmpaddr_{};
  bool pmp_locked_ = false;  // An entry is locked, which binds machine mode too.
  std::uint32_t uie_ = 0;
  std::uint32_t utvec_ = 0;
  std::uint32_t uepc_ = 0;
  std::uint32_t ucause_ = 0;
  struct Trigger {
    std::uint32_t control = 0;  // tdata1
    std::uint32_t address = 0;  // tdata2
  };
  std::array<Trigger, 4> triggers_{};
  unsigned tselect_ = 0;
  std::uint32_t tcontrol_ = 0;
  bool triggers_armed_ = false;
  // Registers that hold what is written, and do nothing: the PMA's at 0xBC0, and user mode's
  // GPIO at 0x803.
  std::array<std::uint32_t, 32> pma_{};
  std::array<std::uint32_t, 3> user_csrs_{};
  std::uint32_t mpcer_ = 0;
  std::uint32_t mpcmr_ = 0;
  std::uint32_t mpccr_ = 0;  // As of the last change to any of the three.
  Cycle mpccr_cycles_ = 0;   // Cycles since reset at that change.
  std::uint64_t mpccr_retired_ = 0;
  std::uint64_t counting_from_ = 0;  // Instructions retired when it was last turned on.
};

}  // namespace fluffy::riscv
