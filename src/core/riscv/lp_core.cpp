// SPDX-License-Identifier: Apache-2.0
//
// The ESP32-C6's low-power core, cycle by cycle. hw/esp32c6/README.md has the rules, under "LP
// core", and how they were measured.
//
// It is an Ibex: a prefetch buffer, and a stage that decodes and executes. Instructions, loads and
// stores share one port. An instruction acts in its first cycle here, or for loads and stores once
// the data is there, and holds the stage for as long as it takes on the chip.
//
// A cycle has two halves. begin_lp_cycle() decides what the port is asked for, and end_lp_cycle()
// takes the answer. If another master has the memory, the request waits, and the core's cycles
// until it is granted are run once the bus has said which that is.
#include <algorithm>
#include <array>
#include <cassert>
#include <utility>

#include "core/riscv/decode.hpp"
#include "core/riscv/hart.hpp"

namespace fluffy::riscv {
namespace {

constexpr std::uint32_t kMstatusWritable = 0x0022'1888;  // TW, MPRV, MPP, MPIE and MIE.
constexpr std::uint32_t kMstatusReset = 0x0000'0080;
constexpr std::uint32_t kMpp = 3U << 11;
constexpr std::uint32_t kMieWritable = 0x7FFF'0888;
constexpr std::uint32_t kMisa = 0x4000'1105;
constexpr std::uint32_t kInhibitWritable = 0x1FFD;
constexpr std::uint32_t kInhibitOnes = 0xFFFF'E000;

// Cycles in the execute stage.
constexpr unsigned kMultiply = 3;
constexpr unsigned kMultiplyHigh = 4;
constexpr unsigned kDivide = 37;
constexpr unsigned kDivideByZero = 2;
constexpr unsigned kWait = 4;       // WFI, if it need not sleep. It stops fetching in the second,
constexpr unsigned kWaitSleep = 3;  // and sleeps in this one.

// Counters, by the number of their CSR from mcycle on. The events are fixed.
enum Counter : unsigned {
  kCycles = 0,
  kInstructions = 2,
  kDataWaits = 3,
  kFetchWaits = 4,
  kLoads = 5,
  kStores = 6,
  kJumps = 7,
  kBranches = 8,
  kBranchesTaken = 9,
  kCompressed = 10,
  kMultiplyWaits = 11,
  kDivideWaits = 12,
  kCounters = 13,
};

}  // namespace

struct Hart::LpCore {
  struct Fetched {
    Addr addr = 0;
    std::uint32_t data = 0;
    bool fault = false;
    bool discard = false;  // A jump has given it up.
    Cycle at = 0;          // When it is there.
  };
  enum class Side : std::uint8_t { None, Fetch, Data };
  // How an instruction goes on after its first cycle.
  enum class Kind : std::uint8_t {
    Simple,  // It does not.
    Jump,    // Fetches from the target at once, and takes a second.
    Flush,   // Fetches from the next address in its second cycle: a branch taken, or a trap.
    FenceI,  // Fetches again at once.
    Pause,   // Nothing follows it for a cycle after its second: a CSR that may let an interrupt in.
    Skip,    // Takes a second cycle, without the port: SC.W that fails.
    Compute,  // Takes `cycles`.
    Memory,
    Wfi,
  };
  // The part of a load or store that is in one word.
  struct Part {
    Addr addr = 0;
    unsigned bytes = 4;
  };

  Cycle cycle = 0;     // The next to run.
  bool begun = false;  // Its first half is over.
  // A request of this cycle, or one before.
  bool asked = false;
  bool answered = false;
  BusResult result{};

  // Prefetch buffer: words in it, those on their way, and the next to ask for.
  std::array<Fetched, 4> words{};
  unsigned held_words = 0;
  std::array<Fetched, 2> coming{};
  unsigned coming_words = 0;
  Addr next = 0;
  bool fetch_waits = false;  // A fetch has been asked for, and does not have the port yet,
  bool waits_old = false;    // from before a jump, so for `old`.
  Addr old = 0;
  Addr waiting_addr = 0;
  bool refetch = false;  // Something other than an instruction has moved the PC.

