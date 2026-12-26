// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/bus.hpp"
#include "core/config.hpp"
#include "core/coprocessor.hpp"
#include "core/debug.hpp"
#include "core/m7_cache.hpp"
#include "core/m7_pipeline.hpp"
#include "core/m7_stale.hpp"
#include "core/mpu.hpp"
#include "core/nvic.hpp"
#include "core/systick.hpp"
#include "core/thumb.hpp"

namespace fluffy {

namespace dbt {
enum class Core : std::uint8_t;
struct Block;
struct Dispatch;
}  // namespace dbt

namespace m7 {
struct Issue;
struct Timing;
}  // namespace m7

// A CPU core with its private peripherals: a Cortex-M0+ (Armv6-M), a Cortex-M4 (Armv7E-M,
// with or without its single-precision FPU) or a Cortex-M33 (Armv8-M Mainline, with or
// without the DSP extension, FPv5 and the Security extension). A core with the Security
// extension starts in Secure state.
class Cpu final : public Master {
 public:
  // Connections to the rest of the system. All are optional.
  struct Hooks {
    // Called when the core may need to leave sleep.
    std::function<void()> wake;
    // Called for BKPT, with r0 and up available. Returns false if nothing handles it,
    // which causes a HardFault as there is no debugger.
    std::function<bool(std::uint32_t comment)> breakpoint;
    // Called when software requests a system reset. The core then waits for reset().
    std::function<void()> system_reset;
    // Called when the core enters Lockup. The core then waits for reset().
    std::function<void()> lockup;
    // Called for SEV, to signal other cores.
    std::function<void()> send_event;
  };

  // Throws std::invalid_argument if the configuration is not valid.
  explicit Cpu(const CoreConfig& config);
  ~Cpu() override;

  void connect(Hooks hooks) { hooks_ = std::move(hooks); }
  // Puts a coprocessor, or a set of custom instructions, at a number from 0 to 7 that the
  // configuration gives the core, in place of any there. Null takes it away. The core does
  // not own it, and resets it with itself.
  void attach(unsigned number, Coprocessor* coprocessor);
  // How the core reaches plain memory. `Code` and `CodeAndData` give identical results and
  // timing. With `None`, instructions are fetched over the bus, which takes extra cycles
  // because fetch timing is not modelled properly yet.
  enum class Direct : std::uint8_t { None, Code, CodeAndData };
  void use_direct_memory(DirectMemory& memory, Direct use = Direct::CodeAndData) {
    memory_ = use == Direct::None ? nullptr : &memory;
    direct_data_ = use == Direct::CodeAndData;
  }

  // Where the vector table is after reset, in place of the configured address.
  void set_reset_vectors(Addr table) { config_.vector_table = table; }

  void reset(Cycle at) override;
  Action advance(Cycle now, Cycle horizon) override;
  void complete(const BusResult& result) override;
  void map_changed() override;

  // Interrupt inputs, for events and bus accesses to call. `now` is the current cycle.
  void set_irq(unsigned irq, bool level, Cycle now);
  // Pend an external interrupt without changing the peripheral line.
  void pend_irq(unsigned irq, Cycle now);
  void set_nmi(Cycle now);
  // An event from another core, for WFE.
  void receive_event(Cycle now);

  // State for debuggers, semihosting and tests. Register 13 is the current stack
  // pointer, and 15 is the address of the next instruction.
  [[nodiscard]] std::uint32_t reg(unsigned number) const {
    return number == 15 ? pc_ : regs_[number];
  }
  void set_reg(unsigned number, std::uint32_t value);
  // Floating-point registers S0 to S31, and FPSCR. Kept even without an FPU.
  [[nodiscard]] bool has_fpu() const { return config_.fpu; }
  [[nodiscard]] const CoreConfig& config() const { return config_; }
  [[nodiscard]] std::uint32_t fp_reg(unsigned number) const { return s_[number & 31]; }
  void set_fp_reg(unsigned number, std::uint32_t value) { s_[number & 31] = value; }
  [[nodiscard]] std::uint32_t fpscr() const { return fpscr_; }
  void set_fpscr(std::uint32_t value);
  [[nodiscard]] std::uint32_t xpsr() const;
  [[nodiscard]] bool locked_up() const { return phase_ == Phase::LockedUp; }
  // In WFI or WFE.
  [[nodiscard]] bool asleep() const {
    return phase_ == Phase::Sleeping || phase_ == Phase::WaitingEvent;
  }
  [[nodiscard]] std::uint64_t instructions() const { return instructions_; }
#ifdef FLUFFY_DBT
  [[nodiscard]] std::uint64_t translated_words() const { return translated_words_; }
  [[nodiscard]] std::uint64_t translated_instructions() const { return translated_; }
  // Live translations a CPU may hold. With none left, the next change of page releases
  // every page's blocks, and the code that runs from then on is translated again.
  static constexpr unsigned kNativeBudget = 65536;
#endif
  [[nodiscard]] Cycle cycle() const { return t_; }

  // --- For a debugger ---

  using HaltReason = fluffy::HaltReason;
  using Watch = fluffy::Watch;

  // These do not change the timing.
  void add_breakpoint(Addr addr);
  void remove_breakpoint(Addr addr);
  void add_watchpoint(Addr addr, std::uint32_t size, Watch kind);
  void remove_watchpoint(Addr addr, std::uint32_t size, Watch kind);
  // Tells `lines` what a Cortex-M7's data cache may hold, while it is on. Null for none. It must
  // outlive the core's last run.
  void watch_stale(m7::StaleLines* lines);

  // Ends the system's run before the next instruction starts.
  void halt() { stop_next_ = attention_ = true; }
  // Ends the run with HaltReason::InstructionLimit once instructions() reaches `total`.
  // Running with a limit is slower. kNever removes it.
  void set_instruction_limit(std::uint64_t total);

  // Passive instruction trace. Unlike code hooks this never synchronizes the
  // system or yields. The observer must not inspect or change guest state.
  // The timestamp is the core cycle before resolving pipeline overlap.
  using InstructionTrace = std::function<void(Cycle, Addr)>;
  void trace_instructions(InstructionTrace trace) { trace_ = std::move(trace); }

