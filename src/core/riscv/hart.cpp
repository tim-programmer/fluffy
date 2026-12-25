// SPDX-License-Identifier: Apache-2.0
#include "core/riscv/hart.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/riscv/decode.hpp"

namespace fluffy::riscv {
namespace {

// mstatus fields.
constexpr std::uint32_t kMie = 1U << 3;
constexpr std::uint32_t kMpie = 1U << 7;
constexpr unsigned kMppShift = 11;
constexpr std::uint32_t kMpp = 3U << kMppShift;
constexpr std::uint32_t kMprv = 1U << 17;
constexpr std::uint32_t kTw = 1U << 21;

// What the ESP32-C6 lets firmware write, measured by writing all ones: UIE, MIE, UPIE, MPIE,
// MPP and TW. Its reset value has MPP machine and TW set.
constexpr std::uint32_t kEspMstatusWritable = 0x0020'1899;
constexpr std::uint32_t kEspMstatusReset = 0x0020'1800;
constexpr std::uint32_t kEspMisa = 0x4090'3105;  // RV32 IMAC, U, and non-standard (X).
constexpr std::uint32_t kEspMideleg = 0x0000'0111;
constexpr std::uint32_t kEspTdata1 = 0x23E0'0000;  // An address match trigger, as read.
constexpr std::uint32_t kEspTdata1Writable = 0x0010'00CF;
// tdata1's fields.
constexpr std::uint32_t kTriggerLoad = 1U << 0;
constexpr std::uint32_t kTriggerStore = 1U << 1;
constexpr std::uint32_t kTriggerExecute = 1U << 2;
constexpr std::uint32_t kTriggerUser = 1U << 3;
constexpr std::uint32_t kTriggerMachine = 1U << 6;
constexpr std::uint32_t kTriggerRange = 1U << 7;  // tdata2 is a base and size, as in pmpaddr.
constexpr std::uint32_t kTriggerHit = 1U << 20;
// tcontrol's: whether triggers work in machine mode, and whether they will after MRET.
constexpr std::uint32_t kMte = 1U << 3;
constexpr std::uint32_t kMpte = 1U << 7;
// mstatus's, for user mode's own interrupts.
constexpr std::uint32_t kUie = 1U << 0;
constexpr std::uint32_t kUpie = 1U << 4;
// pmpcfg's fields.
constexpr std::uint32_t kPmpLock = 1U << 7;
constexpr std::uint32_t kEspMpcer = 0x0001'FFFF;
constexpr std::uint32_t kEspMpcmr = 0x0000'0003;  // Count enable and saturation.

constexpr std::uint32_t sext(std::uint32_t value, unsigned bits) {
  const std::uint32_t sign = 1U << (bits - 1);
  return (value ^ sign) - sign;
}

// What an AMO's funct5 stands for, or None if it is reserved.
Atomic atomic_operation(std::uint32_t funct5) {
  switch (funct5) {
    case 0x00:
      return Atomic::Add;
    case 0x01:
      return Atomic::Swap;
    case 0x04:
      return Atomic::Xor;
    case 0x08:
      return Atomic::Or;
    case 0x0C:
      return Atomic::And;
    case 0x10:
      return Atomic::Min;
    case 0x14:
      return Atomic::Max;
    case 0x18:
      return Atomic::MinU;
    case 0x1C:
      return Atomic::MaxU;
    default:
      return Atomic::None;
  }
}

// How far past its LR.W an SC.W can start: the 16 instructions between them that the standard
// allows for, and the LR.W itself. Measured on the ESP32-C6.
constexpr std::uint32_t kReservationReach = 68;
constexpr std::uint32_t kLpReservationReach = 66;

bool is_csr_instruction(const Op& op, std::uint32_t insn) {
  return op.kind == OpKind::ReadCsr ||
         (op.kind == OpKind::Slow && (insn & 0x7F) == 0x73 && (insn >> 12 & 3) != 0);
}

// The counter's registers from 0x7E0 are also at 0x800, where user mode reaches them.
unsigned counter_register(unsigned number) {
  return number >= 0x800 && number <= 0x802 ? number - 0x20 : number;
}

}  // namespace

std::string_view profile_name(Profile profile) {
  switch (profile) {
    case Profile::Esp32C6Hp:
      return "esp32-c6-hp";
    case Profile::Esp32C6Lp:
      return "esp32-c6-lp";
    case Profile::Generic:
      break;
  }
  return "generic";
}

std::optional<Config> profile_named(std::string_view name) {
  for (const Config& config : {Config{}, esp32c6_hp(), esp32c6_lp()}) {
    if (name == profile_name(config.profile)) return config;
  }
  return std::nullopt;
}

std::string set_extensions(Config& config, const std::vector<std::string>& names) {
  if (config.profile != Profile::Generic) {
    return "only the generic profile takes a list of extensions";
  }
  std::uint32_t extensions = 0;
  std::array<const VendorExtension*, 4> vendor{};
  std::size_t vendors = 0;
  for (auto name = names.begin(); name != names.end(); ++name) {
    if (std::find(names.begin(), name, *name) != name) {
      return "extension " + *name + " is listed twice";
    }
    if (*name == "m") {
      extensions |= kM;
    } else if (*name == "a") {
      extensions |= kA;
    } else if (*name == "c") {
      extensions |= kC;
    } else if (const VendorExtension* found = vendor_extension(*name); found != nullptr) {
      if (vendors == vendor.size()) return "too many vendor extensions";
      vendor[vendors++] = found;
    } else if (*name != "zicsr" && *name != "zifencei") {
      // Zicsr and Zifencei are always there: firmware needs them to set up its traps.
      return "unknown extension '" + *name + "'";
    }
  }
  config.extensions = extensions;
  config.vendor = vendor;
  return {};
}

std::string_view validate(const Config& config) noexcept {
  if ((config.extensions & ~kKnownExtensions) != 0) return "unknown extension";
  if (const auto problem = validate(config.vendor); !problem.empty()) return problem;
  if (config.profile == Profile::Esp32C6Hp && config.extensions != (kM | kA | kC)) {
    return "the ESP32-C6 HP CPU is RV32IMAC: its extensions cannot be changed";
  }
  if (config.profile == Profile::Esp32C6Lp && config.extensions != (kM | kA | kC)) {
    return "the ESP32-C6 LP core is RV32IMAC: its extensions cannot be changed";
  }
  if ((config.reset_pc & ((config.extensions & kC) != 0 ? 1U : 3U)) != 0) {
    return "the reset address is not aligned";
  }
  return {};
}

Hart::Hart(const Config& config) : config_(config) {
  if (const auto problem = validate(config); !problem.empty()) {
    throw std::invalid_argument(std::string(problem));
  }
  reset(0);
}

void Hart::reset(Cycle at) {
  x_ = {};
  pc_ = instruction_pc_ = config_.reset_pc;
  privilege_ = Privilege::Machine;
  phase_ = Phase::Boundary;
  instruction_ = 0;  // Reset may come part-way through an instruction.
  length_ = 0;
  at_ = reset_at_ = now_ = at;
  reservation_.reset();
  timing_ = esp32c6() ? kEsp32C6Timing : Timing{};
  pipeline_ = {};
  op_ = {};
  begun_ = false;
  extra_ = 0;
  hazards_ = uncounted_ = 0;
  events_seen_ = {};
  retired_ = 0;
  hooks_ran_ = stop_next_ = stepping_ = discard_fetch_ = false;
  resume_at_.reset();
  halt_reason_ = HaltReason::None;
  stop_reason_ = HaltReason::Requested;
  last_trap_.reset();
  mstatus_ = esp32c6() ? kEspMstatusReset : kMpp;
  mie_ = 0;  // mip follows the interrupt inputs, which keep their levels.
  mtvec_ = esp32c6() ? 1 : 0;
  mscratch_ = mepc_ = mcause_ = mtval_ = 0;
  mideleg_ = esp32c6() ? kEspMideleg : 0;
  cycle_offset_ = instret_offset_ = 0;
  pmpcfg_ = {};
  pmpaddr_ = {};
  if (pmp_locked_) map_changed();
  pmp_locked_ = false;
  uie_ = uepc_ = ucause_ = 0;
  utvec_ = 1;
  triggers_.fill({.control = kEspTdata1});
  tselect_ = tcontrol_ = 0;
  triggers_armed_ = false;
  pma_ = {};
  user_csrs_ = {};
  counting_from_ = 0;
  mpcer_ = 0;
  mpcmr_ = esp32c6() ? kEspMpcmr : 0;
  mpccr_ = 0;
  mpccr_cycles_ = 0;
  mpccr_retired_ = 0;
  if (lp_core()) reset_lp(at);
}

std::uint32_t Hart::reach() const { return lp_core() ? kLpReservationReach : kReservationReach; }

void Hart::end_reservation() {
  if (!reservation_) return;
  reservation_.reset();
  if (!hooks_.unlock) return;
  hooks_.unlock();
  called_host_ = true;  // Another master may go on now, before the horizon.
}

void Hart::set_interrupt(unsigned line, bool level) {
  if (line >= 32) return;
  const std::uint32_t bit = 1U << line;
  mip_ = level ? mip_ | bit : mip_ & ~bit;
  if (level && phase_ == Phase::Asleep && wakes()) hooks_.wake();
}

void Hart::add_breakpoint(Addr addr) {
  if (std::find(breakpoints_.begin(), breakpoints_.end(), addr) == breakpoints_.end()) {
    breakpoints_.push_back(addr);
  }
}

void Hart::remove_breakpoint(Addr addr) { std::erase(breakpoints_, addr); }

void Hart::add_watchpoint(Addr addr, std::uint32_t size, Watch kind) {
  watchpoints_.push_back({addr, size, kind});
}

void Hart::remove_watchpoint(Addr addr, std::uint32_t size, Watch kind) {
  const auto found =
      std::find(watchpoints_.begin(), watchpoints_.end(), Watchpoint{addr, size, kind});
  if (found != watchpoints_.end()) watchpoints_.erase(found);
}

void Hart::watch(Addr addr, std::uint32_t size, bool write) {
  const Watch kind = write ? Watch::Write : Watch::Read;
  for (const Watchpoint& w : watchpoints_) {
    const bool overlaps =
        addr < std::uint64_t{w.addr} + w.size && w.addr < std::uint64_t{addr} + size;
    if (!overlaps || (static_cast<unsigned>(w.kind) & static_cast<unsigned>(kind)) == 0) continue;
    stop_next_ = true;
    stop_reason_ = HaltReason::Watchpoint;
    watched_address_ = std::max(addr, w.addr);
    watched_kind_ = w.kind;
    return;
  }
}

void Hart::resume(bool only_after_breakpoint) {
  resume_at_.reset();
  if (!only_after_breakpoint || halt_reason_ == HaltReason::Breakpoint) resume_at_ = pc_;
  halt_reason_ = HaltReason::None;
  stop_reason_ = HaltReason::Requested;
  stop_next_ = stepping_ = false;
}

void Hart::set_instruction_limit(std::uint64_t total) {
  limit_left_ = total == kNever ? kNever : total > retired_ ? total - retired_ : 0;
  if (limit_left_ == 0) {
    limit_left_ = kNever;
    stop_next_ = true;
    stop_reason_ = HaltReason::InstructionLimit;
  }
}

void Hart::set_pc(Addr pc) {
  pc_ = pc;
  resume_at_.reset();
  hooks_ran_ = false;
  if (lp_) {
    refetch_lp();
    return;
  }
  switch (phase_) {
    case Phase::Asleep:  // It wakes to run from there.
      phase_ = Phase::Boundary;
      hooks_.wake();
      break;
    case Phase::Waiting:
      discard_fetch_ = length_ == 0;
      break;
    case Phase::FetchHigh:
    case Phase::Execute:
      phase_ = Phase::Boundary;
      instruction_ = 0;
      length_ = 0;
      break;
    case Phase::Boundary:
    case Phase::Data:
      break;
  }
}

std::uint64_t Hart::add_code_hook(Addr begin, std::uint64_t end, CodeHook hook) {
  code_hooks_.push_back({next_code_hook_, begin, end, std::move(hook)});
  return next_code_hook_++;
}

void Hart::remove_code_hook(std::uint64_t id) {
  const auto found = std::find_if(code_hooks_.begin(), code_hooks_.end(),
                                  [&](const HookRange& h) { return h.id == id; });
  if (found == code_hooks_.end()) return;
  if (calling_code_hooks_ == 0) {
    code_hooks_.erase(found);
  } else {
    found->end = found->begin;
  }
}

bool Hart::run_code_hooks() {
  const Addr at = pc_;
  hooks_ran_ = true;
  struct Guard {
    Hart& self;
    ~Guard() {
      if (--self.calling_code_hooks_ == 0) {
        std::erase_if(self.code_hooks_, [](const HookRange& h) { return h.end <= h.begin; });
      }
    }
  };
  ++calling_code_hooks_;
  const Guard guard{*this};
  // Hooks added by a hook wait for the next instruction.
  const std::size_t count = code_hooks_.size();
  for (std::size_t i = 0; i < count && pc_ == at; ++i) {
    const HookRange& hook = code_hooks_[i];
    if (at >= hook.begin && at < hook.end) hook.call(at);
  }
  return pc_ == at;
}

void Hart::end_instruction(bool counts) {
  hooks_ran_ = false;
  resume_at_.reset();
  if (stepping_) stop_next_ = true;
  if (counts && limit_left_ != kNever && --limit_left_ == 0) {
    limit_left_ = kNever;
    stop_next_ = true;
    stop_reason_ = HaltReason::InstructionLimit;
  }
}

bool Hart::at_breakpoint() const {
  return !breakpoints_.empty() && resume_at_ != pc_ &&
         std::find(breakpoints_.begin(), breakpoints_.end(), pc_) != breakpoints_.end();
}

Action Hart::stop_at_breakpoint(Cycle now) {
  stepping_ = false;
  halt_reason_ = HaltReason::Breakpoint;
  return Action::halt(now);
}

Action Hart::stop(Cycle now) {
  stop_next_ = stepping_ = false;
  halt_reason_ = std::exchange(stop_reason_, HaltReason::Requested);
  return Action::halt(now);
}

Action Hart::advance(Cycle now, Cycle horizon) {
  now_ = now;
  if (lp_) return advance_lp(now, horizon);
  if (at_ < now) at_ = now;
  Action action;
  called_host_ = false;
  for (;;) {
    if (at_ >= horizon) return Action::yield(horizon);
    if (at_ > now) return Action::yield(at_);
    switch (phase_) {
      case Phase::Asleep:
        if (stop_next_) return stop(now);
        if (!wakes()) return Action::sleep(now);
        phase_ = Phase::Boundary;
        break;
      case Phase::Boundary: {
        if (stop_next_) return stop(now);
        if (past_reservation()) end_reservation();
        if (!called_host_ && run_direct(now, horizon, action)) return action;
        if (take_interrupt()) break;
        if (!code_hooks_.empty() && !hooks_ran_) {
          called_host_ = true;
          if (!run_code_hooks()) break;
        }
        if (at_breakpoint()) return stop_at_breakpoint(now);
        instruction_pc_ = pc_;
        if (pmp_applies() && !pmp_allows(pc_, kPmpExecute)) {
          if (timing_.pipeline) at_ = now + 1;
          trap(kFetchFault, pc_);
          if (!timing_.pipeline) at_ = now + 1;  // Takes some time, as one from the bus does.
          break;
        }
        phase_ = Phase::Waiting;
        const bool compressed = has(kC);
        begun_ = false;
        return Action::access(now, {.addr = pc_,
                                    .size = compressed ? AccessSize::Half : AccessSize::Word,
                                    .instruction = true,
                                    .privileged = privilege_ == Privilege::Machine,
                                    .ahead = timing_.pipeline});
      }
      case Phase::FetchHigh:
        if (pmp_applies() && !pmp_allows(pc_ + 2, kPmpExecute)) {
          if (timing_.pipeline) at_ = now + 1;
          trap(kFetchFault, pc_ + 2);
          break;
        }
        phase_ = Phase::Waiting;
        return Action::access(now, {.addr = pc_ + 2,
                                    .size = AccessSize::Half,
                                    .instruction = true,
                                    .privileged = privilege_ == Privilege::Machine,
                                    .ahead = timing_.pipeline});
      case Phase::Execute:
        // One may have been added since the fetch, if a run ended during it.
        if (at_breakpoint()) return stop_at_breakpoint(now);
        if (timing_.pipeline && !begun_) {
          begun_ = true;
          at_ = now + begin_instruction(now);
          if (at_ != now) break;
        }
        if (trace_) trace_(now, pc_);
        if (timing_.pipeline) at_ = now + 1;
        if (!execute(now)) {
          if (phase_ == Phase::Asleep) break;
          phase_ = Phase::Waiting;
          return Action::access(now, next_request());
        }
        break;
      case Phase::Data:
        phase_ = Phase::Waiting;
        return Action::access(now, next_request());
      case Phase::Waiting:
        // complete() comes first. Nothing to do until it does.
        return Action::yield(horizon);
    }
  }
}

void Hart::complete(const BusResult& result) {
  if (lp_) {
    complete_lp(result);
    return;
  }
  at_ = result.done;
  if (discard_fetch_) {  // The PC has changed since.
    discard_fetch_ = false;
    instruction_ = 0;
    phase_ = Phase::Boundary;
    return;
  }
  if (length_ == 0) {  // Fetching: the low half is in instruction_ once it has arrived.
    if (result.fault) {
      trap(kFetchFault, pc_ + (instruction_ != 0 ? 2U : 0U));
      instruction_ = 0;
      return;
    }
    if (!has(kC)) {
      instruction_ = result.data;
      length_ = 4;
      phase_ = Phase::Execute;
    } else if (instruction_ == 0 && (result.data & 3) == 3) {
      // The low half of a 32-bit instruction, which is never zero.
      instruction_ = result.data & 0xFFFF;
      phase_ = Phase::FetchHigh;
    } else if (instruction_ != 0) {
      instruction_ |= (result.data & 0xFFFF) << 16;
      length_ = 4;
      phase_ = Phase::Execute;
    } else {
      instruction_ = result.data & 0xFFFF;
      length_ = 2;
      phase_ = Phase::Execute;
    }
    return;
  }

  // A data access.
  MemoryOp& op = memory_;
  const bool natural = op.addr % op.bytes == 0;
  if (result.fault) {
    const bool load = op.kind == MemoryOp::Kind::Load || op.kind == MemoryOp::Kind::LoadReserved;
    trap(load ? kLoadFault : kStoreFault, op.addr);
    return;
  }
  switch (op.kind) {
    case MemoryOp::Kind::Load:
      if (natural) {
        op.value = result.data;
        op.done = op.bytes;
      } else {
        op.value |= (result.data & 0xFF) << (8 * op.done);
        ++op.done;
      }
      if (op.done < op.bytes) {
        phase_ = Phase::Data;
        return;
      }
      set_reg(op.rd, op.sign ? sext(op.value, 8 * op.bytes) : op.value);
      break;
    case MemoryOp::Kind::Store:
      op.done += natural ? op.bytes : 1;
      if (op.done < op.bytes) {
        phase_ = Phase::Data;
        return;
      }
      break;
    case MemoryOp::Kind::LoadReserved:
      reservation_ = op.addr;
      reservation_pc_ = instruction_pc_;
      extra_ += timing_.load_reserved;
      set_reg(op.rd, result.data);
      break;
    case MemoryOp::Kind::StoreConditional:
      extra_ += timing_.store_conditional + (timing_.pipeline ? result.data : 0U);
      set_reg(op.rd, result.data);
      break;
    case MemoryOp::Kind::Atomic:
      // The bus has taken a second cycle for the write.
      extra_ += timing_.atomic - (timing_.atomic != 0 ? 1U : 0U);
      set_reg(op.rd, result.data);
      break;
  }
  retire(instruction_pc_ + length_);
}

BusRequest Hart::next_request() const {
  const MemoryOp& op = memory_;
  const bool natural = op.addr % op.bytes == 0;
  BusRequest request{.privileged = privilege_ == Privilege::Machine};
  if (natural) {
    request.addr = op.addr;
    request.size = static_cast<AccessSize>(op.bytes);
    request.write = op.kind != MemoryOp::Kind::Load && op.kind != MemoryOp::Kind::LoadReserved;
    request.atomic = op.atomic;
    request.locks = op.kind == MemoryOp::Kind::LoadReserved && hooks_.unlock != nullptr;
    request.data = op.bytes == 4 ? op.store : op.store & ((1U << (8 * op.bytes)) - 1);
  } else {
    request.addr = op.addr + op.done;
    request.size = AccessSize::Byte;
    request.write = op.kind == MemoryOp::Kind::Store;
    request.data = op.store >> (8 * op.done) & 0xFF;
    // The chip makes one access for each word.
    request.ahead = timing_.pipeline && op.done != 0 && request.addr % 4 != 0;
  }
  return request;
}

bool Hart::machine_interrupted() const {
  return pending() != 0 && (privilege_ != Privilege::Machine || (mstatus_ & kMie) != 0);
}

bool Hart::interrupted() const {
  return machine_interrupted() ||
         (privilege_ == Privilege::User && (mstatus_ & kUie) != 0 && user_pending() != 0);
}

bool Hart::take_interrupt() {
  if (!interrupted()) return false;
  called_host_ = true;
  if (timing_.pipeline) at_ = now_ + 1;
  const bool machine = machine_interrupted();
  const std::uint32_t pending_bits = machine ? pending() : user_pending();
  // The standard order: external, software, timer. Then other lines, lowest first. The
  // ESP32-C6 takes lines of equal priority lowest first, and has a controller for the rest.
  unsigned code = 0;
  if (hooks_.take_interrupt) {
    code = hooks_.take_interrupt(pending_bits);
  } else if (esp32c6()) {
    code = static_cast<unsigned>(std::countr_zero(pending_bits));
  } else if (lp_core() && pending_bits >> 16 != 0) {  // Ibex's fast interrupts go first.
    code = static_cast<unsigned>(std::countr_zero(pending_bits >> 16)) + 16;
  } else if (pending_bits & 1U << 11) {
    code = 11;
  } else if (pending_bits & 1U << 3) {
    code = 3;
  } else if (pending_bits & 1U << 7) {
    code = 7;
  } else {
    code = static_cast<unsigned>(std::countr_zero(pending_bits));
  }
  instruction_pc_ = pc_;
  if (machine) {
    trap(kInterruptBit | code, 0);
  } else {
    user_trap(code);
  }
  return true;
}

// Takes an interrupt in user mode, which stays in user mode. Trap hooks see machine mode's only.
void Hart::user_trap(std::uint32_t code) {
  end_reservation();
  end_instruction(false);
  uepc_ = pc_;
  ucause_ = kInterruptBit | code;
  mstatus_ = (mstatus_ & ~(kUie | kUpie)) | ((mstatus_ & kUie) != 0 ? kUpie : 0U);
  pc_ = (utvec_ & ~3U) + 4 * code;
  phase_ = Phase::Boundary;
}

bool Hart::pmp_allows(Addr addr, std::uint32_t need) const {
  const std::uint32_t word = addr >> 2;
  for (unsigned i = 0; i < pmpaddr_.size(); ++i) {
    const std::uint32_t config = pmpcfg_[i / 4] >> (8 * (i % 4)) & 0xFF;
    const std::uint32_t address = pmpaddr_[i];
    bool matches = false;
    switch (config >> 3 & 3) {
      case 0:
        break;
      case 1:  // From the address before it up to its own.
        matches = word >= (i == 0 ? 0 : pmpaddr_[i - 1]) && word < address;
        break;
      case 2:
        matches = word == address;
        break;
      default: {  // The ones at the end give the size.
        const std::uint32_t inside = address ^ (address + 1);
        matches = ((word ^ address) & ~inside) == 0;
      }
    }
    if (!matches) continue;
    if (privilege_ == Privilege::Machine && (config & kPmpLock) == 0) return true;
    return (config & need) == need;
  }
  return privilege_ == Privilege::Machine;
}

DirectWindow Hart::permitted(DirectWindow window, Addr addr) const {
  if (window.data == nullptr || !pmp_locked_) return window;
  std::uint64_t begin = window.base;
  std::uint64_t end = begin + window.size;
  for (unsigned i = 0; i < pmpaddr_.size(); ++i) {
    const std::uint32_t config = pmpcfg_[i / 4] >> (8 * (i % 4)) & 0xFF;
    const std::uint64_t address = pmpaddr_[i];
    std::uint64_t from = address;  // In words, up to but not including `to`.
    std::uint64_t to = address + 1;
    switch (config >> 3 & 3) {
      case 0:
        continue;
      case 1:
        from = i == 0 ? 0 : pmpaddr_[i - 1];
        to = address;
        break;
      case 2:
        break;
      default: {
        const std::uint64_t inside = address ^ (address + 1);
        from = address & ~inside;
        to = from + inside + 1;
      }
    }
    if (from >= to) continue;
    from *= 4;
    to *= 4;
    if (addr < from) {
      end = std::min(end, from);
    } else if (addr >= to) {
      begin = std::max(begin, to);
    } else {
      begin = std::max(begin, from);
      end = std::min(end, to);
      if ((config & kPmpLock) != 0) {
        window.readable = window.readable && (config & kPmpRead) != 0;
        window.writable = window.writable && (config & kPmpWrite) != 0;
        window.executable = window.executable && (config & kPmpExecute) != 0;
      }
      break;
    }
  }
  constexpr std::uint32_t kPage = DirectWindow::kPageSize;
  begin = (begin + kPage - 1) / kPage * kPage;
  if (end != std::uint64_t{window.base} + window.size) end = end / kPage * kPage;
  if (addr < begin || addr >= end) return {};
  const auto skipped = static_cast<std::uint32_t>(begin - window.base);
  window.data += skipped;
  window.versions += skipped / kPage;
  window.base += skipped;
  window.size = end - begin;
  return window;
}

void Hart::write_pmpcfg(unsigned index, std::uint32_t value) {
  std::uint32_t& reg = pmpcfg_[index];
  const std::uint32_t before = reg;
  for (unsigned shift = 0; shift < 32; shift += 8) {
    if ((reg >> shift & kPmpLock) == 0) {
      reg = (reg & ~(0xFFU << shift)) | (value & 0xFFU << shift);
    }
  }
  pmp_locked_ = std::any_of(pmpcfg_.begin(), pmpcfg_.end(),
                            [](std::uint32_t r) { return (r & 0x8080'8080) != 0; });
  if (pmp_locked_ && reg != before) map_changed();
}

bool Hart::triggered(Addr addr, std::uint32_t size, std::uint32_t kinds) {
  if (!triggers_armed_) return false;
  const bool machine = privilege_ == Privilege::Machine;
  if (machine && (tcontrol_ & kMte) == 0) return false;
  bool any = false;
  for (Trigger& trigger : triggers_) {
    if ((trigger.control & kinds) == 0) continue;
    if ((trigger.control & (machine ? kTriggerMachine : kTriggerUser)) == 0) continue;
    Addr first = trigger.address;
    std::uint32_t inside = 0;  // The bits of the address that may differ.
    if ((trigger.control & kTriggerRange) != 0) inside = first ^ (first + 1);
    first &= ~inside;
    // Whether [first, first + inside] and [addr, addr + size) overlap.
    if (first - addr >= size && addr - first > inside) continue;
    trigger.control |= kTriggerHit;
    any = true;
  }
  return any;
}

// Counts the instruction that has just retired.
void Hart::count_events(Addr next) {
  const std::uint32_t insn = length_ == 2 ? expand(instruction_) : instruction_;
  const std::uint32_t opcode = insn & 0x7F;
  std::uint32_t loads = 0;
  std::uint32_t stores = 0;
  if (opcode == 0x03 || opcode == 0x23 || opcode == 0x2F) {
    // One for each word that it touches.
    const std::uint32_t words = memory_.addr % 4 + memory_.bytes > 4 ? 2 : 1;
    const bool atomic = opcode == 0x2F;
    if (opcode == 0x03 || (atomic && memory_.kind != MemoryOp::Kind::StoreConditional)) {
      loads = words;
    }
    if (opcode == 0x23 || (atomic && memory_.kind != MemoryOp::Kind::LoadReserved)) {
      stores = words;
    }
  }
  const bool branch = opcode == 0x63;
  std::uint64_t count = 0;
  const std::array<std::uint32_t, 3> now{hazards_, pipeline_.idle, pipeline_.mispredictions};
  if (mpcer_ & 1U << 2) count += now[0] - events_seen_[0];
  if (mpcer_ & 1U << 4) count += now[1] - events_seen_[1];
  if (mpcer_ & 1U << 12) count += now[2] - events_seen_[2];
  events_seen_ = now;
  if (mpcer_ & 1U << 5) count += loads;
  if (mpcer_ & 1U << 6) count += stores;
  if ((mpcer_ & 1U << 8) && branch) ++count;
  if ((mpcer_ & 1U << 9) && branch && next != instruction_pc_ + length_) ++count;
  // These two miss the first instruction after the one that turns the counter on.
  if (retired_ > counting_from_ + 2) {
    if ((mpcer_ & 1U << 7) && (opcode == 0x6F || opcode == 0x67)) ++count;
    if ((mpcer_ & 1U << 10) && length_ == 2) ++count;
  }
  const std::uint64_t total = mpccr_ + count;
  mpccr_ =
      (mpcmr_ & 2) != 0 && total > 0xFFFF'FFFF ? 0xFFFF'FFFF : static_cast<std::uint32_t>(total);
}

void Hart::trap(std::uint32_t cause, std::uint32_t value) {
  end_reservation();
  called_host_ = true;
  const Addr epc = instruction_pc_;
  if (trap_hook_) {
    struct Guard {
      bool& flag;
      ~Guard() { flag = false; }
    };
    in_trap_hook_ = true;
    const Guard guard{in_trap_hook_};
    trap_hook_(Trap{cause, epc, value}, at_);
  }
  end_instruction((cause & kInterruptBit) == 0);
  last_trap_ = Trap{cause, epc, value};
  if (hooks_.exception && (cause & kInterruptBit) == 0) hooks_.exception();
  mepc_ = epc & (has(kC) ? ~1U : ~3U);
  mcause_ = cause;
  mtval_ = value;
  std::uint32_t status = mstatus_ & ~(kMpie | kMie | kMpp);
  if (mstatus_ & kMie) status |= kMpie;
  status |= static_cast<std::uint32_t>(privilege_) << kMppShift;
  mstatus_ = status;
  tcontrol_ = (tcontrol_ & kMte) != 0 ? kMpte : 0;
  privilege_ = Privilege::Machine;
  const Addr base = mtvec_ & ~3U;
  if (timing_.pipeline) {
    at_ += timing_.trap;
    pipeline_.followed(Pipeline::kLanded);
  }
  pc_ = (cause & kInterruptBit) != 0 && (mtvec_ & 1) != 0 ? base + 4 * (cause & 0x1F) : base;
  phase_ = Phase::Boundary;
  instruction_ = 0;
  length_ = 0;
}

bool Hart::vendor_instruction() {
  for (const VendorExtension* extension : config_.vendor) {
    if (extension == nullptr) continue;
    for (const VendorInstruction& instruction : extension->instructions) {
      if ((instruction_ & instruction.mask) != instruction.match) continue;
      const auto result = instruction.execute({.bits = instruction_,
                                               .rs1 = x_[instruction_ >> 15 & 31],
                                               .rs2 = x_[instruction_ >> 20 & 31]});
      if (!result) return false;
      set_reg(instruction_ >> 7 & 31, *result);
      if (timing_.pipeline) {
        extra_ += instruction.extra_cycles;
      } else {
        at_ += instruction.extra_cycles;
      }
      retire(instruction_pc_ + 4);
      return true;
    }
  }
  return false;
}

Cycle Hart::begin_instruction(Cycle now) {
  op_ = decode(instruction_, config_.extensions);
  extra_ = 0;
  const Pipeline::Stall stall = pipeline_.stall(timing_, op_, pc_, now);
  if (stall.hazard != 0) ++hazards_;
  if (stall.split != 0) ++pipeline_.idle;
  return stall.cycles();
}

void Hart::add_time(Addr next) {
  std::uint8_t came = Pipeline::kStraight;
  extra_ += extra_cycles(timing_, op_);
  if (op_.kind >= OpKind::Jal && op_.kind <= OpKind::Bgeu) {
    extra_ += pipeline_.flow(timing_, op_, instruction_pc_, next, came);
  } else if (op_.kind == OpKind::Fence) {
    ++uncounted_;
    ++pipeline_.idle;
    came = Pipeline::kLanded;
  }
  at_ += extra_;
  if (op_.kind >= OpKind::Lb && op_.kind <= OpKind::Lhu) {
    pipeline_.produce(op_.rd, at_, timing_.load_to_data, timing_.load_to_address);
  } else if (op_.kind == OpKind::Mul || is_csr_instruction(op_, instruction_)) {
    pipeline_.produce(op_.rd, at_, 0, timing_.late_to_address);
  }
  pipeline_.followed(came);
}

void Hart::leave_trap(Addr to) {
  extra_ += timing_.trap_return;
  if (timing_.pipeline) {
    ++uncounted_;
    ++pipeline_.idle;
  }
  retire(to);
  pipeline_.followed(Pipeline::kLanded);
}

void Hart::retire(Addr next) {
  ++retired_;
  if (timing_.pipeline) add_time(next);
  if (counts_events()) count_events(next);
  end_instruction(true);
  if (next <= instruction_pc_) end_reservation();
  pc_ = next;
  phase_ = Phase::Boundary;
  instruction_ = 0;
  length_ = 0;
  if (outside_stack(x_[kSp])) [[unlikely]] {
    set_stack_bounds(0, ~0U);
    called_host_ = true;
    if (stack_hook_) stack_hook_(instruction_pc_);
  }
}

bool Hart::execute(Cycle now) {
  if (triggered(instruction_pc_, 1, kTriggerExecute)) {
    trap(kBreakpoint, instruction_);
    return true;
  }
  if (length_ == 4) return execute32(instruction_, now);
  const std::uint32_t expanded = expand(instruction_);
  if (expanded == 0) {
    trap(kIllegalInstruction, instruction_);
    return true;
  }
  return execute32(expanded, now);
}

bool Hart::jump(Addr target, unsigned rd) {
  if (!has(kC) && (target & 3) != 0) {
    trap(kFetchMisaligned, target);
    return true;
  }
  const Addr link = instruction_pc_ + length_;
  set_reg(rd, link);
  retire(target);
  return true;
}

bool Hart::start_memory(const MemoryOp& op) {
  using Kind = MemoryOp::Kind;
  const bool load = op.kind == Kind::Load || op.kind == Kind::LoadReserved;
  if (op.addr % op.bytes != 0) {
    // The ESP32-C6 completes misaligned loads and stores, but not atomic operations.
    const bool chip = esp32c6() || lp_core();
    if (op.kind != Kind::Load && op.kind != Kind::Store) {
      // The LP core shows its last access instead of this one.
      trap(load && !chip ? kLoadMisaligned : kStoreMisaligned, lp_core() ? memory_.addr : op.addr);
      return true;
    }
    if (!chip) {
      trap(load ? kLoadMisaligned : kStoreMisaligned, op.addr);
      return true;
    }
  }
  if (!watchpoints_.empty()) {
    if (op.kind != Kind::Store && op.kind != Kind::StoreConditional)
      watch(op.addr, op.bytes, false);
    if (!load) watch(op.addr, op.bytes, true);
  }
  if (triggers_armed_) {
    const std::uint32_t kinds = op.kind == Kind::Atomic ? kTriggerLoad | kTriggerStore
                                : load                  ? kTriggerLoad
                                                        : kTriggerStore;
    if (triggered(op.addr, op.bytes, kinds)) {
      trap(kBreakpoint, op.addr);
      return true;
    }
  }
  if (pmp_applies()) {
    const std::uint32_t need = op.kind == Kind::Atomic ? kPmpRead | kPmpWrite
                               : load                  ? kPmpRead
                                                       : kPmpWrite;
    // The chip checks the second word of a misaligned store as if it were a load.
    const bool crosses = op.addr % 4 + op.bytes > 4;
    if (!pmp_allows(op.addr, need)) {
      trap(load ? kLoadFault : kStoreFault, op.addr);
      return true;
    }
    if (crosses && !pmp_allows(op.addr + 4, kPmpRead)) {
      trap(load ? kLoadFault : kStoreFault, op.addr + 4);
      return true;
    }
  }
  // The bus unlocks memory once SC.W has written.
  if (op.kind == Kind::StoreConditional) reservation_.reset();
  end_reservation();
  memory_ = op;
  phase_ = Phase::Data;
  return false;
}

bool Hart::execute32(std::uint32_t insn, Cycle now) {
  const unsigned rd = insn >> 7 & 31;
  const unsigned rs1 = insn >> 15 & 31;
  const unsigned rs2 = insn >> 20 & 31;
  const std::uint32_t funct3 = insn >> 12 & 7;
  const std::uint32_t funct7 = insn >> 25;
  const std::uint32_t a = x_[rs1];
  const std::uint32_t b = x_[rs2];
  const std::uint32_t imm_i = sext(insn >> 20, 12);
  const Addr next = instruction_pc_ + length_;
  const auto illegal = [this] {
    trap(kIllegalInstruction, instruction_);
    return true;
  };
  const auto done = [&](unsigned reg, std::uint32_t value) {
    set_reg(reg, value);
    retire(next);
    return true;
  };

  switch (insn & 0x7F) {
    case 0x37:  // LUI
      return done(rd, insn & 0xFFFFF000);
    case 0x17:  // AUIPC
      return done(rd, instruction_pc_ + (insn & 0xFFFFF000));
    case 0x6F: {  // JAL
      const std::uint32_t imm = sext((insn >> 31) << 20 | (insn >> 12 & 0xFF) << 12 |
                                         (insn >> 20 & 1) << 11 | (insn >> 21 & 0x3FF) << 1,
                                     21);
      return jump(instruction_pc_ + imm, rd);
    }
    case 0x67:  // JALR
      if (funct3 != 0) return illegal();
      return jump((a + imm_i) & ~1U, rd);
    case 0x63: {  // Branches
      bool taken = false;
      switch (funct3) {
        case 0:
          taken = a == b;
          break;
        case 1:
          taken = a != b;
          break;
        case 4:
          taken = static_cast<std::int32_t>(a) < static_cast<std::int32_t>(b);
          break;
        case 5:
          taken = static_cast<std::int32_t>(a) >= static_cast<std::int32_t>(b);
          break;
        case 6:
          taken = a < b;
          break;
        case 7:
          taken = a >= b;
          break;
        default:
          return illegal();
      }
      taken_ = taken;
      if (!taken) {
        retire(next);
        return true;
      }
      const std::uint32_t imm = sext((insn >> 31) << 12 | (insn >> 7 & 1) << 11 |
                                         (insn >> 25 & 0x3F) << 5 | (insn >> 8 & 0xF) << 1,
                                     13);
      const Addr target = instruction_pc_ + imm;
      if (!has(kC) && (target & 3) != 0) {
        trap(kFetchMisaligned, target);
        return true;
      }
      retire(target);
      return true;
    }
    case 0x03: {  // Loads
      static constexpr unsigned kBytes[] = {1, 2, 4, 0, 1, 2, 0, 0};
      if (kBytes[funct3] == 0) return illegal();
      return start_memory({.kind = MemoryOp::Kind::Load,
                           .rd = rd,
                           .addr = a + imm_i,
                           .bytes = kBytes[funct3],
                           .sign = funct3 < 4});
    }
    case 0x23: {  // Stores
      if (funct3 > 2) return illegal();
      const std::uint32_t imm = sext(funct7 << 5 | rd, 12);
      return start_memory(
          {.kind = MemoryOp::Kind::Store, .addr = a + imm, .bytes = 1U << funct3, .store = b});
    }
    case 0x13: {  // Operations with an immediate
      const unsigned shamt = rs2;
      switch (funct3) {
        case 0:
          return done(rd, a + imm_i);
        case 1:
          return funct7 != 0 ? illegal() : done(rd, a << shamt);
        case 2:
          return done(rd, static_cast<std::int32_t>(a) < static_cast<std::int32_t>(imm_i));
        case 3:
          return done(rd, a < imm_i);
        case 4:
          return done(rd, a ^ imm_i);
        case 5:
          if (funct7 == 0) return done(rd, a >> shamt);
          if (funct7 == 0x20) {
            return done(rd, static_cast<std::uint32_t>(static_cast<std::int32_t>(a) >> shamt));
          }
          return illegal();
        case 6:
          return done(rd, a | imm_i);
        default:
          return done(rd, a & imm_i);
      }
    }
    case 0x33: {  // Register operations
      if (funct7 == 1) {
        if (!has(kM)) return illegal();
        const auto sa = static_cast<std::int64_t>(static_cast<std::int32_t>(a));
        const auto sb = static_cast<std::int64_t>(static_cast<std::int32_t>(b));
        const auto ua = static_cast<std::uint64_t>(a);
        const auto ub = static_cast<std::uint64_t>(b);
        const auto ia = static_cast<std::int32_t>(a);
        const auto ib = static_cast<std::int32_t>(b);
        const bool overflow = ia == std::numeric_limits<std::int32_t>::min() && ib == -1;
        switch (funct3) {
          case 0:
            return done(rd, a * b);
          case 1:
            return done(rd, static_cast<std::uint32_t>(static_cast<std::uint64_t>(sa * sb) >> 32));
          case 2:
            return done(rd,
                        static_cast<std::uint32_t>(
                            static_cast<std::uint64_t>(sa * static_cast<std::int64_t>(ub)) >> 32));
          case 3:
            return done(rd, static_cast<std::uint32_t>(ua * ub >> 32));
          case 4:
            if (b == 0) return done(rd, 0xFFFFFFFF);
            return done(rd, overflow ? a : static_cast<std::uint32_t>(ia / ib));
          case 5:
            return done(rd, b == 0 ? 0xFFFFFFFF : a / b);
          case 6:
            if (b == 0) return done(rd, a);
            return done(rd, overflow ? 0 : static_cast<std::uint32_t>(ia % ib));
          default:
            return done(rd, b == 0 ? a : a % b);
        }
      }
      if (funct7 == 0x20) {
        if (funct3 == 0) return done(rd, a - b);
        if (funct3 == 5) {
          return done(rd, static_cast<std::uint32_t>(static_cast<std::int32_t>(a) >> (b & 31)));
        }
        return illegal();
      }
      if (funct7 != 0) return illegal();
      switch (funct3) {
        case 0:
          return done(rd, a + b);
        case 1:
          return done(rd, a << (b & 31));
        case 2:
          return done(rd, static_cast<std::int32_t>(a) < static_cast<std::int32_t>(b));
        case 3:
          return done(rd, a < b);
        case 4:
          return done(rd, a ^ b);
        case 5:
          return done(rd, a >> (b & 31));
        case 6:
          return done(rd, a | b);
        default:
          return done(rd, a & b);
      }
    }
    case 0x0F:  // FENCE and FENCE.I. Accesses complete in order, and decoded code follows memory.
      if (funct3 > 1) return illegal();
      end_reservation();
      retire(next);
      return true;
    case 0x2F: {  // Atomics
      if (!has(kA) || funct3 != 2) return illegal();
      const std::uint32_t funct5 = insn >> 27;
      if (funct5 == 0x02) {  // LR.W
        if (rs2 != 0 && !esp32c6()) return illegal();
        return start_memory({.kind = MemoryOp::Kind::LoadReserved,
                             .rd = rd,
                             .addr = a,
                             .atomic = Atomic::LoadReserved});
      }
      if (funct5 == 0x03) {  // SC.W
        if ((a & 3) != 0) {
          trap(kStoreMisaligned, lp_core() ? memory_.addr : a);
          return true;
        }
        if (!reservation_ || *reservation_ != a || instruction_pc_ - reservation_pc_ > reach()) {
          end_reservation();
          extra_ += timing_.store_conditional + (timing_.pipeline ? 1U : 0U);
          return done(rd, 1);
        }
        return start_memory({.kind = MemoryOp::Kind::StoreConditional,
                             .rd = rd,
                             .addr = a,
                             .store = b,
                             .atomic = Atomic::StoreConditional});
      }
      const Atomic operation = atomic_operation(funct5);
      if (operation == Atomic::None) return illegal();
      return start_memory(
          {.kind = MemoryOp::Kind::Atomic, .rd = rd, .addr = a, .store = b, .atomic = operation});
    }
    case 0x73:
      if (funct3 == 0) {
        switch (insn) {
          case 0x0000'0073:  // ECALL
            trap(privilege_ == Privilege::User ? kUserCall : kMachineCall,
                 esp32c6() ? instruction_ : 0);
            return true;
          case 0x0010'0073:  // EBREAK
            called_host_ = true;
            if (hooks_.ebreak && hooks_.ebreak()) {
              retire(next);
              return true;
            }
            trap(kBreakpoint, esp32c6() ? instruction_ : lp_core() ? 0 : instruction_pc_);
            return true;
          case 0x3020'0073: {  // MRET
            if (privilege_ != Privilege::Machine) return illegal();
            const auto previous = static_cast<Privilege>(mstatus_ >> kMppShift & 3);
            std::uint32_t status = mstatus_ & ~(kMie | kMpp);
            if (mstatus_ & kMpie) status |= kMie;
            status |= kMpie;
            // MPP becomes the least privileged mode there is.
            if (!esp32c6() && !lp_core()) status |= kMpp;
            if (lp_core() && previous != Privilege::Machine) status &= ~kMprv;
            mstatus_ = status;
            tcontrol_ = kMpte | ((tcontrol_ & kMpte) != 0 ? kMte : 0U);
            privilege_ = previous;
            leave_trap(mepc_);
            return true;
          }
          case 0x0020'0073:  // URET
            if (!esp32c6()) return illegal();
            mstatus_ = (mstatus_ & ~kUie) | kUpie | ((mstatus_ & kUpie) != 0 ? kUie : 0U);
            privilege_ = Privilege::User;
            leave_trap(uepc_);
            return true;
          case 0x1050'0073:  // WFI
            if (privilege_ == Privilege::User && (mstatus_ & kTw) != 0) return illegal();
            retire(next);
            if (!wakes()) {
              end_reservation();
              phase_ = Phase::Asleep;
            }
            return phase_ != Phase::Asleep;
          default:
            return illegal();
        }
      }
      if (funct3 == 4) return illegal();
      return csr_instruction(insn, now);
    default:
      // Compressed instructions never expand to these.
      return vendor_instruction() || illegal();
  }
}

bool Hart::csr_instruction(std::uint32_t insn, Cycle now) {
  const unsigned rd = insn >> 7 & 31;
  const unsigned rs1 = insn >> 15 & 31;
  const std::uint32_t funct3 = insn >> 12 & 7;
  const unsigned number = insn >> 20;
  const unsigned op = funct3 & 3;  // 1 write, 2 set, 3 clear
  const bool writes = op == 1 || rs1 != 0;
  const auto illegal = [this] {
    trap(kIllegalInstruction, instruction_);
    return true;
  };
  if ((number >> 8 & 3) > static_cast<unsigned>(privilege_)) return illegal();
  if (writes && (number >> 10) == 3) return illegal();
  const auto old = read_csr(number, now);
  if (!old) return illegal();
  const std::uint32_t source = (funct3 & 4) != 0 ? rs1 : x_[rs1];
  if (writes) {
    const std::uint32_t value = op == 1 ? source : op == 2 ? (*old | source) : (*old & ~source);
    if (!write_csr(number, value, now)) return illegal();
  }
  // Of one that only reads, add_time() knows.
  if (op_.kind != OpKind::ReadCsr && is_slow_csr(number)) extra_ += timing_.slow_csr;
  set_reg(rd, *old);
  retire(instruction_pc_ + length_);
  return true;
}

std::optional<std::uint32_t> Hart::read_csr_after(std::uint64_t count, unsigned number, Cycle now) {
  retired_ += count;
  const auto value = read_csr(number, now);
  retired_ -= count;
  return value;
}

std::optional<std::uint32_t> Hart::csr(unsigned number) const { return csr(number, now_); }

std::optional<std::uint32_t> Hart::csr(unsigned number, Cycle now) const {
  if (number > 0xFFF) return std::nullopt;
  return read_csr(number, now);
}

bool Hart::set_csr(unsigned number, std::uint32_t value) { return set_csr(number, value, now_); }

bool Hart::set_csr(unsigned number, std::uint32_t value, Cycle now) {
  if ((number >> 10) >= 3 || !read_csr(number, now)) return false;
  if (!write_csr(number, value, now)) return false;
  // write_csr() allows for the writing instruction, which has yet to retire. There is none.
  if (!esp32c6() && !lp_core() && (number == 0xB02 || number == 0xB82)) ++instret_offset_;
  return true;
}

std::uint32_t Hart::esp_counter(Cycle now) const {
  if ((mpcmr_ & 1) == 0) return mpccr_;
  std::uint64_t events = 0;
  if (mpcer_ & 1) events += cycles(now) - mpccr_cycles_;
  if (mpcer_ & 2) events += retired_ - uncounted_ - mpccr_retired_;
  const std::uint64_t total = mpccr_ + events;
  if ((mpcmr_ & 2) != 0 && total > 0xFFFF'FFFF) return 0xFFFF'FFFF;
  return static_cast<std::uint32_t>(total);
}

void Hart::fold_esp_counter(Cycle now) {
  mpccr_ = esp_counter(now);
  mpccr_cycles_ = cycles(now);
  mpccr_retired_ = retired_ - uncounted_;
  events_seen_ = {hazards_, pipeline_.idle, pipeline_.mispredictions};
}

std::optional<std::uint32_t> Hart::read_csr(unsigned number, Cycle now) const {
  if (lp_core()) return read_lp_csr(number);
  if (esp32c6()) number = counter_register(number);
  const std::uint64_t mcycle = cycles(now) + cycle_offset_;
  const std::uint64_t minstret = retired_ + instret_offset_;
  switch (number) {
    case 0x300:
      return mstatus_;
    case 0x301:
      return esp32c6() ? kEspMisa
                       : 0x4000'0000U | 1U << ('I' - 'A') | config_.extensions |
                             (config_.vendor[0] != nullptr ? 1U << ('X' - 'A') : 0U);
    case 0x304:
      return mie_;
    case 0x305:
      return mtvec_;
    case 0x340:
      return mscratch_;
    case 0x341:
      return mepc_;
    case 0x342:
      return mcause_;
    case 0x343:
      return mtval_;
    case 0x344:
      return esp32c6() ? pending() : mip_;  // The ESP32-C6 shows only enabled lines.
    case 0xF11:
      return esp32c6() ? 0x612U : 0U;  // mvendorid: Espressif
    case 0xF12:
      return esp32c6() ? 0x8000'0002U : 0U;  // marchid
    case 0xF13:
      return esp32c6() ? 2U : 0U;  // mimpid
    case 0xF14:
      return config_.hart_id;  // mhartid
    default:
      break;
  }
  if (esp32c6()) {
    switch (number) {
      case 0x302:
        return 0U;  // medeleg: present, and always zero.
      case 0x303:
        return mideleg_;
      case 0x000:
        return mstatus_ & (kUie | kUpie);
      case 0x004:
        return uie_;
      case 0x005:
        return utvec_;
      case 0x041:
        return uepc_;
      case 0x042:
        return ucause_;
      case 0x043:
        return 0U;  // utval. There is no uscratch.
      case 0x044:
        return user_pending();
      case 0x7A0:
        return tselect_;
      case 0x7A1:
        return triggers_[tselect_].control;
      case 0x7A2:
        return triggers_[tselect_].address;
      case 0x7A5:
        return tcontrol_;
      case 0x7E0:
        return mpcer_;
      case 0x7E1:
        return mpcmr_;
      case 0x7E2:
        return esp_counter(now);
      default:
        break;
    }
    if (number >= 0x3A0 && number <= 0x3A3) return pmpcfg_[number - 0x3A0];
    if (number >= 0x3B0 && number <= 0x3BF) return pmpaddr_[number - 0x3B0];
    if (number >= 0x803 && number <= 0x805) return user_csrs_[number - 0x803];
    if (number >= 0xBC0 && number <= 0xBDF) return pma_[number - 0xBC0];
    return std::nullopt;
  }
  switch (number) {
    case 0x310:
      return 0U;  // mstatush: little-endian, nothing else.
    case 0xF15:
      return 0U;  // mconfigptr
    case 0xB00:
    case 0xC00:
      return static_cast<std::uint32_t>(mcycle);
    case 0xB80:
    case 0xC80:
      return static_cast<std::uint32_t>(mcycle >> 32);
    case 0xB02:
    case 0xC02:
      return static_cast<std::uint32_t>(minstret);
    case 0xB82:
    case 0xC82:
      return static_cast<std::uint32_t>(minstret >> 32);
    default:
      break;
  }
  // Further counters and their events read as zero.
  if ((number >= 0xB03 && number <= 0xB1F) || (number >= 0xB83 && number <= 0xB9F) ||
      (number >= 0x323 && number <= 0x33F)) {
    return 0U;
  }
  return std::nullopt;
}

bool Hart::write_csr(unsigned number, std::uint32_t value, Cycle now) {
  if (lp_core()) return write_lp_csr(number, value);
  if (esp32c6()) number = counter_register(number);
  const std::uint64_t mcycle = cycles(now) + cycle_offset_;
  // A write to minstret takes effect after the writing instruction retires.
  const std::uint64_t retired_after = retired_ + 1;
  const std::uint64_t minstret = retired_after - 1 + instret_offset_;
  switch (number) {
    case 0x300:
      if (esp32c6()) {
        std::uint32_t status = (mstatus_ & ~kEspMstatusWritable) | (value & kEspMstatusWritable);
        // MPP holds only modes that exist, user or machine: its low bit decides.
        status = (status & ~kMpp) | ((value & 1U << kMppShift) != 0 ? kMpp : 0U);
        mstatus_ = status;
      } else {
        mstatus_ = (value & (kMie | kMpie)) | kMpp;
      }
      return true;
    case 0x301:
      return true;  // misa cannot be changed.
    case 0x304:
      mie_ = esp32c6() ? value : value & 0xFFFF'0888;
      return true;
    case 0x305:
      mtvec_ = esp32c6() ? (value & 0xFFFF'FF00) | 1 : value & ~2U;
      return true;
    case 0x340:
      mscratch_ = value;
      return true;
    case 0x341:
      mepc_ = value & (has(kC) ? ~1U : ~3U);
      return true;
    case 0x342:
      mcause_ = value & 0x8000'001F;
      return true;
    case 0x343:
      mtval_ = value;
      return true;
    case 0x344:
      return true;  // mip follows the interrupt inputs.
    default:
      break;
  }
  if (esp32c6()) {
    switch (number) {
      case 0x302:
        return true;
      case 0x303:
        mideleg_ = value;
        return true;
      case 0x000:
        mstatus_ = (mstatus_ & ~(kUie | kUpie)) | (value & (kUie | kUpie));
        return true;
      case 0x004:
        uie_ = value;
        return true;
      case 0x005:
        utvec_ = (value & 0xFFFF'FF00) | 1;
        return true;
      case 0x041:
        uepc_ = value;
        return true;
      case 0x042:
        ucause_ = value & 0x8000'001F;
        return true;
      case 0x043:
      case 0x044:
        return true;  // uip follows the interrupt inputs.
      case 0x7A0:
        if (value < triggers_.size()) tselect_ = value;
        return true;
      case 0x7A1:
        triggers_[tselect_].control = kEspTdata1 | (value & kEspTdata1Writable);
        triggers_armed_ = std::any_of(triggers_.begin(), triggers_.end(), [](const Trigger& t) {
          return (t.control & (kTriggerLoad | kTriggerStore | kTriggerExecute)) != 0 &&
                 (t.control & (kTriggerUser | kTriggerMachine)) != 0;
        });
        return true;
      case 0x7A2:
        triggers_[tselect_].address = value;
        return true;
      case 0x7A5:
        tcontrol_ = value & (kMte | kMpte);
        return true;
      case 0x7E0:
        fold_esp_counter(now);
        mpcer_ = value & kEspMpcer;
        return true;
      case 0x7E1:
        fold_esp_counter(now);
        if ((mpcmr_ & 1) == 0 && (value & 1) != 0) counting_from_ = retired_;
        mpcmr_ = value & kEspMpcmr;
        return true;
      case 0x7E2:
        fold_esp_counter(now);
        mpccr_ = value;
        return true;
      default:
        break;
    }
    if (number >= 0x3A0 && number <= 0x3A3) {
      write_pmpcfg(number - 0x3A0, value);
      return true;
    }
    if (number >= 0x3B0 && number <= 0x3BF) {
      // A locked entry keeps its address, and the one before it if that is its start.
      const unsigned index = number - 0x3B0;
      const auto config = [this](unsigned i) { return pmpcfg_[i / 4] >> (8 * (i % 4)) & 0xFF; };
      const bool starts_locked =
          index + 1 < pmpaddr_.size() && (config(index + 1) & 0x98) == (kPmpLock | 1U << 3);
      if ((config(index) & kPmpLock) == 0 && !starts_locked && pmpaddr_[index] != value) {
        pmpaddr_[index] = value;
        if (pmp_locked_) map_changed();
      }
      return true;
    }
    if (number >= 0x803 && number <= 0x805) {
      user_csrs_[number - 0x803] = value;
      return true;
    }
    if (number >= 0xBC0 && number <= 0xBDF) {
      pma_[number - 0xBC0] = value;
      return true;
    }
    return false;
  }
  switch (number) {
    case 0xB00:
      cycle_offset_ = ((mcycle & 0xFFFF'FFFF'0000'0000) | value) - cycles(now);
      return true;
    case 0xB80:
      cycle_offset_ = ((mcycle & 0xFFFF'FFFF) | std::uint64_t{value} << 32) - cycles(now);
      return true;
    case 0xB02:
      instret_offset_ = ((minstret & 0xFFFF'FFFF'0000'0000) | value) - retired_after;
      return true;
    case 0xB82:
      instret_offset_ = ((minstret & 0xFFFF'FFFF) | std::uint64_t{value} << 32) - retired_after;
      return true;
    default:
      break;
  }
  return read_csr(number, now).has_value();  // Read-only zeros ignore writes.
}

}  // namespace fluffy::riscv
