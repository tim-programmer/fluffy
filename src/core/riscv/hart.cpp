// SPDX-License-Identifier: Apache-2.0
#include "core/riscv/hart.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace fluffy::riscv {
namespace {

// mstatus fields.
constexpr std::uint32_t kMie = 1U << 3;
constexpr std::uint32_t kMpie = 1U << 7;
constexpr unsigned kMppShift = 11;
constexpr std::uint32_t kMpp = 3U << kMppShift;
constexpr std::uint32_t kTw = 1U << 21;

// What the ESP32-C6 lets firmware write, measured by writing all ones: UIE, MIE, UPIE, MPIE,
// MPP and TW. Its reset value has MPP machine and TW set.
constexpr std::uint32_t kEspMstatusWritable = 0x0020'1899;
constexpr std::uint32_t kEspMstatusReset = 0x0020'1800;
constexpr std::uint32_t kEspMisa = 0x4090'3105;  // RV32 IMAC, U, and non-standard (X).
constexpr std::uint32_t kEspMideleg = 0x0000'0111;
constexpr std::uint32_t kEspTdata1 = 0x23E0'0000;  // An address match trigger, as read.
constexpr std::uint32_t kEspMpcer = 0x0001'FFFF;
constexpr std::uint32_t kEspMpcmr = 0x0000'0003;  // Count enable and saturation.

constexpr std::uint32_t sext(std::uint32_t value, unsigned bits) {
  const std::uint32_t sign = 1U << (bits - 1);
  return (value ^ sign) - sign;
}

constexpr std::uint32_t r_type(std::uint32_t funct7, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3, unsigned rd, std::uint32_t opcode) {
  return funct7 << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 | rd << 7 | opcode;
}
constexpr std::uint32_t i_type(std::uint32_t imm, unsigned rs1, std::uint32_t funct3, unsigned rd,
                               std::uint32_t opcode) {
  return (imm & 0xFFF) << 20 | rs1 << 15 | funct3 << 12 | rd << 7 | opcode;
}
constexpr std::uint32_t s_type(std::uint32_t imm, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3) {
  return (imm >> 5 & 0x7F) << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 | (imm & 0x1F) << 7 | 0x23;
}
constexpr std::uint32_t b_type(std::uint32_t imm, unsigned rs2, unsigned rs1,
                               std::uint32_t funct3) {
  return (imm >> 12 & 1) << 31 | (imm >> 5 & 0x3F) << 25 | rs2 << 20 | rs1 << 15 | funct3 << 12 |
         (imm >> 1 & 0xF) << 8 | (imm >> 11 & 1) << 7 | 0x63;
}
constexpr std::uint32_t j_type(std::uint32_t imm, unsigned rd) {
  return (imm >> 20 & 1) << 31 | (imm >> 1 & 0x3FF) << 21 | (imm >> 11 & 1) << 20 |
         (imm >> 12 & 0xFF) << 12 | rd << 7 | 0x6F;
}

// The 32-bit instruction a compressed one stands for, or 0 for one that is reserved or
// needs an extension the hart does not have (no F or D, and none of Zcb and friends).
std::uint32_t expand(std::uint32_t c) {
  const unsigned rd = c >> 7 & 31;
  const unsigned rs2 = c >> 2 & 31;
  const unsigned rd_short = 8 + (c >> 2 & 7);   // rd' and rs2'
  const unsigned rs1_short = 8 + (c >> 7 & 7);  // rs1' and rd'
  const std::uint32_t imm6 = sext((c >> 7 & 0x20) | (c >> 2 & 0x1F), 6);
  const unsigned shamt = (c >> 7 & 0x20) | (c >> 2 & 0x1F);
  const std::uint32_t funct3 = c >> 13 & 7;
  switch (c & 3) {
    case 0:
      switch (funct3) {
        case 0: {  // C.ADDI4SPN
          const std::uint32_t imm =
              (c >> 7 & 0x30) | (c >> 1 & 0x3C0) | (c >> 4 & 0x4) | (c >> 2 & 0x8);
          return imm == 0 ? 0 : i_type(imm, 2, 0, rd_short, 0x13);
        }
        case 2:    // C.LW
        case 6: {  // C.SW
          const std::uint32_t imm = (c >> 7 & 0x38) | (c >> 4 & 0x4) | (c << 1 & 0x40);
          return funct3 == 2 ? i_type(imm, rs1_short, 2, rd_short, 0x03)
                             : s_type(imm, rd_short, rs1_short, 2);
        }
        default:
          return 0;
      }
    case 1:
      switch (funct3) {
        case 0:  // C.ADDI and C.NOP
          return i_type(imm6, rd, 0, rd, 0x13);
        case 1:    // C.JAL
        case 5: {  // C.J
          const std::uint32_t imm =
              sext((c >> 1 & 0x800) | (c >> 7 & 0x10) | (c >> 1 & 0x300) | (c << 2 & 0x400) |
                       (c >> 1 & 0x40) | (c << 1 & 0x80) | (c >> 2 & 0xE) | (c << 3 & 0x20),
                   12);
          return j_type(imm, funct3 == 1 ? 1 : 0);
        }
        case 2:  // C.LI
          return i_type(imm6, 0, 0, rd, 0x13);
        case 3:
          if (rd == 2) {  // C.ADDI16SP
            const std::uint32_t imm = sext((c >> 3 & 0x200) | (c >> 2 & 0x10) | (c << 1 & 0x40) |
                                               (c << 4 & 0x180) | (c << 3 & 0x20),
                                           10);
            return imm == 0 ? 0 : i_type(imm, 2, 0, 2, 0x13);
          } else {  // C.LUI
            const std::uint32_t imm = imm6 << 12;
            return imm == 0 ? 0 : (imm & 0xFFFFF000) | rd << 7 | 0x37;
          }
        case 4:
          switch (c >> 10 & 3) {
            case 0:  // C.SRLI: shamt[5] is reserved on RV32.
              return shamt >= 32 ? 0 : i_type(shamt, rs1_short, 5, rs1_short, 0x13);
            case 1:  // C.SRAI
              return shamt >= 32 ? 0 : i_type(0x400 | shamt, rs1_short, 5, rs1_short, 0x13);
            case 2:  // C.ANDI
              return i_type(imm6, rs1_short, 7, rs1_short, 0x13);
            default: {
              if (c & 0x1000) return 0;                                 // RV64's C.SUBW and C.ADDW.
              static constexpr std::uint32_t kFunct3[] = {0, 4, 6, 7};  // SUB XOR OR AND
              const unsigned op = c >> 5 & 3;
              return r_type(op == 0 ? 0x20 : 0, rd_short, rs1_short, kFunct3[op], rs1_short, 0x33);
            }
          }
        default: {  // C.BEQZ and C.BNEZ
          const std::uint32_t imm = sext((c >> 4 & 0x100) | (c >> 7 & 0x18) | (c << 1 & 0xC0) |
                                             (c >> 2 & 0x6) | (c << 3 & 0x20),
                                         9);
          return b_type(imm, 0, rs1_short, funct3 == 6 ? 0 : 1);
        }
      }
    case 2:
      switch (funct3) {
        case 0:  // C.SLLI
          return shamt >= 32 ? 0 : i_type(shamt, rd, 1, rd, 0x13);
        case 2: {  // C.LWSP
          const std::uint32_t imm = (c >> 7 & 0x20) | (c >> 2 & 0x1C) | (c << 4 & 0xC0);
          return rd == 0 ? 0 : i_type(imm, 2, 2, rd, 0x03);
        }
        case 4:
          if ((c & 0x1000) == 0) {
            if (rs2 == 0) return rd == 0 ? 0 : i_type(0, rd, 0, 0, 0x67);  // C.JR
            return r_type(0, rs2, 0, 0, rd, 0x33);                         // C.MV
          }
          if (rs2 == 0)
            return rd == 0 ? 0x0010'0073 : i_type(0, rd, 0, 1, 0x67);  // C.EBREAK, C.JALR
          return r_type(0, rs2, rd, 0, rd, 0x33);                      // C.ADD
        case 6: {                                                      // C.SWSP
          const std::uint32_t imm = (c >> 7 & 0x3C) | (c >> 1 & 0xC0);
          return s_type(imm, rs2, 2, 2);
        }
        default:
          return 0;
      }
    default:
      return 0;
  }
}

std::uint32_t amo(std::uint32_t funct5, std::uint32_t old, std::uint32_t operand) {
  const auto signed_old = static_cast<std::int32_t>(old);
  const auto signed_operand = static_cast<std::int32_t>(operand);
  switch (funct5) {
    case 0x01:
      return operand;  // AMOSWAP
    case 0x00:
      return old + operand;
    case 0x04:
      return old ^ operand;
    case 0x0C:
      return old & operand;
    case 0x08:
      return old | operand;
    case 0x10:
      return signed_old < signed_operand ? old : operand;  // AMOMIN
    case 0x14:
      return signed_old > signed_operand ? old : operand;  // AMOMAX
    case 0x18:
      return std::min(old, operand);  // AMOMINU
    default:
      return std::max(old, operand);  // AMOMAXU
  }
}

}  // namespace