  // Calls `hook` with the address of each instruction in [begin, end) just before it runs,
  // with the system at that cycle. The hook may read and write registers and memory, change
  // the PC to skip the instruction, or stop the system, which then stops after it. Other
  // instructions run at full speed, and timing is unchanged.
  using CodeHook = std::function<void(Addr)>;
  // The causes of faults. The Cortex-M0+ makes all of them HardFaults.
  enum class Fault : std::uint8_t {
    Undefined,
    InvalidState,
    InvalidPc,
    NoCoprocessor,
    Unaligned,
    DivideByZero,
    InstructionAccess,  // The MPU, or execute-never memory.
    DataAccess,
    StackAccess,
    UnstackAccess,
    InstructionBus,
    DataBus,
    StackBus,
    UnstackBus,
    LazyAccess,  // Saving the floating-point state late.
    LazyBus,
    Breakpoint,     // BKPT with nothing to handle it.
    StackOverflow,  // Armv8-M: below the stack limit.
    // The Security extension's SecureFaults.
    InvalidEntry,          // INVEP: Non-secure code branched into Secure code, not to an SG.
    InvalidIntegrity,      // INVIS: the integrity signature of a frame was wrong.
    InvalidReturn,         // INVER: an EXC_RETURN with the wrong security state.
    AttributionViolation,  // AUVIOL: Non-secure code accessed Secure memory.
    InvalidTransition,     // INVTRAN: Secure code branched to Non-secure code, not by BXNS.
    LazyStateError,        // LSERR
    SecureNoCoprocessor,   // NSACR refuses Non-secure code a coprocessor: Secure UsageFault.
    VectorBus,             // Bus error reading a vector table entry.
    SvcPriority,           // SVC executed when SVCall cannot preempt current execution priority.
  };
  // Calls `hook` on entry to each exception, with its number and the core's cycle, before
  // anything is stacked. The system's clock may be behind the core's. Null removes it.
  using ExceptionHook = std::function<void(unsigned number, Cycle at)>;
  void on_exception(ExceptionHook hook) { exception_hook_ = std::move(hook); }
  // Calls `hook` when a fault is raised, before its exception is taken.
  using FaultHook = std::function<void(Fault cause, Addr addr, Addr pc, Cycle at)>;
  void on_fault(FaultHook hook) { fault_hook_ = std::move(hook); }
  // Calls `hook` on reads/writes to [begin, end) in the core's private system space
  // (0xE0000000..0xE00FFFFF), once the system has reached their cycle.
  using SystemAccessHook = std::function<void(Addr addr, std::uint32_t size, bool write,
                                              std::uint32_t value, bool fault, Addr pc, Cycle at)>;
  void on_system_access(SystemAccessHook hook, Addr begin = 0xE000'0000, Addr end = 0xE010'0000) {
    system_hook_ = std::move(hook);
    system_hook_begin_ = begin;
    system_hook_end_ = system_hook_ ? end : begin;
  }
  // Calls `hook` for a register in the private space that has no model here, which otherwise
  // reads as zero and ignores writes. A read asks for the whole word, in `value`; a write gives
  // its `size` bytes at `addr`.
  using SystemRegisterHook = std::function<void(Addr addr, std::uint32_t size, bool write,
                                                std::uint32_t& value, Addr pc, Cycle at)>;
  void on_unmodelled_system_register(SystemRegisterHook hook) { register_hook_ = std::move(hook); }
  // As a privileged store of a word would write it, between instructions. False if `addr` is not
  // a word in the private space.
  bool poke_system(Addr addr, std::uint32_t value);
  // Side-effect-free read of a word-aligned register in the core's private space (0xE0000000+).
  [[nodiscard]] bool peek_system(Addr addr, std::uint32_t& value) const;
  std::uint64_t add_code_hook(Addr begin, std::uint64_t end, CodeHook hook);
  void remove_code_hook(std::uint64_t id);
  // Ends the run after one more instruction, or on entering an exception handler.
  void step() { stepping_ = true; }
  // Call before running on. A breakpoint on the next instruction does not stop the core,
  // unless `only_after_breakpoint` is set and the core did not end the last run at one.
  void resume(bool only_after_breakpoint = false);
  // Why this core ended the run, or None if it did not.
  [[nodiscard]] HaltReason halt_reason() const { return halt_reason_; }
  [[nodiscard]] Addr watched_address() const { return watched_address_; }
  [[nodiscard]] Watch watched_kind() const { return watched_kind_; }
  // For hosts that set the registers themselves: if the core has been reset and has not yet
  // started to read its vector table, it skips doing so, and starts at the PC it is given.
  // Returns whether the core is now between instructions.
  bool skip_reset_vectors();
  // Whether the core has been reset and has not yet started to read its vector table.
  [[nodiscard]] bool awaiting_reset_vectors() const;
  // Whether the core is between instructions, so that its registers can be changed.
  [[nodiscard]] bool between_instructions() const {
    return phase_ != Phase::Transferring && phase_ != Phase::Fetching;
  }
  // Whether an instruction is being run, or a hook called for it.
  [[nodiscard]] bool in_instruction() const {
    return phase_ == Phase::Transferring || phase_ == Phase::AwaitingReset ||
           phase_ == Phase::LockedUp || in_callback_;
  }
  // The instruction being run if there is one, or else the next.
  [[nodiscard]] Addr current_instruction() const { return in_instruction() ? instruction_ : pc_; }
  // xPSR, with the IT state of current_instruction(): an instruction in an IT block moves
  // the state on to the next one before it runs.
  [[nodiscard]] std::uint32_t current_xpsr() const;
  // Numbered as for MRS and MSR, but with no privilege needed.
  [[nodiscard]] std::uint32_t special(std::uint32_t number) const;
  void set_special(std::uint32_t number, std::uint32_t value);
  void set_xpsr_flags(std::uint32_t value) { set_apsr(value); }
  // Whether the core, in its current security and privilege state, may read or write every
  // byte of [addr, addr + size) for a host service such as semihosting.
  [[nodiscard]] bool can_access(Addr addr, std::size_t size, bool write) const;

 private:
  enum class Phase : std::uint8_t {
    Running,
    Transferring,  // Part-way through `transfer_`.
    Fetching,      // Waiting for the bus to fetch ahead.
    Sleeping,      // WFI.
    WaitingEvent,  // WFE.
    AwaitingReset,
    LockedUp,
  };

