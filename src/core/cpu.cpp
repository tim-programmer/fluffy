// SPDX-License-Identifier: Apache-2.0
//
// Behaviour follows the Armv6-M Architecture Reference Manual (DDI 0419): chapter A6 for
// instructions and B1 for exceptions. Cycle counts are measured on an
// RP2040 where possible. See AS-BUILT.md.
//
// The Cortex-M4 shares all of this. What only Armv7-M has is in cpu_v7.cpp, following the
// Armv7-M Architecture Reference Manual (DDI 0403).
#include "core/cpu.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/arm_shift.hpp"
#ifdef FLUFFY_DBT
#include "core/dbt.hpp"
#endif
#include "core/m33_timing.hpp"
#include "core/m4_timing.hpp"

namespace fluffy {
namespace {

constexpr unsigned kSp = 13;
constexpr unsigned kLr = 14;

constexpr std::uint32_t kXpsrThumb = 1U << 24;
constexpr std::uint32_t kXpsrAligned = 1U << 9;  // The frame was padded to 8 bytes.

constexpr std::uint32_t kReturnHandler = 0xFFFF'FFF1;
constexpr std::uint32_t kReturnThreadMain = 0xFFFF'FFF9;
constexpr std::uint32_t kReturnThreadProcess = 0xFFFF'FFFD;
// Armv8-M's EXC_RETURN has two more bits, both set in Secure state: ES, for an exception
// taken to Secure state, and S, for a frame on a Secure stack. Without the Security
// extension, both are clear, so the values above become 0xFFFFFFB0, 0xFFFFFFB8 and
// 0xFFFFFFBC.
constexpr std::uint32_t kReturnSecure = 0x41;

// Cycles beyond the first, and beyond any bus accesses.
constexpr Cycle kBranchExtra = 1;
// On the Cortex-M4, a branch to an address from a register takes 3 cycles, not 2.
constexpr Cycle kRegisterBranchExtra = 2;
constexpr Cycle kBranchLinkExtra = 2;
constexpr Cycle kSpecialExtra = 2;
constexpr std::uint8_t kPopPcExtra = 2;
// Exception entry is an idle cycle, eight stores, the vector, another idle cycle and the
// refill. Return loads xPSR, is idle for a cycle, loads the other seven words, is idle again
// and then refills.
constexpr Cycle kEntryDelay = 1;
constexpr Cycle kVectorExtra = 1;
constexpr Cycle kFirstUnstackExtra = 1;
constexpr std::uint8_t kReturnExtra = 1;
// Refilling the pipeline after exception entry or return.
constexpr Cycle kExceptionRefill = 1;

constexpr Addr kSystControl = 0xE000'E010;
constexpr Addr kSystReload = 0xE000'E014;
constexpr Addr kSystCurrent = 0xE000'E018;
constexpr Addr kSystCalib = 0xE000'E01C;
constexpr Addr kIser = 0xE000'E100;
constexpr Addr kIcer = 0xE000'E180;
constexpr Addr kIspr = 0xE000'E200;
constexpr Addr kIcpr = 0xE000'E280;
constexpr Addr kIpr = 0xE000'E400;
constexpr Addr kCpuid = 0xE000'ED00;
constexpr Addr kIcsr = 0xE000'ED04;
constexpr Addr kVtor = 0xE000'ED08;
constexpr Addr kAircr = 0xE000'ED0C;
constexpr Addr kScr = 0xE000'ED10;
constexpr Addr kCcr = 0xE000'ED14;
constexpr Addr kShpr2 = 0xE000'ED1C;
constexpr Addr kShpr3 = 0xE000'ED20;
constexpr Addr kShcsr = 0xE000'ED24;
constexpr Addr kMpu = 0xE000'ED90;
constexpr Addr kMpuSize = 0x14;

constexpr std::uint32_t kAircrKey = 0x05FA;
constexpr std::uint32_t kAircrResetRequest = 1U << 2;

// From an interrupt input changing, or a store to the system registers, to the core acting
// on it. An instruction that would finish later than that is abandoned, and runs again after
// the handler. Branches are the exception: they take effect at once, and only the refill
// that follows is cut short. So with no wait states, interrupt latency is the same whatever
// is running.
constexpr Cycle kRecognitionDelay = 3;
// The same, from SysTick reaching zero.
constexpr Cycle kTimerRecognitionDelay = 2;
// From the end of CPSIE.
constexpr Cycle kUnmaskDelay = 1;
// From another core's SEV to WFE seeing the event, and from there to the next instruction if
// the core was asleep.
constexpr Cycle kEventDelay = 3;
constexpr Cycle kEventWakeExtra = 2;
// Leaving sleep takes longer than interrupting a running core. If PRIMASK holds the
// interrupt off, the next instruction starts a cycle later than the handler's entry would.
constexpr Cycle kWakeExtra = 1;
constexpr Cycle kMaskedWakeExtra = 2;
// What MRS, MSR and CPS take on a Cortex-M7, as measured on an STM32H723.
constexpr Cycle kM7Special = 4;
// From a handler returning to the next handler's vector being fetched, with no stacking.
constexpr Cycle kTailChainDelay = 6;
// The Cortex-M4 differs, as measured on an nRF52840: BX LR returning takes no extra cycle,
// restoring has no idle cycles, and tail-chaining takes 4.
constexpr Cycle kM4TailChainDelay = 4;
// The Cortex-M33's, as measured on an MCXN947.
constexpr Cycle kM33TailChainDelay = 3;
// The same, from an interrupt that arrives too late to preempt the handler, but before the
// registers have been restored.
constexpr Cycle kLateTailChainDelay = 3;
// The same, when the core was asleep with the registers still stacked.
constexpr Cycle kSleepingTailChainDelay = 5;
// A more urgent exception can replace the one being entered until its vector has been
// fetched. Doing so after stacking has finished means fetching again.
constexpr Cycle kRefetchDelay = 2;
// The Cortex-M7's, as measured on an STM32H723. An exception that an instruction makes has these
// idle cycles too. An interrupt has none, but lets instructions run for longer first: see
// Cpu::m7_recognition().
constexpr Cycle kM7EntryDelay = 4;
// What reading the vector and then the handler each add if not from tightly coupled memory. They
// are read while the frame is written, so one with floating-point state hides both.
constexpr Cycle kM7ReadExtra = 4;
// How long before the end of entry or return, without those, the vector, the handler's first line
// and the line returned to are read.
constexpr Cycle kM7VectorRead = 5;
constexpr Cycle kM7HandlerRead = 2;
constexpr Cycle kM7ReturnRead = 6;
constexpr Cycle kM7TailChainDelay = 8;
// If neither the vector nor the handler is in the instruction cache, how much longer the second
// takes, and if a line of the frame, or two, has to be read for the data cache too.
constexpr Cycle kM7BothMiss = 4;
constexpr Cycle kM7FrameFills = 3;
constexpr Cycle kM7FrameFillsTwo = 9;
// A return whose frame is not in the data cache any more, by one line and then by more.
constexpr Cycle kM7FrameMisses = 6;
constexpr Cycle kM7FrameMissesMore = 2;
// From when the handler could have started to when a return can read the frame.
constexpr Cycle kM7FrameWritten = 4;
// How long before that an MRS or the like, as the handler's first instruction, can go on.
constexpr Cycle kM7SpecialWaits = 1;
// How long before that its last doubleword goes to the store buffer, if it is in AXI SRAM.
constexpr Cycle kM7Stacked = 8;
// From the last word of a frame that is not in DTCM to the first instruction, with and without
// floating-point state to load. A frame that starts with a line of 32 bytes takes longer.
constexpr Cycle kM7FrameExtra = 6;
constexpr Cycle kM7FpFrameExtra = 13;
constexpr Cycle kM7WholeLineExtra = 5;

// No divide takes longer. An interrupt gives up one that is not over.
constexpr Cycle kM7LongestDivide = 20;

// CACR's bits.
constexpr std::uint32_t kM7SharedWriteThrough = 1;
constexpr std::uint32_t kM7ForceWriteThrough = 4;

// How many cycles longer exceptions take if a cycle of the AXI bus is two of the core's, than the
// constants of the same names say.
namespace slow_bus {
// Reading the vector, the handler and a frame.
constexpr int kRead = 4;
constexpr int kReadAt = 1;
constexpr int kVectorAfterCode = 3;
constexpr int kBothMiss = 2;
constexpr int kFrameFills = 6;
constexpr int kFrameFillsTwo = 10;
// If the code is in AXI SRAM too, each line of the frame that has to be read for the data cache
// goes before the handler. Without the instruction cache that hides some of the rest.
constexpr Cycle kFrameLine = 14;
constexpr Cycle kFrameUncached = 10;
// Returning.
constexpr int kReturnRead = 4;
constexpr int kFrameMisses = 7;
constexpr int kFrameMissesMore = 3;
constexpr int kReturnCode = 4;
constexpr int kReturnFlash = 3;
constexpr int kReturnFar = 2;
constexpr int kFrame = 6;
constexpr int kFpFrame = 13;
constexpr int kWholeLine = 5;
constexpr int kUnstacked = 1;
constexpr int kFromFar = 1;
}  // namespace slow_bus

constexpr bool m7_tightly_coupled(Addr addr) {
  return addr < 0x10000 || addr - 0x2000'0000 < 0x20000;
}

// Cycles for an instruction that can be abandoned before it has any effect, or zero.
constexpr Cycle abandonable_cycles(const Op& op) {
  switch (op.kind) {
    case OpKind::Undefined:  // The slower form loses even to an interrupt as it finishes.
      return op.imm != 0 ? 3 : 0;
    case OpKind::Cps:  // In the last cycle, CPSID is too late to stop the interrupt.
    case OpKind::LdrLiteral:
    case OpKind::StoreReg:
    case OpKind::LoadReg:
    case OpKind::LoadSignedReg:
    case OpKind::StoreImm:
    case OpKind::LoadImm:
      return 2;
    case OpKind::Bl:  // Unlike other branches, it takes effect only at the end.
    case OpKind::Mrs:
    case OpKind::Msr:
    case OpKind::Barrier:
      return 3;
    default:
      return 0;
  }
}

// Instructions that always go elsewhere do not fetch what follows them.
constexpr bool fetches_ahead(const Op& op) {
  switch (op.kind) {
    case OpKind::AddToPc:
    case OpKind::MovToPc:
    case OpKind::Bx:
    case OpKind::Blx:
    case OpKind::B:
    case OpKind::PopPc:
      return false;
    default:
      return true;
  }
}

constexpr bool is_private(Addr addr) { return (addr >> 20) == 0xE00; }

// Code cannot run from the peripheral, device or system regions of the default map.
constexpr bool is_executable(Addr addr) {
  const std::uint32_t region = addr >> 29;
  return region != 2 && region < 5;
}

}  // namespace

// Decoded instructions for one page of memory.
struct Cpu::CodePage {
  Addr number = 0;
  const std::uint8_t* data = nullptr;
  const std::uint32_t* current_version = nullptr;
  std::uint32_t version = 0;
  std::uint32_t bytes = 0;  // Less than a full page at the end of a memory.
  std::array<Op, DirectWindow::kPageSize / 2> ops{};
#ifdef FLUFFY_DBT
  std::unique_ptr<dbt::Page> native;
  // Of the window that the page is in: whether its literals can be read as direct() would,
  // if this bank is free. Null if they cannot.
  Arbiter* literals = nullptr;
  std::size_t port = 0;
  Addr window = 0;
  Addr window_last = 0;
#endif
  using Timing = std::array<m7::Info, DirectWindow::kPageSize / 2>;
  std::unique_ptr<Timing> timing;  // M7 only. Refreshed together with each decoded op.
};

constexpr std::size_t kCachedPages = 1024;

#ifdef FLUFFY_DBT
// Leads to no blocks.
static const dbt::Dispatch kNoBlocks;
#endif

Cpu::Cpu(const CoreConfig& config)
    : config_(config),
      v7_(config.type != CoreType::CortexM0Plus),
      v8_(config.type == CoreType::CortexM33),
      secure_(config.trustzone),
      nvic_(config.irq_count, priority_bits(config), config.trustzone),
      mpu_(config.type == CoreType::CortexM0Plus ? Mpu::Pmsa::V6
           : v8_                                 ? Mpu::Pmsa::V8
                                                 : Mpu::Pmsa::V7,
           config.mpu_regions),
      security_(config.trustzone),
      pages_(kCachedPages) {
  const std::string_view problem = validate(config);
  if (!problem.empty()) throw std::invalid_argument(std::string(problem));
}

Cpu::~Cpu() = default;

void Cpu::reset(Cycle at) {
  for (Coprocessor* coprocessor : coprocessors_) {
    if (coprocessor != nullptr) coprocessor->reset();
  }
  t_ = at;
  regs_.fill(0);
  regs_[kLr] = 0xFFFF'FFFF;
  other_sp_ = 0;
  flag_n_ = 0;
  flag_z_ = 1;
  flag_c_ = flag_v_ = false;
  thumb_ = true;
  ipsr_ = 0;
  process_stack_ = spsel_ = unprivileged_thread_ = primask_ = false;
  itstate_ = instruction_it_ = 0;
  flag_q_ = false;
  flag_ge_ = 0;
  basepri_ = 0;
  faultmask_ = exclusive_ = deep_sleep_ = false;
  msplim_ = psplim_ = 0;
  // Armv8-M has CCR bit 0 always set: returning to Thread mode with exceptions still active
  // is allowed.
  // The M7 shows that it predicts branches, in bit 18.
  ccr_ = v8_ ? 0x201 : config_.type == CoreType::CortexM7 ? 0x4'0200 : 0x200;
  cfsr_ = hfsr_ = dfsr_ = mmfar_ = bfar_ = 0;
  demcr_ = dwt_control_ = cycle_count_ = 0;
  counted_from_ = at;
  s_.fill(0);
  fpscr_ = cpacr_ = fpcar_ = fpdscr_ = 0;
  // FPCCR.S, set in Secure state, as on the MCXN947.
  fpccr_ = config_.fpu ? kFpccrAspen | kFpccrLspen | (security_ ? kFpccrSecure : 0) : 0;
  fpca_ = sfpa_ = false;
  if (config_.type == CoreType::CortexM7) {
    m7_pipeline_ =
        std::make_unique<m7::Pipeline>(true, config_.flash_wait_states, config_.bus_divider);
    m7_flash_line_ = m7::kNowhere;
    m7_end_ = m7_waits_at_ = kNever;
    m7_csselr_ = 0;
    m7_cacr_ = 0;
    m7_instructions_.reset();
    m7_data_.reset();
    if (stale_ != nullptr) stale_->forget();
    m7_caches_changed();
  }
  m4_access_stored_ = m4_access_private_ = false;
  m4_pending_ = 0;
  m4_access_end_ = m4_fpu_free_at_ = m4_fpscr_ready_at_ = 0;
  m4_access_loaded_ = kNoRegister;
  m4_previous_end_ = kNever;
  m4_previous_kind_ = OpKind::It;
  m4_previous_cycles_ = 0;
  m4_repeats_at_ = kNever;
  m4_s_ready_at_.fill(0);
  m4_fp_latest_ = 0;
  m33_pendsv_at_ = kNever;
  m33_short_entry_ = false;
  m7_frame_at_ = 0;
  m7_s_loaded_at_.fill(0);
  m7_interrupt_ = m7_loaded_return_ = false;
  m33_before_ = 0;
  m33_late_ = 0;
  m33_late_at_ = kNever;
  event_at_ = kNever;
  event_ = sleep_on_exit_ = send_event_on_pend_ = false;
  attention_ = yield_ = uncached_ready_ = false;
  stop_next_ = stepping_ = false;
  halt_reason_ = HaltReason::None;
  stop_reason_ = HaltReason::Requested;
  next_interrupt_ = kNever;
  unmasked_at_ = 0;
  sleeping_return_ = 0;
  vtor_ = config_.vector_table;
  nvic_.reset();
  systick_.reset(at);
  systick_ns_.reset(at);
  mpu_.reset();
  // The Security extension: Secure state, with the Non-secure registers at their reset values.
  secure_ = security_;
  other_ = {.ccr = ccr_, .fpccr = config_.fpu ? kFpccrAspen : 0, .mpu = mpu_};
  sau_ctrl_ = sau_rnr_ = sfsr_ = sfar_ = nsacr_ = 0;
  sau_rbar_.fill(0);
  sau_rlar_.fill(0);
  bfhfnmins_ = sysresetreqs_ = sleep_deep_s_ = false;
  forget_attribution();
  if (secure_) {
    set_data_range(0, 0xFFFF'FFFF);
  }
  prefetched_ = kNotPrefetched;
  fetch_timing_known_ = refill_fetch_ = fetched_ahead_ = refilled_ = false;
  windows_.fill({});
  page_ = nullptr;
  begin(After::Reset, vtor_, 2, false);
  untouched_ = true;
}

// --- Inputs ---

void Cpu::set_irq(unsigned irq, bool level, Cycle now) {
  if (irq >= config_.irq_count) return;
  if (!nvic_.set_line(irq, level, now + kRecognitionDelay + m7_recognition())) return;
  attention_ = true;
  if (send_event_on_pend_) event_ = true;
  if (hooks_.wake) hooks_.wake();
}

void Cpu::pend_irq(unsigned irq, Cycle now) {
  if (irq >= config_.irq_count) return;
  nvic_.pend(exception::kFirstIrq + irq, now + kRecognitionDelay + m7_recognition());
  attention_ = true;
  if (send_event_on_pend_) event_ = true;
  if (hooks_.wake) hooks_.wake();
}

void Cpu::set_nmi(Cycle now) {
  nvic_.pend(exception::kNmi, now + kRecognitionDelay + m7_recognition());
  attention_ = true;
  if (send_event_on_pend_) event_ = true;
  if (hooks_.wake) hooks_.wake();
}

void Cpu::receive_event(Cycle now) {
  event_at_ = std::min(event_at_, now + kEventDelay);
  if (hooks_.wake) hooks_.wake();
}

// --- Debugging ---

void Cpu::add_breakpoint(Addr addr) {
  breakpoints_.push_back(addr & ~1U);
  forget_decoded();
}

void Cpu::set_instruction_limit(std::uint64_t total) {
  instruction_limit_ = total;
  if (total <= instructions_) {
    stop_reason_ = HaltReason::InstructionLimit;
    halt();
  }
}

std::uint64_t Cpu::add_code_hook(Addr begin, std::uint64_t end, CodeHook hook) {
  if (end <= begin) throw std::invalid_argument("bad hook range");
  code_hooks_.push_back({next_code_hook_, begin & ~1U, end, std::move(hook)});
  forget_decoded();
  return next_code_hook_++;
}

void Cpu::remove_code_hook(std::uint64_t id) {
  if (calling_code_hooks_ > 0) {
    for (HookRange& h : code_hooks_) {
      if (h.id == id) h.end = h.begin;  // Removed once the hooks have been called.
    }
    return;
  }
  std::erase_if(code_hooks_, [&](const HookRange& h) { return h.id == id; });
  forget_decoded();
}

bool Cpu::hooked(Addr addr) const {
  return std::any_of(code_hooks_.begin(), code_hooks_.end(),
                     [&](const HookRange& h) { return addr >= h.begin && addr < h.end; });
}

const Op* Cpu::run_code_hooks() {
  const Addr at = pc_;
  hooked_at_ = at;
  hooked_instructions_ = instructions_;
  // A hook may add hooks, which wait for the next instruction, or remove them, which happens
  // afterwards.
  struct Guard {
    Cpu& self;
    ~Guard() {
      if (--self.calling_code_hooks_ == 0 &&
          std::any_of(self.code_hooks_.begin(), self.code_hooks_.end(),
                      [](const HookRange& h) { return h.end <= h.begin; })) {
        std::erase_if(self.code_hooks_, [](const HookRange& h) { return h.end <= h.begin; });
        self.forget_decoded();
      }
    }
  };
  ++calling_code_hooks_;
  {
    const Guard guard{*this};
    const std::size_t count = code_hooks_.size();
    for (std::size_t i = 0; i < count && pc_ == at; ++i) {
      const HookRange& hook = code_hooks_[i];
      if (at >= hook.begin && at < hook.end) hook.call(at);
    }
  }
  page_ = nullptr;  // The hook may have written to memory.
  if (pc_ != at) {
    hooked_at_ = kNowhere;
    return nullptr;
  }
  return at_breakpoint();
}

void Cpu::remove_breakpoint(Addr addr) {
  const auto found = std::find(breakpoints_.begin(), breakpoints_.end(), addr & ~1U);
  if (found != breakpoints_.end()) breakpoints_.erase(found);
  forget_decoded();
}

void Cpu::add_watchpoint(Addr addr, std::uint32_t size, Watch kind) {
  watchpoints_.push_back({addr, size, kind});
  watching_ = true;
}

void Cpu::remove_watchpoint(Addr addr, std::uint32_t size, Watch kind) {
  const auto found =
      std::find(watchpoints_.begin(), watchpoints_.end(), Watchpoint{addr, size, kind});
  if (found != watchpoints_.end()) watchpoints_.erase(found);
  update_watching();
}

void Cpu::resume(bool only_after_breakpoint) {
  resume_at_ = !only_after_breakpoint || halt_reason_ == HaltReason::Breakpoint ? pc_ : kNowhere;
  halt_reason_ = HaltReason::None;
  stop_next_ = false;
}

// As below, for a transfer of `count` words. Watchpoints do not see an exception's frame.
void Cpu::watch(After after, Addr addr, unsigned count, bool write) {
  if (after == After::LoadMultiple || after == After::StoreMultiple || after == After::Pop) {
    watch(addr, count * 4, write);
  } else if (after == After::Stack || after == After::Unstack || after == After::LazyStack) {
    note_stale(addr, count * 4, write, false);
  }
}

void Cpu::update_watching() {
  watching_ = !watchpoints_.empty() || (stale_ != nullptr && (m7_data_on_ || m7_instructions_on_));
}

void Cpu::watch_stale(m7::StaleLines* lines) {
  stale_ = lines;
  update_watching();
}

// How the data at `addr` is cached, wherever it is.
m7::Cacheable Cpu::m7_cacheable_data(Addr addr) const {
  if (m7_tightly_coupled(addr) || addr >= 0xE000'0000) return {};
  if (mpu_.memory_type(addr) >= 0) return m7_cacheable(addr);
  // The default memory map: written through, written back, or not cached, 512 MB each.
  const bool back = (m7_cacr_ & kM7ForceWriteThrough) == 0;
  switch (addr >> 29) {
    case 0:
    case 4:
      return {.reads = true, .writes = false, .back = false};
    case 1:
    case 3:
      return {.reads = true, .writes = true, .back = back};
    default:
      return {};
  }
}

// Tells the record of what the data cache may hold about an access.
void Cpu::note_stale(Addr addr, std::uint32_t size, bool write, bool preload) {
  if (stale_ == nullptr || (!write && !stale_->wants_load(addr, size))) return;
  const m7::Cacheable how = m7_data_on_ ? m7_cacheable_data(addr) : m7::Cacheable{};
  if (how.reads) {
    stale_->core(addr, size, write, preload, how, instruction_);
  } else if (write && !m7_tightly_coupled(addr)) {
    stale_->store(addr, size, instruction_);
  }
}

// Stops after this instruction if a watchpoint covers the access.
void Cpu::watch(Addr addr, std::uint32_t size, bool write) {
  note_stale(addr, size, write, false);
  const Watch kind = write ? Watch::Write : Watch::Read;
  for (const Watchpoint& w : watchpoints_) {
    const bool overlaps =
        addr < std::uint64_t{w.addr} + w.size && w.addr < std::uint64_t{addr} + size;
    if (!overlaps || (static_cast<unsigned>(w.kind) & static_cast<unsigned>(kind)) == 0) continue;
    stop_next_ = attention_ = true;
    stop_reason_ = HaltReason::Watchpoint;
    watched_address_ = std::max(addr, w.addr);
    watched_kind_ = w.kind;
    return;
  }
}

void Cpu::forget_decoded() {
  page_ = nullptr;
  for (const auto& page : pages_) {
    if (page != nullptr) page->current_version = nullptr;
  }
#ifdef FLUFFY_DBT
  if (dispatch_ != nullptr) dispatch_->clear();
#endif
}

std::uint32_t Cpu::special(std::uint32_t number) const {
  switch (number) {
    case 8:
      return process_stack_ ? other_sp_ : regs_[kSp];
    case 9:
      return process_stack_ ? regs_[kSp] : other_sp_;
    case 16:
      return primask_ ? 1 : 0;
    case 17:
    case 18:
      return basepri_;
    case 19:
      return faultmask_ ? 1 : 0;
    case 10:
      return msplim_;
    case 11:
      return psplim_;
    default:
      return read_special(number);
  }
}

void Cpu::set_special(std::uint32_t number, std::uint32_t value) {
  const bool unprivileged = std::exchange(unprivileged_thread_, false);
  write_special(number, value);
  if (number != 20) unprivileged_thread_ = unprivileged;
}

// --- Registers ---

bool Cpu::awaiting_reset_vectors() const {
  return untouched_ && phase_ == Phase::Transferring && transfer_.after == After::Reset;
}

bool Cpu::skip_reset_vectors() {
  if (awaiting_reset_vectors()) {
    phase_ = Phase::Running;
    attention_ = true;
  }
  return phase_ == Phase::Running;
}

void Cpu::set_reg(unsigned number, std::uint32_t value) {
  if (number == 15) {
    pc_ = value & ~1U;
    resume_at_ = kNowhere;
    fetched_ahead_ = uncached_ready_ = false;
  } else {
    regs_[number] = number == kSp ? value & ~3U : value;
  }
}

std::uint32_t Cpu::apsr() const {
  return (flag_n_ & 0x8000'0000) | (flag_z_ == 0 ? 1U << 30 : 0U) | (flag_c_ ? 1U << 29 : 0U) |
         (flag_v_ ? 1U << 28 : 0U) | (flag_q_ ? 1U << 27 : 0U) | (std::uint32_t{flag_ge_} << 16);
}

// Q and the GE bits exist only on Armv7-M.
void Cpu::set_apsr(std::uint32_t value) {
  flag_n_ = value;
  flag_z_ = (value >> 30 & 1) ^ 1;
  flag_c_ = (value >> 29 & 1) != 0;
  flag_v_ = (value >> 28 & 1) != 0;
  if (v7_) {
    flag_q_ = (value >> 27 & 1) != 0;
    flag_ge_ = static_cast<std::uint8_t>(value >> 16 & 0xF);
  }
}

// The IT state is split between bits 26:25 and 15:10.
std::uint32_t Cpu::xpsr() const {
  const std::uint32_t it = itstate_;
  return apsr() | (thumb_ ? kXpsrThumb : 0) | ipsr_visible() | (it & 3U) << 25 | (it >> 2) << 10;
}

std::uint32_t Cpu::current_xpsr() const {
  const std::uint32_t it = in_instruction() ? instruction_it_ : itstate_;
  return (xpsr() & ~(3U << 25 | 0x3FU << 10)) | (it & 3U) << 25 | (it >> 2) << 10;
}

void Cpu::select_stack(bool process) {
  if (process != process_stack_) std::swap(regs_[kSp], other_sp_);
  process_stack_ = process;
}

std::uint32_t Cpu::add(std::uint32_t a, std::uint32_t b, std::uint32_t carry) {
  const std::uint64_t wide = std::uint64_t{a} + b + carry;
  const auto result = static_cast<std::uint32_t>(wide);
  set_nz(result);
  flag_c_ = (wide >> 32) != 0;
  flag_v_ = ((~(a ^ b) & (a ^ result)) >> 31) != 0;
  return result;
}

// EQ and NE only need the saved zero result. Avoid a second switch in the branch path.
inline bool Cpu::branch_condition(unsigned code) const {
  if (code < 2) return (flag_z_ == 0) == (code == 0);
  return condition(code);
}

bool Cpu::condition(unsigned code) const {
  const bool n = (flag_n_ >> 31) != 0;
  const bool z = flag_z_ == 0;
  bool result = false;
  switch (code >> 1) {
    case 0:
      result = z;
      break;
    case 1:
      result = flag_c_;
      break;
    case 2:
      result = n;
      break;
    case 3:
      result = flag_v_;
      break;
    case 4:
      result = flag_c_ && !z;
      break;
    case 5:
      result = n == flag_v_;
      break;
    case 6:
      result = n == flag_v_ && !z;
      break;
    default:
      return true;
  }
  return result != ((code & 1) != 0);
}

std::uint32_t Cpu::read_special(std::uint32_t number) const {
  if ((number & 0x80) != 0) return read_banked_special(number);
  std::uint32_t value = 0;
  if (number < 8) {  // Views of the program status register.
    if ((number & 1) != 0 && (v7_ || privileged())) value |= ipsr_visible();
    if ((number & 4) == 0) value |= apsr();
    return value;  // The Thumb bit always reads as zero here.
  }
  switch (number) {
    case 8:
      return !privileged() ? 0 : process_stack_ ? other_sp_ : regs_[kSp];
    case 9:
      return !privileged() ? 0 : process_stack_ ? regs_[kSp] : other_sp_;
    case 10:
      return v8_ && privileged() ? msplim_ : 0;
    case 11:
      return v8_ && privileged() ? psplim_ : 0;
    case 16:
      return privileged() && primask_ ? 1 : 0;
    case 17:
    case 18:
      return privileged() ? basepri_ : 0;
    case 19:
      return privileged() && faultmask_ ? 1 : 0;
    case 20:
      return (unprivileged_thread_ ? 1U : 0U) | (spsel_ ? 2U : 0U) | (fpca_ ? 4U : 0U) |
             (secure_ && sfpa_ ? 8U : 0U);
    default:
      return 0;
  }
}

void Cpu::write_special(std::uint32_t number, std::uint32_t value, std::uint32_t mask) {
  if (number < 4) {
    if (mask == 0 || (mask & 2) != 0) {
      const std::uint8_t ge = flag_ge_;
      set_apsr(value);
      flag_ge_ = ge;
    }
    if ((mask & 1) != 0) flag_ge_ = static_cast<std::uint8_t>(value >> 16 & 0xF);
    return;
  }
  if (!privileged()) return;
  if ((number & 0x80) != 0) {
    write_banked_special(number, value);
    return;
  }
  switch (number) {
    case 8:
      (process_stack_ ? other_sp_ : regs_[kSp]) = value & ~3U;
      break;
    case 9:
      (process_stack_ ? regs_[kSp] : other_sp_) = value & ~3U;
      break;
    case 10:
      if (v8_) msplim_ = value & ~7U;
      break;
    case 11:
      if (v8_) psplim_ = value & ~7U;
      break;
    case 16:
      primask_ = (value & 1) != 0;
      attention_ = true;
      break;
    case 17:
      if (v7_) basepri_ = static_cast<std::uint8_t>(value & nvic_.priority_mask());
      attention_ = true;
      break;
    case 18:
      if (v7_) {
        const auto raised = static_cast<std::uint8_t>(value & nvic_.priority_mask());
        if (raised != 0 && (basepri_ == 0 || raised < basepri_)) basepri_ = raised;
      }
      attention_ = true;
      break;
    case 19:
      // FAULTMASK cannot be set by NMI or HardFault handlers.
      if (v7_) faultmask_ = (value & 1) != 0 && (faultmask_ || execution_priority() > -1);
      attention_ = true;
      break;
    case 20:
      unprivileged_thread_ = config_.unprivileged && (value & 1) != 0;
      fpca_ = config_.fpu && (value & 4) != 0;
      if (secure_) sfpa_ = config_.fpu && (value & 8) != 0;
      // The word holding the next instruction was fetched with the old privilege.
      prefetched_ = pc_ & ~3U;
      // Armv7-M ignores SPSEL in Handler mode. Armv8-M keeps it, and SP stays MSP.
      if (!handler_mode() || v8_) spsel_ = (value & 2) != 0;
      select_stack(spsel_ && !handler_mode());
      break;
    default:
      break;
  }
}

// --- Memory ---

const DirectWindow* Cpu::code_window(Addr addr) {
  const DirectWindow* w = window(addr);
  return w != nullptr && w->executable ? w : nullptr;
}

void Cpu::map_changed() {
  windows_.fill({});
  forget_decoded();
  fetch_timing_known_ = false;
}

const DirectWindow* Cpu::fill_window(Addr addr, DirectWindow& cached) {
  if (memory_ == nullptr) return nullptr;
  const DirectWindow found = memory_->window(addr);
  if (found.data == nullptr) {
    // Not in place of a window: memory and registers in one 256 MiB keep the memory's.
    if (found.size != 0 && cached.data == nullptr) cached = found;
    return nullptr;
  }
  cached = found;
  return &cached;
}

// Makes an aligned access in cycle `t_` without the bus, if that is sure to be
// equivalent. On success, advances `t_` as the bus would have.
template <bool Code>
bool Cpu::direct(Addr addr, std::uint32_t size, bool write, std::uint32_t& data) {
  if (!direct_data_) return false;
  const DirectWindow* w = window(addr);
  if (w == nullptr || t_ + 1 + w->wait_states >= horizon_) return false;
  const std::uint32_t offset = addr - w->base;
  Arbiter& arbiter = w->arbiter(offset);
  if (t_ < arbiter.free_at) return false;
  const bool allowed = Code ? w->executable : (write ? w->writable : w->readable);
  if (offset + std::uint64_t{size} > w->size || !allowed) {
    return false;
  }
  std::uint8_t* host = w->data + offset;
  // Constant lengths let the compiler emit unaligned loads and stores directly.
  const auto copy = [size](void* dst, const void* src) {
    if (size == 4)
      std::memcpy(dst, src, 4);
    else if (size == 2)
      std::memcpy(dst, src, 2);
    else
      std::memcpy(dst, src, 1);
  };
  if (write) {
    copy(host, &data);
    const std::uint32_t page = offset / DirectWindow::kPageSize;
    std::uint32_t& version = w->versions[page];
    ++version;
    if (page_ != nullptr && page_->current_version == &version) page_ = nullptr;
    if ((offset + size - 1) / DirectWindow::kPageSize != page) [[unlikely]] {
      wrote_next_page(*w, page + 1);
    }
  } else {
    data = 0;
    copy(&data, host);
  }
  arbiter.last_granted = w->port;
  t_ += 1 + w->wait_states;
  return true;
}

template bool Cpu::direct<false>(Addr, std::uint32_t, bool, std::uint32_t&);
template bool Cpu::direct<true>(Addr, std::uint32_t, bool, std::uint32_t&);

void Cpu::wrote_next_page(const DirectWindow& w, std::uint32_t page) {
  std::uint32_t& version = w.versions[page];
  ++version;
  if (page_ != nullptr && page_->current_version == &version) page_ = nullptr;
}

// Spends the time to fetch a word of instructions, starting in cycle `t_`. Fetching ahead
// overlaps the instruction being run, so it takes time only if the memory is busy or slow.
// Returns false if the system must act first. The decoder reads memory for itself.
bool Cpu::fetch_word(Addr addr, bool ahead, Action& action) {
  const DirectWindow* w = code_window(addr);
  if (w != nullptr) {
    Arbiter& arbiter = w->arbiter(addr - w->base);
    if (!direct_data_ || t_ + 1 + w->wait_states >= horizon_ || t_ < arbiter.free_at) {
      phase_ = Phase::Fetching;
      action = Action::access(t_, {.addr = addr,
                                   .instruction = true,
                                   .privileged = privileged(),
                                   .secure = secure_,
                                   .pipelined = ahead});
      return false;
    }
    arbiter.last_granted = w->port;
    t_ += w->wait_states;
  }
  if (ahead) {
    if (w != nullptr) w->arbiter(addr - w->base).free_at = t_ + 1;
    fetched_ahead_ = true;
  } else {
    ++t_;
    refill_fetch_ = false;
    refilled_ = true;
  }
  return true;
}

// The whole of a single load or store. The register is written now if possible.
void Cpu::access_one(Addr addr, std::uint32_t size, bool write, bool sign, unsigned reg) {
  if ((addr & (size - 1)) != 0) {
    ++t_;
    raise(Fault::Unaligned, addr);
    return;
  }
  std::uint32_t data = 0;
  if (write) data = size == 4 ? regs_[reg] : regs_[reg] & ((1U << (size * 8)) - 1);
  if (is_private(addr)) {
    // This may reset the whole system or fire a system-space hook, so synchronize time first.
    const bool hooked = system_hooked(addr, size);
    if (((write && addr == kAircr) || hooked) && t_ - 1 > advance_start_) {
      --t_;
      again();
      yield_ = true;
      return;
    }
    const bool ok = size == 4 && system_access(addr, write, data);
    ++t_;
    if (hooked) notify_system_access(addr, size, write, data, !ok);
    if (!ok) {
      raise(Fault::DataBus, addr);
      return;
    }
    if (!write) regs_[reg] = data;
    return;
  }
  if (watching_) watch(addr, size, write);
  if (mpu_.enabled() && !permitted(addr, write ? Mpu::Access::Write : Mpu::Access::Read)) {
    ++t_;
    raise(Fault::DataAccess, addr);
    return;
  }
  if (addr - config_.io_port_base < config_.io_port_size) {
    --t_;  // The access happens in the instruction's first and only cycle.
  } else if (direct(addr, size, write, data)) {
    if (write) return;
    if (sign)
      data = size == 1 ? static_cast<std::uint32_t>(static_cast<std::int8_t>(data))
                       : static_cast<std::uint32_t>(static_cast<std::int16_t>(data));
    regs_[reg] = data;
    return;
  }
  begin(write ? After::Store : After::Load, addr, 1, write);
  transfer_.data[0] = data;
  transfer_.size = static_cast<AccessSize>(size);
  transfer_.sign = sign;
  transfer_.registers = reg;
}

// Loads and stores that instructions make, of data.
constexpr bool Cpu::is_data(After after) {
  switch (after) {
    case After::Load:
    case After::Store:
    case After::LoadMultiple:
    case After::StoreMultiple:
    case After::Pop:
    case After::LoadDual:
    case After::FpLoad:
    case After::LazyStore:
      return true;
    default:
      return false;
  }
}

void Cpu::begin(After after, Addr addr, unsigned count, bool write) {
  transfer_.addr = addr;
  transfer_.count = static_cast<std::uint8_t>(count);
  transfer_.index = 0;
  transfer_.size = AccessSize::Word;
  transfer_.after = after;
  transfer_.write = write;
  transfer_.sign = transfer_.fault = transfer_.user = false;
  transfer_.failure = transfer_.stacking_fault = Failure::None;
  transfer_.extra = 0;
  transfer_.writeback = kNoRegister;
  transfer_.skip = 0;
  phase_ = Phase::Transferring;
  // On the Cortex-M33, loads and stores of several words overlap others as single ones do.
  if (v8_ && is_data(after) && m4_pipelines(addr)) --t_;
  if (watching_) watch(after, addr, count, write);
}

// DTCM and the data cache give two words in a cycle. If the word at `addr` of the current transfer
// goes with the one before, this makes the access, which then takes no time, whatever else uses
// the bus. A full floating-point frame pairs only S0 through S15.
bool Cpu::m7_paired(Addr addr) {
  Transfer& x = transfer_;
  const bool near = addr - 0x2000'0000 < 0x20000;
  if (!near && !(x.after == After::Unstack && m7_frame_cached_)) return false;
  const bool fp = (x.after == After::Stack || x.after == After::Unstack) && x.index >= 8 &&
                  x.index < 24 && (addr & 7) == 4;
  if (!fp) {
    const bool several =
        x.after == After::LoadMultiple || x.after == After::StoreMultiple || x.after == After::Pop;
    const bool returns = x.after == After::Pop && (x.registers >> 15) != 0;
    if (!several || x.count < 2 || (instruction_ >= 0x10000 && !returns)) return false;
  }
  const DirectWindow* w = window(addr);
  const std::uint32_t offset = w != nullptr ? addr - w->base : 0;
  if (w == nullptr || offset + std::uint64_t{4} > w->size || !(x.write ? w->writable : w->readable))
    return false;
  std::uint32_t& data = x.data[x.word()];
  if (x.write) {
    std::memcpy(w->data + offset, &data, 4);
    std::uint32_t& version = w->versions[offset / DirectWindow::kPageSize];
    ++version;
    if (page_ != nullptr && page_->current_version == &version) page_ = nullptr;
  } else {
    std::memcpy(&data, w->data + offset, 4);
  }
  return true;
}

// Continues the current transfer. Returns false if the system must act first.
bool Cpu::transfer(Cycle horizon, Action& action) {
  Transfer& x = transfer_;
  const bool restartable =
      x.after == After::LoadMultiple || x.after == After::StoreMultiple || x.after == After::Pop;
  while (x.index < x.count && !x.fault) {
    if (restartable) {
      if (attention_) update_next_interrupt();
      if (t_ >= next_interrupt_) {
        abandon_transfer();
        return true;
      }
    }
    if (x.after == After::Unstack && abandon_return(t_)) return true;
    if (t_ >= horizon) {
      action = Action::yield(horizon);
      return false;
    }
    const auto size = static_cast<std::uint32_t>(x.size);
    const Addr addr = x.addr + x.word() * size;
    std::uint32_t& data = x.data[x.word()];
    const bool privileged_access = privileged() && !x.user;
    if ((x.skip >> x.index & 1) != 0) {  // A word of a frame that is left as it was.
      ++x.index;
      continue;
    }
    // Non-secure code may not touch Secure memory. Saving Secure floating-point state late is
    // done for Secure state, whichever is running.
    const bool checked = !data_known(addr) && x.after != After::Fetch &&
                         !(x.after == After::LazyStack && (fpccr_ & kFpccrSecure) != 0);
    if (checked && !data_allowed(addr)) [[unlikely]] {
      if (x.after == After::Stack) {
        x.stacking_fault = Failure::Security;
      } else {
        x.fault = true;
        x.failure = Failure::Security;
        x.fault_addr = addr;
      }
      ++t_;
      finish_word();
      continue;
    }
    if ((addr & (size - 1)) != 0) {
      x.fault = true;
      x.failure = Failure::Unaligned;
      x.fault_addr = addr;
      if (restartable && ++t_ > next_interrupt_) {
        t_ = next_interrupt_;
        abandon_transfer();
        return true;
      }
    } else if (is_private(addr) && x.after != After::Fetch) {
      const bool hooked = system_hooked(addr, size);
      const bool sync_needed =
          hooked ||
          (x.write && ((addr & ~3U) == kAircr || (security_ && (addr & ~3U) == kAircr + 0x2'0000)));
      if (sync_needed && t_ > advance_start_) {
        action = Action::yield(t_);
        return false;
      }
      x.fault = v7_ ? !system_access_v7(addr, size, x.write, privileged_access, data)
                    : !system_access(addr, x.write, data);
      if (hooked) notify_system_access(addr, size, x.write, data, x.fault);
      if (x.fault) {
        x.failure = Failure::Bus;
        x.fault_addr = addr;
      }
      ++t_;
      finish_word();
    } else if (mpu_.enabled() && x.after != After::Vector && x.after != After::Reset &&
               !permitted(addr,
                          x.write                   ? Mpu::Access::Write
                          : x.after == After::Fetch ? Mpu::Access::Execute
                                                    : Mpu::Access::Read,
                          privileged_access)) {
      if (x.after == After::Stack) {
        x.stacking_fault = Failure::Mpu;
      } else {
        x.fault = true;
        x.failure = Failure::Mpu;
        x.fault_addr = addr;
      }
      ++t_;
      finish_word();
    } else if ((x.index & 1) != 0 && config_.type == CoreType::CortexM7 && m7_paired(addr)) {
      finish_word();
    } else if (const bool code =
                   x.after == After::Fetch || x.after == After::Vector || x.after == After::Reset;
               code ? direct<true>(addr, size, x.write, data)
                    : direct<false>(addr, size, x.write, data)) {
      finish_word();
    } else {
      const BusRequest request{.addr = addr,
                               .data = x.write ? data : 0,
                               .size = x.size,
                               .write = x.write,
                               .instruction = code,
                               .privileged = privileged_access,
                               .secure = secure_ && (!security_ || data_secure(addr))};
      // A Cortex-M7's second load of a pair issues with the first, which the system may have seen
      // the end of. The pipeline has the cycles that it takes, whenever it is asked for.
      t_ = std::max(t_, advance_start_);
      const std::optional<Cycle> next = direct_data_ ? memory_->request(request, t_) : std::nullopt;
      if (!next) {
        action = Action::access(t_, request);
        return false;
      }
      // complete() has been called, or reset(). What advance() found out as it began may have
      // changed.
      if (*next == 0 || !fetch_timing_known_ || needs_care()) {
        action = Action::yield(advance_start_);  // Not t_: finish_word() may have added to it.
        return false;
      }
      horizon = horizon_ = *next;
      if (page_ != nullptr &&
          (page_->current_version == nullptr || page_->version != *page_->current_version))
        page_ = nullptr;
    }
  }
  if (restartable && !x.write && !x.fault) {
    // The last word loaded needs one more cycle than the last word stored.
    if (attention_) update_next_interrupt();
    if (t_ >= next_interrupt_) {
      abandon_transfer();
      return true;
    }
  }
  if (x.after == After::Unstack && !x.fault && abandon_return(t_ + x.extra - 1)) return true;
  if (x.after == After::Pop &&
      !((x.registers >> 15) != 0 && returns_from_exception(x.data[x.count - 1U]))) {
    refill(x.extra);
    if (v7_ && (x.registers >> 15) != 0) m4_pending_ |= kM4CheckTarget;
  } else if (config_.type != CoreType::CortexM7 || x.after != After::Pop) {
    t_ += x.extra;
  }
  phase_ = Phase::Running;
  finish_transfer();
  if (m7_multiple_.kind != m7::Class::Other) {
    if (phase_ == Phase::Running) {
      m7_transferred();
    } else {
      m7_multiple_ = {};  // An exception return.
    }
  }
  return true;
}

// Gives up on a load or store of several registers, to run it again after an interrupt.
// Stores already made will be made again. Registers already loaded keep their new values,
// except for the base, and for a word that arrived only in the last cycle.
void Cpu::abandon_transfer() {
  const Transfer& x = transfer_;
  if (!x.write) {
    std::uint32_t list = x.registers & 0x7FFF;
    for (unsigned i = 0; i + 1 < x.index && list != 0; ++i, list &= list - 1) {
      const auto number = static_cast<unsigned>(std::countr_zero(list));
      if (number != x.base) regs_[number] = x.data[i];
    }
  }
  m7_multiple_ = {};
  again();
  phase_ = Phase::Running;
}

void Cpu::complete(const BusResult& result) {
  advance_start_ = result.done;  // Where it goes on, in the same advance() or the next.
  if (phase_ == Phase::Fetching) {
    phase_ = Phase::Running;
    if (refill_fetch_) {
      t_ = result.done;
      refill_fetch_ = false;
      refilled_ = true;
    } else {
      t_ = result.done - 1;
      fetched_ahead_ = true;
    }
    return;
  }
  t_ = result.done;
  if (phase_ != Phase::Transferring) return;
  Transfer& x = transfer_;
  if (!x.write) x.data[x.word()] = result.data;
  if (x.after == After::Stack) {
    if (result.fault) x.stacking_fault = Failure::Bus;
  } else if (result.fault) {
    x.fault = true;
    x.failure = Failure::Bus;
    x.fault_addr = x.addr + x.word() * static_cast<std::uint32_t>(x.size);
  }
  finish_word();
}

// Moves on to the next word of the current transfer.
void Cpu::finish_word() {
  if (transfer_.index++ == 0 && transfer_.after == After::Unstack && !transfer_.fault && !v7_) {
    t_ += kFirstUnstackExtra;
  }
}

void Cpu::finish_transfer() {
  Transfer& x = transfer_;
  if (x.fault) {
    m7_multiple_ = {};
    switch (x.after) {
      case After::Reset:
        notify_fault(Fault::VectorBus, x.fault_addr);
        enter_lockup();
        return;
      case After::Vector:
        notify_fault(Fault::VectorBus, x.fault_addr);
        // Armv7-M takes a HardFault instead, unless that is what failed.
        if (v7_ && entering_ != exception::kHardFault && entering_ != exception::kNmi) {
          hfsr_ |= 2;  // VECTTBL
          switch_state(true);
          nvic_.pend(exception::kHardFault, t_);
          entering_ = exception::kHardFault;
          begin(After::Vector, vtor_ + exception::kHardFault * 4, 1, false);
          return;
        }
        enter_lockup();
        return;
      case After::Unstack:
      case After::UnstackExtra:
      case After::FunctionReturn:
        instruction_ = pc_;
        instruction_it_ = itstate_;
        break;
      case After::Fetch:
        instruction_it_ = itstate_;
        break;
      case After::LazyStack:
        // LSPACT stays set, so the instruction that started the save starts it again once
        // the fault is handled, as QEMU and TI's description of the Cortex-M4F do. Not yet
        // checked on hardware.
        break;
      default:
        break;
    }
    raise(transfer_fault(), x.fault_addr);
    return;
  }

  if (x.writeback != kNoRegister) regs_[x.writeback] = x.written;
  const bool multiple =
      x.after == After::LoadMultiple || x.after == After::StoreMultiple || x.after == After::Pop;
  const bool m7_burst = config_.type == CoreType::CortexM7 && instruction_ < 0x10000 &&
                        x.addr - 0x2000'0000 < 0x20000 && multiple;
  if ((v8_ || m7_burst) && (x.count > 1 || multiple) && is_data(x.after) &&
      !(x.after == After::Pop && (x.registers >> 15) != 0)) {
    // A following independent operation can overlap the final data phase.
    const Addr last = x.addr + (x.count - 1U) * 4U;
    unsigned reg = kNoRegister;
    if (x.after == After::LoadDual) {
      reg = x.registers >> 4;
    } else if ((x.after == After::LoadMultiple || x.after == After::Pop) &&
               (x.registers & 0x7FFF) != 0) {
      reg = 31U - static_cast<unsigned>(std::countl_zero(x.registers & 0x7FFFU));
    }
    m4_accessed(x.write, last, reg);
  } else if (v7_ && x.count == 1) {  // A single load or store that the next may overlap.
    if (x.after == After::Store || x.after == After::FpLoad) {
      m4_accessed(x.after == After::Store, x.addr, kNoRegister);
    } else if (x.after == After::Load && x.registers != 15) {
      m4_accessed(false, x.addr, x.registers);
    }
  }
  switch (x.after) {
    case After::Store:
    case After::StoreMultiple:
      break;
    case After::Load:
    case After::Table: {
      std::uint32_t data = x.data[0];
      auto size = static_cast<std::uint32_t>(x.size);
      if (x.count > 1) {  // Unaligned, so made of bytes.
        data = 0;
        for (unsigned i = 0; i < x.count; ++i) data |= (x.data[i] & 0xFF) << (8 * i);
        size = x.count;
      }
      if (x.after == After::Table) {
        loaded(15, data, size, false, kTable);
      } else if (x.sign || x.registers == 15 || x.registers == kSp) {
        loaded(x.registers, data, size, x.sign, 0);
      } else {
        regs_[x.registers] = data;
      }
      break;
    }
    case After::LoadDual:
      regs_[x.registers & 0xF] = x.data[0];
      regs_[x.registers >> 4] = x.data[1];
      break;
    case After::FpLoad:
      std::copy_n(x.data.begin(), x.count, s_.begin() + x.registers);
      break;
    case After::LazyStack:
      lazy_fpccr() &= ~kFpccrLspact;
      fp_saved(x.count > 17);
      break;
    case After::BitBandLoad:
      loaded(x.registers, x.data[0] >> x.bit & 1, 4, false, 0);
      break;
    case After::BitBandStore: {
      const std::uint32_t value = (x.data[0] & ~(1U << x.bit)) | (x.registers << x.bit);
      const AccessSize size = x.size;
      begin(After::Store, x.addr, 1, true);
      x.size = size;
      x.data[0] = value;
      return;
    }
    case After::LoadMultiple:
    case After::Pop: {
      unsigned i = 0;
      for (std::uint32_t list = x.registers & 0x7FFF; list != 0; list &= list - 1) {
        regs_[static_cast<std::size_t>(std::countr_zero(list))] = x.data[i++];
      }
      if ((x.registers >> 15) != 0) {
        m7_loaded_return_ = config_.type == CoreType::CortexM7;
        branch_exchange(x.data[i]);
      }
      break;
    }
    case After::Fetch:
      if (x.count == 1 && is_wide(x.data[0])) {
        // Go back for the second half.
        const std::uint32_t first = x.data[0];
        begin(After::Fetch, x.addr, 2, false);
        x.size = AccessSize::Half;
        x.index = 1;
        x.data[0] = first;
        return;
      }
      if (security_ && !secure_) {
        const Attribution a = attribute(x.addr);
        if (a.security == Security::NonSecureCallable) {
          if (x.count == 2 && x.data[0] == 0xE97F && x.data[1] == 0xE97F && itstate_ == 0 &&
              thumb_) {
            regs_[kLr] &= ~1U;
            switch_state(true);
            fetch_low_ = a.low;
            fetch_high_ = a.high;
            if (mpu_.enabled() && !fetch_permitted()) {
              instruction_ = pc_;
              instruction_it_ = itstate_;
              raise(Fault::InstructionAccess);
              return;
            }
          } else {
            instruction_ = pc_;
            instruction_it_ = itstate_;
            raise(Fault::InvalidEntry);
            return;
          }
        }
      }
      uncached_op_ = decode(x.data[0], x.data[1]);
      uncached_ready_ = true;
      break;
    case After::Reset:
      regs_[kSp] = x.data[0] & ~3U;
      pc_ = x.data[1] & ~1U;
      thumb_ = (x.data[1] & 1) != 0;
      attention_ = true;
      break;
    case After::Stack: {
      regs_[kSp] = x.stacking_fault == Failure::StackLimit ? x.written : x.addr;
      const bool fp_frame = (x.registers & 1) != 0;
      // Record stacking faults in the state whose stack failed, before switching to the target.
      if (x.stacking_fault != Failure::None) {
        const Fault cause = x.stacking_fault == Failure::Mpu          ? Fault::StackAccess
                            : x.stacking_fault == Failure::StackLimit ? Fault::StackOverflow
                            : x.stacking_fault == Failure::Security   ? Fault::AttributionViolation
                                                                      : Fault::StackBus;
        notify_fault(cause, x.addr);
        if (v7_) {
          const unsigned fault = record(cause, 0);
          take_fault(fault);
        } else {
          nvic_.pend(exception::kHardFault, t_ - 1);
        }
      }
      if (v8_) {
        const bool to_secure = targets_secure(entering_);
        regs_[kLr] = exc_return(fp_frame, secure_, to_secure, true);
        if ((x.registers & 2) != 0) {
          // The additional state context is on the Secure stack: Non-secure code sees none of
          // the registers, as on the MCXN947.
          std::fill_n(regs_.begin(), 13, 0U);
        }
        switch_state(to_secure);
      } else {
        const bool process = process_stack_;
        regs_[kLr] = (handler_mode() ? kReturnHandler
                      : process      ? kReturnThreadProcess
                                     : kReturnThreadMain) &
                     ~(fp_frame ? kReturnBasicFrame : 0);
      }
      spsel_ = false;  // The state the exception is taken in.
      select_stack(false);
      // On the Cortex-M33, the vector fetched is chosen with the fault pending, so at the same
      // priority the fault's lower number wins, as measured on an MCXN947.
      fetch_vector(v8_ && x.stacking_fault != Failure::None ? t_ : t_ - 1);
      break;
    }
    case After::Vector: {
      sync_systick();
      const unsigned late = nvic_.next(execution_priority(), t_);
      if (late != 0 && nvic_.level(late) < nvic_.level(entering_) &&
          targets_secure(late) == targets_secure(entering_)) {
        entering_ = late;
        t_ += kRefetchDelay;
        begin(After::Vector, vtor_ + exception::visible(entering_) * 4, 1, false);
        break;
      }
      ipsr_ = entering_;
      nvic_.activate(entering_);
      event_ = true;
      pc_ = x.data[0] & ~1U;
      thumb_ = (x.data[0] & 1) != 0;
      const bool idle = !m33_short_entry_ && !m7_interrupt_;
      if (idle) t_ += kVectorExtra;
      if (config_.type == CoreType::CortexM7) m7_entered();
      update_next_interrupt();
      if (idle) refill(kExceptionRefill);
      m33_short_entry_ = m7_interrupt_ = false;
      attention_ = true;
      if (stepping_) stop_next_ = true;
      break;
    }
    case After::Unstack: {
      const std::uint32_t status = x.data[7];
      const bool to_handler = (x.registers & 8) == 0;
      const bool fp_frame = (x.registers & kReturnBasicFrame) == 0;
      // A Secure frame with FPCCR.TS has room for S16 to S31 after the reserved word.
      const std::uint32_t fp_size = !fp_frame ? 0 : fp_high_saved() ? 0x88 : 0x48;
      const std::uint32_t sp = (x.addr + 0x20 + fp_size) | ((status & kXpsrAligned) != 0 ? 4U : 0U);
      if (fp_frame) {
        if (x.count > 8) {
          std::copy_n(x.data.begin() + 8, 16, s_.begin());
          fpscr_ = x.data[24] & kFpscrWritable;
          if (x.count > 25) std::copy_n(x.data.begin() + 26, 16, s_.begin() + 16);
        } else {
          lazy_fpccr() &= ~kFpccrLspact;  // Never saved, so still in the registers.
        }
      }
      if (config_.fpu) fpca_ = fp_frame;
      sfpa_ = config_.fpu && secure_ && (status & kRetpsrSfpa) != 0;
      ipsr_ = status & (v7_ ? 0x1FFU : 0x3FU);
      if (security_) ipsr_ = exception::instance(ipsr_, secure_);
      if (v7_) {
        itstate_ = static_cast<std::uint8_t>((status >> 25 & 3) | (status >> 10 & 0x3F) << 2);
      }
      spsel_ = (x.registers & 4) != 0;
      select_stack(spsel_);
      regs_[kSp] = sp;
      std::copy_n(x.data.begin(), 4, regs_.begin());
      regs_[12] = x.data[4];
      regs_[kLr] = x.data[5];
      pc_ = x.data[6] & ~1U;
      set_apsr(status);
      thumb_ = (status & kXpsrThumb) != 0;
      event_ = true;
      attention_ = true;
      if (to_handler != (ipsr_ != 0)) {  // The frame does not match where we returned to.
        ipsr_ = 0;
        instruction_ = pc_;
        instruction_it_ = itstate_;
        raise(Fault::InvalidPc);
      } else {
        update_next_interrupt();
        if (config_.type == CoreType::CortexM7) {
          const unsigned code = m7_code_line(pc_);
          const bool far_code = !m7_tightly_coupled(pc_) && code != m7::Lines::kHits;
          const Cycle cycles = m7_resuming(x.addr, x.count > 8, fp_frame, code);
          // A return that was loaded starts as the word arrives. Time cannot go back for that, so
          // the cycle comes off here.
          // With the frame in the data cache it is quicker still.
          const Cycle early = !m7_loaded_return_ ? 0 : m7_frame_cached_ ? 3 : 1;
          t_ += cycles - std::min(cycles, early);
          // The line that it returns to. What a frame in AXI SRAM or a floating-point one takes was
          // measured with this in it.
          if (m7_pipeline_ != nullptr && x.count <= 8 &&
              (m7_tightly_coupled(x.addr) || m7_frame_cached_) && far_code)
            t_ += m7_pipeline_->fetches(t_ - kM7ReturnRead - m7_slow(slow_bus::kReturnRead), true,
                                        false);
        }
        refill(kExceptionRefill);
        attention_ = true;
      }
      break;
    }
    case After::UnstackExtra: {
      // The integrity signature, then R4 to R11. The second word is not used.
      const std::uint32_t value = x.registers;
      const std::uint32_t signature =
          (value & kReturnBasicFrame) != 0 ? 0xFEFA'125BU : 0xFEFA'125AU;
      if (x.data[0] != signature) {
        instruction_ = pc_;
        instruction_it_ = itstate_;
        raise(Fault::InvalidIntegrity);
        break;
      }
      std::copy_n(x.data.begin() + 2, 8, regs_.begin() + 4);
      const bool fp_state = (value & kReturnBasicFrame) == 0 && (lazy_fpccr() & kFpccrLspact) == 0;
      begin(After::Unstack, x.addr + 0x28, !fp_state ? 8 : fp_high_saved() ? 42 : 25, false);
      transfer_.registers = value;
      break;
    }
    case After::StackExtra: {
      // Before a tail-chain from a Secure handler to a Non-secure one.
      (x.registers != 0 ? other_sp_ : regs_[kSp]) = x.addr;
      std::fill_n(regs_.begin(), 13, 0U);
      switch_state(false);
      begin(After::Vector, vtor_ + exception::visible(entering_) * 4, 1, false);
      break;
    }
    case After::NonSecureCall:
      regs_[kSp] = x.addr;
      regs_[kLr] = kFunctionReturn;
      if (handler_mode()) ipsr_ = 1;
      sfpa_ = false;
      switch_state(false);
      pc_ = x.registers & ~1U;
      thumb_ = true;
      refill(kBranchExtra);
      break;
    case After::FunctionReturn: {
      // A call from Thread mode returns to Thread mode, and one from Handler mode, which left
      // IPSR at 1, to Handler mode.
      const std::uint32_t target = x.data[0];
      const std::uint32_t status = x.data[1];
      const unsigned number = status & 0x1FF;
      if ((ipsr_ == 0) != (number == 0) || (ipsr_ != 0 && ipsr_ != 1)) {
        instruction_ = pc_;
        instruction_it_ = itstate_;
        raise(Fault::InvalidPc);
        break;
      }
      regs_[kSp] = x.addr + 8;
      ipsr_ = number;
      sfpa_ = config_.fpu && (status & kRetpsrSfpa) != 0;
      pc_ = target & ~1U;
      thumb_ = (target & 1) != 0;
      attention_ = true;
      refill(kBranchExtra);
      break;
    }
    case After::LazyLoad:
      std::copy_n(x.data.begin(), 16, s_.begin());
      fpscr_ = x.data[16] & kFpscrWritable;
      if (x.count > 17) std::copy_n(x.data.begin() + 18, 16, s_.begin() + 16);
      if (security_ && secure_) fpccr_ |= kFpccrSecure;
      break;
    case After::LazyStore:
      fpca_ = false;
      fp_saved(x.count > 17);
      break;
  }
}

// --- Exceptions ---

// With the Security extension, the masks of both states apply. Non-secure FAULTMASK raises the
// priority only as far as Non-secure exceptions can go, unless AIRCR.BFHFNMINS.
int Cpu::execution_priority() const {
  int priority = nvic_.active_priority();
  const auto mask = [&](bool primask, std::uint8_t basepri, bool faultmask, bool non_secure) {
    if (basepri != 0) priority = std::min(priority, nvic_.mask_level(basepri, non_secure));
    if (primask) priority = std::min(priority, nvic_.mask_level(0, non_secure));
    if (faultmask) {
      priority = std::min(priority, non_secure && !bfhfnmins_ ? nvic_.mask_level(0, true) : -1);
    }
  };
  mask(primask_, basepri_, faultmask_, security_ && !secure_);
  if (security_) mask(other_.primask, other_.basepri, other_.faultmask, secure_);
  return priority;
}

// Brings the timer up to date, and works out when the next interrupt will be taken.
void Cpu::update_next_interrupt() {
  attention_ = stop_next_ || (m7_cached_ && !m7_careful_);
  sync_systick();
  const int priority = execution_priority();
  next_interrupt_ = nvic_.next_ready(priority);
  if (nvic_.group_level(exception::kSysTick) < priority) {
    const Cycle timer = systick_.next_interrupt();
    if (timer != kNever) {
      next_interrupt_ =
          std::min(next_interrupt_, timer + kTimerRecognitionDelay + m7_recognition());
    }
  }
  if (security_ && nvic_.group_level(exception::kSysTick + exception::kNonSecure) < priority) {
    const Cycle timer = systick_ns_.next_interrupt();
    if (timer != kNever) {
      next_interrupt_ = std::min(next_interrupt_, timer + kTimerRecognitionDelay);
    }
  }
  next_interrupt_ = std::max(next_interrupt_, unmasked_at_);
}

// Whether WFE has an event to consume.
bool Cpu::has_event() {
  if (event_at_ <= t_) {
    event_ = true;
    event_at_ = kNever;
  }
  return event_;
}

// The second cycle of WFI and WFE. If an interrupt is already pending, the core does not
// sleep, but it does wait until the interrupt is ready.
bool Cpu::wait_for_pending(int priority) {
  sync_systick();
  ++t_;
  const Cycle ready = nvic_.next_ready(priority);
  if (ready == kNever) return false;
  const bool taken = nvic_.next(execution_priority()) != 0;
  if (ready > t_) t_ = ready + (taken ? 0 : kMaskedWakeExtra - kWakeExtra);
  attention_ = true;
  return true;
}

// Spends cycles refilling the pipeline after a branch. An interrupt cuts this short.
// The target is fetched in the last of these cycles.
void Cpu::refill(Cycle cycles) {
  if (cycles == 0) return;
  if (fetches_take_time_ && t_ + cycles <= next_interrupt_) {
    t_ += cycles - 1;
    refill_fetch_ = true;
    return;
  }
  t_ = std::min(t_ + cycles, std::max(t_, next_interrupt_));
}

// Spends cycles at the end of an instruction that discards what follows it, and fetches again.
void Cpu::refetch(Cycle cycles) {
  t_ += cycles;
  if (fetches_take_time_) {
    --t_;
    refill_fetch_ = true;
  }
}

void Cpu::sync_systick(Cycle now) {
  const Cycle zero = systick_.next_interrupt();
  if (systick_.update(now)) {
    nvic_.pend(exception::kSysTick, zero + kTimerRecognitionDelay + m7_recognition());
    attention_ = true;
    if (send_event_on_pend_) event_ = true;
  }
  if (!security_) return;
  const Cycle ns_zero = systick_ns_.next_interrupt();
  if (systick_ns_.update(now)) {
    nvic_.pend(exception::kSysTick + exception::kNonSecure, ns_zero + kTimerRecognitionDelay);
    attention_ = true;
    if (send_event_on_pend_) event_ = true;
  }
}

// Starts handling the most urgent pending exception, if it can preempt.
bool Cpu::take_pending() {
  const unsigned number = nvic_.next(execution_priority(), t_);
  if (number == 0) return false;
  entering_ = number;
  // No instruction is being run: a hook called during entry sees the one interrupted.
  instruction_ = pc_;
  instruction_it_ = itstate_;
  enter(pc_);
  return true;
}

void Cpu::enter(std::uint32_t return_address) {
  uncached_ready_ = fetched_ahead_ = false;  // Any instruction already fetched will not run now.
  hooked_at_ = kNowhere;
  if (exception_hook_) exception_hook_(entering_, t_);
  const std::uint32_t sp = regs_[kSp];
  // Account for the measured three-cycle difference in the non-bus cycles of
  // entry. The eight frame stores and the vector read still use the bus.
  m33_short_entry_ = m33_short_entry_ && t_ == m33_pendsv_at_ &&
                     exception::visible(entering_) == exception::kPendSv;
  const unsigned entering = exception::visible(entering_);
  m7_interrupt_ = config_.type == CoreType::CortexM7 &&
                  (entering >= exception::kPendSv || entering == exception::kNmi);
  // CCR.STKALIGN, always set on the M0+, pads the frame to 8 bytes.
  const bool align = (ccr_ & 0x200) != 0;
  // With floating-point state, the frame has room for S0 to S15 and FPSCR. They are saved
  // now, or later if they are used. The Cortex-M4 saves them later only if FPCCR has both
  // LSPEN and ASPEN: measured on an nRF52840, where LSPEN alone saves them now. The
  // Cortex-M33 needs only LSPEN, as measured on an MCXN947.
  const bool fp_frame = fpca_;
  const std::uint32_t lazy_bits = v8_ ? kFpccrLspen : kFpccrLspen | kFpccrAspen;
  const bool lazy = fp_frame && (fpccr_ & lazy_bits) == lazy_bits;
  // From Secure state with FPCCR.TS, S16 to S31 go after the reserved word, and are cleared
  // too, as on the MCXN947: for a Secure handler as for a Non-secure one.
  // Deferred preservation moves only the basic frame.
  const bool high = fp_frame && fp_high_saved();
  // From Secure state to a Non-secure handler, the additional state context goes below the
  // frame: the integrity signature, a word left as it was, and R4 to R11.
  const bool additional = security_ && secure_ && !targets_secure(entering_);
  const unsigned extra = additional ? 10 : 0;
  const Addr frame = (sp -
                      (!fp_frame ? 0x20
                       : high    ? 0xA8
                                 : 0x68) -
                      extra * 4) &
                     (align ? ~7U : ~3U);
  if (config_.type == CoreType::CortexM7) {
    m7_entry_ = fp_frame && !lazy ? M7Entry::Eager : M7Entry::Basic;
    // Writing floating-point state elsewhere than to DTCM, a word at a time, takes these up.
    const bool slow = m7_entry_ == M7Entry::Eager && !m7_tightly_coupled(frame) &&
                      !(m7_data_on_ && m7::in_lines(frame) && m7_cacheable(frame).reads);
    if (!m7_interrupt_ && !slow) t_ += kEntryDelay + kM7EntryDelay;
  } else if (!m33_short_entry_) {
    t_ += kEntryDelay;
  }
  begin(After::Stack, frame + extra * 4, !fp_frame || lazy ? 8 : high ? 42 : 25, true);
  std::copy_n(regs_.begin(), 4, transfer_.data.begin());
  transfer_.data[4] = regs_[12];
  transfer_.data[5] = regs_[kLr];
  transfer_.data[6] = return_address;
  transfer_.data[7] =
      xpsr() | (align && (sp & 4) != 0 ? kXpsrAligned : 0) | (secure_ && sfpa_ ? kRetpsrSfpa : 0);
  // Armv8-M stacks nothing below the stack limit. The MCXN947 writes xPSR, then the return
  // address, then R0, stopping at the first word below the limit: so only those two can be
  // written. The stack pointer goes to the limit, and a UsageFault (STKOF) follows.
  const std::uint32_t limit = process_stack_ ? psplim_ : msplim_;
  if (v8_ && frame < limit && !ignores_stack_limit()) {
    const Addr basic = frame + extra * 4;
    const unsigned first = basic + 24 >= limit ? 6 : basic + 28 >= limit ? 7 : 8;
    std::copy_n(transfer_.data.begin() + first, 8 - first, transfer_.data.begin());
    transfer_.addr = basic + first * 4;
    transfer_.count = static_cast<std::uint8_t>(8 - first);
    transfer_.stacking_fault = Failure::StackLimit;
    transfer_.written = limit;
  }
  transfer_.registers = fp_frame ? 1 : 0;
  if (lazy) {
    const Addr fpcar = frame + extra * 4 + 0x20;
    save_late(fpcar, fpcar < limit && !ignores_stack_limit());
  } else if (fp_frame) {
    std::copy_n(s_.begin(), 16, transfer_.data.begin() + 8);
    transfer_.data[24] = fpscr_;
    if (high && transfer_.stacking_fault == Failure::None) {
      transfer_.skip = 1ULL << 25;  // The reserved word.
      std::copy_n(s_.begin() + 16, 16, transfer_.data.begin() + 26);
    }
    fp_saved(high);
  }
  if (additional) {
    transfer_.registers |= 2;
    if (transfer_.stacking_fault == Failure::None) {
      std::copy_backward(transfer_.data.begin(), transfer_.data.begin() + transfer_.count,
                         transfer_.data.begin() + transfer_.count + extra);
      transfer_.data[0] = fp_frame ? 0xFEFA'125AU : 0xFEFA'125BU;
      std::copy_n(regs_.begin() + 4, 8, transfer_.data.begin() + 2);
      transfer_.addr = frame;
      transfer_.count = static_cast<std::uint8_t>(transfer_.count + extra);
      transfer_.skip = transfer_.skip << extra | 2;  // And the word after the signature.
    }
  }
  fpca_ = sfpa_ = false;
  itstate_ = 0;
  exclusive_ = false;
}

void Cpu::save_late(Addr fpcar, bool below_limit) {
  const auto ready = [&](unsigned number) {
    const unsigned instance = fault_instance(number);
    return nvic_.enabled(instance) && nvic_.group_level(instance) < execution_priority();
  };
  fpcar_ = fpcar;
  // Armv8-M adds S, the context's security state, readiness for SecureFault (SFRDY) and
  // UsageFault, and SPLIMVIOL: the space for the state is below the stack limit, so it will
  // not be saved. Measured on an MCXN947.
  const std::uint32_t v8_bits =
      !v8_ ? 0
           : (ready(exception::kUsageFault) ? kFpccrUfrdy : 0) |
                 (security_ && ready(exception::kSecureFault) ? kFpccrSfrdy : 0) |
                 (below_limit ? kFpccrSplimviol : 0);
  fpccr_ = (fpccr_ & ~(kFpccrUser | kFpccrSecure | kFpccrThread | kFpccrHfrdy | kFpccrMmrdy |
                       kFpccrBfrdy | (v8_ ? kFpccrUfrdy | kFpccrSplimviol | kFpccrSfrdy : 0))) |
           v8_bits | kFpccrLspact | (secure_ ? kFpccrSecure : 0) | (privileged() ? 0 : kFpccrUser) |
           (handler_mode() ? 0 : kFpccrThread) | (execution_priority() > -1 ? kFpccrHfrdy : 0) |
           (ready(exception::kMemManage) ? kFpccrMmrdy : 0) |
           (ready(exception::kBusFault) ? kFpccrBfrdy : 0);
}

// Fetches the vector of the most urgent exception that is ready by the given cycle. That may
// have arrived during stacking.
void Cpu::fetch_vector(Cycle by) {
  sync_systick();
  const unsigned number = nvic_.next(execution_priority(), by);
  if (number != 0) {
    if (targets_secure(number) == targets_secure(entering_)) {
      entering_ = number;
    } else if (security_ && targets_secure(number) && !targets_secure(entering_) &&
               exception::visible(number) == exception::kHardFault) {
      // A Secure stacking fault escalated to Secure HardFault must preempt a Non-secure entry.
      entering_ = number;
      switch_state(true);
      spsel_ = false;
      select_stack(false);
    }
  }
  begin(After::Vector, vtor_ + exception::visible(entering_) * 4, 1, false);
}

// Goes straight to another handler. The frame stays where it is.
void Cpu::tail_chain(unsigned number, std::uint32_t return_value, Cycle at) {
  entering_ = number;
  fpca_ = sfpa_ = false;
  t_ = at;
  const bool stacking = tail_chain_state(number, return_value);
  regs_[kLr] = return_value;
  if (stacking) return;
  m7_entry_ = M7Entry::TailChain;
  m7_loaded_return_ = false;
  begin(After::Vector, vtor_ + exception::visible(number) * 4, 1, false);
}

// Gives up on restoring registers if an interrupt will be ready by the given cycle.
bool Cpu::abandon_return(Cycle by) {
  if (attention_) update_next_interrupt();
  if (next_interrupt_ > by) return false;
  const Cycle ready = next_interrupt_;
  const Cycle now = t_;
  t_ = std::max(t_, ready);
  sync_systick();
  const unsigned number = nvic_.next(execution_priority(), ready);
  if (number == 0) {
    t_ = now;
    return false;
  }
  attention_ = true;
  // Not before the word that has just arrived, if that was slow.
  tail_chain(number, transfer_.registers, std::max(ready + kLateTailChainDelay, now));
  return true;
}

// What the instruction cache has of the line at `addr`, which is read now.
unsigned Cpu::m7_code_line(Addr addr) {
  if (!m7_instructions_on_ || (!m7::in_lines(addr) && !m7_timed_flash(addr)))
    return m7::Lines::kNotCached;
  return m7_instructions_->look(addr, false, [this](Addr at) { return m7_cacheable(at); });
}

// Whether the code that runs at `addr` takes as long as in tightly coupled memory.
bool Cpu::m7_code_near(Addr addr) const {
  return m7_tightly_coupled(addr) ||
         (m7_instructions_on_ && (m7::in_lines(addr) || m7_timed_flash(addr)) &&
          m7_cacheable(addr).reads);
}

// The handler's first instruction comes later if its vector or it is not in tightly coupled memory.
void Cpu::m7_entered() {
  const unsigned vector = m7_code_line(vtor_ + ipsr_ * 4);
  const unsigned code = m7_code_line(pc_);
  const bool far_vector = !m7_tightly_coupled(vtor_) && vector != m7::Lines::kHits;
  const bool far_code = !m7_tightly_coupled(pc_) && code != m7::Lines::kHits;
  std::optional<unsigned> missing;  // Lines of a frame that is cached.
  if (m7_entry_ != M7Entry::TailChain) {
    m7_frame_at_ = t_ + (m7_interrupt_ ? 0 : kExceptionRefill) + kM7FrameWritten;
    const Addr frame = regs_[kSp];
    if (m7_pipeline_ != nullptr) {
      const bool floating = (regs_[kLr] & kReturnBasicFrame) == 0;
      if (m7_data_on_ && m7::in_lines(frame)) {
        const std::uint8_t size = m7_entry_ == M7Entry::Eager ? 104 : 32;
        Cycle wait = 0;
        missing = m7_data_->stacked(
            frame, size, std::max(m7_frame_at_ - kM7Stacked, m7_pipeline_->cycle()),
            [this](Addr at) { return m7_cacheable(at); }, wait);
        // One with floating-point state takes long enough to hide that, and a cycle less.
        if (m7_entry_ == M7Entry::Eager && missing) {
          --t_;
          --m7_frame_at_;
        } else if (m7_entry_ == M7Entry::Basic) {
          t_ += wait;
          m7_frame_at_ += wait;
        }
      }
      const bool shared = m7::in_lines(frame) && !missing;
      const Addr before = frame + (floating ? 104 : 32);
      const bool at_end = m7::place_of(before) != m7::place_of(frame);
      m7_pipeline_->entered(
          m7_frame_at_ - kM7Stacked,
          {.nearby = !shared && !missing, .at_end = at_end, .floating = floating});
      if (shared && m7_entry_ == M7Entry::Basic)
        m7_pipeline_->stacked({.addr = frame, .size = 32, .write = true, .multiple = true},
                              m7_frame_at_ - kM7Stacked);
      // Without room for floating-point state it can be read back a cycle sooner, if not from AXI.
      if (!floating && !shared) --m7_frame_at_;
    }
  }
  if (m7_entry_ == M7Entry::Eager) return;
  const bool from_far_code = !m7_code_near(instruction_);
  // The lines after the code's are being read, and flash is only read after them, or AXI SRAM if
  // they come from flash.
  Cycle ahead = 0;
  Cycle vector_took = 0;
  if (m7_pipeline_ != nullptr && (far_vector || far_code) && config_.flash_wait_states >= 0 &&
      m7_entry_ != M7Entry::TailChain && !m7_tightly_coupled(instruction_)) {
    unsigned lines = 2;
    if (m7_instructions_on_) {
      for (lines = 0; lines < 2 && !m7_instructions_->has(instruction_ + 32 * (lines + 1));)
        ++lines;
    }
    ahead = m7_pipeline_->reading(t_ - kM7VectorRead, lines, m7_instructions_on_ && lines != 0);
  }
  const auto waits = [&](Addr addr, Cycle before) {
    if (!m7_timed_flash(addr) && !m7_timed_flash(instruction_)) return;
    const Cycle at = t_ - (far_vector ? kM7VectorRead + vector_took : before);
    if (ahead > at) t_ += ahead - at;
    ahead = 0;
  };
  const auto reads = [&](Addr addr, Cycle before, bool last) {
    waits(addr, before);
    if (m7_timed_flash(addr)) {
      // The line read last may be a vector's. After a handler's the next has been read.
      const bool there = before == kM7VectorRead && addr >> 5 == m7_flash_line_;
      t_ += kM7ReadExtra - 1 + m7_slow(slow_bus::kRead) +
            (there ? 0 : config_.bus_divider * static_cast<Cycle>(config_.flash_wait_states));
      m7_flash_line_ = addr >> 5;
      return;
    }
    if (m7_pipeline_ != nullptr)
      t_ += m7_pipeline_->fetches(t_ - before - m7_slow(slow_bus::kReadAt), last, from_far_code);
    t_ += kM7ReadExtra + m7_slow(slow_bus::kRead) +
          (from_far_code && before == kM7VectorRead ? m7_slow(slow_bus::kVectorAfterCode) : 0);
  };
  const Cycle before = t_;
  if (far_vector) reads(vtor_ + ipsr_ * 4, kM7VectorRead, !far_code || m7_timed_flash(pc_));
  vector_took = t_ - before;
  if (far_code) reads(pc_, kM7HandlerRead, true);
  if (vector != m7::Lines::kNotCached && code != m7::Lines::kNotCached) {
    const bool floating = (regs_[kLr] & kReturnBasicFrame) == 0;
    if (far_vector && far_code) {
      t_ += kM7BothMiss + m7_slow(slow_bus::kBothMiss);
      if (missing && m7::in_lines(pc_) &&
          (config_.bus_divider == 1 || m7_tightly_coupled(instruction_)))
        t_ += *missing == 0   ? 0
              : *missing == 1 ? kM7FrameFills + m7_slow(slow_bus::kFrameFills)
                              : kM7FrameFillsTwo + m7_slow(slow_bus::kFrameFillsTwo);
    }
    if (m7_entry_ == M7Entry::TailChain || !floating) --t_;
  } else if (m7_entry_ == M7Entry::TailChain && far_vector && far_code) {
    --t_;
  }
  // Lines of the frame go ahead of the handler's first line.
  if (config_.bus_divider != 1 && missing && *missing != 0 && far_code && m7::in_lines(pc_)) {
    if (m7_instructions_on_ ? !m7_tightly_coupled(instruction_) : far_vector)
      t_ += static_cast<Cycle>(*missing) * slow_bus::kFrameLine -
            (m7_instructions_on_ ? 0 : slow_bus::kFrameUncached);
  }
}

// From the end of reading the frame at `frame` to the code it returns to.
Cycle Cpu::m7_resuming(Addr frame, bool eager, bool fp_frame, unsigned code) const {
  const bool far_code = !m7_tightly_coupled(pc_) && code != m7::Lines::kHits;
  // How much longer a line of code takes from flash than from AXI SRAM.
  const Cycle longer =
      far_code && m7_timed_flash(pc_)
          ? config_.bus_divider * (static_cast<Cycle>(config_.flash_wait_states) - 1)
          : 0;
  if (m7_tightly_coupled(frame) || m7_frame_cached_) {
    Cycle reads = longer;
    if (m7_frame_cached_ && m7_frame_missing_ != 0) {
      reads += kM7FrameMisses + m7_slow(slow_bus::kFrameMisses) +
               (kM7FrameMissesMore + m7_slow(slow_bus::kFrameMissesMore)) *
                   (m7_frame_missing_ - 1) * (far_code ? 2 : 1);
    }
    if (eager) return reads;
    // One with room for floating-point state never saved is a cycle quicker, or slower to ITCM.
    // Code that is cached comes a cycle later or earlier than from there.
    if (code == m7::Lines::kHits) return reads + (fp_frame ? 3 : 4);
    return reads +
           (far_code ? (fp_frame ? 7 : 8) + m7_slow(slow_bus::kReturnCode) : (fp_frame ? 4 : 3));
  }
  Cycle cycles = eager ? kM7FpFrameExtra + m7_slow(slow_bus::kFpFrame)
                       : kM7FrameExtra + m7_slow(slow_bus::kFrame);
  const unsigned at = (frame & 31) / 8;  // The doubleword of its line that the frame starts at.
  if (eager && at == 0) cycles += kM7WholeLineExtra + m7_slow(slow_bus::kWholeLine);
  if (!eager) cycles += m7_unstacking_;
  if (far_code && m7_timed_flash(pc_)) {
    cycles += longer + 3 + m7_slow(slow_bus::kReturnFlash);  // It is read beside the frame.
  } else if (far_code) {
    cycles += (eager ? 3 : 4) + m7_slow(slow_bus::kReturnFar) +
              (at == 0 ? 2 : 3 - at) * config_.bus_divider;
  }
  // The handler's last, if that is read from there too.
  if (!eager && !m7_code_near(instruction_) && !m7_timed_flash(instruction_))
    cycles -= 1 + m7_slow(slow_bus::kFromFar);
  return cycles;
}

void Cpu::exception_return(std::uint32_t value) {
  // Bit 4 clear means a frame with floating-point state. Without the Security extension,
  // Armv8-M's ES and S must be clear, and are set here to compare with Armv7-M's values.
  std::uint32_t kind = value | kReturnBasicFrame;
  // The exception that returns. With the Security extension, ES says which state's it is.
  unsigned returning = ipsr_;
  bool es = true;
  if (security_) {
    // Non-secure code cannot return from a Secure exception. Secure code can return from a
    // Non-secure one, as FreeRTOS's TrustZone port does when a Non-secure SVC handler
    // branches to a Secure function with EXC_RETURN in LR, on the MCXN947 too. S and DCRS say
    // where the frame is and what it holds, which restore() follows.
    es = (value & 1) != 0;
    if ((value >> 7) == 0x1FF'FFFF && (value & 2) == 0 && es && !secure_) {
      raise(Fault::InvalidReturn, value);
      return;
    }
    if (es != targets_secure(ipsr_)) {
      raise(Fault::InvalidPc, value);
      return;
    }
    returning = exception::instance(exception::visible(ipsr_), es);
    kind = value | kReturnBasicFrame | kReturnSecure | 0x20U;
  } else if (v8_) {
    kind ^= kReturnSecure;
  }
  const bool known =
      (kind == kReturnHandler || kind == kReturnThreadMain || kind == kReturnThreadProcess) &&
      ((value & kReturnBasicFrame) != 0 || config_.fpu);
  if (!known) {
    raise(Fault::InvalidPc, value);
    return;
  }
  if (v7_) {
    // Returning to Thread mode from a nested handler needs CCR.NONBASETHRDENA.
    if (!nvic_.active(returning) ||
        (kind != kReturnHandler && nvic_.active_count() != 1 && (ccr_ & 1) == 0)) {
      raise(Fault::InvalidPc, value);
      return;
    }
    if (returning != exception::kNmi) {
      if (security_ && es != secure_) {
        other_.faultmask = false;
      } else {
        faultmask_ = false;
      }
    }
  }
  exclusive_ = false;
  sync_systick();
  const Cycle urgent = nvic_.next_ready(execution_priority());
  nvic_.deactivate(returning);
  const unsigned next = nvic_.next(execution_priority());
  if (next != 0) {
    tail_chain(next, value,
               urgent == kNever ? t_ + (v8_                                  ? kM33TailChainDelay
                                        : config_.type == CoreType::CortexM7 ? kM7TailChainDelay
                                        : v7_                                ? kM4TailChainDelay
                                                                             : kTailChainDelay)
                                : std::max(urgent, t_ + 1) + kLateTailChainDelay);
    return;
  }
  attention_ = true;
  if (sleep_on_exit_ && kind != kReturnHandler) {
    // Sleep without restoring the registers.
    const Cycle returned = t_++;
    sync_systick();
    if (const unsigned number = nvic_.next(execution_priority()); number != 0) {
      tail_chain(number, value, returned + kTailChainDelay);
      return;
    }
    ++t_;
    sleeping_return_ = value;
    phase_ = Phase::Sleeping;
    if (wait_for_pending(nvic_.active_priority())) wake_from_exit();
    return;
  }
  restore(value);
}

// Leaves a sleep that began as a handler returned.
void Cpu::wake_from_exit() {
  const std::uint32_t value = std::exchange(sleeping_return_, 0);
  const unsigned number = nvic_.next(execution_priority());
  if (number != 0) {
    tail_chain(number, value, t_ + kSleepingTailChainDelay);
  } else {
    restore(value);
  }
}

// Starts restoring the registers that exception entry saved.
void Cpu::restore(std::uint32_t value) {
  // With the Security extension, to the state whose stack the frame is on. The additional
  // state context is there too if a Non-secure handler, or one that tail-chained from one,
  // returns to Secure state.
  bool additional = false;
  // FPCCR.CLRONRET: a handler's own floating-point state is not left for code that had none,
  // as measured on an MCXN947. S16 to S31 stay.
  if (fpca_ && (fpccr_ & kFpccrClronret) != 0 && (value & kReturnBasicFrame) != 0) {
    std::fill_n(s_.begin(), 16, 0U);
    fpscr_ = 0;
  }
  if (security_) {
    const bool to_secure = (value & 0x40) != 0;
    additional = to_secure && ((value & 1) == 0 || (value & 0x20) == 0);
    switch_state(to_secure);
  }
  if (config_.type == CoreType::CortexM7 && t_ <= m7_frame_at_) {
    t_ = m7_frame_at_;
    m7_loaded_return_ = false;
  }
  const bool process = (value & 0xC) == 0xC;  // To Thread mode, on the process stack.
  // Floating-point state never saved is still in the registers.
  const bool fp_state = (value & kReturnBasicFrame) == 0 && (lazy_fpccr() & kFpccrLspact) == 0;
  const Addr sp = process ? other_sp_ : regs_[kSp];
  if (additional) {
    begin(After::UnstackExtra, sp, 10, false);
    transfer_.registers = value;
    return;
  }
  m7_unstacking_ = 0;
  m7_frame_cached_ = false;
  m7_frame_missing_ = 0;
  if (m7_data_on_ && m7::in_lines(sp)) {
    if (const auto missing =
            m7_data_->unstacks(sp, fp_state ? 100 : 32, std::max(t_, m7_pipeline_->cycle()),
                               [this](Addr at) { return m7_cacheable(at); })) {
      m7_frame_cached_ = true;
      m7_frame_missing_ = *missing;
    }
  }
  if (m7_pipeline_ != nullptr && !fp_state && m7::in_lines(sp) && !m7_frame_cached_) {
    // What still waits in the store buffer comes from there. If the code to return to does not,
    // the frame is read, and that takes longer if it goes on in the next line early.
    bool read = false;
    const Cycle wait = m7_pipeline_->unstacks({.addr = sp, .size = 32, .multiple = true}, t_,
                                              m7_code_near(instruction_), read);
    if (read)
      m7_unstacking_ =
          (kM7WholeLineExtra + m7_slow(slow_bus::kWholeLine)) * ((sp & 31) < 16 ? 1 : 2) +
          m7_slow(slow_bus::kUnstacked) + wait;
  }
  begin(After::Unstack, sp, !fp_state ? 8 : fp_high_saved() ? 42 : 25, false);
  transfer_.registers = value;
  transfer_.extra = v7_ ? 0 : kReturnExtra;
}

// Raises a HardFault for the current instruction.
void Cpu::fault() {
  pc_ = instruction_;
  itstate_ = instruction_it_;
  escalate();
}

// Raises a HardFault that returns to `pc_`.
void Cpu::escalate() {
  if (execution_priority() < 0) {
    enter_lockup();
    return;
  }
  nvic_.pend(exception::kHardFault, t_);
  attention_ = true;
}

void Cpu::enter_lockup() {
  phase_ = Phase::LockedUp;
  if (hooks_.lockup) {
    const bool prev = in_callback_;
    in_callback_ = true;
    hooks_.lockup();
    in_callback_ = prev;
  }
}

void Cpu::notify_fault(Fault cause, Addr addr) {
  if (!fault_hook_) return;
  const bool prev = in_callback_;
  in_callback_ = true;
  fault_hook_(cause, addr, instruction_, t_);
  in_callback_ = prev;
}

void Cpu::notify_system_access(Addr addr, std::uint32_t size, bool write, std::uint32_t value,
                               bool fault) {
  if (!system_hook_) return;  // Taken away by another callback of this access.
  const bool prev = in_callback_;
  in_callback_ = true;
  system_hook_(addr, size, write, value, fault, instruction_, t_);
  in_callback_ = prev;
}

// --- Execution ---

// Whether run() has to be `Careful`.
bool Cpu::needs_care() const {
  // Breakpoints are already marked at decode. Only stepping over one
  // requires tracking resume_at_ after each instruction.
  const bool passing = !breakpoints_.empty() && resume_at_ != kNowhere;
  return fetches_take_time_ || stepping_ || stop_next_ || passing || instruction_limit_ != kNever ||
         trace_ != nullptr;
}

Action Cpu::advance(Cycle now, Cycle horizon) {
  untouched_ = false;
  advance_start_ = now;
  t_ = std::max(t_, now);
  horizon_ = horizon;
  page_ = nullptr;  // Other masters may have written to it.
  if (!fetch_timing_known_) {
    fetch_timing_known_ = true;
    // Competing for the bus to fetch is measured only on the Cortex-M0+.
    fetches_take_time_ = memory_ != nullptr && memory_->fetches_take_time(!v7_);
  }
  const bool careful = needs_care();
  if (security_) {
    return careful ? run<true, true, true, true>(horizon) : run<false, true, true, true>(horizon);
  }
  if (v8_) {
    return careful ? run<true, true, false, true>(horizon) : run<false, true, false, true>(horizon);
  }
  if (config_.type == CoreType::CortexM7) {
    m7_careful_ = careful || m7_cached_;
    return m7_careful_ ? run<true, true, false, false, true>(horizon)
                       : run<false, true, false, false, true>(horizon);
  }
  if (v7_) {
    return careful ? run<true, true, false, false>(horizon)
                   : run<false, true, false, false>(horizon);
  }
  return careful ? run<true, false, false, false>(horizon)
                 : run<false, false, false, false>(horizon);
}

// What the Cortex-M4 overlaps, as measured on an nRF52840:
// - A single load or store takes an address phase and a data phase. The next one's address
//   phase can be in that data phase, if it uses the same bus (the private peripheral bus or
//   not) and its address does not come from what was loaded.
// - Any instruction that does not use memory can run in a store's data phase. After a load,
//   only NOP can.
// - A branch takes a cycle more if it lands on a 32-bit instruction at an odd halfword,
//   which takes two fetches, unless it was decoded early and the instruction before it took
//   long enough to fetch both.
[[gnu::always_inline]] inline void Cpu::m4_before(const Op& op) {
  const std::uint8_t pending = m4_pending_;
  m4_pending_ = 0;
  if ((pending & kM4CheckTarget) != 0 && (pc_ & 2) != 0 && is_wide_kind(op)) ++t_;
  if ((pending & kM4Accessed) == 0 || t_ != m4_access_end_) return;
  switch (m4::kind_of(op)) {
    case m4::Kind::Single:
      if (m4_access_loaded_ == kNoRegister || !m4::addresses_with(op, m4_access_loaded_)) {
        m4_pending_ = kM4Pipelining;
      }
      break;
    case m4::Kind::Nop:
      --t_;  // Taken back as it starts.
      break;
    case m4::Kind::Other:
      if (m4_access_stored_) --t_;
      break;
    case m4::Kind::Memory:
      break;
  }
}

// Where the instruction will read or write, before it runs.
static constexpr std::uint32_t bytes_of(std::uint32_t registers) {
  return static_cast<std::uint32_t>(std::popcount(registers)) * 4;
}

// What the load or store at `pc` accesses.
[[gnu::always_inline]] inline m7::Access Cpu::m7_access(const Op& op, const m7::Info& info,
                                                        Addr pc) {
  using K = OpKind;
  m7::Access x;
  if (info.memory) {
    Addr base = op.b == 15 ? (pc + 4) & ~3U : regs_[op.b & 15];
    x.write = info.kind == m7::Class::Store;
    x.multiple = info.kind == m7::Class::Dual;
    x.size = op.c & 7;
    switch (op.kind) {
      case K::Hint:
        x.addr = base + (op.a == kPreload ? op.imm : regs_[op.imm & 15] << (op.imm >> 8));
        x.size = 1;
        break;
      case K::LdrLiteral:
        base = (pc + 4) & ~3U;
        x.addr = base + op.imm;
        x.size = 4;
        break;
      case K::LoadReg:
      case K::LoadSignedReg:
      case K::StoreReg:
        x.addr = base + regs_[op.imm & 15];
        break;
      case K::LoadRegW:
      case K::StoreRegW:
        x.addr = base + (regs_[op.imm & 15] << (op.imm >> 8));
        break;
      case K::LoadImm:
      case K::StoreImm:
        x.addr = base + op.imm;
        break;
      case K::LoadDual:
      case K::StoreDual:
      case K::LoadW:
      case K::StoreW: {
        const bool dual = info.kind == m7::Class::Dual;
        const std::uint32_t offset = dual ? op.imm & 0xFFFF : op.imm;
        x.addr = (op.c & kIndex) == 0 ? base : (op.c & kAdd) != 0 ? base + offset : base - offset;
        if ((op.c & kWriteback) != 0) x.writeback = op.b;
        if (dual) {
          x.size = 8;
          x.multiple = false;
          x.write = op.kind == K::StoreDual;
          if (!x.write) x.loaded = static_cast<std::uint16_t>(1U << op.a | 1U << (op.imm >> 16));
        }
        break;
      }
      case K::Push:
        x.size = bytes_of(op.imm);
        base = regs_[kSp];
        x.addr = base - x.size;
        x.write = true;
        x.writeback = kSp;
        break;
      case K::Pop:
      case K::PopPc:
        x.size = bytes_of(op.imm) + (op.kind == K::PopPc && (op.imm >> 15) == 0 ? 4 : 0);
        x.addr = base = regs_[kSp];
        x.loaded = op.imm & 0x5FFF;
        x.writeback = kSp;
        break;
      case K::VLdr:
      case K::VStr:
        x.size = op.c * 4U;
        x.addr = base + op.imm;
        break;
      case K::VLdm:
      case K::VStm:
        x.size = op.imm * 4;
        x.write = op.kind == K::VStm;
        x.addr = (op.c & kDecrement) != 0 ? base - x.size : base;
        x.floating = true;
        if ((op.c & kWriteback) != 0) x.writeback = op.b;
        break;
      default:  // Multiple loads and stores.
        x.size = bytes_of(op.imm & 0xFFFF);
        x.write = op.kind == K::Stm || op.kind == K::StmW;
        x.addr = op.kind == K::StmW || op.kind == K::LdmW
                     ? ((op.c & kDecrement) != 0 ? base - x.size : base)
                     : base;
        if (!x.write) x.loaded = op.imm & 0x5FFF;
        if (op.kind == K::Stm ||
            ((op.kind == K::StmW || op.kind == K::LdmW) && (op.c & kWriteback) != 0) ||
            (op.kind == K::Ldm && (op.imm >> op.b & 1) == 0)) {
          x.writeback = op.b;
        }
        break;
    }
    x.elsewhere = m7::place_of(base) != m7::place_of(x.addr);
  }
  return x;
}

template <bool Careful>
[[gnu::always_inline]] inline void Cpu::m7_issue(const Op& op, const m7::Info& info) {
  if (t_ != m7_end_) {
    if (m7_waited()) return;  // It has issued. What is left of it is to run.
    if (!Careful || !m7_cached_) m7_pipeline_->restart(t_, pc_);
  }
  m7_address_ = pc_;
  m7_multiple_.kind = m7::Class::Other;
  if (Careful && m7_cached_) {
    m7_issue_cached(op, info);
    return;
  }
  if (info.memory) {
    m7_access_ = m7_access(op, info, pc_);
    // The bus takes one access at a time, so elsewhere none issues before it can start.
    Cycle earliest = t_ == m7_end_ && m7_measured(pc_) ? 0 : t_;
    if (op.kind == OpKind::VStr || op.kind == OpKind::VStm) [[unlikely]]
      earliest = std::max(earliest, m7_fp_stored(op));
    t_ = m7_pipeline_->issue(op, info, pc_, m7_access_, earliest);
    if (op.kind == OpKind::VLdr || op.kind == OpKind::VLdm) [[unlikely]] {
      const unsigned count = op.kind == OpKind::VLdr ? op.c : op.imm;
      for (unsigned i = 0; i < count && (op.a & 31) + i < 32; ++i) {
        m7_s_loaded_at_[(op.a & 31) + i] = t_ + i / 2;
      }
    }
    if (m7_access_.is_private() && info.dest != m7::Info::kNone) [[unlikely]]
      m7_private_load(info);
    return;
  }
  t_ = m7_pipeline_->issue(op, info, pc_, t_ == m7_end_ ? 0 : t_);
  if (info.kind == m7::Class::Other) [[unlikely]] {
    if (op.kind == OpKind::Svc) ++t_;
    if (info.special)
      t_ = std::max(t_ + kM7SpecialWaits, m7_frame_at_) - kM7SpecialWaits + kM7Special - 1;
    if (op.kind == OpKind::Barrier && op.imm == kIsb) {  // An interrupt cuts the refill short.
      t_ = std::min(t_ + (pc_ < 0x10000 ? 5 : 12), std::max(t_, next_interrupt_));
    }
  }
}

// The same if a cache is on.
[[gnu::noinline]] void Cpu::m7_issue_cached(const Op& op, const m7::Info& info) {
  const auto how = [this](Addr addr) { return m7_cacheable(addr); };
  const unsigned code =
      m7_instructions_on_ ? m7_instructions_->look(pc_, info.wide, how) : m7::Lines::kNotCached;
  if (stale_ != nullptr && stale_->wants(pc_, info.wide) && !m7_tightly_coupled(pc_))
    stale_->run(pc_, info.wide, m7_instructions_on_ && m7_cacheable_data(pc_).reads);
  if (t_ != m7_end_) m7_pipeline_->restart(t_, pc_, code);
  // Flash has one line at hand, of code or data.
  if ((code & 3) != m7::Lines::kHits && m7_timed_flash(pc_) && pc_ >> 5 != m7_flash_code_)
    m7_flash_line_ = m7_flash_code_ = pc_ >> 5;
  Cycle earliest = t_ == m7_end_ && m7_measured(pc_) ? 0 : t_;
  if (info.memory) {
    m7_access_ = m7_access(op, info, pc_);
    if (info.preload && watching_) note_stale(m7_access_.addr, 1, false, true);
    if (op.kind == OpKind::VStr || op.kind == OpKind::VStm)
      earliest = std::max(earliest, m7_fp_stored(op));
    const Addr addr = m7_access_.addr;
    const bool flash = m7_timed_flash(addr) && !m7_access_.write;
    if (flash) m7_reads_flash(m7_access_);
    if (m7_data_on_ && (m7::in_lines(addr) || flash)) {
      earliest = std::max(earliest, m7_data_->issues(m7_access_, m7_pipeline_->cycle(),
                                                     info.preload, pc_ == m7_stored_by_, how));
    }
    t_ = m7_pipeline_->issue(op, info, pc_, m7_access_, earliest, code);
    // It is read if that is not from the cache.
    if (flash && !info.preload && (!m7::in_cache(m7_access_.addr) || m7_access_.later != 0))
      m7_flash_line_ = (addr + m7_access_.size - 1) >> 5;
    if (m7::in_cache(m7_access_.addr)) {
      m7_data_->issued(m7_access_, t_);
      if (m7_access_.write) m7_stored_by_ = pc_ + (info.wide ? 4 : 2);
    }
    if (op.kind == OpKind::VLdr || op.kind == OpKind::VLdm) {
      const unsigned count = op.kind == OpKind::VLdr ? op.c : op.imm;
      for (unsigned i = 0; i < count && (op.a & 31) + i < 32; ++i)
        m7_s_loaded_at_[(op.a & 31) + i] = t_ + i / 2;
    }
    if (m7_access_.is_private() && info.dest != m7::Info::kNone) m7_private_load(info);
    return;
  }
  if (m7_data_on_ && op.kind == OpKind::Barrier && op.imm == 4)  // DSB
    earliest = std::max(earliest, m7_data_->drained(m7_pipeline_->cycle()));
  t_ = m7_pipeline_->issue(op, info, pc_, earliest, code);
  if (info.kind == m7::Class::Other) {
    if (op.kind == OpKind::Svc) ++t_;
    if (info.special)
      t_ = std::max(t_ + kM7SpecialWaits, m7_frame_at_) - kM7SpecialWaits + kM7Special - 1;
    if (op.kind == OpKind::Barrier && op.imm == kIsb)
      t_ = std::min(t_ + (pc_ < 0x10000 || (code & 3) == m7::Lines::kHits ? 5
                          : m7_timed_flash(pc_) ? 11 + static_cast<Cycle>(config_.flash_wait_states)
                                                : 12),
                    std::max(t_, next_interrupt_));
  }
}

// How long a load of flash takes. That has the line it read last at hand.
void Cpu::m7_reads_flash(m7::Access& access) {
  access.flash = (access.addr >> 5) == m7_flash_line_
                     ? 1
                     : static_cast<std::uint8_t>(config_.flash_wait_states + 1);
}

// How the data at `addr`, in AXI SRAM, is cached, by the MPU and CACR.
m7::Cacheable Cpu::m7_cacheable(Addr addr) const {
  // The default memory map has it written back.
  const int type = mpu_.memory_type(addr);
  if (type < 0)
    return {.reads = true, .writes = true, .back = (m7_cacr_ & kM7ForceWriteThrough) == 0};
  const unsigned tex = static_cast<unsigned>(type) >> 3;
  const unsigned cb = static_cast<unsigned>(type) & 3;
  // For the caches in the core, and whether a store that misses has the line fetched.
  enum : std::uint8_t { kNone, kWriteBackAllocates, kWriteThrough, kWriteBack };
  unsigned policy = kNone;
  if (tex >= 4) {
    policy = cb;
  } else if (tex == 0 && cb >= 2) {
    policy = cb;
  } else if (tex == 1 && cb == 3) {
    policy = kWriteBackAllocates;
  }
  if (policy == kNone) return {};
  if ((type & 4) != 0) {
    if ((m7_cacr_ & kM7SharedWriteThrough) == 0) return {};
    policy = kWriteThrough;
  }
  return {.reads = true,
          .writes = policy == kWriteBackAllocates,
          .back = policy != kWriteThrough && (m7_cacr_ & kM7ForceWriteThrough) == 0};
}

// CCR has turned them on or off. What is in them stays.
void Cpu::m7_caches_changed() {
  const bool was_on = m7_data_on_;
  const bool had_code = m7_instructions_on_;
  m7_instructions_on_ =
      m7_pipeline_ != nullptr && config_.instruction_cache != 0 && (ccr_ >> 17 & 1) != 0;
  m7_data_on_ = m7_pipeline_ != nullptr && config_.data_cache != 0 && (ccr_ >> 16 & 1) != 0;
  if (m7_instructions_on_ && m7_instructions_ == nullptr)
    m7_instructions_ = std::make_unique<m7::InstructionCache>(config_.instruction_cache);
  if (m7_data_on_ && m7_data_ == nullptr)
    m7_data_ = std::make_unique<m7::DataCache>(config_.data_cache, config_.flash_wait_states,
                                               config_.bus_divider);
  if (m7_instructions_ != nullptr) m7_instructions_->forget();
  // What was noted before the data cache was off says nothing about it now.
  if (stale_ != nullptr && m7_data_on_ != was_on) stale_->turned(m7_data_on_);
  if (stale_ != nullptr && m7_instructions_on_ && !had_code) stale_->forget_code();
  update_watching();
  m7_cached_ = m7_instructions_on_ || m7_data_on_ || config_.flash_wait_states >= 0;
  attention_ = true;
}

// The instruction has run, and `t_` is where the Cortex-M4's timing left it.
[[gnu::always_inline]] inline void Cpu::m7_issued(const Op& op, const m7::Info& info) {
  using m7::Class;
  using K = OpKind;
  if (info.plain) {
    t_ = m7_end_ = m7_pipeline_->cycle() + 1;
    return;
  }
  if (info.memory && phase_ == Phase::Transferring) {
    m7_multiple_ = info;  // finish_transfer() has the time.
    return;
  }
  const Addr next = m7_address_ + (info.wide ? 4 : 2);
  if ((!info.branch && pc_ != next) || phase_ != Phase::Running || info.kind == Class::Other) {
    m7_pipeline_->busy(t_);
    // An ISB fetches what follows it again.
    m7_end_ =
        (!info.branch && pc_ != next) || (op.kind == K::Barrier && op.imm == kIsb) ? kNever : t_;
    return;
  }
  if (info.memory && op.kind != K::Hint) {
    // Only the tightly coupled memories and the core's own registers take no other time.
    const Addr addr = m7_access_.addr;
    if (!m7_measured(m7_address_) || (addr - 0x2000'0000 >= 0x20000 && !is_private(addr) &&
                                      !m7_measured(addr) && !m7::in_cache(addr))) {
      m7_pipeline_->busy(t_);
      m7_end_ = t_;
      return;
    }
  }
  t_ = m7_pipeline_->cycle() + 1;
  if (info.kind == Class::Dual || (info.both && info.kind == Class::Store)) {
    t_ += m7_access_.cycles() - 1;
    m7_pipeline_->busy(t_);
  }
  if (info.branch) {
    // CBZ and CBNZ are not `conditional`, as they read no flags.
    bool taken = pc_ != next || (!info.conditional && op.kind != K::Cbz);
    if (!taken && info.conditional && m7_address_ + 4 + op.imm == next) [[unlikely]] {
      taken = branch_condition(op.a);
    }
    if (!m7_pipeline_->went(info, m7_address_, pc_, taken)) m7_branched(op, info, taken);
  }
  m7_end_ = t_;
}

// After a branch that may have gone another way than expected.
[[gnu::noinline]] void Cpu::m7_branched(const Op& op, const m7::Info& info, bool taken) {
  using K = OpKind;
  Addr target = m7::Pipeline::kIndirect;
  switch (op.kind) {
    case K::B:
    case K::BW:
    case K::BCond:
    case K::BCondW:
    case K::Bl:
    case K::Cbz:
      target = m7_address_ + 4 + op.imm;
      break;
    default:
      break;
  }
  m7_pipeline_->branched(info, m7_address_, pc_, target, taken);
  if (m7_pipeline_->misled()) m7_wrong_way();
}

// Kept out of the loop that runs instructions, which only asks when it has something else to do.
[[gnu::cold, gnu::noinline]] bool Cpu::m7_waited() const {
  return t_ == m7_waits_at_ && pc_ == m7_address_;
}

// An instruction in ITCM or AXI SRAM that has not issued.
std::optional<Op> Cpu::m7_peek(Addr at) {
  if (at >= 0x10000 && !m7::in_lines(at) && !m7_timed_flash(at)) return std::nullopt;
  const DirectWindow* w = code_window(at);
  if (w == nullptr || at - w->base + 4 > w->size) return std::nullopt;
  std::array<std::uint16_t, 2> half{};
  std::memcpy(half.data(), w->data + (at - w->base), 4);
  return decode(half[0], is_wide(half[0]) ? half[1] : 0);
}

[[gnu::noinline]] void Cpu::m7_private_load(const m7::Info& info) {
  const Addr at = pc_ + (info.wide ? 4 : 2);
  if (const auto op = m7_peek(at)) t_ = m7_pipeline_->followed(m7::info(*op), at);
}

[[gnu::noinline]] void Cpu::m7_wrong_way() {
  const Addr at = m7_pipeline_->wrong_way();
  const auto op = m7_peek(at);
  if (!op) return;
  const m7::Info info = m7::info(*op);
  if (info.kind == m7::Class::Load) m7_pipeline_->misled(info, m7_access(*op, info, at));
}

// Whether an interrupt will be taken before a divide is over, or a DSB that waits for what goes to
// the data cache. It starts again after the handler.
bool Cpu::m7_abandons(const Op& op) {
  if (m7_data_on_ && op.kind == OpKind::Barrier && op.imm == 4)
    return m7_data_->drained(t_) > next_interrupt_;
  if (op.kind != OpKind::Udiv && op.kind != OpKind::Sdiv) return false;
  return t_ + m7::divide_cycles(regs_[op.b], regs_[op.c], op.kind == OpKind::Sdiv) >
         next_interrupt_;
}

// A transfer of several registers has finished.
void Cpu::m7_transferred() {
  const m7::Info info = std::exchange(m7_multiple_, {});
  m4_pending_ = 0;
  m7_issued(Op{.kind = OpKind::Nop}, info);
}

// The stacked PC on an MCXN947 shows two issue cycles after the store to
// ICSR. The first overlaps the store's data phase. In the last cycle only
// the second half of a pair can still issue. See hw/mcxn947/timing.
[[gnu::cold]] bool Cpu::m33_interrupt_before(const Op& op) {
  if (next_interrupt_ != m33_pendsv_at_ || itstate_ != 0) {
    return t_ + abandonable_cycles(op) > next_interrupt_;
  }
  const bool alone = (m33_before_ & kM33Alone) != 0;
  if (t_ + 1 == next_interrupt_) {
    if (alone && op.kind == OpKind::Nop && op.imm == 0) return false;
    m33_short_entry_ = alone && (pc_ & 2) == 0;
    return true;
  }

  // Multiple transfers and divides restart after the handler. If they
  // followed the store immediately (including a paired NOP), entry is short.
  const bool first = (m4_pending_ & kM4Accessed) != 0 && m4_access_end_ == t_;
  switch (op.kind) {
    case OpKind::Ldm:
    case OpKind::Stm:
    case OpKind::LdmW:
    case OpKind::StmW:
    case OpKind::Sdiv:
    case OpKind::Udiv:
      m33_short_entry_ = first;
      return true;
    case OpKind::Barrier:
      return false;  // Two cycles on the M33.
    default:
      if (m4::kind_of(op) == m4::Kind::Single) {
        m33_short_entry_ = first || (!is_wide_kind(op) && (pc_ & 2) != 0);
      }
      return t_ + abandonable_cycles(op) > next_interrupt_;
  }
}

[[gnu::always_inline]] inline void Cpu::m33_before(const Op& op) {
  const std::uint8_t pending = m4_pending_;
  if (pending == 0 && t_ != m33_late_at_) return;
  m4_pending_ = 0;
  // A branch's target, if 32-bit at an odd halfword, takes a cycle more to fetch.
  if ((pending & kM4CheckTarget) != 0 && (pc_ & 2) != 0 && is_wide_kind(op)) ++t_;
  // The registers it needs at once. An instruction skipped in an IT block needs none.
  const auto reads = [&] {
    return itstate_ != 0 && !condition(itstate_ >> 4U) ? std::uint16_t{0} : m33::reads(op);
  };
  // A result written a cycle late, used at once.
  if (t_ == m33_late_at_ && (reads() & m33_late_) != 0) ++t_;
  if ((pending & kM4Accessed) == 0 || t_ != m4_access_end_) return;
  switch (m4::kind_of(op)) {
    case m4::Kind::Single:
    case m4::Kind::Memory:
      if (m4_access_loaded_ == kNoRegister || !m4::addresses_with(op, m4_access_loaded_)) {
        m4_pending_ = kM4Pipelining;
      }
      break;
    case m4::Kind::Nop:
      --t_;
      break;
    case m4::Kind::Other:
      // Anything that does not need what was loaded runs in the data phase.
      if (m4_access_stored_ || m4_access_loaded_ == kNoRegister ||
          (reads() & m33::bit(m4_access_loaded_)) == 0) {
        --t_;
      }
      break;
  }
}

[[gnu::always_inline]] inline void Cpu::m33_after(const Op& op, Cycle start, Cycle issue,
                                                  std::uint8_t pending) {
  const std::uint8_t traits = m33::kTraits[static_cast<unsigned>(op.kind)];
  const bool wide = (traits & m33::kWide) != 0;
  constexpr std::uint8_t kSlow = m33::kLate | m33::kBranch | m33::kCond | m33::kCbz | m33::kSpecial;
  if ((traits & kSlow) == 0 && pc_ == instruction_ + (wide ? 4U : 2U)) [[likely]] {
    // Without branches: alone if 16-bit and not at an odd target; the flags if it sets
    // them, which a 16-bit instruction in an IT block does only to compare.
    const unsigned t = traits;
    const unsigned before = m33_before_;
    const unsigned narrow = (t >> 7 ^ 1U) & (before >> 2 ^ 1U) & 1U;
    const unsigned flags = (t >> 6 | (t >> 5 & (instruction_it_ == 0 ? 1U : 0U))) & 1U;
    m33_before_ = static_cast<std::uint8_t>(narrow * (kM33Alone | flags << 1));
    m33_late_at_ = kNever;
    return;
  }
  m33_after_slow(op, start, issue, pending);
}

void Cpu::m33_after_slow(const Op& op, Cycle start, Cycle issue, std::uint8_t pending) {
  const std::uint8_t traits = m33::kTraits[static_cast<unsigned>(op.kind)];
  const auto straight = [&] {
    if ((traits & m33::kWide) != 0 || (m33_before_ & kM33OddTarget) != 0) {
      return std::uint8_t{0};
    }
    const bool flags =
        (traits & m33::kCompare) != 0 || ((traits & m33::kFlags) != 0 && instruction_it_ == 0);
    return static_cast<std::uint8_t>(kM33Alone | (flags ? kM33Flags : 0));
  };
  if (phase_ != Phase::Running) [[unlikely]] {
    m33_before_ = 0;
    m33_late_at_ = kNever;
    return;
  }
  const bool alone = (m33_before_ & kM33Alone) != 0;
  // Whether it branched, to the next instruction or anywhere else.
  bool taken = false;
  if ((traits & m33::kBranch) != 0) {
    taken = true;
  } else if ((traits & m33::kCond) != 0) {
    // Reuse the execution result unless the target equals the fall-through
    // address or the instruction was conditional on an IT block.
    const unsigned length = (traits & m33::kWide) != 0 ? 4U : 2U;
    taken = instruction_it_ != 0 || op.imm + 4U == length ? condition(op.a)
                                                          : pc_ != instruction_ + length;
  } else if ((traits & m33::kCbz) != 0) {
    taken = (regs_[op.a] == 0) == (op.c == 0);
  } else {
    taken = pc_ != instruction_ + (is_wide_kind(op) ? 4U : 2U);
  }
  bool muls = false;
  if ((traits & m33::kSpecial) != 0 || ((traits & m33::kCond) != 0 && !taken)) {
    // A 16-bit NOP, or a 16-bit conditional branch not taken, issues with the 16-bit
    // instruction before it, outside IT blocks. An IT takes no time after any 16-bit
    // instruction. Either leaves the state as it was.
    const bool second =
        alone && instruction_it_ == 0 &&
        ((op.kind == OpKind::Nop && op.imm == 0) || (op.kind == OpKind::BCond && !taken));
    if (second || (op.kind == OpKind::It && alone)) {
      t_ = start;
      m4_pending_ = pending;
      if (second) m33_before_ &= static_cast<std::uint8_t>(~kM33Alone);
      return;
    }
    // MULS takes 2 cycles, and its result is ready after them.
    muls = op.kind == OpKind::Mul && instruction_it_ == 0;
    if (muls) ++t_;
  }
  if (taken) {
    // A 16-bit B, or B<c> on flags not set by the instruction before, is decoded early after
    // a 16-bit instruction issued alone, and takes a cycle. Other branches take 2.
    switch (op.kind) {
      case OpKind::B:
      case OpKind::BCond:
        if (alone && (op.kind == OpKind::B || (m33_before_ & kM33Flags) == 0) && t_ > issue + 1) {
          --t_;
        }
        break;
      case OpKind::Bl:
      case OpKind::Cbz:
      case OpKind::Bx:
      case OpKind::Blx:
      case OpKind::MovToPc:
      case OpKind::AddToPc:
        if (t_ > issue + 2) --t_;
        break;
      default:
        break;
    }
    m4_pending_ |= kM4CheckTarget;
    // After a branch to an odd halfword, the instruction there arrives alone, so the one
    // after it is not decoded early either.
    m33_before_ = (pc_ & 2) != 0 ? kM33OddTarget : 0;
  } else {
    m33_before_ = straight();
  }
  if ((traits & m33::kLate) != 0 && !muls) {
    m33_late_ = m33::late(op);
    m33_late_at_ = m33_late_ != 0 ? t_ : kNever;
  } else {
    m33_late_at_ = kNever;
  }
}

#ifdef FLUFFY_DBT
// The first instruction has already paid any alignment or overlap
// adjustment. Validate the entire block before changing any guest state.
// `C` selects the pipeline state to keep: the Cortex-M4's, the Cortex-M33's or none.
template <dbt::Core C, bool Guarded>
[[gnu::always_inline]] inline bool Cpu::run_native(const dbt::Block& block, Cycle start,
                                                   [[maybe_unused]] std::uint8_t pending) {
  constexpr bool M4 = C == dbt::Core::M4;
  constexpr bool M33 = C == dbt::Core::M33;
  static_assert(dbt::kM33Alone == kM33Alone && dbt::kM33Flags == kM33Flags &&
                dbt::kM33OddTarget == kM33OddTarget);
  // Where a block's loads and stores may be. The Cortex-M0+ has no bit-band alias and
  // times every region alike, so any direct window below the core's own registers will
  // do: a Kinetis has RAM from 0x1fff'f000. The Cortex-M4's stay in SRAM below the alias, or
  // code memory. The Cortex-M33 has no alias, and may have its Secure SRAM from 0x3000'0000.
  const auto native_data = [](const DirectWindow& window) {
    const std::uint64_t end = std::uint64_t{window.base} + window.size;
    return end <= (C == dbt::Core::M0Plus ? 0xe000'0000U : M33 ? 0x4000'0000U : 0x2200'0000U);
  };
  // The block starts with a load or store whose address phase may be in the data phase of
  // the one before the block, as m4_before found: a cycle earlier if both use the same bus,
  // as m4_pipelines has it, and a block's memory is never on the private peripheral bus.
  // Put back if the block does not run.
  struct Entry {
    Cpu& cpu;
    Cycle t;
    std::uint8_t pending;
    bool run = false;
    ~Entry() {
      if (!run) {
        cpu.t_ = t;
        cpu.m4_pending_ = pending;
      }
    }
  } entry{*this, t_, m4_pending_};
  if constexpr (M4 || M33) {
    if (m4_pending_ == kM4Pipelining && (block.words != 0 || block.literals)) {
      m4_pending_ = 0;
      if (!m4_access_private_) --t_;
    }
  }
  if constexpr (M33) {
    // m33_interrupt_before decides how a fresh PendSV interrupts. An instruction that issues
    // with the one before leaves what that one left for the next, which the block does not
    // have: a late result, a load or store to overlap, or POP's target to check.
    if ((next_interrupt_ == m33_pendsv_at_ && next_interrupt_ != kNever) ||
        (block.m33_joins && (pending != 0 || m33_late_at_ == t_)))
      return false;
    // The interpreter finds which instruction takes SP below its limit, and if that matters.
    if (block.moves_sp && regs_[kSp] + static_cast<std::uint32_t>(block.sp_lowest) <
                              (process_stack_ ? psplim_ : msplim_))
      return false;
  }
  // With the MPU on, native code runs only on a page that may all be executed, and goes to
  // others only if their whole window may be. What may be executed may also be read, so its
  // literals need nothing more. Its loads and stores are checked below.
  const bool guarded = Guarded && protection_on();
  const bool privileged_now = guarded && privileged();
  bool anywhere = true;
  if (guarded) {
    const Addr first = pc_ / DirectWindow::kPageSize * DirectWindow::kPageSize;
    const Mpu::Span& run = mpu_.span(pc_, Mpu::Access::Execute, privileged_now);
    if (!run.allowed || !run.holds(first) || !run.holds(first + (page_->bytes - 1))) {
      return false;
    }
    anywhere = run.holds(page_->window) && run.holds(page_->window_last);
  }
  const Cycle deadline = std::min(horizon_, next_interrupt_);
  // An interrupt within BL's three cycles is taken before it, however fast its branch.
  // They count from before it overlaps a store, when it adds no cycle to the block. One as a
  // load of several words ends undoes it.
  const Cycle needed = block.cycles + block.taken_extra +
                       (block.last == OpKind::Bl ? (block.last_cycles == 0 ? 2U : 1U)
                        : block.restartable || (M33 && block.last_cycles == 0) ? 1U
                                                                               : 0U) +
                       (block.barrier ? 2U : 0U);
  if (t_ >= deadline || deadline - t_ < needed) {
    FLUFFY_DBT_COUNT(rejected_deadline);
    return false;
  }
  // On the Cortex-M33 the blocks linked to this one are on its page.
  const bool floating = (M4 || (M33 && page_->native->floats())) && fp_native();
  if (block.fp && !floating) return false;
  // Of each access.
  std::array<Arbiter*, dbt::Block::kAccesses> arbiters;
  std::array<std::uint32_t*, dbt::Block::kAccesses> versions;  // Of a store's page.
  // Whether the page's literals can be read, by this block or one linked to it, with nothing
  // pending for access_v7 to pipeline. On the Cortex-M33, what the current state may run from
  // its own memory it may read, too: links stay in the page.
  Arbiter* const code = page_->literals;
  const std::size_t code_port = page_->port;
  const Addr page = pc_ / DirectWindow::kPageSize * DirectWindow::kPageSize;
  const bool literals =
      code != nullptr && direct_data_ && !watching_ && code->free_at <= t_ &&
      (!M33 || (page >= fetch_low_ && page + (DirectWindow::kPageSize - 1) <= fetch_high_));
  if (block.literals && (!literals || m4_pending_ != 0)) {
    FLUFFY_DBT_COUNT(rejected_memory);
    return false;
  }
  std::array<std::uint8_t*, dbt::Block::kAccesses> host;
  std::size_t data_port = 0;
  // An address in the memory that linked blocks may use: the first here of memory that may be
  // written, or the stack's.
  Addr near = regs_[13];
  bool linkable = true;
  if (block.words) {
    // Let access_v7 handle a load or store pipelined with the one before the
    // block, watchpoints, wait states, faults and unaligned addresses. Native
    // accesses are aligned and in windows that native_data allows.
    bool ok = direct_data_ && !watching_ && m4_pending_ == 0;
    // An access is not to memory that a block may use, which no later entry is likely to
    // change: the block is split before it after kRefusals of these running.
    bool elsewhere = false;
    unsigned at_fault = 0;
    const DirectWindow* w = nullptr;
    bool found = false;  // `near`.
    for (unsigned i = 0; ok && i < block.words; ++i) {
      const auto& access = block.accesses[i];
      const Addr addr = access.word.address(regs_.data());
      at_fault = i;
      if (w == nullptr || addr - w->base >= w->size) w = window(addr);
      if (w == nullptr || w->wait_states != 0 || !native_data(*w) ||
          !(access.store ? w->writable : w->readable)) {
        ok = false;
        elsewhere = true;
        break;
      }
      const std::uint32_t offset = addr - w->base;
      // No other master can intervene before the horizon.
      const bool running =
          access.store && page_->current_version == &w->versions[offset / DirectWindow::kPageSize];
      const std::uint32_t bytes = std::uint32_t{access.size} * access.count;
      const bool inside = std::uint64_t{offset} + bytes <= w->size;
      ok = inside && !(addr & (access.size - 1U)) &&
           t_ + access.phase >= w->arbiter(offset).free_at && !(access.guarded && running) &&
           // Several words in one bank and one page, whose version one step changes.
           (access.count == 1 || (w->bank_mask == 0 && offset % DirectWindow::kPageSize + bytes <=
                                                           DirectWindow::kPageSize));
      elsewhere = !inside;
      // With the Security extension, it must be memory that the current state may use.
      if (M33 && ok) {
        ok = (data_known(addr) || data_allowed(addr)) && data_known(addr + (bytes - 1));
      }
      if (guarded && ok) {
        const Mpu::Span& span =
            mpu_.span(addr, access.store ? Mpu::Access::Write : Mpu::Access::Read, privileged_now);
        ok = span.allowed && span.holds(addr + bytes - 1);
      }
      // After a store to the code being run, nothing more of it may run.
      linkable = linkable && !running;
      arbiters[i] = &w->arbiter(offset);
      if (access.store) versions[i] = &w->versions[offset / DirectWindow::kPageSize];
      host[i] = w->data + offset;
      data_port = w->port;
      if (w->writable && !found) {
        found = true;
        near = addr;
      }
    }
    if (!ok) {
      FLUFFY_DBT_COUNT(rejected_memory);
      if (elsewhere && ++block.refused == dbt::Block::kRefusals)
        page_->native->split(block, at_fault);
      return false;
    }
    block.refused = 0;
  }

#ifdef FLUFFY_DBT_PROFILE
  {
    auto& p = dbt::profile;
    ++p.lengths[block.count];
    if (block.natural) {
      ++p.finished[static_cast<unsigned>(block.last)];
    } else if (block.count == 16) {
      ++p.full;
    } else {
      ++p.stopped[static_cast<unsigned>(block.stop)];
    }
    const std::uint32_t page = pc_ / DirectWindow::kPageSize;
    if (p.last_native) {
      ++p.follows;
      if (page == p.last_page) ++p.follows_same_page;
    }
    p.last_native = true;
    p.last_page = page;
  }
#endif
  dbt::Results flags{dbt::Results::pack(flag_n_, flag_z_), flag_c_, flag_v_, flag_q_};
  // Blocks linked to this one must each pass the checks above and those of
  // the loop that calls this. The margin covers the recognition delay, a
  // branch refill and a cycle a link can add. Nothing can change the
  // bank's arbiter before the horizon.
  flags.budget =
      linkable ? static_cast<std::int32_t>(std::min<Cycle>(deadline - t_, 1U << 30)) - 4 : -1;
  constexpr Addr kSram = 0x2000'0000;
  const DirectWindow& sram = windows_[(M33 ? near : kSram) >> kWindowShift];
  if (direct_data_ && !watching_ && sram.data != nullptr && native_data(sram) && sram.size >= 4 &&
      sram.wait_states == 0 && sram.readable && sram.writable && sram.bank_mask == 0 &&
      sram.arbiters[0].free_at <= t_) {
    flags.base = sram.base;
    flags.limit = static_cast<std::uint32_t>(sram.size) - 3;
    flags.data = sram.data;
    flags.versions = sram.versions;
    const bool divided = M33 && security_ && !secure_;
    if (guarded || divided) {
      // Only the part that the current state may use, and that may be both read and written:
      // from the start of a page, for its versions.
      const Addr at = M33 || near >> kWindowShift == kSram >> kWindowShift ? near : regs_[13];
      Addr first = sram.base;
      std::uint64_t end = std::uint64_t{sram.base} + sram.size;
      bool allowed = true;
      const auto within = [&](Addr low, std::uint64_t past) {
        first = std::max(first, low);
        end = std::min(end, past);
      };
      if (divided) {
        allowed = data_known(at) || data_allowed(at);
        if (allowed) within(static_cast<Addr>(data_low_), data_low_ + data_span_ + 1);
      }
      if (guarded) {
        for (const auto access : {Mpu::Access::Read, Mpu::Access::Write}) {
          const Mpu::Span& span = mpu_.span(at, access, privileged_now);
          allowed = allowed && span.allowed;
          within(span.first, std::uint64_t{span.last} + 1);
        }
      }
      const std::uint32_t skipped =
          (first - sram.base + (DirectWindow::kPageSize - 1)) / DirectWindow::kPageSize;
      const std::uint32_t from = skipped * DirectWindow::kPageSize;
      if (allowed && sram.base + std::uint64_t{from} + 4 <= end) {
        flags.base = sram.base + from;
        flags.limit = static_cast<std::uint32_t>(end - flags.base) - 3;
        flags.data = sram.data + from;
        flags.versions = sram.versions + skipped;
      } else {
        flags.limit = 0;
      }
    }
  }
  flags.code_version = page_->current_version;
  flags.literals = literals;
  flags.code_base = page_->window;
  flags.dispatch = !M33 && (!Guarded || anywhere) ? dispatch_.get() : &kNoBlocks;
  if (M33) flags.stack_limit = process_stack_ ? psplim_ : msplim_;
  // What the block stores changes its pages' versions first, for blocks linked to it that
  // are on them.
  for (unsigned i = 0; i < block.words; ++i) {
    arbiters[i]->last_granted = data_port;
    if (block.accesses[i].store) ++*versions[i];
  }
  flags.last = &block;
  if (floating) {
    flags.fp_ready = 1;
    flags.fp_on = 0;
    flags.inexact = (fpscr_ & 0x10) != 0;
    flags.mxcsr = 0x1f80;
    flags.fp = s_.data();
    flags.fp_status = fpscr_;
    flags.undo = nullptr;
  }
  const unsigned left = block.run(regs_.data(), flags, host.data());
  if (block.literals || flags.literals_ran) code->last_granted = code_port;
  if (floating) {
    if (flags.fp_on != 0) {
      __builtin_ia32_ldmxcsr(flags.host_mxcsr);
      if (flags.inexact != 0) fpscr_ |= 0x10;
    }
    fpscr_ = (fpscr_ & 0x0FFF'FFFF) | (flags.fp_status & 0xF000'0000);
  }
  // The first block's floating point had a result for the interpreter to give. A linked
  // block's leaves it as if that had not been followed.
  if (left == dbt::Block::kUndone) return false;
  const bool taken = left != 0;
  const dbt::Block* last = &block;
  if (flags.count != 0) {
    // Linked blocks ran. `block` and any between finished before `last`,
    // which generated code checked and whose page versions it has changed.
    last = flags.last;
    t_ += static_cast<Cycle>(flags.cycles);
    start = t_ - static_cast<Cycle>(std::int64_t{flags.delta});
    pc_ = last->address;
    if (page_->number != pc_ / DirectWindow::kPageSize)
      page_ = pages_[pc_ / DirectWindow::kPageSize % kCachedPages].get();
    instructions_ += flags.count;
    translated_ += flags.count;
    translated_words_ += flags.words;
    // Those of `block` itself may be in another window, and have been seen to.
    if (flags.limit != 0 && flags.words - block.words + last->words != 0)
      sram.arbiters[0].last_granted = sram.port;
  }
  if ((M4 || M33) && last->fp) {
    // As m4_fp_done leaves them. What earlier blocks did was finished before this one.
    m4_fpu_free_at_ = t_ + last->fp_state.free;
    m4_fpscr_ready_at_ = t_ + last->fp_state.status;
    m4_fp_latest_ = t_ + last->fp_state.last();
    for (std::uint32_t written = last->fp_written; written != 0; written &= written - 1) {
      const auto s = static_cast<unsigned>(std::countr_zero(written));
      m4_s_ready_at_[s] = t_ + last->fp_state.ready[s];
    }
  }
  native_last_ = last;
  native_taken_ = taken;
  const Cycle overlap = last->count == 1 ? t_ - start : 0;  // What entering its only one added.
  flag_n_ = flags.n();
  flag_z_ = flags.z();
  flag_c_ = flags.carry != 0;
  flag_v_ = flags.overflow != 0;
  flag_q_ = flags.q != 0;
  instruction_ = pc_ + last->last_offset;
  instruction_it_ = last->last_it;
  pc_ += last->bytes;
  instructions_ += last->count;
  translated_ += last->count;
  if (last->indirect) {
    if (M4 && !returns_from_exception(flags.target)) m4_pending_ |= kM4CheckTarget;
  } else if (taken) {
    pc_ += last->displacement;
    // Decoded early, so its target is fetched during the instruction before
    // unless that took only a cycle. In a two-instruction block that one
    // can have alignment or overlap before it.
    const Cycle earlier = last->earlier_cycles + (last->count == 2 ? t_ - start : 0);
    // CBZ and CBNZ are not, so theirs never is.
    if (M4 && (earlier <= 1 || last->last == OpKind::Cbz)) m4_pending_ |= kM4CheckTarget;
  }
  t_ += last->cycles + (taken ? last->taken_extra : 0);
  if constexpr (M33) {
    // As m33_after leaves them.
    if (taken) {
      m4_pending_ |= kM4CheckTarget;
      m33_before_ = (pc_ & 2) != 0 ? kM33OddTarget : 0;
      m33_late_at_ = kNever;
    } else {
      m33_before_ = last->m33_state;
      m33_late_ = last->m33_late;
      m33_late_at_ = last->m33_late != 0 ? t_ : kNever;
    }
  }
  translated_words_ += last->words;
  if (!linkable) page_ = nullptr;  // The block stored to its own page, and none followed it.
  if ((M4 || (M33 && !taken)) && last->last_accesses) {
    // The address only tells the buses apart, and none of these is the private one.
    const bool store = last->last_loaded == dbt::kNone;
    m4_accessed(store, 0x2000'0000,
                store || last->last_loaded == dbt::kLoadsFloat ? kNoRegister : last->last_loaded);
  }
  m4_previous_cycles_ = last->last_cycles + overlap;
  m4_previous_end_ = t_;
  if (last->last_words != 0) {
    m4_previous_end_ -= last->last_words + (taken ? last->taken_extra : 0U);
  } else if (taken) {
    m4_previous_cycles_ += last->taken_extra;
  }
  m4_previous_kind_ = last->last;
#ifdef FLUFFY_DBT_PROFILE
  if (taken) ++dbt::profile.taken;
  if (m4_pending_ != 0) ++dbt::profile.pending_after;
#endif
  entry.run = true;
  if (last->indirect) {
    if (last->last == OpKind::Blx) {
      pc_ = flags.target & ~1U;
      thumb_ = (flags.target & 1) != 0;
      if (!thumb_) attention_ = true;
      if (M33) m33_before_ = (pc_ & 2) != 0 ? kM33OddTarget : 0;
    } else {
      // BX that returns from an exception takes no refill on the Cortex-M4, and LDR of PC takes
      // a cycle in its place.
      const bool exception = returns_from_exception(flags.target);
      const bool loads = M4 && last->last == OpKind::LoadW;
      const bool returns = (M4 || M33) && (last->last == OpKind::Bx || loads) && exception;
      if (returns) t_ -= last->taken_extra - (loads ? 1U : 0U);
      // On the Cortex-M33 one that returns to Secure state takes a cycle more than others.
      if (M33 && last->last == OpKind::Bx && security_ && !secure_ && (flags.target >> 24) == 0xFE)
        ++t_;
      const Cycle issued = t_ - (loads ? 1U : 0U) - last->last_cycles - overlap;
      branch_exchange(flags.target);
      if constexpr (M33) {
        // As m33_after and transfer() leave them.
        const bool pops = last->last == OpKind::PopPc || last->last == OpKind::LdmW;
        if (exception && (pops || phase_ != Phase::Running)) m4_pending_ = 0;
        m33_before_ = pops                                         ? last->m33_state
                      : phase_ == Phase::Running && (pc_ & 2) != 0 ? kM33OddTarget
                                                                   : 0;
      }
      if (returns) {
        m4_previous_cycles_ = t_ - issued;
        m4_previous_end_ = t_;
      }
    }
  }
  return true;
}
// Moves to the page at `pc_` if it is as it was when it was decoded, as fetch_miss does.
[[gnu::always_inline]] inline bool Cpu::turn_page() {
  const Addr number = pc_ / DirectWindow::kPageSize;
  CodePage* const page = pages_[number % kCachedPages].get();
  if (security_ || native_budget_ == 0 || page == nullptr || page->number != number ||
      page->native == nullptr || page->current_version == nullptr ||
      page->version != *page->current_version)
    return false;
  page_ = page;
  return true;
}

// The block to run in place of `block`, which starts at `pc_`, for how it is entered: its first
// instruction would have begun at `start` if it did not overlap the one before. Null if there
// is none yet.
template <dbt::Core C>
[[gnu::always_inline]] inline const dbt::Block* Cpu::entered(const dbt::Block& block, Cycle start) {
  if constexpr (C == dbt::Core::M33) return page_->native->entered(page_->ops, block, m33_before_);
  if (C != dbt::Core::M4 || block.m4_needs == 0) return &block;
  const bool folds = m4_previous_end_ == t_ && m4_previous_cycles_ == 1 &&
                     m4::kFoldsIt[static_cast<unsigned>(m4_previous_kind_)];
  return page_->native->entered_m4(
      page_->ops, block,
      static_cast<std::uint8_t>((m4_previous_cycles_ <= 1 ? dbt::kM4Short : 0) |
                                (folds ? dbt::kM4Folds : 0) | (t_ == start ? dbt::kM4Apart : 0)));
}

// Runs the translated block at `pc_`, if there is one and it may run, then those that follow
// it on the page. False if the interpreter must run `op`, the instruction there.
template <dbt::Core C, bool Guarded>
[[gnu::always_inline]] inline bool Cpu::run_blocks(const Op& op, bool hooked, Cycle start,
                                                   std::uint8_t pending) {
  if (page_ && page_->native && !hooked && !itstate_ && &op != &uncached_op_) {
    const unsigned index = (pc_ % DirectWindow::kPageSize) / 2;
    const auto* block = page_->native->lookup(page_->ops, index);
    if (block) block = entered<C>(*block, start);
    if (block && run_native<C, Guarded>(*block, start, pending)) {
      // Run the blocks that follow on this page without going round the
      // loop. These are its checks for a decoded instruction with the
      // MPU off: nothing native code runs can change the others.
      for (;;) {
        const std::uint32_t at = pc_ % DirectWindow::kPageSize;
        if (attention_ || phase_ != Phase::Running) break;
        [[maybe_unused]] CodePage* const left = page_;
        if ((!page_ || page_->number != pc_ / DirectWindow::kPageSize) && !turn_page()) break;
        if (at >= page_->bytes) break;
        const Op& next = page_->ops[at / 2];
        if (next.kind == OpKind::NotDecoded || next.kind >= OpKind::Breakpoint) break;
        if (t_ + kRecognitionDelay > next_interrupt_) break;
        block = page_->native->lookup(page_->ops, at / 2);
        if (!block) break;
        const Cycle before = t_;
        const std::uint8_t waiting = m4_pending_;
        if constexpr (C == dbt::Core::M4) {
          if (waiting != 0) m4_before(next);
        } else if constexpr (C == dbt::Core::M33) {
          m33_before(next);
        }
        block = entered<C>(*block, before);
        if (!block) {
          t_ = before;
          m4_pending_ = waiting;
          break;
        }
#ifndef FLUFFY_DBT_PROFILE  // Which counts every block.
        if (left != nullptr) left->native->link(page_->ops, *native_last_, native_taken_, *block);
        // On the Cortex-M4 not one that a branch there takes a cycle more to reach.
        if (block->entry != nullptr &&
            (C == dbt::Core::M0Plus || (pc_ & 2) == 0 || !is_wide_kind(next)))
          dispatch_->set(pc_ | 1, block->entry);
#endif
        if (!run_native<C, Guarded>(*block, before, waiting)) {
          // The loop will reach this instruction again, so undo what came before it.
          t_ = before;
          m4_pending_ = waiting;
          break;
        }
      }
      return true;
    }
#ifdef FLUFFY_DBT_PROFILE
    auto& p = dbt::profile;
    if (!block) ++(page_->native->failed(index) ? p.failed : p.warming);
    ++p.interpreted[static_cast<unsigned>(op.kind)];
    if (op.kind == OpKind::BCond) ++p.conditions[op.a & 15];
  } else if (!page_ || !page_->native || &op == &uncached_op_) {
    FLUFFY_DBT_COUNT(gate_page);
  } else if (hooked) {
    FLUFFY_DBT_COUNT(gate_hooked);
  } else if (itstate_) {
    FLUFFY_DBT_COUNT(gate_it);
  } else {
    FLUFFY_DBT_COUNT(gate_mpu);
#endif
  }
#ifdef FLUFFY_DBT_PROFILE
  dbt::profile.last_native = false;
#endif
  return false;
}
// On its own, so that what the MPU needs costs nothing with it off. Nothing native code does
// can turn it on or off.
template <dbt::Core C>
[[gnu::noinline]] bool Cpu::run_guarded(const Op& op, bool hooked, Cycle start,
                                        std::uint8_t pending) {
  return run_blocks<C, true>(op, hooked, start, pending);
}
template <dbt::Core C>
[[gnu::always_inline]] inline bool Cpu::run_translated(const Op& op, bool hooked, Cycle start,
                                                       std::uint8_t pending) {
  if (mpu_.enabled()) [[unlikely]]
    return run_guarded<C>(op, hooked, start, pending);
  return run_blocks<C, false>(op, hooked, start, pending);
}
#endif

// `Careful` adds the timing of fetches, and stopping for a debugger. It is left out when
// neither is needed, because checking would slow every instruction. On the Cortex-M7 it also
// adds the caches. `V7` adds IT blocks, and `Secure` the Security extension's checks on where
// code may run.
template <bool Careful, bool V7, bool Secure, bool M33, bool M7>
[[gnu::noinline]] Action Cpu::run(Cycle horizon) {
  Action action;
  for (;;) {
    switch (phase_) {
      case Phase::Transferring:
        if (!transfer(horizon, action)) return action;
        horizon = horizon_;  // Its requests may have moved it.
        continue;
      case Phase::LockedUp:
      case Phase::AwaitingReset:
        if (t_ >= horizon) return Action::yield(horizon);
        return Action::sleep(t_);
      case Phase::Sleeping:
      case Phase::WaitingEvent: {
        if (t_ >= horizon) return Action::yield(horizon);
        sync_systick();
        // PRIMASK stops an interrupt from ending WFE, but not WFI.
        const bool wake = phase_ == Phase::WaitingEvent
                              ? has_event() || nvic_.next(execution_priority()) != 0
                              : nvic_.next(nvic_.active_priority()) != 0;
        if (wake) {
          const bool by_event = phase_ == Phase::WaitingEvent && event_;
          phase_ = Phase::Running;
          attention_ = true;
          // If the interrupt can be taken, that happens before the next instruction.
          const Cycle ready = nvic_.next_ready(nvic_.active_priority());
          if (ready != kNever) {
            const bool taken = nvic_.next(execution_priority()) != 0;
            t_ = std::max(t_, ready + (taken ? kWakeExtra : kMaskedWakeExtra));
          }
          if (ready == kNever && by_event) t_ += kEventWakeExtra;
          if (sleeping_return_ != 0) wake_from_exit();
          break;
        }
        Cycle timer = systick_.next_zero();
        if (security_) timer = std::min(timer, systick_ns_.next_zero());
        if (phase_ == Phase::WaitingEvent) timer = std::min(timer, event_at_);
        if (timer == kNever) return Action::sleep(t_);
        t_ = std::min(timer, horizon);
        continue;
      }
      case Phase::Fetching:
      case Phase::Running:
        break;
    }

    if (t_ >= horizon) return Action::yield(horizon);
    while (t_ < horizon && phase_ == Phase::Running) {
      if (Careful && refill_fetch_) {
        if (!fetch_word(pc_ & ~3U, false, action)) return action;
        continue;
      }
      if (attention_) {
        // The instruction before has turned on a cache, which only the other loop looks at.
        if constexpr (M7 && !Careful) {
          if (m7_cached_) {
            m7_careful_ = true;
            return run<true, V7, Secure, M33, M7>(horizon);
          }
        }
        if (stop_next_) {
          if (t_ != advance_start_) return Action::yield(t_);
          stop_next_ = stepping_ = false;
          halt_reason_ = std::exchange(stop_reason_, HaltReason::Requested);
          return Action::halt(t_);
        }
        update_next_interrupt();
      }
      // One that has issued on the Cortex-M7, and waits for the system, is not stopped any more.
      if (t_ >= next_interrupt_ && (!M7 || !m7_waited())) {
        sync_systick();
        next_interrupt_ = kNever;
        attention_ = true;
        if (take_pending()) break;
        continue;
      }
      if (!thumb_) {
        // A branch to the other security state's code faults for that first, as on the
        // MCXN947: INVTRAN before INVSTATE.
        if (Secure && !fetch_secure(false)) continue;
        instruction_ = pc_;
        instruction_it_ = itstate_;
        ++t_;
        raise(Fault::InvalidState);
        continue;
      }
      const m7::Info* timing = nullptr;
      const Op* op = fetch<Secure, M7>(timing);
      if (op == nullptr) continue;
      bool at_stop = false;
      bool hooked = false;
      if (op->kind >= OpKind::Breakpoint) [[unlikely]] {
        timing = nullptr;
        if (op->kind == OpKind::Hooked) {
          hooked = true;
          if (!hooks_ran()) {
            if (t_ != advance_start_) return Action::yield(t_);  // Show the system this cycle.
            op = run_code_hooks();
            if (op == nullptr) continue;
          } else {
            op = at_breakpoint();
            if (op == nullptr) continue;
          }
        } else {
          at_stop = true;
          if (!Careful || pc_ != resume_at_) {
            if (t_ != advance_start_) return Action::yield(t_);
            stepping_ = false;
            halt_reason_ = HaltReason::Breakpoint;
            return Action::halt(t_);
          }
          op = at_breakpoint();
          if (op == nullptr) continue;
        }
      }
      if (t_ + (M7 ? kM7LongestDivide : kRecognitionDelay) > next_interrupt_) [[unlikely]] {
        const bool waited = M7 && m7_waited();
        if (M7 && !waited && m7_abandons(*op)) {
          t_ = next_interrupt_;
          continue;
        }
        if (M33 ? m33_interrupt_before(*op)
                : !waited && t_ + abandonable_cycles(*op) > next_interrupt_) {
          t_ = next_interrupt_;
          continue;
        }
      }
      // Straight after a refill the next fetch is issued before the instruction is decoded,
      // so even a branch fetches ahead then.
      const bool refilled = Careful && std::exchange(refilled_, false);
      if (Careful && fetches_take_time_ && (pc_ & 2) != 0 && !fetched_ahead_ &&
          (refilled || fetches_ahead(*op))) {
        const Cycle before = t_;
        if (!fetch_word(pc_ + 2, true, action)) return action;
        if (t_ != before) continue;  // An interrupt may be ready by now.
      }
      const bool ahead = Careful && std::exchange(fetched_ahead_, false);
      const std::uint64_t count = instructions_;
      [[maybe_unused]] const Cycle dispatch = t_;
      [[maybe_unused]] const Addr address = pc_;
      if constexpr (V7) {
        const Cycle start = t_;  // Before any overlap with the instruction before.
        [[maybe_unused]] const std::uint8_t pending = m4_pending_;
        [[maybe_unused]] Cycle issue = start;  // After any overlap.
        if constexpr (M33) {
          m33_before(*op);
          issue = t_;
        } else if constexpr (M7) {
          if (timing != nullptr) {
            m7_info_ = *timing;
          } else {
            m7_info_ = m7::info(*op);
          }
          if (itstate_ != 0) m7_info_.make_conditional();
          m7_issue<Careful>(*op, m7_info_);
        } else if (m4_pending_ != 0) {
          m4_before(*op);
        }
        instruction_it_ = itstate_;
#ifdef FLUFFY_DBT
        // With the Security extension too: page_ is kept only while the state may run all
        // of the page, and a block's loads and stores are checked before it runs.
        if constexpr (!Careful && !M7) {
          if (run_translated<M33 ? dbt::Core::M33 : dbt::Core::M4>(*op, hooked, start, pending))
            continue;
        }
#endif
        if (itstate_ != 0) [[unlikely]] {
          execute_it(*op);
        } else {
          execute<true, !M33 && !M7>(*op);
        }
        if constexpr (M7) {
          if (instructions_ != count) m7_issued(*op, m7_info_);
        }
        if constexpr (M33) {
          if (instructions_ != count) m33_after(*op, start, issue, pending);
        }
        // An IT after a 16-bit instruction that took a cycle of its own, outside an IT
        // block, takes none, as measured on an nRF52840. MULS is the exception.
        m4_previous_cycles_ = t_ - start;
        if constexpr (!M33 && !M7) {
          if (start == m4_repeats_at_) --m4_previous_cycles_;  // The overlap is not its own.
          m4_previous_end_ = t_;
          m4_previous_kind_ = instruction_it_ == 0 ? op->kind : OpKind::It;
        }
      } else {
#ifdef FLUFFY_DBT
        if constexpr (!Careful) {
          if (run_translated<dbt::Core::M0Plus>(*op, hooked, t_, 0)) continue;
        }
#endif
        execute<false>(*op);
      }
      const bool ran = instructions_ != count;  // Otherwise it has to wait for the system.
      if (Careful && ran && trace_) trace_(dispatch, address);
      if (hooked && ran) [[unlikely]] {
        hooked_at_ = kNowhere;                        // So that its hooks run again next time.
        if (phase_ == Phase::Running) yield_ = true;  // In case a hook has stopped the system.
      }
      if (Careful && resume_at_ == instruction_ && ran) {
        resume_at_ = kNowhere;
      }
      if (Careful && instructions_ >= instruction_limit_) {
        instruction_limit_ = kNever;
        stop_reason_ = HaltReason::InstructionLimit;
        stop_next_ = attention_ = true;
      }
      if (M7 && yield_ && !ran) [[unlikely]] {
        // It runs again once the system is there, but issues only once.
        m7_waits_at_ = t_;
        m7_end_ = kNever;
      }
      if (!Careful && yield_) {
        yield_ = false;
        return Action::yield(std::min(std::max(t_, advance_start_ + 1), horizon));
      }
      if (Careful && (yield_ || stepping_ || at_stop)) {
        const bool again = yield_ && !ran;
        if (again) {
          fetched_ahead_ = ahead;
        } else {
          resume_at_ = kNowhere;
          if (stepping_) stop_next_ = attention_ = true;
        }
        if (!yield_) continue;
        yield_ = false;
        return Action::yield(std::min(std::max(t_, advance_start_ + 1), horizon));
      }
    }
  }
}

#ifdef FLUFFY_DBT
// With the budget spent, nothing more could be translated, and what was translated first is
// often start-up code that never runs again. No block is running here.
void Cpu::forget_translations() {
  for (const auto& page : pages_) {
    if (page != nullptr && page->native != nullptr) page->native->clear();
  }
}
#endif

// Whether the MPU allows the next instruction to be fetched.
bool Cpu::fetch_permitted() {
  const auto allowed = [&](Addr addr) {
    return addr - prefetched_ < 4 || permitted(addr, Mpu::Access::Execute);
  };
  if (pc_ - prefetched_ >= 4) prefetched_ = kNotPrefetched;
  if (!allowed(pc_)) return false;
  if (pc_ % 4 == 0) return true;
  // Both halves have the same MPU permissions within a granule, unless
  // the first half was prefetched with the previous privilege.
  if (pc_ - prefetched_ >= 4 && pc_ % Mpu::kGranule != Mpu::kGranule - 2) return true;
  // A wide instruction could cross the permission boundary.
  const DirectWindow* w = window(pc_);
  if (w == nullptr) return true;  // Fetched over the bus, which checks each half.
  std::uint16_t first = 0;
  std::memcpy(&first, w->data + (pc_ - w->base), 2);
  if (!is_wide(first) || allowed(pc_ + 2)) return true;
  ++t_;
  return false;
}

// Returns the instruction at `pc_`, or null if it is not ready or cannot be fetched.
template <bool Secure, bool M7>
[[gnu::always_inline]] inline const Op* Cpu::fetch(const m7::Info*& timing) {
  // With the Security extension, whether the current state may run code from here is checked
  // before the MPU, and otherwise only when the page changes: page_ is kept only while all of
  // it may be run, so the check costs nothing until then.
  if (mpu_.enabled()) {
    if (Secure && !fetch_secure()) return nullptr;
    if (!fetch_permitted()) {
      instruction_ = pc_;
      instruction_it_ = itstate_;
      ++t_;
      raise(Fault::InstructionAccess);
      return nullptr;
    }
  }
  constexpr std::uint32_t kPage = DirectWindow::kPageSize;
  const std::uint32_t offset = pc_ % kPage;
  if (page_ != nullptr && page_->number == pc_ / kPage && offset < page_->bytes) {
    const Op& op = page_->ops[offset / 2];
    if (op.kind != OpKind::NotDecoded) {
      if constexpr (M7) timing = &(*page_->timing)[offset / 2];
      return &op;
    }
  }
  return fetch_miss<Secure>();
}

// Keep page lookup and decoding out of each specialised instruction loop.
template <bool Secure>
[[gnu::noinline]] const Op* Cpu::fetch_miss() {
  constexpr std::uint32_t kPage = DirectWindow::kPageSize;
  const Addr number = pc_ / kPage;
  if (page_ == nullptr || page_->number != number) {
    page_ = nullptr;
#ifdef FLUFFY_DBT
    if (native_budget_ == 0) [[unlikely]]
      forget_translations();
#endif
    if (Secure && !fetch_secure()) return nullptr;
    if (Secure && mpu_.enabled() && !fetch_permitted()) {
      instruction_ = pc_;
      instruction_it_ = itstate_;
      ++t_;
      raise(Fault::InstructionAccess);
      return nullptr;
    }
    instruction_ = pc_;
    if (!is_executable(pc_)) {
      instruction_it_ = itstate_;
      ++t_;
      raise(Fault::InstructionAccess);
      return nullptr;
    }
    const DirectWindow* w = code_window(pc_);
    if (w != nullptr) {
      std::unique_ptr<CodePage>& slot = pages_[number % kCachedPages];
      if (slot == nullptr) {
        slot = std::make_unique<CodePage>();
        if (config_.type == CoreType::CortexM7) slot->timing = std::make_unique<CodePage::Timing>();
      }
      const std::uint32_t start = number * kPage - w->base;
      const std::uint32_t* version = &w->versions[start / kPage];
      if (slot->number != number || slot->current_version != version || slot->version != *version) {
        slot->number = number;
        slot->data = w->data + start;
        slot->current_version = version;
        slot->version = *version;
        slot->bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(kPage, w->size - start));
        slot->ops.fill({});
#ifdef FLUFFY_DBT
        // Not on the Cortex-M33, whose state between blocks these entries know nothing of.
        if (dispatch_ == nullptr && config_.type != CoreType::CortexM33)
          dispatch_ = std::make_unique<dbt::Dispatch>();
        slot->literals =
            w->readable && w->wait_states == 0 && w->bank_mask == 0 ? w->arbiters : nullptr;
        slot->port = w->port;
        slot->window = w->base;
        slot->window_last = static_cast<Addr>(w->base + (w->size - 1));
        const dbt::Origin origin{dispatch_.get(), version, *version, w->base};
        // A block gives a multiply one cycle, so not with the 32-cycle multiplier.
        if (config_.type == CoreType::CortexM4) {
          slot->native = std::make_unique<dbt::Page>(native_budget_, dbt::Core::M4, slot->data,
                                                     slot->bytes, number * kPage, origin);
        } else if (config_.type == CoreType::CortexM0Plus && !config_.slow_multiplier) {
          slot->native = std::make_unique<dbt::Page>(native_budget_, dbt::Core::M0Plus, slot->data,
                                                     slot->bytes, number * kPage, origin);
        } else if (config_.type == CoreType::CortexM33) {
          slot->native = std::make_unique<dbt::Page>(native_budget_, dbt::Core::M33, slot->data,
                                                     slot->bytes, number * kPage);
        }
#endif
      }
      // A page the current state may run only some of is not cached, and is fetched as
      // memory without a direct window is.
      const std::uint64_t first = std::uint64_t{number} * kPage;
      if (!Secure || (first >= fetch_low_ && first + kPage - 1 <= fetch_high_)) {
        page_ = slot.get();
      }
    }
  }

  const std::uint32_t offset = pc_ % kPage;
  if (page_ != nullptr && offset < page_->bytes) {
    Op& op = page_->ops[offset / 2];
    if (op.kind != OpKind::NotDecoded) return &op;
    const auto half = [&](std::uint32_t at) {
      std::uint16_t value = 0;
      std::memcpy(&value, page_->data + at, 2);
      return std::uint32_t{value};
    };
    if (!breakpoints_.empty() &&
        std::find(breakpoints_.begin(), breakpoints_.end(), pc_) != breakpoints_.end()) {
      op.kind = OpKind::Breakpoint;
      return &op;
    }
    if (!code_hooks_.empty() && hooked(pc_)) {
      op.kind = OpKind::Hooked;
      return &op;
    }
    const std::uint32_t first = half(offset);
    const bool wide = is_wide(first);
    if (!wide || offset + 2 < page_->bytes) {
      op = decode(first, wide ? half(offset + 2) : 0);
      if (page_->timing) (*page_->timing)[offset / 2] = m7::info(op);
      return &op;
    }
    // The second half is on another page, so it cannot be cached here.
    if (const DirectWindow* w = code_window(pc_ + 2); w != nullptr) {
      const Addr next = pc_ + 2;
      const bool next_ok =
          is_executable(next) && (!Secure || (next >= fetch_low_ && next <= fetch_high_));
      if (next_ok) {
        std::uint16_t second = 0;
        std::memcpy(&second, w->data + (next - w->base), 2);
        uncached_op_ = decode(first, second);
        return &uncached_op_;
      }
    }
  }

  static constexpr Op kBreakpointOp{.kind = OpKind::Breakpoint};
  static constexpr Op kHookedOp{.kind = OpKind::Hooked};
  if (!breakpoints_.empty() && pc_ != resume_at_ &&
      std::find(breakpoints_.begin(), breakpoints_.end(), pc_) != breakpoints_.end()) {
    return &kBreakpointOp;
  }
  if (!code_hooks_.empty() && !hooks_ran() && hooked(pc_)) {
    return &kHookedOp;
  }

  if (uncached_ready_) {
    uncached_ready_ = false;
    return &uncached_op_;
  }
  instruction_ = pc_;
  instruction_it_ = itstate_;
  begin(After::Fetch, pc_, 1, false);
  transfer_.size = AccessSize::Half;
  return nullptr;
}

// The instruction that a debugger's breakpoint hides.
const Op* Cpu::at_breakpoint() {
  const auto read_half = [&](Addr addr, std::uint16_t& value) -> bool {
    const DirectWindow* w = code_window(addr);
    if (w == nullptr || std::uint64_t{addr} + 2 > std::uint64_t{w->base} + w->size) return false;
    std::memcpy(&value, w->data + (addr - w->base), 2);
    return true;
  };
  std::uint16_t first = 0;
  std::uint16_t second = 0;
  if (!read_half(pc_, first) || (is_wide(first) && !read_half(pc_ + 2, second))) {
    instruction_ = pc_;
    instruction_it_ = itstate_;
    begin(After::Fetch, pc_, 1, false);
    transfer_.size = AccessSize::Half;
    return nullptr;
  }
  uncached_op_ = decode(first, is_wide(first) ? second : 0);
  return &uncached_op_;
}

void Cpu::branch_exchange(std::uint32_t target) {
  if (security_ && !secure_ && (target >> 24) == 0xFE) [[unlikely]] {
    function_return();
    return;
  }
  if (returns_from_exception(target)) {
    exception_return(target);
    return;
  }
  pc_ = target & ~1U;
  thumb_ = (target & 1) != 0;
  if (!thumb_) attention_ = true;
}

// For instructions whose effects reach beyond this core. The rest of the system must
// be at this exact cycle first, so the instruction runs again if it is not.
void Cpu::host_call(const Op& op) {
  yield_ = true;
  if (t_ > advance_start_) {
    pc_ = instruction_;
    itstate_ = instruction_it_;
    return;
  }
  ++t_;
  ++instructions_;
  if (op.kind == OpKind::Sev) {
    event_ = true;
    if (hooks_.send_event) hooks_.send_event();
    return;
  }
  // The host may read registers or change memory.
  page_ = nullptr;
  if (!hooks_.breakpoint || !hooks_.breakpoint(op.imm)) raise(Fault::Breakpoint);
}

template <bool V7, bool M4>
[[gnu::always_inline]] inline void Cpu::execute(const Op& op) {
  instruction_ = pc_;
  const std::uint32_t pc = pc_ + 4;  // As seen by the instruction.
  pc_ += 2;
  const auto read = [&](unsigned n) { return n == 15 ? pc : regs_[n]; };
  const auto result = [&](std::uint32_t value) {
    regs_[op.a] = value;
    set_nz(value);
  };
  const auto branch = [&](std::uint32_t target) {
    pc_ = target;
    refill(kBranchExtra);
    // Decoded early, so the Cortex-M4 fetches its target during the instruction before,
    // unless that takes only a cycle.
    if constexpr (V7) m4_check_early_target();
  };
  const auto register_branch = [&](std::uint32_t target) {
    pc_ = target;
    if constexpr (V7) {
      refill(kRegisterBranchExtra);
      m4_pending_ |= kM4CheckTarget;
    } else {
      refill(kBranchExtra);
    }
  };

  if (op.kind == OpKind::Bkpt || op.kind == OpKind::Sev) {
    host_call(op);
    return;
  }
  ++t_;
  ++instructions_;

  switch (op.kind) {
    case OpKind::NotDecoded:
    case OpKind::Undefined:
      t_ += op.imm;
      raise(Fault::Undefined);
      break;

    case OpKind::LslImm:
      if (op.imm != 0) flag_c_ = (regs_[op.b] >> (32 - op.imm) & 1) != 0;
      result(regs_[op.b] << op.imm);
      break;
    case OpKind::LsrImm:
      flag_c_ = (regs_[op.b] >> (op.imm - 1) & 1) != 0;
      result(op.imm == 32 ? 0 : regs_[op.b] >> op.imm);
      break;
    case OpKind::AsrImm: {
      const auto value = static_cast<std::int32_t>(regs_[op.b]);
      flag_c_ = (value >> (op.imm - 1) & 1) != 0;
      result(static_cast<std::uint32_t>(value >> std::min(op.imm, 31U)));
      break;
    }
    case OpKind::AddReg:
      regs_[op.a] = add(regs_[op.b], regs_[op.c], 0);
      break;
    case OpKind::SubReg:
      regs_[op.a] = add(regs_[op.b], ~regs_[op.c], 1);
      break;
    case OpKind::AddImm:
      regs_[op.a] = add(regs_[op.b], op.imm, 0);
      break;
    case OpKind::SubImm:
      regs_[op.a] = add(regs_[op.b], ~op.imm, 1);
      break;
    case OpKind::MovImm:
      result(op.imm);
      break;
    case OpKind::CmpImm:
      add(regs_[op.b], ~op.imm, 1);
      break;

    case OpKind::And:
      result(regs_[op.b] & regs_[op.c]);
      break;
    case OpKind::Eor:
      result(regs_[op.b] ^ regs_[op.c]);
      break;
    case OpKind::Orr:
      result(regs_[op.b] | regs_[op.c]);
      break;
    case OpKind::Bic:
      result(regs_[op.b] & ~regs_[op.c]);
      break;
    case OpKind::Mvn:
      result(~regs_[op.c]);
      break;
    case OpKind::Tst:
      set_nz(regs_[op.b] & regs_[op.c]);
      break;
    case OpKind::LslReg: {
      const std::uint32_t shift = regs_[op.c] & 0xFF;
      const std::uint32_t value = regs_[op.b];
      if (shift != 0) flag_c_ = shift <= 32 && (value >> (32 - shift) & 1) != 0;
      result(shift < 32 ? value << shift : 0);
      break;
    }
    case OpKind::LsrReg: {
      const std::uint32_t shift = regs_[op.c] & 0xFF;
      const std::uint32_t value = regs_[op.b];
      if (shift != 0) flag_c_ = shift <= 32 && (value >> (shift - 1) & 1) != 0;
      result(shift < 32 ? value >> shift : 0);
      break;
    }
    case OpKind::AsrReg: {
      const std::uint32_t shift = std::min(regs_[op.c] & 0xFF, 32U);
      const auto value = static_cast<std::int32_t>(regs_[op.b]);
      if (shift != 0) flag_c_ = (value >> (shift - 1) & 1) != 0;
      result(static_cast<std::uint32_t>(value >> std::min(shift, 31U)));
      break;
    }
    case OpKind::RorReg: {
      const std::uint32_t shift = regs_[op.c] & 0xFF;
      const std::uint32_t value = std::rotr(regs_[op.b], static_cast<int>(shift % 32));
      if (shift != 0) flag_c_ = (value >> 31) != 0;
      result(value);
      break;
    }
    case OpKind::Adc:
      regs_[op.a] = add(regs_[op.b], regs_[op.c], flag_c_ ? 1 : 0);
      break;
    case OpKind::Sbc:
      regs_[op.a] = add(regs_[op.b], ~regs_[op.c], flag_c_ ? 1 : 0);
      break;
    case OpKind::Rsb:
      regs_[op.a] = add(~regs_[op.c], 0, 1);
      break;
    case OpKind::CmpReg:
      add(read(op.b), ~read(op.c), 1);
      break;
    case OpKind::Cmn:
      add(regs_[op.b], regs_[op.c], 0);
      break;
    case OpKind::Mul:
      result(regs_[op.b] * regs_[op.c]);
      if (config_.slow_multiplier) t_ += 31;
      break;

    case OpKind::AddHigh:
      if constexpr (V7) {
        if (op.a == kSp && below_stack_limit((regs_[op.b] + read(op.c)) & ~3U)) break;
      }
      set_reg(op.a, regs_[op.b] + read(op.c));
      break;
    case OpKind::MovHigh:
      if constexpr (V7) {
        if (op.a == kSp && below_stack_limit(read(op.c) & ~3U)) break;
      }
      set_reg(op.a, read(op.c));
      break;
    case OpKind::AddToPc:
      register_branch((pc + read(op.c)) & ~1U);
      break;
    case OpKind::MovToPc:
      register_branch(read(op.c) & ~1U);
      break;
    case OpKind::Bx:
      if (returns_from_exception(read(op.c))) {
        m7_loaded_return_ = false;
        if (t_ >= next_interrupt_) {  // Too late to be preempted, except in this cycle.
          again();
          break;
        }
        if constexpr (!V7) t_ += kBranchExtra;
      } else {
        register_branch(pc_);
      }
      branch_exchange(read(op.c));
      break;
    case OpKind::Blx: {
      const std::uint32_t target = read(op.c);
      regs_[kLr] = pc_ | 1;
      register_branch(pc_);
      pc_ = target & ~1U;
      thumb_ = (target & 1) != 0;
      if (!thumb_) attention_ = true;
      break;
    }
    case OpKind::B:
      branch(pc + op.imm);
      break;
    case OpKind::BCond:
      if (branch_condition(op.a)) branch(pc + op.imm);
      break;
    case OpKind::Bl:
      regs_[kLr] = (pc_ + 2) | 1;
      pc_ = pc + op.imm;
      refill(V7 ? kBranchExtra : kBranchLinkExtra);  // 2 cycles on the Cortex-M4, as B.
      if constexpr (V7) m4_check_early_target();
      break;

    case OpKind::LdrLiteral:
      if constexpr (V7) {
        access_v7<M4>((pc & ~3U) + op.imm, 4, 0, op.a);
      } else {
        access_one((pc & ~3U) + op.imm, 4, false, false, op.a);
      }
      break;
    case OpKind::StoreReg:
      if constexpr (V7) {
        access_v7<M4>(regs_[op.b] + regs_[op.imm], op.c, kWrite, op.a);
      } else {
        access_one(regs_[op.b] + regs_[op.imm], op.c, true, false, op.a);
      }
      break;
    case OpKind::LoadReg:
      if constexpr (V7) {
        access_v7<M4>(regs_[op.b] + regs_[op.imm], op.c, 0, op.a);
      } else {
        access_one(regs_[op.b] + regs_[op.imm], op.c, false, false, op.a);
      }
      break;
    case OpKind::LoadSignedReg:
      if constexpr (V7) {
        access_v7<M4>(regs_[op.b] + regs_[op.imm], op.c, kSignExtend, op.a);
      } else {
        access_one(regs_[op.b] + regs_[op.imm], op.c, false, true, op.a);
      }
      break;
    case OpKind::StoreImm:
      if constexpr (V7) {
        access_v7<M4>(regs_[op.b] + op.imm, op.c, kWrite, op.a);
      } else {
        access_one(regs_[op.b] + op.imm, op.c, true, false, op.a);
      }
      break;
    case OpKind::LoadImm:
      if constexpr (V7) {
        access_v7<M4>(regs_[op.b] + op.imm, op.c, 0, op.a);
      } else {
        access_one(regs_[op.b] + op.imm, op.c, false, false, op.a);
      }
      break;

    case OpKind::Push:
    case OpKind::Stm: {
      const auto count = static_cast<unsigned>(std::popcount(op.imm));
      const bool push = op.kind == OpKind::Push;
      if constexpr (V7) {
        if (push && below_stack_limit(regs_[kSp] - count * 4)) break;
      }
      const unsigned base = push ? kSp : op.b;
      begin(After::StoreMultiple, push ? regs_[kSp] - count * 4 : regs_[base], count, true);
      transfer_.base = static_cast<std::uint8_t>(base);
      // PUSH moves the stack pointer down, and STM moves its base up.
      transfer_.writeback = static_cast<std::uint8_t>(base);
      transfer_.written = push ? transfer_.addr : transfer_.addr + count * 4;
      unsigned i = 0;
      for (std::uint32_t list = op.imm; list != 0; list &= list - 1) {
        transfer_.data[i++] = regs_[static_cast<std::size_t>(std::countr_zero(list))];
      }
      break;
    }
    case OpKind::Pop:
    case OpKind::PopPc:
    case OpKind::Ldm: {
      const bool pop = op.kind != OpKind::Ldm;
      const unsigned base = pop ? kSp : op.b;
      const auto count = static_cast<unsigned>(std::popcount(op.imm));
      if constexpr (V7) {
        if (pop && below_stack_limit(regs_[kSp] + count * 4)) break;
      }
      begin(pop ? After::Pop : After::LoadMultiple, regs_[base], count, false);
      transfer_.base = static_cast<std::uint8_t>(base);
      transfer_.registers = op.imm;
      // LDM leaves its base alone if the base is also loaded.
      if ((op.imm >> base & 1) == 0) {
        transfer_.writeback = static_cast<std::uint8_t>(base);
        transfer_.written = transfer_.addr + count * 4;
      }
      // On the Cortex-M4, POP {PC} takes a cycle more, as measured on an nRF52840.
      if (op.kind == OpKind::PopPc) transfer_.extra = kPopPcExtra + (V7 && !v8_ ? 1 : 0);
      break;
    }

    case OpKind::Adr:
      regs_[op.a] = (pc & ~3U) + op.imm;
      break;
    case OpKind::AddSpImm:
      regs_[op.a] = regs_[kSp] + op.imm;
      break;
    case OpKind::AdjustSp:
      if constexpr (V7) {
        if (below_stack_limit(regs_[kSp] + op.imm)) break;
      }
      regs_[kSp] += op.imm;
      break;

    case OpKind::Sxth:
      regs_[op.a] = static_cast<std::uint32_t>(static_cast<std::int16_t>(regs_[op.c]));
      break;
    case OpKind::Sxtb:
      regs_[op.a] = static_cast<std::uint32_t>(static_cast<std::int8_t>(regs_[op.c]));
      break;
    case OpKind::Uxth:
      regs_[op.a] = regs_[op.c] & 0xFFFF;
      break;
    case OpKind::Uxtb:
      regs_[op.a] = regs_[op.c] & 0xFF;
      break;
    case OpKind::Rev:
      regs_[op.a] = __builtin_bswap32(regs_[op.c]);
      break;
    case OpKind::Rev16:
      regs_[op.a] = std::rotl(__builtin_bswap32(regs_[op.c]), 16);
      break;
    case OpKind::Revsh:
      regs_[op.a] = static_cast<std::uint32_t>(
          static_cast<std::int16_t>(__builtin_bswap32(regs_[op.c]) >> 16));
      break;

    case OpKind::Cps:
      if (privileged()) {
        primask_ = op.imm != 0;
        unmasked_at_ = primask_ ? 0 : t_ + kUnmaskDelay;
        attention_ = true;
      }
      break;
    case OpKind::Svc:
      // Escalates if it cannot be taken now. The return address is still the next
      // instruction, as measured on an RP2040.
      if (const unsigned svc = exception::instance(exception::kSvCall, secure_ || !security_);
          nvic_.group_level(svc) >= execution_priority()) {
        hfsr_ |= 1U << 30;  // FORCED, which only Armv7-M can read.
        notify_fault(Fault::SvcPriority, 0);
        escalate();
      } else {
        nvic_.pend(svc, t_);
        attention_ = true;
      }
      break;
    case OpKind::Nop:
      break;
    case OpKind::Wfe:
      if (has_event()) {
        ++t_;
        event_ = false;
      } else if (!wait_for_pending(execution_priority())) {
        phase_ = Phase::WaitingEvent;
      }
      break;
    case OpKind::Wfi:
      if (!wait_for_pending(nvic_.active_priority())) phase_ = Phase::Sleeping;
      break;
    // On the Cortex-M4, MRS, MSR, DSB and DMB take one cycle, as measured on an nRF52840,
    // and ISB three. On the M0+, all take three.
    case OpKind::Mrs:
      pc_ += 2;
      if (!V7) refetch(kSpecialExtra);
      set_reg(op.a, read_special(op.imm));
      break;
    case OpKind::Msr:
      pc_ += 2;
      if (!V7) refetch(kSpecialExtra);
      write_special(op.imm, read(op.b), op.c);
      break;
    case OpKind::Barrier:
      pc_ += 2;
      if (!V7 || op.imm == kIsb) {
        refetch(V7 && v8_ ? 1 : kSpecialExtra);
      } else if (v8_) {
        ++t_;  // The Cortex-M33's DSB and DMB take 2 cycles.
      }
      break;
    // These common Thumb-2 operations have the same one-cycle execution
    // cost as the narrow ALU and memory instructions. Decode them through
    // the same dispatch instead of entering the extended-instruction switch.
    case OpKind::Sbfx:
    case OpKind::Ubfx:
      if constexpr (V7) {
        pc_ += 2;
        const unsigned lsb = op.imm & 0xFF;
        const unsigned width = op.imm >> 8;
        const std::uint32_t field = regs_[op.b] << (32 - lsb - width);
        regs_[op.a] =
            op.kind == OpKind::Sbfx
                ? static_cast<std::uint32_t>(static_cast<std::int32_t>(field) >> (32 - width))
                : field >> (32 - width);
      }
      break;
    case OpKind::MulW:
      if constexpr (V7) {
        pc_ += 2;
        regs_[op.a] = regs_[op.b] * regs_[op.c];
      }
      break;
    case OpKind::Mla:
      if constexpr (V7) {
        pc_ += 2;
        regs_[op.a] = regs_[op.b] * regs_[op.c] + regs_[op.imm];
      }
      break;
    case OpKind::Mls:
      if constexpr (V7) {
        pc_ += 2;
        regs_[op.a] = regs_[op.imm] - regs_[op.b] * regs_[op.c];
      }
      break;
    case OpKind::CmpImmW:
      if constexpr (V7) {
        pc_ += 2;
        add(read(op.b), ~op.imm, 1);
      }
      break;
    case OpKind::EorShift:
      if constexpr (V7) {
        pc_ += 2;
        const Shifted m = shift_c(regs_[op.imm & 0xF], op.imm >> 8 & 0xFF, op.imm >> 16, flag_c_);
        if (op.a == kSp && below_stack_limit(m.value & ~3U)) break;
        const std::uint32_t value = read(op.b) ^ m.value;
        if ((op.c & kS) != 0) {
          set_nz(value);
          flag_c_ = m.carry;
        }
        regs_[op.a] = op.a == kSp ? value & ~3U : value;
      }
      break;
    case OpKind::LoadW:
    case OpKind::StoreW:
    case OpKind::LoadRegW:
    case OpKind::StoreRegW:
      if constexpr (V7) {
        pc_ += 2;
        const bool store = op.kind == OpKind::StoreW || op.kind == OpKind::StoreRegW;
        unsigned flags = store ? kWrite : 0;
        if ((op.c & kSigned) != 0) flags |= kSignExtend;
        if ((op.c & kUser) != 0) flags |= kUnprivileged;
        const std::uint32_t size = op.c & 7;
        if (op.kind == OpKind::LoadRegW || op.kind == OpKind::StoreRegW) {
          access_v7<M4>(regs_[op.b] + (regs_[op.imm & 0xF] << (op.imm >> 8)), size, flags, op.a);
          break;
        }
        const std::uint32_t base = op.b == 15 ? pc & ~3U : regs_[op.b];
        const std::uint32_t offset = (op.c & kAdd) != 0 ? base + op.imm : base - op.imm;
        access_v7<M4>((op.c & kIndex) != 0 ? offset : base, size, flags, op.a,
                      (op.c & kWriteback) != 0 ? op.b : kNoRegister, offset);
      }
      break;
    case OpKind::Breakpoint:
    case OpKind::Hooked:
    case OpKind::Bkpt:
    case OpKind::Sev:
      break;  // Handled above.
    default:
      if constexpr (V7) execute_v7(op);
      break;
  }
}

// 16-bit instructions that set the flags outside IT blocks, but not inside them.
constexpr bool sets_flags_outside_it(OpKind kind) {
  switch (kind) {
    case OpKind::LslImm:
    case OpKind::LsrImm:
    case OpKind::AsrImm:
    case OpKind::AddReg:
    case OpKind::SubReg:
    case OpKind::AddImm:
    case OpKind::SubImm:
    case OpKind::MovImm:
    case OpKind::And:
    case OpKind::Eor:
    case OpKind::Orr:
    case OpKind::Bic:
    case OpKind::Mvn:
    case OpKind::LslReg:
    case OpKind::LsrReg:
    case OpKind::AsrReg:
    case OpKind::RorReg:
    case OpKind::Adc:
    case OpKind::Sbc:
    case OpKind::Rsb:
    case OpKind::Mul:
      return true;
    default:
      return false;
  }
}

// An instruction in an IT block: it runs only if its condition passes.
void Cpu::execute_it(const Op& op) {
  const bool pass = condition(itstate_ >> 4U);
  // Move on to the next instruction's condition, or leave the block.
  itstate_ = (itstate_ & 7) == 0
                 ? 0
                 : static_cast<std::uint8_t>((itstate_ & 0xE0) | ((itstate_ << 1) & 0x1F));
  if (!pass && op.kind != OpKind::Bkpt) {
    instruction_ = pc_;
    pc_ += is_wide_kind(op) ? 4 : 2;
    ++t_;
    ++instructions_;
    return;
  }
  // On the Cortex-M4, an ISB that runs ends the IT block: the instructions left in it run
  // whatever their conditions. Measured on an nRF52840. DSB and DMB do not, nor does an
  // ISB that is skipped. The Cortex-M33 carries on with the block, as measured on an
  // MCXN947.
  if (op.kind == OpKind::Barrier && op.imm == kIsb && !v8_) itstate_ = 0;
  if (!sets_flags_outside_it(op.kind)) {
    execute<true>(op);
    return;
  }
  const std::uint32_t n = flag_n_;
  const std::uint32_t z = flag_z_;
  const bool c = flag_c_;
  const bool v = flag_v_;
  execute<true>(op);
  flag_n_ = n;
  flag_z_ = z;
  flag_c_ = c;
  flag_v_ = v;
}

// --- Private peripherals ---

bool Cpu::peek_system(Addr addr, std::uint32_t& value) const {
  if ((addr & 3) != 0 || !is_private(addr)) return false;
  struct Peeking {
    bool& on;
    explicit Peeking(bool& flag) : on(flag) { on = true; }
    ~Peeking() { on = false; }
  } const peeking{const_cast<Cpu*>(this)->peeking_};
  if (addr == kSystControl) {
    value = (security_ && !secure_ ? systick_ns_ : systick_).peek_control(t_);
    return true;
  }
  if (addr == kSystCurrent) {
    value = (security_ && !secure_ ? systick_ns_ : systick_).peek_current(t_);
    return true;
  }
  if (security_ && (addr & ~0xFFFU) == 0xE002'E000) {
    if (!secure_) {
      value = 0;
      return true;
    }
    const Addr mapped = addr - 0x2'0000;
    if (mapped == kSystControl) {
      value = systick_ns_.peek_control(t_);
      return true;
    }
    if (mapped == kSystCurrent) {
      value = systick_ns_.peek_current(t_);
      return true;
    }
    // Read as Non-secure state would. Swapping the banked registers twice restores them, but
    // also forgets what the core keeps between instructions, which a read must not change.
    auto* self = const_cast<Cpu*>(this);
    const Addr prefetched = prefetched_;
    const bool attention = attention_;
    const Addr fetch_low = fetch_low_;
    const Addr fetch_high = fetch_high_;
    const std::uint64_t data_low = data_low_;
    const std::uint64_t data_span = data_span_;
    self->switch_state(false);
    value = self->system_read_v7(mapped);
    self->switch_state(true);
    self->prefetched_ = prefetched;
    self->attention_ = attention;
    self->fetch_low_ = fetch_low;
    self->fetch_high_ = fetch_high;
    self->data_low_ = data_low;
    self->data_span_ = data_span;
    return true;
  }
  auto* self = const_cast<Cpu*>(this);
  value = v7_ ? self->system_read_v7(addr) : self->system_read(addr);
  return true;
}

bool Cpu::system_access(Addr addr, bool write, std::uint32_t& data) {
  if (!privileged()) return false;
  sync_systick();
  if (write) {
    system_write(addr, data);
  } else {
    data = system_read(addr);
  }
  return true;
}

// Registers that are not implemented read as zero.
std::uint32_t Cpu::unmodelled_read(Addr addr) {
  std::uint32_t value = 0;
  if (register_hook_ && !peeking_) register_hook_(addr, 4, false, value, instruction_, t_);
  return value;
}

void Cpu::unmodelled_write(Addr addr, std::uint32_t data, std::uint32_t lanes) {
  if (!register_hook_) return;
  const auto shift = static_cast<std::uint32_t>(std::countr_zero(lanes));
  std::uint32_t value = (data & lanes) >> shift;
  register_hook_(addr + shift / 8, static_cast<std::uint32_t>(std::popcount(lanes)) / 8, true,
                 value, instruction_, t_);
}

bool Cpu::poke_system(Addr addr, std::uint32_t value) {
  if ((addr & 3) != 0 || !is_private(addr)) return false;
  if (v7_) return system_access_v7(addr, 4, true, true, value);
  sync_systick();
  system_write(addr, value);
  return true;
}

std::uint32_t Cpu::system_read(Addr addr) {
  if (config_.mpu && addr - kMpu < kMpuSize) return mpu_.read(addr - kMpu);
  if (addr >= kIpr && addr < kIpr + 32) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
      const int priority = nvic_.priority(exception::kFirstIrq + addr - kIpr + i);
      value |= static_cast<std::uint32_t>(priority) << (8 * i);
    }
    return value;
  }
  switch (addr) {
    case kSystControl:
      return systick_.read_control();
    case kSystReload:
      return systick_.reload();
    case kSystCurrent:
      return systick_.current(t_);
    case kSystCalib:
      return config_.systick_calib;
    case kIser:
    case kIcer:
      return nvic_.irqs_enabled();
    case kIspr:
    case kIcpr:
      return nvic_.irqs_pending();
    case kCpuid:
      return config_.cpuid != 0 ? config_.cpuid : 0x410C'C601U;  // Cortex-M0+ r0p1.
    case kIcsr: {
      const unsigned next = nvic_.next(Nvic::kThreadPriority);
      return ipsr_ | (next << 12) | (nvic_.any_irq_pending() ? 1U << 22 : 0U) |
             (nvic_.pending(exception::kSysTick) ? 1U << 26 : 0U) |
             (nvic_.pending(exception::kPendSv) ? 1U << 28 : 0U) |
             (nvic_.pending(exception::kNmi) ? 1U << 31 : 0U);
    }
    case kVtor:
      return vtor_;
    case kAircr:
      return kAircrKey << 16;
    case kScr:
      return (sleep_on_exit_ ? 2U : 0U) | (send_event_on_pend_ ? 16U : 0U);
    case kCcr:
      return 0x208;  // Stack alignment, and traps for unaligned access.
    case kShpr2:
      return static_cast<std::uint32_t>(nvic_.priority(exception::kSvCall)) << 24;
    case kShpr3:
      return (static_cast<std::uint32_t>(nvic_.priority(exception::kPendSv)) << 16) |
             (static_cast<std::uint32_t>(nvic_.priority(exception::kSysTick)) << 24);
    case kShcsr:
      return nvic_.pending(exception::kSvCall) ? 1U << 15 : 0;
    default:
      return unmodelled_read(addr);
  }
}

void Cpu::system_write(Addr addr, std::uint32_t data) {
  if (config_.mpu && addr - kMpu < kMpuSize) {
    mpu_.write(addr - kMpu, data);
    return;
  }
  attention_ = true;
  const Cycle written = t_ + 1;  // Writes take effect at the end of the access.
  const Cycle ready = t_ + kRecognitionDelay;
  if (addr >= kIpr && addr < kIpr + 32) {
    for (unsigned i = 0; i < 4; ++i) {
      nvic_.set_priority(exception::kFirstIrq + addr - kIpr + i, data >> (8 * i), ready);
    }
    return;
  }
  switch (addr) {
    case kSystControl:
      sync_systick(written);
      systick_.write_control(written, data);
      break;
    case kSystReload:
      sync_systick(written);
      systick_.write_reload(written, data);
      break;
    case kSystCurrent:
      sync_systick(written);
      systick_.clear_current(written);
      break;
    case kIser:
      nvic_.enable_irqs(data, ready);
      break;
    case kIcer:
      nvic_.disable_irqs(data);
      break;
    case kIspr:
      nvic_.pend_irqs(data, ready);
      break;
    case kIcpr:
      nvic_.unpend_irqs(data);
      break;
    case kIcsr:
      if ((data >> 31 & 1) != 0) nvic_.pend(exception::kNmi, ready);
      if ((data >> 28 & 1) != 0) nvic_.pend(exception::kPendSv, ready);
      if ((data >> 27 & 1) != 0) nvic_.unpend(exception::kPendSv);
      if ((data >> 26 & 1) != 0) nvic_.pend(exception::kSysTick, ready);
      if ((data >> 25 & 1) != 0) nvic_.unpend(exception::kSysTick);
      break;
    case kVtor:
      if (config_.vtor) vtor_ = data & ~0xFFU;
      break;
    case kAircr:
      if ((data >> 16) == kAircrKey && (data & kAircrResetRequest) != 0) {
        phase_ = Phase::AwaitingReset;
        if (hooks_.system_reset) hooks_.system_reset();
      }
      break;
    case kScr:
      sleep_on_exit_ = (data & 2) != 0;
      send_event_on_pend_ = (data & 16) != 0;
      break;
    case kShpr2:
      nvic_.set_priority(exception::kSvCall, data >> 24, ready);
      break;
    case kShpr3:
      nvic_.set_priority(exception::kPendSv, data >> 16, ready);
      nvic_.set_priority(exception::kSysTick, data >> 24, ready);
      break;
    case kSystCalib:
    case kCpuid:
    case kCcr:
    case kShcsr:
      break;  // Read-only, or no more of it than reads.
    default:
      unmodelled_write(addr, data, ~0U);
      break;
  }
}

}  // namespace fluffy