std::string_view profile_name(Profile profile) {
  return profile == Profile::Esp32C6Hp ? "esp32-c6-hp" : "generic";
}

std::optional<Config> profile_named(std::string_view name) {
  for (const Config& config : {Config{}, esp32c6_hp()}) {
    if (name == profile_name(config.profile)) return config;
  }
  return std::nullopt;
}

std::string set_extensions(Config& config, const std::vector<std::string>& names) {
  if (config.profile != Profile::Generic) {
    return "only the generic profile takes a list of extensions";
  }
  std::uint32_t extensions = 0;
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
    } else if (*name != "zicsr" && *name != "zifencei") {
      // Zicsr and Zifencei are always there: firmware needs them to set up its traps.
      return "unknown extension '" + *name + "'";
    }
  }
  config.extensions = extensions;
  return {};
}

std::string_view validate(const Config& config) noexcept {
  if ((config.extensions & ~kKnownExtensions) != 0) return "unknown extension";
  if (config.profile == Profile::Esp32C6Hp && config.extensions != (kM | kA | kC)) {
    return "the ESP32-C6 HP CPU is RV32IMAC: its extensions cannot be changed";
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
  tdata2_ = 0;
  mpcer_ = 0;
  mpcmr_ = esp32c6() ? kEspMpcmr : 0;
  mpccr_ = 0;
  mpccr_cycles_ = 0;
  mpccr_retired_ = 0;
}

void Hart::set_interrupt(unsigned line, bool level) {
  if (line >= 32) return;
  const std::uint32_t bit = 1U << line;
  mip_ = level ? mip_ | bit : mip_ & ~bit;
  if (level && phase_ == Phase::Asleep && pending() != 0) hooks_.wake();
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
  if (at_ < now) at_ = now;
  for (;;) {
    if (at_ >= horizon) return Action::yield(horizon);
    if (at_ > now) return Action::yield(at_);
    switch (phase_) {
      case Phase::Asleep:
        if (stop_next_) return stop(now);
        if (pending() == 0) return Action::sleep(now);
        phase_ = Phase::Boundary;
        break;
      case Phase::Boundary: {
        if (stop_next_) return stop(now);
        if (take_interrupt()) break;
        if (!code_hooks_.empty() && !hooks_ran_ && !run_code_hooks()) break;
        if (at_breakpoint()) return stop_at_breakpoint(now);
        instruction_pc_ = pc_;
        phase_ = Phase::Waiting;
        const bool compressed = has(kC);
        return Action::access(now, {.addr = pc_,
                                    .size = compressed ? AccessSize::Half : AccessSize::Word,
                                    .instruction = true,
                                    .privileged = privilege_ == Privilege::Machine});
      }
      case Phase::FetchHigh:
        phase_ = Phase::Waiting;
        return Action::access(now, {.addr = pc_ + 2,
                                    .size = AccessSize::Half,
                                    .instruction = true,
                                    .privileged = privilege_ == Privilege::Machine});
      case Phase::Execute:
        // One may have been added since the fetch, if a run ended during it.
        if (at_breakpoint()) return stop_at_breakpoint(now);
        if (trace_) trace_(now, pc_);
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
      set_reg(op.rd, result.data);
      reservation_ = op.addr;
      break;
    case MemoryOp::Kind::StoreConditional:
      set_reg(op.rd, 0);
      reservation_.reset();
      break;
    case MemoryOp::Kind::Atomic:
      if (!op.writing) {
        op.value = result.data;
        op.store = amo(op.funct5, op.value, op.store);
        op.writing = true;
        phase_ = Phase::Data;
        return;
      }
      set_reg(op.rd, op.value);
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
    request.write = op.kind == MemoryOp::Kind::Store ||
                    op.kind == MemoryOp::Kind::StoreConditional ||
                    (op.kind == MemoryOp::Kind::Atomic && op.writing);
    request.data = op.bytes == 4 ? op.store : op.store & ((1U << (8 * op.bytes)) - 1);
  } else {
    request.addr = op.addr + op.done;
    request.size = AccessSize::Byte;
    request.write = op.kind == MemoryOp::Kind::Store;
    request.data = op.store >> (8 * op.done) & 0xFF;
  }
  return request;
}

bool Hart::take_interrupt() {
  const std::uint32_t pending_bits = pending();
  if (pending_bits == 0) return false;
  if (privilege_ == Privilege::Machine && (mstatus_ & kMie) == 0) return false;
  // The standard order: external, software, timer. Then other lines, lowest first. The
  // ESP32-C6 takes lines of equal priority lowest first, and has a controller for the rest.
  unsigned code = 0;
  if (hooks_.take_interrupt) {
    code = hooks_.take_interrupt(pending_bits);
  } else if (esp32c6()) {
    code = static_cast<unsigned>(std::countr_zero(pending_bits));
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
  trap(kInterruptBit | code, 0);
  return true;
}

void Hart::trap(std::uint32_t cause, std::uint32_t value) {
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
  mepc_ = epc & (has(kC) ? ~1U : ~3U);
  mcause_ = cause;
  mtval_ = value;
  std::uint32_t status = mstatus_ & ~(kMpie | kMie | kMpp);
  if (mstatus_ & kMie) status |= kMpie;
  status |= static_cast<std::uint32_t>(privilege_) << kMppShift;
  mstatus_ = status;
  privilege_ = Privilege::Machine;
  const Addr base = mtvec_ & ~3U;
  pc_ = (cause & kInterruptBit) != 0 && (mtvec_ & 1) != 0 ? base + 4 * (cause & 0x1F) : base;
  phase_ = Phase::Boundary;
  instruction_ = 0;
  length_ = 0;
}

void Hart::retire(Addr next) {
  ++retired_;
  end_instruction(true);
  pc_ = next;
  phase_ = Phase::Boundary;
  instruction_ = 0;
  length_ = 0;
}

bool Hart::execute(Cycle now) {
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
    if (op.kind != Kind::Load && op.kind != Kind::Store) {
      trap(load ? kLoadMisaligned : kStoreMisaligned, op.addr);
      return true;
    }
    if (!esp32c6()) {
      trap(load ? kLoadMisaligned : kStoreMisaligned, op.addr);
      return true;
    }
  }
  if (!watchpoints_.empty()) {
    if (op.kind != Kind::Store && op.kind != Kind::StoreConditional)
      watch(op.addr, op.bytes, false);
    if (!load) watch(op.addr, op.bytes, true);
  }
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
    case 0x0F:  // FENCE and FENCE.I. Accesses complete in order, and nothing is cached.
      if (funct3 > 1) return illegal();
      retire(next);
      return true;
    case 0x2F: {  // Atomics
      if (!has(kA) || funct3 != 2) return illegal();
      const std::uint32_t funct5 = insn >> 27;
      if (funct5 == 0x02) {  // LR.W
        if (rs2 != 0) return illegal();
        return start_memory({.kind = MemoryOp::Kind::LoadReserved, .rd = rd, .addr = a});
      }
      if (funct5 == 0x03) {  // SC.W
        if ((a & 3) != 0) {
          trap(kStoreMisaligned, a);
          return true;
        }
        if (!reservation_ || *reservation_ != a) {
          reservation_.reset();
          return done(rd, 1);
        }
        return start_memory(
            {.kind = MemoryOp::Kind::StoreConditional, .rd = rd, .addr = a, .store = b});
      }
      switch (funct5) {
        case 0x00:
        case 0x01:
        case 0x04:
        case 0x08:
        case 0x0C:
        case 0x10:
        case 0x14:
        case 0x18:
        case 0x1C:
          return start_memory(
              {.kind = MemoryOp::Kind::Atomic, .rd = rd, .addr = a, .store = b, .funct5 = funct5});
        default:
          return illegal();
      }
    }
    case 0x73:
      if (funct3 == 0) {
        switch (insn) {
          case 0x0000'0073:  // ECALL
            trap(privilege_ == Privilege::User ? kUserCall : kMachineCall,
                 esp32c6() ? instruction_ : 0);
            return true;
          case 0x0010'0073:  // EBREAK
            if (hooks_.ebreak && hooks_.ebreak()) {
              retire(next);
              return true;
            }
            trap(kBreakpoint, esp32c6() ? instruction_ : instruction_pc_);
            return true;
          case 0x3020'0073: {  // MRET
            if (privilege_ != Privilege::Machine) return illegal();
            const auto previous = static_cast<Privilege>(mstatus_ >> kMppShift & 3);
            std::uint32_t status = mstatus_ & ~(kMie | kMpp);
            if (mstatus_ & kMpie) status |= kMie;
            status |= kMpie;
            // MPP becomes the least privileged mode there is.
            if (!esp32c6()) status |= kMpp;
            mstatus_ = status;
            privilege_ = previous;
            retire(mepc_);
            return true;
          }
          case 0x1050'0073:  // WFI
            if (privilege_ == Privilege::User && (mstatus_ & kTw) != 0) return illegal();
            retire(next);
            if (pending() == 0) phase_ = Phase::Asleep;
            return phase_ != Phase::Asleep;
          default:
            return illegal();
        }
      }
      if (funct3 == 4) return illegal();
      return csr_instruction(insn, now);
    default:
      return illegal();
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
  set_reg(rd, *old);
  retire(instruction_pc_ + length_);
  return true;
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
  if (!esp32c6() && (number == 0xB02 || number == 0xB82)) ++instret_offset_;
  return true;
}

std::uint32_t Hart::esp_counter(Cycle now) const {
  if ((mpcmr_ & 1) == 0) return mpccr_;
  std::uint64_t events = 0;
  if (mpcer_ & 1) events += cycles(now) - mpccr_cycles_;
  if (mpcer_ & 2) events += retired_ - mpccr_retired_;
  const std::uint64_t total = mpccr_ + events;
  if ((mpcmr_ & 2) != 0 && total > 0xFFFF'FFFF) return 0xFFFF'FFFF;
  return static_cast<std::uint32_t>(total);
}

void Hart::fold_esp_counter(Cycle now) {
  mpccr_ = esp_counter(now);
  mpccr_cycles_ = cycles(now);
  mpccr_retired_ = retired_;
}

std::optional<std::uint32_t> Hart::read_csr(unsigned number, Cycle now) const {
  const std::uint64_t mcycle = cycles(now) + cycle_offset_;
  const std::uint64_t minstret = retired_ + instret_offset_;
  switch (number) {
    case 0x300:
      return mstatus_;
    case 0x301:
      return esp32c6() ? kEspMisa : 0x4000'0000U | 1U << ('I' - 'A') | config_.extensions;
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
      return 0U;  // mhartid
    default:
      break;
  }
  if (esp32c6()) {
    switch (number) {
      case 0x302:
        return 0U;  // medeleg: present, and always zero.
      case 0x303:
        return mideleg_;
      case 0x7A0:
        return 0U;  // tselect: one trigger.
      case 0x7A1:
        return kEspTdata1;
      case 0x7A2:
        return tdata2_;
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
  const std::uint64_t mcycle = cycles(now) + cycle_offset_;
  // A write to minstret takes effect after the writing instruction retires.
  const std::uint64_t retired_after = retired_ + 1;
  const std::uint64_t minstret = retired_after - 1 + instret_offset_;
  switch (number) {
    case 0x300:
      if (esp32c6()) {
        std::uint32_t status = (mstatus_ & ~kEspMstatusWritable) | (value & kEspMstatusWritable);
        // MPP holds only modes that exist: user or machine.
        const std::uint32_t mpp = value >> kMppShift & 3;
        if (mpp != 0 && mpp != 3) status = (status & ~kMpp) | (mstatus_ & kMpp);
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
      case 0x7A0:
      case 0x7A1:
        return true;  // Triggers are not modelled.
      case 0x7A2:
        tdata2_ = value;
        return true;
      case 0x7E0:
        fold_esp_counter(now);
        mpcer_ = value & kEspMpcer;
        return true;
      case 0x7E1:
        fold_esp_counter(now);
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
      pmpcfg_[number - 0x3A0] = value;
      return true;
    }
    if (number >= 0x3B0 && number <= 0x3BF) {
      pmpaddr_[number - 0x3B0] = value;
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