  // What to do once a transfer finishes.
  enum class After : std::uint8_t {
    Load,
    Store,
    LoadMultiple,
    StoreMultiple,
    Pop,
    Fetch,
    Reset,
    Stack,
    Vector,
    Unstack,
    // Armv7-M only.
    LoadDual,      // Into registers & 0xF and registers >> 4.
    Table,         // TBB and TBH: branch by the value loaded.
    BitBandLoad,   // Load the bit `bit` of the word.
    BitBandStore,  // Read the word, then write it back with bit `bit` changed.
    FpLoad,        // Into S registers from `registers` up.
    LazyStack,     // The floating-point state, saved late. Then the instruction runs again.
    // The Security extension.
    StackExtra,      // The additional state context, for a tail-chain to Non-secure state.
    UnstackExtra,    // The additional state context, then the frame.
    NonSecureCall,   // BLXNS: the return address and partial RETPSR, then the call.
    FunctionReturn,  // A Non-secure branch to FNC_RETURN: those two words back.
    LazyLoad,        // VLLDM: S0 to S31, then FPSCR.
    LazyStore,       // VLSTM with LSPEN == 0: S0 to S31 and FPSCR, clearing state on completion.
  };
  static constexpr bool is_data(After after);

  // How a transfer failed.
  enum class Failure : std::uint8_t { None, Bus, Mpu, Unaligned, StackLimit, Security };

  static constexpr std::uint8_t kNoRegister = 0xFF;

  // The floating-point extension's registers.
  static constexpr std::uint32_t kFpccrLspact = 1U;  // State to save late, at FPCAR.
  static constexpr std::uint32_t kFpccrUser = 2U;
  static constexpr std::uint32_t kFpccrSecure = 4U;  // Armv8-M: S.
  static constexpr std::uint32_t kFpccrThread = 8U;
  static constexpr std::uint32_t kFpccrHfrdy = 16U;
  static constexpr std::uint32_t kFpccrMmrdy = 32U;
  static constexpr std::uint32_t kFpccrBfrdy = 64U;
  static constexpr std::uint32_t kFpccrSfrdy = 128U;  // The Security extension.
  static constexpr std::uint32_t kFpccrMonrdy = 256U;
  static constexpr std::uint32_t kFpccrSplimviol = 1U
                                                   << 9;  // Armv8-M: the state is below the limit.
  static constexpr std::uint32_t kFpccrUfrdy = 1U << 10;  // Armv8-M
  static constexpr std::uint32_t kFpccrTs = 1U << 26;     // Secure frames hold S16 to S31.
  static constexpr std::uint32_t kFpccrClronrets = 1U << 27;  // CLRONRET is Secure's only.
  static constexpr std::uint32_t kFpccrClronret = 1U << 28;   // Clear S0 to S15 on return.
  static constexpr std::uint32_t kFpccrLspens = 1U << 29;     // LSPEN is Secure's only.
  static constexpr std::uint32_t kFpccrLspen = 1U << 30;      // Save late.
  static constexpr std::uint32_t kFpccrAspen = 1U << 31;      // Set CONTROL.FPCA automatically.
  static constexpr std::uint32_t kFpccrWritable = 0xC000'017BU;
  // With the Security extension, each state has its own of these, as on the MCXN947.
  static constexpr std::uint32_t kFpccrBanked = kFpccrAspen | kFpccrLspact | kFpccrUser |
                                                kFpccrThread | kFpccrMmrdy | kFpccrSplimviol |
                                                kFpccrUfrdy;
  static constexpr std::uint32_t kFpscrModes = 0x07C0'0000U;  // AHP, DN, FZ and RMode.
  static constexpr std::uint32_t kFpscrWritable = 0xF7C0'009FU;
  static constexpr std::uint32_t kReturnBasicFrame = 0x10U;  // EXC_RETURN without FP state.
  static constexpr std::uint32_t kRetpsrSfpa = 1U << 20;     // Armv8-M: CONTROL.SFPA, in a frame.
  // FNC_RETURN, what LR holds in Non-secure code that Secure code called, as the MCXN947 gives
  // it.
  static constexpr std::uint32_t kFunctionReturn = 0xFEFF'FFFF;

  // A run of bus accesses to rising addresses. Loads are held here until all have
  // finished, so an instruction that faults changes no registers.
  struct Transfer {
    Addr addr = 0;
    std::uint8_t count = 0;
    std::uint8_t index = 0;
    AccessSize size = AccessSize::Word;  // Also the distance between accesses.
    After after = After::Load;
    bool write = false;
    bool sign = false;
    bool fault = false;
    bool user = false;  // LDRT and STRT: unprivileged.
    Failure failure = Failure::None;
    Failure stacking_fault = Failure::None;  // Entry carries on regardless, then faults.
    Addr fault_addr = 0;
    std::uint8_t base = 0;                 // Base register, for multiple transfers.
    std::uint8_t extra = 0;                // Extra cycles at the end.
    std::uint8_t bit = 0;                  // For bit-banding.
    std::uint8_t writeback = kNoRegister;  // Register to write `written` to once done.
    std::uint32_t written = 0;
    std::uint32_t registers = 0;  // Register to load, or register list.
    std::uint64_t skip = 0;       // Words of a frame not to store, one bit each.
    // Last, so that the fields used on every access stay together. Big enough for a frame with
    // the additional state context and S0 to S31.
    std::array<std::uint32_t, 52> data{};

    // Which word is next. An exception frame's xPSR, its eighth word, is loaded first.
    [[nodiscard]] std::uint32_t word() const {
      if (after != After::Unstack || index > 7) return index;
      return index == 0 ? 7U : index - 1U;
    }
  };

  struct CodePage;
#ifdef FLUFFY_DBT
  // `Guarded` with the MPU on. `start` and `pending` are the time and m4_pending_ before
  // m4_before or m33_before.
  template <dbt::Core C, bool Guarded>
  bool run_native(const dbt::Block& block, Cycle start, std::uint8_t pending);
  template <dbt::Core C, bool Guarded>
  bool run_blocks(const Op& op, bool hooked, Cycle start, std::uint8_t pending);
  template <dbt::Core C>
  bool run_guarded(const Op& op, bool hooked, Cycle start, std::uint8_t pending);
  template <dbt::Core C>
  bool run_translated(const Op& op, bool hooked, Cycle start, std::uint8_t pending);
  bool turn_page();
  template <dbt::Core C>
  const dbt::Block* entered(const dbt::Block& block, Cycle start);
#endif