  // The port.
  Cycle port_free = 0;
  Cycle writing = kNever;  // The cycle in which a write uses the memory.
  bool away = false;       // The last access was of something slower than LP SRAM.
  Side last = Side::Fetch;
  Side locked = Side::None;  // Waits for the port, and goes first.

  // The execute stage.
  bool busy = false;
  std::uint32_t bits = 0;
  unsigned length = 0;
  bool fault = false;  // Of its fetch, in the half at fault_at.
  Addr fault_at = 0;
  unsigned stage = 0;  // Its cycle, from 1. 0 before it has begun.
  Kind kind = Kind::Simple;
  unsigned cycles = 1;
  Counter waits = kMultiplyWaits;

  // Its load or store.
  std::array<Part, 2> parts{};
  unsigned part_count = 0;
  unsigned part = 0;     // The next.
  unsigned written = 0;  // Bytes of a part that takes two writes, after the first.
  unsigned rs1 = 0;
  unsigned rs2 = 0;
  std::uint32_t value = 0;
  bool data_fault = false;
  Addr data_fault_at = 0;
  Cycle response = 0;  // Of the last part.

  // Of this cycle.
  bool arrived = false;
  bool redirect = false;
  bool done = false;
  bool fetches = false;
  Side pick = Side::None;

  std::uint32_t inhibit = 0;
  std::array<std::uint64_t, kCounters> counters{};

  unsigned written_counter = kCounters;  // In this cycle, which does not count then.