  // Execution.
  // `M33` times instructions as the Cortex-M33 does, and `Secure` checks the Security
  // extension's rules, which only the Cortex-M33 has.
  template <bool Careful, bool V7, bool Secure, bool M33, bool M7 = false>
  Action run(Cycle horizon);
  template <bool Secure, bool M7>
  const Op* fetch(const m7::Info*& timing);
  template <bool Secure>
  const Op* fetch_miss();
  const Op* at_breakpoint();
  [[nodiscard]] Op decode(std::uint32_t first, std::uint32_t second) const {
    return v7_ ? decode_v7m(first, second, config_.dsp, config_.fpu, v8_,
                            config_.type == CoreType::CortexM7)
               : decode_v6m(first, second);
  }
  bool fetch_word(Addr addr, bool ahead, Action& action);
  template <bool V7, bool M4 = false>
  [[gnu::always_inline]] inline void execute(const Op& op);
  void execute_it(const Op& op);
  void execute_v7(const Op& op);
  void execute_fp(const Op& op);
  template <typename Word>
  void fp_data(const Op& op);
  bool fp_enabled();
  bool fp_check();
  bool coprocessor_enabled(unsigned number);
  void execute_coprocessor(std::uint32_t instruction);
  void lazy_stack();
  // Armv8-M clears S0 to S15 and FPSCR once it has saved them.
  // Armv8-M clears the registers it has saved: S0 to S15 and FPSCR, and S16 to S31 with them
  // if `high`.
  void fp_saved(bool high = false) {
    if (!v8_) return;
    std::fill_n(s_.begin(), high ? 32 : 16, 0U);
    fpscr_ = 0;
  }
  // The FPCCR bits of the state whose floating-point context it is, FPCCR.S: LSPACT and USER
  // for the state to save late.
  std::uint32_t& lazy_fpccr() {
    return security_ && ((fpccr_ & kFpccrSecure) != 0) != secure_ ? other_.fpccr : fpccr_;
  }
  // Whether the current state's frames and saves hold S16 to S31 too: FPCCR.TS, in Secure
  // state.
  [[nodiscard]] bool fp_high_saved() const {
    return security_ && secure_ && (fpccr_ & kFpccrTs) != 0;
  }
  // Leaves the floating-point state to save late at `fpcar`, as exception entry and VLSTM do.
  void save_late(Addr fpcar, bool below_limit);
  void fp_transfer(Addr addr, unsigned words, unsigned first, bool store, unsigned writeback,
                   std::uint32_t written);
  bool condition(unsigned code) const;
  bool branch_condition(unsigned code) const;
  void host_call(const Op& op);
  // Undoes the start of the current instruction, to run it again.
  void again() {
    pc_ = instruction_;
    itstate_ = instruction_it_;
    --instructions_;
  }

  // Memory.
  const DirectWindow* window(Addr addr) {
    DirectWindow& cached = windows_[addr >> kWindowShift];
    // What is cached may be that the range has no window: device registers, mostly.
    if (addr - cached.base < cached.size) return cached.data != nullptr ? &cached : nullptr;
    return fill_window(addr, cached);
  }
  const DirectWindow* fill_window(Addr addr, DirectWindow& cached);
  // The window, if instructions may be fetched from it directly.
  const DirectWindow* code_window(Addr addr);
  // `Code` for instruction fetches and vectors, which need execute permission.
  template <bool Code = false>
  bool direct(Addr addr, std::uint32_t size, bool write, std::uint32_t& data);
  // An unaligned write by direct() that went on into the next page: code cached from it is
  // stale too.
  [[gnu::cold, gnu::noinline]] void wrote_next_page(const DirectWindow& w, std::uint32_t page);
  // Whether the MPU applies to what the core is doing now.
  [[nodiscard]] bool protection_on() const {
    if (!mpu_.enabled()) return false;
    if (mpu_.covers_faults()) return true;
    // Only NMI, HardFault and FAULTMASK can lower the execution priority below zero. Avoid
    // scanning all active interrupts.
    if (!faultmask_ && !nvic_.active(exception::kNmi) && !nvic_.active(exception::kHardFault) &&
        (!security_ ||
         (!other_.faultmask && !nvic_.active(exception::kHardFault + exception::kNonSecure))))
      return true;
    // Non-secure state's FAULTMASK may not.
    return security_ && execution_priority() >= 0;
  }
  [[nodiscard]] bool permitted(Addr addr, Mpu::Access access) {
    return permitted(addr, access, privileged());
  }
  [[nodiscard]] bool permitted(Addr addr, Mpu::Access access, bool privileged) {
    return !protection_on() || mpu_.permits(addr, access, privileged);
  }
  bool fetch_permitted();
  void access_one(Addr addr, std::uint32_t size, bool write, bool sign, unsigned reg);
  // Flags for access_v7.
  static constexpr unsigned kWrite = 1;
  static constexpr unsigned kSignExtend = 2;
  static constexpr unsigned kUnprivileged = 4;
  static constexpr unsigned kAligned = 8;  // Must be aligned whatever CCR says.
  static constexpr unsigned kTable = 16;   // TBB and TBH.
  // A single load or store for Armv7-M, which may be unaligned, bit-banded, unprivileged or
  // load the PC, and may write `written` back to `writeback` afterwards.
  template <bool M4 = false>
  void access_v7(Addr addr, std::uint32_t size, unsigned flags, unsigned reg,
                 unsigned writeback = kNoRegister, std::uint32_t written = 0);
  void loaded(unsigned reg, std::uint32_t data, std::uint32_t size, bool sign, unsigned flags);
  // Cortex-M4 timing, as measured on an nRF52840: see "Cortex-M4 timing" in docs/AS-BUILT.md.
  // Before each instruction, applies what the instruction before it allows, if anything.
  void m4_before(const Op& op);
  // For code in ITCM: moves the time to when the instruction issues, and past it once it ran.
  template <bool Careful>
  void m7_issue(const Op& op, const m7::Info& info);
  void m7_issue_cached(const Op& op, const m7::Info& info);
  [[nodiscard]] m7::Cacheable m7_cacheable(Addr addr) const;
  void m7_caches_changed();
  [[nodiscard]] unsigned m7_code_line(Addr addr);
  [[nodiscard]] bool m7_code_near(Addr addr) const;
  // How much longer something takes if a cycle of the AXI bus is two of the core's.
  [[nodiscard]] Cycle m7_slow(int more) const {
    return config_.bus_divider == 1 ? 0 : static_cast<Cycle>(more);
  }
  // Whether `addr` is in flash that the board has given wait states.
  [[nodiscard]] bool m7_timed_flash(Addr addr) const {
    return config_.flash_wait_states >= 0 && m7::in_flash(addr);
  }
  [[nodiscard]] bool m7_measured(Addr addr) const {
    return m7::measured(addr) || m7_timed_flash(addr);
  }
  void m7_reads_flash(m7::Access& access);
  void m7_maintain(Addr operation, std::uint32_t value);
  // Whether the next instruction has issued already, and only waited for the system.
  [[nodiscard]] bool m7_waited() const;
  void m7_issued(const Op& op, const m7::Info& info);
  void m7_branched(const Op& op, const m7::Info& info, bool taken);
  void m7_transferred();
  void m7_wrong_way();
  [[nodiscard]] Cycle m7_fp_stored(const Op& op) const;
  void m7_private_load(const m7::Info& info);
  [[nodiscard]] std::optional<Op> m7_peek(Addr at);
  m7::Access m7_access(const Op& op, const m7::Info& info, Addr pc);
  // Whether this load or store's address phase may be in the last one's data phase.
  bool m4_pipelines(Addr addr) {
    if ((m4_pending_ & kM4Pipelining) == 0) return false;
    m4_pending_ &= static_cast<std::uint8_t>(~kM4Pipelining);
    return ((addr >> 20) == 0xE00) == m4_access_private_;
  }
  // A single load or store has just finished. `reg` is the core register it loaded, if any.
  void m4_accessed(bool write, Addr addr, unsigned reg) {
    m4_access_end_ = t_;
    m4_pending_ |= kM4Accessed;
    m4_access_stored_ = write;
    m4_access_private_ = (addr >> 20) == 0xE00;  // The private peripheral bus.
    m4_access_loaded_ = static_cast<std::uint8_t>(reg);
  }
  // A branch decoded early fetches its target during the instruction before, unless that
  // took only a cycle.
  void m4_check_early_target() {
    if (m4_previous_cycles_ <= 1) m4_pending_ |= kM4CheckTarget;
  }
  // Cortex-M33 timing, as measured on an MCXN947: see "Cortex-M33 timing" in
  // docs/AS-BUILT.md. Before each instruction, and after it: from `start`, or `issue` after
  // any overlap with the instruction before, and with the Cortex-M4 state `pending` it had.
  bool m33_interrupt_before(const Op& op);
  void m33_before(const Op& op);
  void m33_after(const Op& op, Cycle start, Cycle issue, std::uint8_t pending);
  // The same, for instructions that branch, or that need more.
  void m33_after_slow(const Op& op, Cycle start, Cycle issue, std::uint8_t pending);
  // Waits until the FPU can start `op`, as execute_fp's first step. Returns when it starts.
  Cycle m4_fp_issue(const Op& op);
#ifdef FLUFFY_DBT
  // Whether fp_check and m4_fp_issue would do nothing at `t_`: the FPU is enabled, its context
  // is this one's with nothing left to save, and it and every S register are ready. The host
  // must round as FPSCR says too: to nearest, with subnormals and NaNs kept.
  [[nodiscard]] bool fp_native() const {
    const std::uint32_t access = cpacr_ >> 20 & 3;
    if (!config_.fpu || m4_fp_latest_ > t_ || (access != 3 && (access != 1 || !privileged())) ||
        (fpccr_ & kFpccrLspact) != 0 || ((fpccr_ & kFpccrAspen) != 0 && !fpca_) ||
        (fpscr_ & 0x03c0'0000U) != 0)
      return false;
    return !security_ ||
           ((secure_ || (nsacr_ & 0x400) != 0) && ((fpccr_ & kFpccrSecure) != 0) == secure_ &&
            (!secure_ || sfpa_ || (fpccr_ & kFpccrAspen) == 0));
  }
#endif
  void m4_fp_done(const Op& op, Cycle issue);
  // Armv8-M: whether moving the current stack pointer to `sp` takes it below its limit, in
  // which case the instruction raises a UsageFault (STKOF) instead.
  bool below_stack_limit(std::uint32_t sp) {
    if (!v8_ || sp >= (process_stack_ ? psplim_ : msplim_)) return false;
    return stack_overflow();
  }
  bool stack_overflow();
  bool ignores_stack_limit();
  void bit_band(Addr addr, std::uint32_t size, bool write, unsigned reg);
  void watch(Addr addr, std::uint32_t size, bool write);
  [[gnu::noinline]] void watch(After after, Addr addr, unsigned count, bool write);
  void update_watching();
  [[gnu::noinline]] void note_stale(Addr addr, std::uint32_t size, bool write, bool preload);
  [[nodiscard]] m7::Cacheable m7_cacheable_data(Addr addr) const;
  void forget_decoded();
  void begin(After after, Addr addr, unsigned count, bool write);
  bool transfer(Cycle horizon, Action& action);
  [[nodiscard]] bool needs_care() const;
  void finish_word();
  [[nodiscard]] bool m7_paired(Addr addr);
  void finish_transfer();
  void abandon_transfer();

  // Private peripherals.
  bool system_access(Addr addr, bool write, std::uint32_t& data);
  std::uint32_t unmodelled_read(Addr addr);
  [[nodiscard]] std::uint32_t m7_cache_register(Addr addr) const;
  void unmodelled_write(Addr addr, std::uint32_t data, std::uint32_t lanes);
  std::uint32_t system_read(Addr addr);
  void system_write(Addr addr, std::uint32_t data);
  bool system_access_v7(Addr addr, std::uint32_t size, bool write, bool privileged,
                        std::uint32_t& data);
  std::uint32_t system_read_v7(Addr addr);
  // Writes the bytes of `data` that `lanes` selects.
  void system_write_v7(Addr addr, std::uint32_t data, std::uint32_t lanes);
  [[nodiscard]] bool counting_cycles() const {
    return (demcr_ >> 24 & 1) != 0 && (dwt_control_ & 1) != 0;
  }
  [[nodiscard]] std::uint32_t cycle_count() const {
    return counting_cycles() ? cycle_count_ + static_cast<std::uint32_t>(t_ - counted_from_)
                             : cycle_count_;
  }

  // Exceptions.
  [[nodiscard]] int execution_priority() const;
  bool take_pending();
  void update_next_interrupt();
  void refill(Cycle cycles);
  void refetch(Cycle cycles);
  void enter(std::uint32_t return_address);
  void fetch_vector(Cycle by);
  void m7_entered();
  [[nodiscard]] Cycle m7_resuming(Addr frame, bool eager, bool fp_frame, unsigned code) const;
  [[nodiscard]] bool m7_abandons(const Op& op);
  // How much longer than an M4 the Cortex-M7 runs instructions for before it takes an interrupt.
  [[nodiscard]] Cycle m7_recognition() const { return m7_pipeline_ != nullptr ? 4 : 0; }
  void tail_chain(unsigned number, std::uint32_t return_value, Cycle at);
  bool abandon_return(Cycle by);
  bool has_event();
  bool wait_for_pending(int priority);
  void wake_from_exit();
  void restore(std::uint32_t value);
  [[nodiscard]] bool returns_from_exception(std::uint32_t target) const {
    return handler_mode() && (target >> 28) == 0xF;
  }
  void exception_return(std::uint32_t value);
  void fault();
  void escalate();
  void enter_lockup();
  void notify_fault(Fault cause, Addr addr);
  // Whether the system access hook covers any of an access.
  [[nodiscard]] bool system_hooked(Addr addr, std::uint32_t size) const {
    return addr < system_hook_end_ && addr + size > system_hook_begin_;
  }
  void notify_system_access(Addr addr, std::uint32_t size, bool write, std::uint32_t value,
                            bool fault);
  // Raises a fault for the current instruction. On the Cortex-M0+ that is a HardFault.
  void raise(Fault cause, Addr addr = 0);
  // Records the cause of a fault in the status registers, and returns its exception.
  unsigned record(Fault cause, Addr addr);
  unsigned record_status(Fault cause, Addr addr);
  // Pends a fault's exception, or HardFault if it cannot be taken now.
  void take_fault(unsigned number);
  [[nodiscard]] Fault transfer_fault() const;
  void sync_systick() { sync_systick(t_); }
  void sync_systick(Cycle now);

  // The Security extension (cpu_security.cpp).
  struct Attribution {
    Security security = Security::Secure;
    int sau_region = -1;   // The one SAU region that matched, if any.
    int idau_region = -1;  // The IDAU's region number, if any.
    Addr low = 0;          // The same answer holds from low to high.
    Addr high = 0xFFFF'FFFF;
  };
  [[nodiscard]] Attribution attribute(Addr addr) const;
  // Whether a data access by the current state may go ahead. Raises the fault if not.
  // Out of line and cold: kept out of the loop that runs instructions.
  [[gnu::noinline, gnu::cold]] bool data_allowed(Addr addr);
  [[nodiscard]] bool data_secure(Addr addr);  // Whether a bus access is Secure.
  // Whether the instruction at pc_ may run in the current state, perhaps after SG changes it.
  [[gnu::noinline, gnu::cold]] bool fetch_allowed(bool allow_sg = true);
  // Whether the current state may run code at the PC, as fetch_allowed, but quick when the
  // PC is where it last could.
  bool fetch_secure(bool allow_sg = true) {
    return (pc_ >= fetch_low_ && pc_ <= fetch_high_) || fetch_allowed(allow_sg);
  }
  // Data accesses from data_low_ to data_low_ + data_span_ need no check: one comparison, in
  // 64 bits so that the range can be empty.
  [[nodiscard]] bool data_known(Addr addr) const {
    return std::uint64_t{addr} - data_low_ <= data_span_;
  }
  void set_data_range(Addr low, Addr high) {
    data_low_ = low;
    data_span_ = high - low;
  }
  void forget_attribution() {
    fetch_low_ = security_ ? 1 : 0;
    fetch_high_ = security_ ? 0 : 0xFFFF'FFFF;
    data_low_ = security_ ? std::uint64_t{1} << 32 : 0;
    data_span_ = 0xFFFF'FFFF;
    attributed_ = {.low = 1, .high = 0};
    page_ = nullptr;  // Kept only while the current state may run all of it.
  }
  void switch_state(bool secure);
  [[nodiscard]] bool targets_secure(unsigned number) const {
    return !security_ || !nvic_.non_secure(number);
  }
  // The exception of a fault raised in the current security state.
  [[nodiscard]] unsigned fault_instance(unsigned number) const;
  [[nodiscard]] std::uint32_t ipsr_visible() const { return exception::visible(ipsr_); }
  // The current state's instance of an exception.
  [[nodiscard]] unsigned own(unsigned number) const {
    return exception::instance(number, secure_ || !security_);
  }
  std::uint32_t exc_return(bool fp_frame, bool from_secure, bool to_secure, bool dcrs) const;
  void non_secure_call(std::uint32_t target);
  void function_return();
  bool tail_chain_state(unsigned number, std::uint32_t& value);
  std::uint32_t read_banked_special(std::uint32_t number) const;
  void write_banked_special(std::uint32_t number, std::uint32_t value);
  bool security_read(Addr addr, std::uint32_t& value);
  bool security_write(Addr addr, std::uint32_t data, std::uint32_t lanes);
  void lazy_store(Addr addr);
  void lazy_load(Addr addr);
  [[nodiscard]] SysTick& current_systick() {
    return secure_ || !security_ ? systick_ : systick_ns_;
  }

  // Registers.
  [[nodiscard]] bool handler_mode() const { return ipsr_ != 0; }
  [[nodiscard]] bool privileged() const { return handler_mode() || !unprivileged_thread_; }
  void select_stack(bool process);
  void branch_exchange(std::uint32_t target);
  std::uint32_t add(std::uint32_t a, std::uint32_t b, std::uint32_t carry);
  void set_nz(std::uint32_t result) { flag_n_ = flag_z_ = result; }
  [[nodiscard]] std::uint32_t apsr() const;
  void set_apsr(std::uint32_t value);
  std::uint32_t read_special(std::uint32_t number) const;
  // `mask` is MSR's: bit 1 writes the flags and Q, bit 0 the GE bits. Zero is Armv6-M's.
  void write_special(std::uint32_t number, std::uint32_t value, std::uint32_t mask = 0);

  CoreConfig config_;
  Hooks hooks_;
  DirectMemory* memory_ = nullptr;
  bool direct_data_ = false;
  bool fetch_timing_known_ = false;
  bool fetches_take_time_ = false;

  // Hot state. `pc_` is the next instruction, and `instruction_` the current one.
  Cycle t_ = 0;
  Cycle advance_start_ = 0;
  Cycle horizon_ = 0;
  std::array<std::uint32_t, 15> regs_{};
  std::uint32_t pc_ = 0;
  std::uint32_t instruction_ = 0;
  std::uint32_t flag_n_ = 0;  // Negative if bit 31 is set.
  std::uint32_t flag_z_ = 1;  // Zero flag is set if this is zero.
  bool flag_c_ = false;
  bool flag_v_ = false;
  bool thumb_ = true;
  bool v7_ = false;
  bool v8_ = false;           // Armv8-M Mainline.
  bool secure_ = false;       // In Secure state, which is all there is with the Security extension.
  std::uint8_t itstate_ = 0;  // IT block state, as in EPSR.
  std::uint8_t instruction_it_ = 0;  // The same at the start of the current instruction.
  bool flag_q_ = false;
  std::uint8_t flag_ge_ = 0;
  bool attention_ = false;  // Something may need handling before the next instruction.
  bool yield_ = false;      // Return to the system after this instruction.
  bool stepping_ = false;
  bool watching_ = false;       // There are watchpoints, or stale_ has to know.
  bool refill_fetch_ = false;   // The instruction at `pc_` has yet to be fetched.
  bool fetched_ahead_ = false;  // The word after this instruction has been fetched.
  bool refilled_ = false;       // The last fetch refilled the pipeline, so nothing is decoded yet.
  Phase phase_ = Phase::Running;
  std::uint64_t instructions_ = 0;
  // Cortex-M4 timing.
  static constexpr std::uint8_t kM4Accessed = 1;  // The instruction just run was that one.
  static constexpr std::uint8_t kM4Pipelining =
      2;  // This load or store may start in its data phase.
  static constexpr std::uint8_t kM4CheckTarget = 4;  // After a branch that refills.
  std::uint8_t m4_pending_ = 0;                      // What m4_before has to do: kM4* bits.
  bool m4_access_stored_ = false;
  bool m4_access_private_ = false;        // To the private peripheral bus.
  std::uint8_t m4_access_loaded_ = 0xFF;  // The core register it loaded, if any.
  Cycle m4_access_end_ = 0;               // When the last single load or store finished.
  Cycle m4_previous_end_ = kNever;
  OpKind m4_previous_kind_ = OpKind::It;  // A previous operation inside IT cannot fold into IT.
  Cycle m4_previous_cycles_ = 0;          // What the instruction before took.
  // When a load or store that overlaps the one before it starts, if it had to wait for the system.
  Cycle m4_repeats_at_ = kNever;
  std::unique_ptr<m7::Pipeline> m7_pipeline_;  // M7 only.
  Cycle m7_end_ = kNever;                      // When the last instruction it timed was over.
  // Where the instruction at m7_address_ issued, if it has to wait for the system before it runs.
  Cycle m7_waits_at_ = kNever;
  Addr m7_address_ = 0;
  m7::Access m7_access_;
  m7::Info m7_info_;      // Of the instruction running. Here, it is copied as a whole.
  m7::Info m7_multiple_;  // Of the transfer of several registers in progress, if any.
  // Cortex-M33 timing, with the Cortex-M4's state above.
  // What the instruction before was, as kM33* bits.
  static constexpr std::uint8_t kM33Alone = 1;      // 16-bit, issued alone, and no branch.
  static constexpr std::uint8_t kM33Flags = 2;      // It set the flags.
  static constexpr std::uint8_t kM33OddTarget = 4;  // It branched to an odd halfword.
  std::uint8_t m33_before_ = 0;
  std::uint16_t m33_late_ = 0;  // Registers that the instruction before writes a cycle late.
  Cycle m33_late_at_ = kNever;  // When the instruction after that one starts.

  std::uint32_t ipsr_ = 0;
  std::uint32_t other_sp_ = 0;  // The stack pointer not in r13.
  bool process_stack_ = false;  // SP is PSP: SPSEL, in Thread mode.
  // CONTROL.SPSEL of the current state. Armv8-M keeps what Handler mode writes, for when the
  // state's Thread mode next runs, as measured on an MCXN947.
  bool spsel_ = false;
  bool unprivileged_thread_ = false;
  bool primask_ = false;
  bool event_ = false;
  bool sleep_on_exit_ = false;
  bool send_event_on_pend_ = false;
  std::uint32_t vtor_ = 0;
  // Armv7-M.
  std::uint8_t basepri_ = 0;
  bool faultmask_ = false;
  // Armv8-M: MSPLIM and PSPLIM.
  std::uint32_t msplim_ = 0;
  std::uint32_t psplim_ = 0;
  bool exclusive_ = false;  // The local monitor is open for `exclusive_addr_`.
  Addr exclusive_addr_ = 0;
  std::uint32_t ccr_ = 0x200;
  std::uint32_t cfsr_ = 0;
  std::uint32_t hfsr_ = 0;
  std::uint32_t dfsr_ = 0;
  std::uint32_t mmfar_ = 0;
  std::uint32_t bfar_ = 0;
  std::uint32_t demcr_ = 0;
  std::uint32_t dwt_control_ = 0;
  std::uint32_t cycle_count_ = 0;  // DWT_CYCCNT when it last started or stopped counting.
  Cycle counted_from_ = 0;
  bool deep_sleep_ = false;
  // The floating-point extension.
  std::array<std::uint32_t, 32> s_{};
  std::uint32_t fpscr_ = 0;
  std::uint32_t cpacr_ = 0;
  std::array<Coprocessor*, 8> coprocessors_{};  // Not owned.
  std::uint32_t fpccr_ = 0;
  std::uint32_t fpcar_ = 0;
  std::uint32_t fpdscr_ = 0;
  bool fpca_ = false;      // CONTROL.FPCA: the floating-point state belongs to this context.
  bool sfpa_ = false;      // Armv8-M's CONTROL.SFPA: and it is Secure state's.
  unsigned entering_ = 0;  // Exception being entered.
  std::uint32_t sleeping_return_ = 0;  // EXC_RETURN, if asleep with registers stacked.
  Cycle event_at_ = kNever;            // When another core's event arrives.
  Cycle unmasked_at_ = 0;              // No interrupt is taken before this cycle.
  Cycle next_interrupt_ = kNever;      // When one will be, unless something changes.

  Nvic nvic_;
  SysTick systick_;  // Secure state's, with the Security extension.
  Mpu mpu_;          // The current security state's.

  // The Security extension.
  bool security_ = false;  // There is one.
  // The registers of the security state that is not current. Those of the current state are
  // the plain members above, so that nothing else needs to know about banking.
  struct Banked {
    std::uint32_t msp = 0;
    std::uint32_t psp = 0;
    bool spsel = false;  // CONTROL.SPSEL
    bool unprivileged_thread = false;
    bool primask = false;
    std::uint8_t basepri = 0;
    bool faultmask = false;
    std::uint32_t msplim = 0;
    std::uint32_t psplim = 0;
    std::uint32_t vtor = 0;
    std::uint32_t ccr = 0;
    std::uint32_t cpacr = 0;
    std::uint32_t cfsr = 0;  // MMFSR and UFSR. BFSR is not banked.
    std::uint32_t mmfar = 0;
    std::uint32_t fpdscr = 0;
    std::uint32_t fpccr = 0;  // Only the bits in kFpccrBanked.
    bool sleep_on_exit = false;
    bool send_event_on_pend = false;
    Mpu mpu;
  };
  Banked other_;
  SysTick systick_ns_;  // Non-secure state's.
  Attribution attributed_{.low = 1, .high = 0};  // What data_secure() last looked up.
  std::uint32_t sau_ctrl_ = 0;
  std::uint32_t sau_rnr_ = 0;
  std::array<std::uint32_t, 8> sau_rbar_{};
  std::array<std::uint32_t, 8> sau_rlar_{};
  std::uint32_t sfsr_ = 0;
  std::uint32_t sfar_ = 0;
  std::uint32_t nsacr_ = 0;
  bool bfhfnmins_ = false;     // AIRCR.BFHFNMINS: NMI, BusFault and HardFault are Non-secure.
  bool sysresetreqs_ = false;  // AIRCR.SYSRESETREQS
  bool sleep_deep_s_ = false;  // SCR.SLEEPDEEPS
  // Addresses from which the current state may fetch, and to which it may make data accesses,
  // without asking the SAU and IDAU: one stretch each, remembered from the last time.
  Addr fetch_low_ = 0;
  Addr fetch_high_ = 0xFFFF'FFFF;
  std::uint64_t data_low_ = 0;
  std::uint64_t data_span_ = 0xFFFF'FFFF;
  static constexpr Addr kNotPrefetched = 0xFFFF'FFF0;  // Never executable.
  Addr prefetched_ = kNotPrefetched;  // A word fetched before privilege last changed.
  Transfer transfer_;

  // Debugging.
  struct Watchpoint {
    Addr addr;
    std::uint32_t size;
    Watch kind;
    bool operator==(const Watchpoint&) const = default;
  };
  static constexpr Addr kNowhere = 1;
  std::vector<Addr> breakpoints_;
  struct HookRange {
    std::uint64_t id;
    Addr begin;
    std::uint64_t end;
    CodeHook call;
  };
  // A deque, so that a hook can add hooks without moving the one being called. Any with an
  // empty range are waiting to be removed.
  std::deque<HookRange> code_hooks_;
  int calling_code_hooks_ = 0;
  bool untouched_ = false;  // Reset, and not yet advanced.
  ExceptionHook exception_hook_;
  std::uint64_t next_code_hook_ = 1;
  Addr hooked_at_ = kNowhere;  // Its hooks have run, and it has yet to.
  // How many instructions had run then. Once another has, hooked_at_'s hooks are due again,
  // so the run loop need not clear it after every instruction.
  std::uint64_t hooked_instructions_ = 0;
  [[nodiscard]] bool hooks_ran() const {
    return pc_ == hooked_at_ && instructions_ == hooked_instructions_;
  }
  std::uint64_t instruction_limit_ = kNever;
  [[nodiscard]] bool hooked(Addr addr) const;
  // Calls the hooks for the instruction at pc_, then returns it, decoded, or null if the
  // hooks moved the PC.
  const Op* run_code_hooks();
  std::vector<Watchpoint> watchpoints_;
  bool stop_next_ = false;
  Addr resume_at_ = kNowhere;  // A breakpoint to pass over once.
  HaltReason halt_reason_ = HaltReason::None;
  HaltReason stop_reason_ = HaltReason::Requested;  // For `stop_next_`.
  Addr watched_address_ = 0;
  Watch watched_kind_ = Watch::Access;

  // Caches.
  // The window last used in each 256 MiB. Code at 0 and RAM that starts just below
  // 0x2000'0000, as a Kinetis has them, do not then take each other's place.
  static constexpr unsigned kWindowShift = 28;
  std::array<DirectWindow, 16> windows_{};
#ifdef FLUFFY_DBT
  unsigned native_budget_ = kNativeBudget;  // Live mappings left. Must outlive pages_.
  void forget_translations();
  std::uint64_t translated_ = 0;
  std::uint64_t translated_words_ = 0;
  const dbt::Block* native_last_ = nullptr;  // The last native block, and whether it branched.
  bool native_taken_ = false;
  std::unique_ptr<dbt::Dispatch> dispatch_;  // Must outlive pages_ too.
#endif
  std::vector<std::unique_ptr<CodePage>> pages_;
  CodePage* page_ = nullptr;  // The page being executed, if known to be current.
  Op uncached_op_;
  bool uncached_ready_ = false;

  // The Cortex-M4's FPU, for timing.
  Cycle m4_fpu_free_at_ = 0;               // When it can start another instruction.
  Cycle m4_fpscr_ready_at_ = 0;            // When the last one's flags are in FPSCR.
  std::array<Cycle, 32> m4_s_ready_at_{};  // When each S register's new value is ready.
  Cycle m4_fp_latest_ = 0;                 // The last of all these.

  // Rarely used, so last: members added before the caches above move them, which has cost
  // the M0+ and M33 several percent.
  FaultHook fault_hook_;
  SystemAccessHook system_hook_;
  Addr system_hook_begin_ = 0;
  Addr system_hook_end_ = 0;
  SystemRegisterHook register_hook_;
  bool peeking_ = false;          // In peek_system(), which asks no hook.
  bool in_callback_ = false;      // In a fault, system access or lockup hook.
  Cycle m33_pendsv_at_ = kNever;  // Recognition of a fresh ICSR write.
  bool m33_short_entry_ = false;
  enum class M7Entry : std::uint8_t { Basic, Eager, TailChain };
  M7Entry m7_entry_ = M7Entry::Basic;
  bool m7_loaded_return_ = false;  // POP or LDR gave the last address branched to.
  bool m7_interrupt_ = false;      // Being entered, and not made by an instruction.
  Cycle m7_frame_at_ = 0;          // When a return can read the frame that was written last.
  std::array<Cycle, 32> m7_s_loaded_at_{};  // When a load of each S register issued.
  bool m7_frame_cached_ = false;            // The frame that a return loads is, or was before,
  unsigned m7_frame_missing_ = 0;           // without so many of its lines.
  Cycle m7_unstacking_ = 0;  // How much longer a return takes as its frame is in AXI SRAM.
  std::uint32_t m7_csselr_ = 0;  // Which cache CCSIDR describes: 1 for instructions, 0 for data.
  std::uint32_t m7_cacr_ = 0;
  std::unique_ptr<m7::InstructionCache> m7_instructions_;
  std::unique_ptr<m7::DataCache> m7_data_;
  bool m7_instructions_on_ = false;  // As CCR has them.
  bool m7_data_on_ = false;
  bool m7_cached_ = false;         // Either is, or flash has a time of its own.
  Addr m7_flash_line_ = ~Addr{0};  // The line that flash was last read for,
  Addr m7_flash_code_ = ~Addr{0};  // and the last of code.
  bool m7_careful_ = false;  // The loop that looks at them runs.
  Addr m7_stored_by_ = 0;    // What comes after the last store to the data cache.
  InstructionTrace trace_;
  m7::StaleLines* stale_ = nullptr;
};

}  // namespace fluffy