  void count(Counter counter) {
    if ((inhibit >> counter & 1) == 0 && counter != written_counter) ++counters[counter];
  }
  // The bytes that one write can have, from `written` on. An odd halfword and three bytes take two.
  [[nodiscard]] unsigned write_bytes() const {
    const Part& p = parts[part];
    const Addr at = p.addr + written;
    const unsigned left = p.bytes - written;
    if (left == 4) return 4;
    return left >= 2 && at % 2 == 0 ? 2 : 1;
  }
};

void Hart::FreeLpCore::operator()(LpCore* core) const { delete core; }

void Hart::reset_lp(Cycle at) {
  if (!lp_) lp_.reset(new LpCore);
  *lp_ = {};
  lp_->cycle = at;
  lp_->next = pc_ & ~3U;
  memory_ = {};
  mstatus_ = kMstatusReset;
  mtvec_ = (config_.reset_pc & 0xFFFF'FF00) | 1;
}

void Hart::refetch_lp() {
  if (phase_ == Phase::Data) return;
  lp_->busy = false;
  lp_->refetch = true;
  if (phase_ == Phase::Asleep) {
    phase_ = Phase::Boundary;
    hooks_.wake();
  }
}

void Hart::complete_lp(const BusResult& result) {
  lp_->result = result;
  lp_->answered = true;
}

bool Hart::lp_seen() const {
  const LpCore& core = *lp_;
  if (called_host_ || stop_next_ || stepping_ || reservation_ || trace_ || trap_hook_ ||
      stack_span_ != ~0U || !breakpoints_.empty() || !code_hooks_.empty() ||
      !watchpoints_.empty()) {
    return true;
  }
  return core.busy && core.stage == 0 && hooks_.ebreak &&
         (core.bits == 0x0010'0073 || core.bits == 0x9002);
}

// Before an instruction begins: whether the run ends here instead.
std::optional<Action> Hart::stop_lp(Cycle now) {
  LpCore& core = *lp_;
  if (core.busy && core.stage != 0) return std::nullopt;
  if (stop_next_) return stop(now);
  if (past_reservation()) end_reservation();
  if (!core.busy || interrupted()) return std::nullopt;
  if (!code_hooks_.empty() && !hooks_ran_) {
    called_host_ = true;
    if (!run_code_hooks()) return std::nullopt;  // set_pc() has emptied the stage.
  }
  if (at_breakpoint()) return stop_at_breakpoint(now);
  return std::nullopt;
}

Action Hart::advance_lp(Cycle now, Cycle horizon) {
  LpCore& core = *lp_;
  called_host_ = false;
  if (phase_ == Phase::Asleep) {
    if (stop_next_) return stop(now);
    if (!wakes()) return Action::sleep(now);
    phase_ = Phase::Boundary;
    core.cycle = std::max(core.cycle, now);
  }
  for (;;) {
    if (!core.begun) {
      if (core.cycle >= horizon) return Action::yield(horizon);
      if (core.cycle > now && lp_seen()) return Action::yield(core.cycle);
      if (core.busy && core.kind == LpCore::Kind::Wfi && core.stage == kWaitSleep - 1 && !wakes() &&
          !core.asked && !core.fetch_waits && core.coming_words == 0) {
        phase_ = Phase::Asleep;
        return Action::sleep(std::max(core.cycle, now));
      }
      if (const auto action = stop_lp(now)) return *action;
      core.begun = true;
      if (begin_lp_cycle() && !core.asked) {
        core.asked = true;
        core.answered = false;
        assert(core.cycle >= now);
        return Action::access(core.cycle, lp_request());
      }
    }
    if (core.asked && !core.answered) return Action::yield(horizon);
    if (core.asked && core.cycle >= core.result.granted) {
      core.asked = false;
      end_lp_cycle(&core.result);
    } else {
      end_lp_cycle(nullptr);
    }
    core.begun = false;
    ++core.cycle;
  }
}

// Runs the instruction in the execute stage, and says how long it stays there.
void Hart::execute_lp() {
  using Kind = LpCore::Kind;
  LpCore& core = *lp_;
  at_ = core.cycle;
  instruction_pc_ = pc_;
  instruction_ = core.bits;
  length_ = core.length;
  core.kind = Kind::Simple;
  if (core.fault) {
    trap(kFetchFault, core.fault_at);
    core.kind = Kind::Flush;
    return;
  }
  const std::uint32_t insn = core.length == 2 ? expand(core.bits) : core.bits;
  const std::uint32_t opcode = insn & 0x7F;
  const std::uint32_t funct3 = insn >> 12 & 7;
  core.rs1 = insn >> 15 & 31;
  core.rs2 = insn >> 20 & 31;
  const bool by_zero = x_[core.rs2] == 0;
  const std::uint64_t before = retired_;
  if (trace_) trace_(core.cycle, pc_);
  const bool finished = execute(core.cycle);
  const bool retired = retired_ != before;
  if (retired) {
    core.count(kInstructions);
    if (core.length == 2) core.count(kCompressed);
  }
  if (insn == 0x1050'0073 && retired) {
    phase_ = Phase::Boundary;  // Not asleep before the fetches under way are over.
    core.kind = Kind::Wfi;
    return;
  }
  if (!finished) {
    core.kind = Kind::Memory;
    start_lp_access();
    return;
  }
  if (!retired) {
    core.kind = Kind::Flush;
    return;
  }
  switch (opcode) {
    case 0x6F:
    case 0x67:
      core.count(kJumps);
      core.kind = Kind::Jump;
      break;
    case 0x63:
      core.count(kBranches);
      if (!taken_) break;
      core.count(kBranchesTaken);
      core.kind = Kind::Flush;
      break;
    case 0x0F:
      if (funct3 != 1) break;
      core.count(kJumps);
      core.kind = Kind::FenceI;
      break;
    case 0x33:
      if (insn >> 25 != 1) break;
      core.kind = Kind::Compute;
      core.waits = funct3 < 4 ? kMultiplyWaits : kDivideWaits;
      core.cycles = funct3 == 0  ? kMultiply
                    : funct3 < 4 ? kMultiplyHigh
                    : by_zero    ? kDivideByZero
                                 : kDivide;
      break;
    case 0x2F:  // SC.W without a reservation.
      core.count(kDataWaits);
      core.count(kStores);
      core.kind = Kind::Skip;
      break;
    case 0x73: {
      const std::uint32_t number = insn >> 20;
      // Only what can let an interrupt in: not CSRRC.
      const bool writes = (funct3 & 3) == 1 || ((funct3 & 3) == 2 && core.rs1 != 0);
      if (insn == 0x3020'0073) {
        core.kind = Kind::Flush;
      } else if (writes && (number == 0x300 || number == 0x304)) {
        core.kind = Kind::Pause;
      }
      break;
    }
    default:
      break;
  }
}

// memory_ has a load, store or atomic operation: finds its words.
void Hart::start_lp_access() {
  LpCore& core = *lp_;
  const MemoryOp& op = memory_;
  const unsigned first = std::min(op.bytes, 4 - op.addr % 4);
  core.parts = {{{op.addr, first}, {op.addr + first, op.bytes - first}}};
  // An AMO reads and then writes.
  core.part_count = op.kind == MemoryOp::Kind::Atomic || first != op.bytes ? 2 : 1;
  core.part = core.written = 0;
  core.data_fault = false;
  core.value = 0;
  if (op.kind != MemoryOp::Kind::Store && op.kind != MemoryOp::Kind::StoreConditional) {
    core.count(kLoads);
  }
  if (op.kind != MemoryOp::Kind::Load && op.kind != MemoryOp::Kind::LoadReserved) {
    core.count(kStores);
  }
}

BusRequest Hart::lp_request() const {
  const LpCore& core = *lp_;
  if (core.pick == LpCore::Side::Fetch) {
    return {.addr = core.waits_old ? core.old : core.next, .instruction = true};
  }
  const MemoryOp& op = memory_;
  using Kind = MemoryOp::Kind;
  if (op.kind == Kind::Atomic) {
    if (core.part == 0) {
      return {.addr = op.addr, .atomic = Atomic::LoadReserved, .locks = hooks_.unlock != nullptr};
    }
    // The chip reads the registers again for the write, and by now `rd` has the old value.
    return {.addr = x_[core.rs1] & ~3U,
            .data = combine(op.atomic, core.value, x_[core.rs2]),
            .write = true};
  }
  const LpCore::Part& part = core.parts[core.part];
  if (op.kind == Kind::Store) {
    const Addr addr = part.addr + core.written;
    const unsigned bytes = core.write_bytes();
    const std::uint32_t data = op.store >> (8 * (addr - op.addr));
    return {.addr = addr,
            .data = bytes == 4 ? data : data & ((1U << (8 * bytes)) - 1),
            .size = static_cast<AccessSize>(bytes),
            .write = true};
  }
  if (op.kind == Kind::StoreConditional) {
    return {.addr = op.addr, .data = op.store, .write = true, .atomic = Atomic::StoreConditional};
  }
  // A misaligned load reads whole words.
  const bool natural = op.addr % op.bytes == 0;
  return {.addr = natural ? op.addr : part.addr & ~3U,
          .size = natural ? static_cast<AccessSize>(op.bytes) : AccessSize::Word,
          .atomic = op.atomic,
          .locks = op.kind == Kind::LoadReserved && hooks_.unlock != nullptr};
}

// The data is there.
void Hart::finish_lp_access() {
  using Kind = MemoryOp::Kind;
  LpCore& core = *lp_;
  const MemoryOp& op = memory_;
  at_ = core.cycle;
  phase_ = Phase::Boundary;
  if (core.data_fault) {
    const bool load = op.kind == Kind::Load || op.kind == Kind::LoadReserved;
    trap(load ? kLoadFault : kStoreFault, core.data_fault_at);
    return;
  }
  switch (op.kind) {
    case Kind::Load:
      if (op.sign && op.bytes < 4) {
        const std::uint32_t sign = 1U << (8 * op.bytes - 1);
        set_reg(op.rd, (core.value ^ sign) - sign);
      } else {
        set_reg(op.rd, core.value);
      }
      break;
    case Kind::LoadReserved:
      reservation_ = op.addr;
      reservation_pc_ = instruction_pc_;
      set_reg(op.rd, core.value);
      break;
    case Kind::StoreConditional:
      set_reg(op.rd, core.value);
      break;
    case Kind::Store:
    case Kind::Atomic:
      break;
  }
  retire(instruction_pc_ + length_);
  core.count(kInstructions);
  if (core.length == 2) core.count(kCompressed);
}

bool Hart::begin_lp_cycle() {
  using Kind = LpCore::Kind;
  using Side = LpCore::Side;
  LpCore& core = *lp_;
  core.arrived = core.coming_words != 0 && core.coming[0].at <= core.cycle;
  core.redirect = std::exchange(core.refetch, false);
  core.done = false;
  bool data = false;
  bool may_fetch = true;

  if ((!core.busy || core.stage == 0) && interrupted()) {
    at_ = core.cycle;
    take_interrupt();
    core.busy = true;
    core.stage = 1;
    core.kind = Kind::Flush;
  } else if (core.busy) {
    if (++core.stage == 1) execute_lp();
    switch (core.kind) {
      case Kind::Simple:
        core.done = true;
        break;
      case Kind::Jump:
        core.redirect |= core.stage == 1;
        core.done = core.stage == 2;
        break;
      case Kind::Flush:
        core.redirect |= core.stage == 2;
        core.done = core.stage == 2;
        break;
      case Kind::Skip:
      case Kind::Pause:
        core.done = core.stage == 2;
        break;
      case Kind::FenceI:
        core.redirect = core.done = true;
        break;
      case Kind::Compute:
        core.done = core.stage == core.cycles;
        if (!core.done) core.count(core.waits);
        break;
      case Kind::Memory:
        if (core.part == core.part_count) break;
        data = true;
        if (core.part == 1 && core.written == 0) {
          // The second word waits for the first's answer, and an AMO's write a cycle longer.
          const bool atomic = memory_.kind == MemoryOp::Kind::Atomic;
          data = core.response + (atomic ? 1 : 0) <= core.cycle;
          if (data && atomic) {
            if (core.data_fault) {  // Nothing to write.
              core.part = core.part_count;
              data = false;
            } else {
              set_reg(memory_.rd, core.value);
            }
          }
        }
        break;
      case Kind::Wfi:
        may_fetch = core.stage < kWaitSleep - 1 || core.stage == kWait;
        if (core.stage == kWaitSleep && !wakes()) --core.stage;
        core.done = core.stage == kWait;
        break;
    }
  }

  unsigned words = core.held_words;
  if (core.redirect) {
    words = core.held_words = 0;
    for (unsigned i = 0; i < core.coming_words; ++i) core.coming[i].discard = true;
    // One that waits for the port is made all the same.
    if (core.fetch_waits && !core.waits_old) {
      core.waits_old = true;
      core.old = core.waiting_addr;
    }
    core.next = pc_ & ~3U;
  }
  const unsigned coming = core.coming_words;
  const bool full = (words > 2 || coming >= 1) && (words > 1 || coming >= 2);
  core.fetches = core.fetch_waits || (may_fetch && (!full || core.redirect) && coming < 2);

  if (core.written != 0) {
    core.pick = Side::Data;  // The rest of a write.
  } else if (core.fetches && data) {
    core.pick = core.locked != Side::None ? core.locked
                : core.last == Side::Data ? Side::Fetch
                                          : Side::Data;
  } else {
    core.pick = core.fetches ? Side::Fetch : data ? Side::Data : Side::None;
  }
  return core.pick != Side::None && core.cycle >= core.port_free;
}

void Hart::end_lp_cycle(const BusResult* granted) {
  using Kind = LpCore::Kind;
  using Side = LpCore::Side;
  LpCore& core = *lp_;
  core.locked = granted != nullptr ? Side::None : core.pick;
  const bool fetched = granted != nullptr && core.pick == Side::Fetch;
  if (granted != nullptr) {
    core.last = core.pick;
    const Cycle waits = granted->done - granted->granted - 1;
    Cycle response = core.cycle + 1 + waits;
    core.port_free = response;
    const bool writes = !fetched && memory_.kind != MemoryOp::Kind::Load &&
                        memory_.kind != MemoryOp::Kind::LoadReserved &&
                        (memory_.kind != MemoryOp::Kind::Atomic || core.part == 1);
    // LP SRAM takes a cycle more to read while it writes, and when the port comes back to it.
    if (waits == 0 && (core.away || (!writes && core.cycle == core.writing))) {
      core.port_free = ++response;
    }
    core.writing = writes && waits == 0 ? core.cycle + 1 : kNever;
    core.away = waits != 0;
    if (fetched) {
      core.coming[core.coming_words++] = {.addr = core.waits_old ? core.old : core.next,
                                          .data = granted->data,
                                          .fault = granted->fault,
                                          .discard = core.waits_old,
                                          .at = response};
      if (!core.waits_old) core.next += 4;
      core.waits_old = core.fetch_waits = false;
    } else {
      const MemoryOp& op = memory_;
      const LpCore::Part& part = core.parts[core.part];
      core.response = response;
      if (granted->fault && !core.data_fault) {
        core.data_fault = true;
        core.data_fault_at = part.addr + core.written;
      }
      if (writes && op.kind == MemoryOp::Kind::Store) {
        const unsigned written = core.written + core.write_bytes();
        core.written = written == part.bytes ? 0 : written;
      } else if (op.kind == MemoryOp::Kind::Load && op.addr % op.bytes != 0) {
        const std::uint32_t mask = part.bytes == 4 ? ~0U : (1U << (8 * part.bytes)) - 1;
        core.value |= (granted->data >> (8 * (part.addr % 4)) & mask)
                      << (8 * (part.addr - op.addr));
      } else if (!writes || op.kind == MemoryOp::Kind::StoreConditional) {
        core.value = granted->data;
      }
      if (core.written == 0) ++core.part;
    }
  }
  if (core.fetches && !fetched && !core.fetch_waits) {
    core.fetch_waits = true;
    core.waiting_addr = core.next;
  }

  if (core.busy && core.kind == Kind::Memory) {
    if (core.part == core.part_count && core.response <= core.cycle) {
      finish_lp_access();
      core.done = !core.data_fault;
      if (core.data_fault) {
        core.kind = Kind::Flush;
        core.stage = 1;
      }
    } else {
      core.count(kDataWaits);
    }
  }

  if (core.arrived) {
    if (!core.coming[0].discard) core.words[core.held_words++] = core.coming[0];
    core.coming[0] = core.coming[1];
    --core.coming_words;
  }
  if (core.done || !core.busy) {
    const bool pause = core.done && (core.kind == Kind::Pause || core.kind == Kind::Wfi);
    core.busy = false;
    const bool upper = (pc_ & 2) != 0;
    if (core.held_words != 0 && !pause && !core.redirect && !core.refetch) {
      assert(core.words[0].addr == (pc_ & ~3U));
      const std::uint32_t low = core.words[0].data >> (upper ? 16 : 0);
      const unsigned length = (low & 3) == 3 && !core.words[0].fault ? 4 : 2;
      const bool crosses = upper && length == 4;
      if (!crosses || core.held_words > 1) {
        core.bits = length == 2 ? low & 0xFFFF : crosses ? low | core.words[1].data << 16 : low;
        core.length = length;
        core.fault = core.words[0].fault || (crosses && core.words[1].fault);
        core.fault_at = core.words[0].fault ? pc_ : pc_ + 2;
        if (upper || length == 4) {
          --core.held_words;
          std::copy(core.words.begin() + 1, core.words.end(), core.words.begin());
        }
        core.busy = true;
        core.stage = 0;
      }
    }
    // FENCE.I's own cycle does not count as one, though nothing follows it.
    if (!core.busy && !(core.done && core.kind == Kind::FenceI)) core.count(kFetchWaits);
  }
  core.count(kCycles);
  core.written_counter = kCounters;
}

std::optional<std::uint32_t> Hart::read_lp_csr(unsigned number) const {
  const LpCore& core = *lp_;
  switch (number) {
    case 0x300:
      return mstatus_;
    case 0x301:
      return kMisa;
    case 0x304:
      return mie_;
    case 0x305:
      return mtvec_;
    case 0x320:
      return kInhibitOnes | core.inhibit;
    case 0x340:
      return mscratch_;
    case 0x341:
      return mepc_;
    case 0x342:
      return mcause_;
    case 0x343:
      return mtval_;
    case 0x344:
      return mip_ & kMieWritable;
    case 0x7A1:
      return 0x2800'1048U;  // A trigger that only a debugger can set.
    case 0xF12:
      return 22U;  // Ibex
    case 0xF14:
      return config_.hart_id;
    case 0x306:  // mcounteren
    case 0x7A0:
    case 0x7A2:
    case 0x7A3:
    case 0x7A8:
    case 0x7AA:
    case 0x7C0:
    case 0x7C1:
    case 0xF11:
    case 0xF13:
      return 0U;
    default:
      break;
  }
  if (number >= 0x323 && number <= 0x33F) {  // The counters' events.
    return number - 0x320 < kCounters ? 1U << (number - 0x320) : 0U;
  }
  // The PMP is not there.
  if ((number >= 0x3A0 && number <= 0x3A3) || (number >= 0x3B0 && number <= 0x3BF)) return 0U;
  const unsigned index = number & 0x1F;
  if ((number & ~0x9FU) != 0xB00 || index == 1) return std::nullopt;
  const std::uint64_t count = index < kCounters ? core.counters[index] : 0;
  return static_cast<std::uint32_t>((number & 0x80) != 0 ? count >> 32 : count);
}

bool Hart::write_lp_csr(unsigned number, std::uint32_t value) {
  LpCore& core = *lp_;
  switch (number) {
    case 0x300:
      mstatus_ = value & kMstatusWritable;
      if ((mstatus_ & kMpp) != 0) mstatus_ |= kMpp;  // Machine or user mode.
      return true;
    case 0x304:
      mie_ = value & kMieWritable;
      return true;
    case 0x305:
      mtvec_ = (value & 0xFFFF'FF00) | 1;
      return true;
    case 0x320:
      core.inhibit = value & kInhibitWritable;
      return true;
    case 0x340:
      mscratch_ = value;
      return true;
    case 0x341:
      mepc_ = value & ~1U;
      return true;
    case 0x342:
      mcause_ = value & 0x8000'001F;
      return true;
    case 0x343:
      mtval_ = value;
      return true;
    default:
      break;
  }
  const unsigned index = number & 0x1F;
  if ((number & ~0x9FU) == 0xB00 && index != 1 && index < kCounters) {
    core.written_counter = index;
    std::uint64_t& count = core.counters[index];
    count = (number & 0x80) != 0 ? (count & 0xFFFF'FFFF) | std::uint64_t{value} << 32
                                 : (count & ~std::uint64_t{0xFFFF'FFFF}) | value;
    return true;
  }
  return read_lp_csr(number).has_value();  // The rest ignore writes.
}

}  // namespace fluffy::riscv
