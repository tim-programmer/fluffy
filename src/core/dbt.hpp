// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "core/bus.hpp"
#include "core/thumb.hpp"

namespace fluffy::dbt {

// Host-independent operations on 32-bit registers and checked memory.
// A block can end with a branch. Its target is always a guest address.
enum class Kind {
  Load,   // `imm` is the access's slot, its size << 8 and kSignedLoad.
  Store,  // The same, storing `lhs`.
  Move,
  Add,
  Sub,  // With no `lhs`, from `imm`.
  And,
  Or,
  Xor,
  ExtractSigned,
  Extract,
  AddCarry,  // With C from Results.
  SubCarry,
  AndNot,    // `lhs` and the complement of `rhs`.
  XorShift,  // `rhs` shifted by `imm` (type, and amount << 8), then combined with `lhs`.
  AddShift,
  AndShift,
  OrShift,
  AndNotShift,
  SubShift,       // `lhs` minus that.
  SubFromShift,   // That minus `lhs`.
  AddCarryShift,  // With C from Results, as AddCarry.
  SubCarryShift,
  Shift,          // `rhs` shifted alone.
  LeadingZeros,   // Of `lhs`.
  Multiply,       // `lhs` times `rhs` plus `acc`, with the kMultiply* options in `imm`.
  MultiplyLong,   // The same in 64 bits, of which `dst` becomes the low half.
  TopHalf,        // The high half of the MultiplyLong just before, plus `lhs`.
  Float,          // Single precision, on the S registers named in `imm`.
  FloatConstant,  // `s` becomes `imm`.
  FloatFromCore,  // `s` becomes `lhs`.
  FloatToCore,    // `dst` becomes `s`.
  FloatLoad,      // As Load, to `s`.
  FloatStore,     // As Store, of `s`.
  FloatCompare,   // `s` with the S register `imm`, or with zero if that is 32, to FPSCR's flags.
  FloatStatus,    // `dst` becomes FPSCR.
  FloatFlags,     // The flags become FPSCR's.
  // `s` becomes one of two S registers: the one in the low byte of `imm` if the condition in the
  // third byte holds, or the one in the second.
  FloatSelect,
  Branch,      // On condition `imm`, from the flags in Results.
  BranchZero,  // If `lhs` is zero, or with `imm` 1 if it is not.
  Target,      // `lhs` is where the Jump that follows goes.
  LoadTarget,  // As Load, of the same.
  Jump,
  // For RV32, which has no flags. A right operand of kNone is `imm`, where that is not taken.
  SetLess,       // 1 if `lhs` is less than the right operand, signed, or 0.
  SetBelow,      // The same, unsigned.
  ShiftBy,       // `lhs` by the low five bits of `rhs`; `imm` is the type, as for Shift.
  MultiplyHigh,  // The product's high half. `imm` is 0 for signed, 1 if `rhs` is not, 2 if neither.
  Divide,        // With kDivide* options in `imm`.
  BranchCompare,  // If `lhs` compares with `rhs` as `imm`, a kCompare* value, says.
  TargetAdd       // As Target, with `imm` added and bit 0 cleared.
};
// What takes C from Results.
constexpr bool takes_carry(Kind kind) {
  return kind == Kind::AddCarry || kind == Kind::SubCarry || kind == Kind::AddCarryShift ||
         kind == Kind::SubCarryShift;
}
// Whose timing a page's blocks follow.
// - M0Plus: 16-bit instructions only, each taking its own cycles.
// - M4: a load or store overlaps what follows it.
// - M33: as the M4, but more can overlap a load, a 16-bit instruction can issue with the
//   one before it, and some results are written a cycle late.
enum class Core : std::uint8_t { M0Plus, M4, M33 };
// How a Cortex-M33 instruction issued, as Cpu::m33_before_ holds it.
inline constexpr std::uint8_t kM33Alone = 1;
inline constexpr std::uint8_t kM33Flags = 2;
inline constexpr std::uint8_t kM33OddTarget = 4;
// How a block may be entered, where its first two instructions' cycles depend on that:
// - EvenTarget: not at an odd halfword that a branch led to.
// - NotAlone: from a branch, or at an even halfword after an instruction not issued alone.
// - Exactly: as `m33_from` says. Page::entered() finds such a block for an entry that the one
//   made first is not for.
enum class M33Entry : std::uint8_t { Any, EvenTarget, NotAlone, Exactly };
// What of that makes a difference to the next instruction.
constexpr std::uint8_t m33_entry_state(std::uint8_t before) {
  return (before & kM33Alone) != 0 ? before : before & kM33OddTarget;
}

// What a Cortex-M4 block's timing can need to know of how it was entered: that the instruction
// before took a cycle at most, that an IT would fold into it, and that the block's first
// instruction starts where that one ended, not a cycle before.
inline constexpr std::uint8_t kM4Short = 1;
inline constexpr std::uint8_t kM4Folds = 2;
inline constexpr std::uint8_t kM4Apart = 4;

enum class Flags { Keep, NZ, NZC, NZCV };
constexpr std::uint8_t kNone = 0xff;
constexpr std::uint8_t kLoadsFloat = 0xfd;  // As Block::last_loaded.
constexpr std::uint32_t kSignedLoad = 1U << 16;
constexpr unsigned kWordShift = 20;  // Above it in a Load's or Store's `imm`, which word.
constexpr std::uint32_t kMultiplyTopLhs = 1;  // With kMultiplyHalves: the top half, not the low.
constexpr std::uint32_t kMultiplyTopRhs = 2;
constexpr std::uint32_t kMultiplyHalves = 4;     // Of signed halfwords.
constexpr std::uint32_t kMultiplySaturates = 8;  // Sets Q if adding `acc` overflows.
// The low halves' product plus the top halves', or minus with
// kMultiplySubtracts, plus `acc`. Sets Q if that overflows. With
// kMultiplyExchange the halves of `rhs` swap first.
constexpr std::uint32_t kMultiplyDual = 16;
constexpr std::uint32_t kMultiplySubtracts = 32;
constexpr std::uint32_t kMultiplyExchange = 64;
// For MultiplyLong, which has no other options than this and the first three: neither factor
// has a sign, and nor does `acc`, which never has.
constexpr std::uint32_t kMultiplyUnsigned = 128;
// For Kind::Float, in `imm`: one of these, then Sd << 8, Sn << 16 and Sm << 24.
constexpr std::uint32_t kFloatMultiply = 0, kFloatAdd = 1, kFloatSubtract = 2,
                        kFloatNegatedMultiply = 3,
                        // With Sd: first the product, rounded, then the sum. As FpOp has them.
    kFloatMultiplyAdd = 4, kFloatMultiplySubtract = 5, kFloatNegatedMultiplyAdd = 6,
                        kFloatNegatedMultiplySubtract = 7,
                        // The same, rounded once: these need host_fuses().
    kFloatFused = 8, kFloatDivide = 12, kFloatMaximum = 13, kFloatMinimum = 14,
                        // Of Sm alone, from here on. The first three are always right.
    kFloatCopy = 16, kFloatAbsolute = 17, kFloatNegate = 18, kFloatRoot = 19,
                        // From an integer, + 1 if unsigned, and to one, + 1 if unsigned and
                        // + 2 if rounded to nearest and not to zero.
    kFloatFromInteger = 20, kFloatToInteger = 22;
bool host_fuses();
// The most S registers of a block, each of which has a host register while it runs.
constexpr unsigned kFloatRegisters = 14;
constexpr std::uint32_t kDivideUnsigned = 1, kDivideRemainder = 2;
// The host's condition codes.
constexpr std::uint32_t kCompareEqual = 4, kCompareNotEqual = 5, kCompareLess = 12,
                        kCompareNotLess = 13, kCompareBelow = 2, kCompareNotBelow = 3;
struct Operation {
  Kind kind;
  Flags flags;
  std::uint8_t dst, lhs, rhs;  // kNone discards a result or selects an immediate.
  std::uint32_t imm;
  std::uint8_t acc = kNone;  // A third register that Multiply adds.
  // Inside an IT block: the condition for `dst` to change. `acc` is then
  // `dst`, whose old value is kept otherwise.
  std::uint8_t cond = kNone;
  std::uint8_t s = 0;  // An S register.
};

#ifdef FLUFFY_DBT_PROFILE
// Process-wide counters for the profiling build, printed at exit.
// Arrays indexed by kind use OpKind. bench/dbt-profile.py names them.
struct Profile {
  std::uint64_t lengths[17]{};      // Executed blocks by instruction count.
  std::uint64_t finished[256]{};    // Blocks ended by their own branch or store.
  std::uint64_t stopped[256]{};     // By the instruction that could not join. NotDecoded
                                    // is a cold slot or the end of the page.
  std::uint64_t full = 0;           // At the 16-instruction limit.
  std::uint64_t taken = 0;
  std::uint64_t pending_after = 0;  // M4 timing work left for the next instruction.
  std::uint64_t follows = 0;        // No instruction interpreted since the last native block.
  std::uint64_t follows_same_page = 0;
  std::uint64_t rejected_deadline = 0;
  std::uint64_t rejected_memory = 0;
  std::uint64_t failed = 0;   // Interpreted at a start that cannot translate or had no budget.
  std::uint64_t warming = 0;  // Interpreted before the eighth visit.
  std::uint64_t gate_it = 0, gate_mpu = 0, gate_hooked = 0, gate_page = 0;
  std::uint64_t no_budget = 0;
  std::uint64_t translations = 0, bytes = 0;
  std::uint64_t interpreted[256]{};  // Eligible instructions the interpreter ran.
  std::uint64_t conditions[16]{};    // Of those, B<cond> by condition.
  bool last_native = false;
  std::uint32_t last_page = 0;
  ~Profile();
  void print() const;  // To stderr, as at exit.
};
extern Profile profile;
#define FLUFFY_DBT_COUNT(x) (++::fluffy::dbt::profile.x)
#else
#define FLUFFY_DBT_COUNT(x) ((void)0)
#endif

// The caller fills this with the flags at entry. A block replaces the
// groups it writes, and a conditional branch tests the final values.
// N and Z share one 64-bit field that each side writes and reads whole:
// a load wider than the store before it would stall the host.
struct Block;
struct Dispatch;
struct Results {
  std::uint64_t nz;  // Low half: negative if bit 31 is set. High half: zero if zero.
  std::uint8_t carry, overflow;
  std::uint8_t q;  // Only ever set by a block.

  // For blocks linked in generated code. A block jumps to the next only if
  // that one's cycles fit in `budget` and its loads and stores are aligned
  // and inside the window given here. The caller then accounts for every
  // block that finished before the last one from these totals, and for
  // the last one as if it had run alone.
  std::int32_t budget = 0;   // The most `cycles` may reach, with the next block's own.
  std::int32_t cycles = 0;   // Of the blocks before the last, with what each link added.
  std::uint32_t count = 0;   // Their instructions.
  std::uint32_t words = 0;   // Their loads and stores.
  std::uint8_t unused = 0;
  std::int8_t delta = 0;     // What the link into it added to `cycles`.
  std::uint32_t base = 0;    // The window's first guest address.
  std::uint32_t limit = 0;   // Offsets below this may hold a word. 0 for no window.
  std::uint8_t* data = nullptr;
  std::uint32_t* versions = nullptr;             // One per page of the window.
  const std::uint32_t* code_version = nullptr;   // Of the page being run: never stored to.

  // For blocks with floating point, which run with the host's default rounding. The first of
  // them to run sets that and `fp_on`, and the caller then puts `host_mxcsr` back.
  //
  // A result that is a NaN, an infinity, subnormal, the smallest normal number or a product
  // that underflowed to zero is where the host and the core can differ. The block with one
  // undoes all it did and goes to `undo`, code that leaves these totals as they were and
  // returns as the block before it did, or if that is null returns kUndone.
  std::uint32_t* fp;          // S0 to S31.
  std::uint8_t fp_ready = 0;  // Blocks with floating point may run, from their first cycle.
  std::uint8_t fp_on;         // These four are only read if so.
  std::uint8_t inexact;       // A result was, or FPSCR said so before.
  std::uint32_t host_mxcsr;
  std::uint32_t mxcsr;   // 0x1f80 to begin with.
  std::uint32_t target;  // Where a block that is `indirect` goes, once it has run.
  std::uint8_t literals = 0;      // The page's literals could be read: blocks with some may run.
  std::uint8_t literals_ran = 0;  // One was linked to, and did.
  std::uint32_t code_base;        // The window that they are in.
  const Dispatch* dispatch;       // Where blocks look for one on another page.
  const Block* last;              // The block that ran last, if `count` is not 0.
  std::array<std::uint32_t, 4> remembered;  // For RV32: the jumps whose targets are.
  std::uint32_t replaced;                   // How many have been. The next is the oldest of them.
  std::uint32_t jumped;  // `count` at the last jump that replaced one, which the cycles have too.
  const std::uint8_t* undo;
  // What a block with floating point has to put back.
  const Block* last_before;
  std::array<std::uint32_t, 3> edge_before;
  std::uint32_t flags_before;  // C, V and Q.
  std::uint64_t nz_before;
  std::array<std::uint32_t, 16> regs_before;
  // FPSCR's N, Z, C and V, in its top bits, which VCMP replaces.
  std::uint32_t fp_status, fp_status_before;
  std::uint32_t stack_limit;  // For the Cortex-M33: a block that takes SP below it may not run.
  std::uint32_t stack_span;   // For RV32: nor one that takes it above this much more.

  // Not an aggregate, which would clear the members above that need not be: with them GCC
  // clears the whole with REP STOS, some 30 cycles at each entry to a block.
  Results() = default;
  Results(std::uint64_t nz_flags, std::uint8_t c, std::uint8_t v, std::uint8_t saturated = 0)
      : nz(nz_flags), carry(c), overflow(v), q(saturated) {}

  static std::uint64_t pack(std::uint32_t n, std::uint32_t z) { return n | std::uint64_t{z} << 32; }
  std::uint32_t n() const { return static_cast<std::uint32_t>(nz); }
  std::uint32_t z() const { return static_cast<std::uint32_t>(nz >> 32); }
};

// The address of a load or store, computed from the register values at
// block entry. Never cache a host pointer.
struct Word {
  std::uint8_t base = kNone;
  std::uint8_t index = kNone;
  std::uint8_t shift = 0;
  std::uint32_t offset = 0;

  bool operator==(const Word&) const = default;
  Addr address(const std::uint32_t* regs) const {
    return (base == kNone ? 0 : regs[base]) + offset + (index == kNone ? 0 : regs[index] << shift);
  }
};

// One load or store of a block: of one register, or of several words in a row.
struct Access {
  Word word;
  std::uint8_t size = 0;    // In bytes, of each.
  std::uint8_t count = 1;   // Words, for PUSH, POP, STM and LDM.
  std::uint8_t loaded = 0;  // The register a load of one writes.
  std::uint8_t phase = 0;   // Cycles from block entry to its data phase.
  bool store = false;
  bool guarded = false;  // A store that must not change the code being run.
  std::uint8_t at = 0;   // Its instruction's first halfword, from the block's.
};

// When the FPU has finished what it was given: 0 for already, or a number of cycles.
struct FpState {
  std::uint8_t free = 0;                 // When it can start another instruction.
  std::uint8_t status = 0;               // When FPSCR has its flags.
  std::array<std::uint8_t, 32> ready{};  // When each S register has its new value.
  [[nodiscard]] std::uint8_t last() const;
  // The same, that many cycles on.
  [[nodiscard]] FpState after(int cycles) const;
  bool operator==(const FpState&) const = default;
};
// A floating-point instruction's part in that, as m4_fp_issue and m4_fp_done have it.
struct FpStep {
  std::uint32_t reads = 0, late = 0, writes = 0;  // S registers. Of those read, a cycle late.
  // How long the FPU takes, if it takes part, and then until what it writes is ready, and
  // FPSCR's flags, if it sets those.
  std::uint8_t busy = 0, latency = 1, status = 0;
  std::uint8_t words = 0;                         // That it loads or stores.
  std::uint8_t stored = kNone;                    // The first S register of a VSTM.
  bool overlaps = false;                          // Its address phase, the load or store before it.
  bool reads_status = false;                      // VMRS.
  // On the Cortex-M33 the core hands it over a cycle before what it reads is ready, and VSTM
  // needs each register a cycle sooner.
  bool early = false, m33 = false;
  // In an IT block, so it may be skipped. That takes the same time if settled() at `cycles`.
  bool conditional = false;
  [[nodiscard]] bool settled(unsigned cycles, const FpState& state) const;
  // Cycles from the end of the one before it in the block, or the block's start, to where it
  // would begin, and its place in the block.
  std::int8_t gap = 0;
  std::uint8_t place = 0;
  // Runs it from `cycles`, and returns when it ends.
  [[nodiscard]] unsigned run(unsigned cycles, FpState& state) const;
};

struct Block {
  static constexpr unsigned kAccesses = 8;
  static constexpr unsigned kUndone = 2;
  // Returns 1 for a taken branch, or kUndone. The last argument has a host pointer
  // for each access, checked for this call only.
  // A linked block writes its own pointers there.
  // Generated code takes its arguments as the System V convention passes them, on
  // Windows too.
#ifdef _WIN32
  using Code = unsigned (__attribute__((sysv_abi)) *)(std::uint32_t*, Results*, std::uint8_t**);
#else
  using Code = unsigned (*)(std::uint32_t*, Results*, std::uint8_t**);
#endif
  // JIT entry points have no Clang UBSan function-type prefix.
#ifdef __clang__
  __attribute__((no_sanitize("function")))
#endif
  unsigned run(std::uint32_t* regs, Results& results, std::uint8_t** host) const {
    return code(regs, &results, host);
  }

  Code code = nullptr;
  // Generated code that Dispatch leads to, which checks that the block may run, and runs it.
  const std::uint8_t* entry = nullptr;
  Addr address = 0;
  std::uint16_t index = 0;  // Of its first halfword in the page.
  std::uint16_t used = 0;   // Bytes of generated code.
  // Where the jump for a branch not taken, and taken, can be redirected to
  // another block. 0 if there is none, or it has been tried.
  std::array<std::uint16_t, 2> exits{};
  unsigned count = 0;
  unsigned bytes = 0;
  unsigned last_offset = 0;
  OpKind last = OpKind::NotDecoded;
  std::uint8_t last_it = 0;  // ITSTATE at its last instruction, if that is in an IT block.
  std::uint8_t taken_extra = 1;  // Cycles more when its branch is taken.
  // Cortex-M33, when it ends without branching: how its last instruction issued, and the
  // registers that one writes a cycle late.
  std::uint8_t m33_state = 0;
  std::uint16_t m33_late = 0;
  M33Entry m33_entry = M33Entry::Any;
  std::uint8_t m33_from = 0;
  // Its first instruction issues with the one before, which must have nothing pending.
  bool m33_joins = false;
  // It has a DSB, DMB or ISB, before which an interrupt is taken up to 3 cycles early.
  bool barrier = false;
  // Cortex-M4: which one of the three above it needs, if any, and that bit as it is timed for.
  std::uint8_t m4_needs = 0, m4_from = 0;
  // The blocks for its other entries, by state, each as in Page::entries_.
  mutable std::array<std::uint8_t, 4> others{};
  // Cortex-M33 and RV32: it changes SP, and the lowest that it goes, from where it is at entry.
  bool moves_sp = false;
  std::int32_t sp_lowest = 0;
  std::int32_t sp_highest = 0;  // RV32 only.
  bool for_rv32 = false;        // SP is then x2, and has bounds on both sides.
  std::uint32_t displacement = 0;
  // It ends in BX, BLX or POP {pc}, which leave the address in Results.
  bool indirect = false;
  // It ends in a load of several words that an interrupt in its last cycle undoes.
  bool restartable = false;
  // For RV32: only a jump or a branch back, which costs more straight after a jump whose
  // target is remembered. So no link that such a jump takes leads to it.
  bool lone_jump = false;
  // Cycles more to enter it from another page. 0 for the Thumb cores.
  std::uint8_t entry_extra = 0;
  // Cortex-M4 timing with no wait states, fixed when the block is made.
  unsigned cycles = 0;              // For the block, without a taken branch's refill.
  std::uint8_t last_cycles = 0;     // For its last instruction, likewise.
  std::uint8_t last_words = 0;      // Not in that: the words of a PUSH, POP, STM or LDM.
  std::uint8_t earlier_cycles = 0;  // For the instruction before that.
  bool last_accesses = false;       // The last instruction is a load or store.
  std::uint8_t last_loaded = kNone;  // The register it loads, if a load, or kLoadsFloat.
  // It loads literals, as constants. The CPU checks that the code's memory could be read.
  bool literals = false;
  std::uint8_t words = 0;
  bool loads = false;  // Among its accesses.
  bool stores = false;
  // Floating point, timed for an FPU that has finished at entry.
  bool fp = false;
  FpState fp_state;              // Afterwards, in cycles from entry.
  std::uint32_t fp_written = 0;  // A bit for each S register.
  std::vector<FpStep> fp_steps;
  std::array<Access, kAccesses> accesses;
  // Times running that the CPU has refused the block because one of its accesses was not to
  // memory a block may use: a device's register, mostly. At kRefusals the block is split.
  static constexpr unsigned kRefusals = 8;
  mutable std::uint8_t refused = 0;
#ifdef FLUFFY_DBT_PROFILE
  OpKind stop = OpKind::NotDecoded;  // What ended translation, unless `natural` or full.
  bool natural = false;
#endif
};

// The host memory that holds a page's generated code: mappings of kChunk bytes, each filled
// from its start, writable while code is added to it or changed and executable otherwise.
class CodeMemory {
 public:
  static constexpr std::size_t kChunk = 16384;
  CodeMemory() = default;
  CodeMemory(const CodeMemory&) = delete;
  CodeMemory& operator=(const CodeMemory&) = delete;
  ~CodeMemory() { clear(); }

  // Writable room for `size` bytes, or null. Nothing may run from this memory until seal().
  std::uint8_t* allocate(std::size_t size);
  // Makes the mapping that holds `code` writable, to change code already there.
  bool open(const std::uint8_t* code);
  // Makes every mapping executable again. If false, none of this memory may run.
  bool seal();
  [[nodiscard]] bool sealed() const;  // No mapping is writable.
  void clear();  // Releases the mappings.
  [[nodiscard]] std::size_t mappings() const { return chunks_.size(); }

 private:
  struct Chunk {
    std::uint8_t* base;
    std::size_t used;
    bool writable;
  };
  std::vector<Chunk> chunks_;
};

// The blocks that generated code can go on to by their address: after a return or a call
// through a register, and on another page. A slot for each of an address's low bits, which
// the CPU fills with the block it last entered there. What a slot leads to makes its own
// checks, so all it has to be is a block of a page still there.
struct Dispatch {
  static constexpr unsigned kSlots = 4096;
  struct Slot {
    std::uint32_t target;  // The block's address with bit 0 set, as a branch has it.
    const std::uint8_t* entry;
  };
  std::array<Slot, kSlots> slots;

  Dispatch() { clear(); }
  static unsigned slot(std::uint32_t target) { return target >> 1 & (kSlots - 1); }
  void set(std::uint32_t target, const std::uint8_t* entry) { slots[slot(target)] = {target, entry}; }
  void forget(std::uint32_t target) {
    if (slots[slot(target)].target == target) slots[slot(target)] = empty(slot(target));
  }
  void clear() {
    for (unsigned i = 0; i < kSlots; ++i) slots[i] = empty(i);
  }
  // With an address that belongs in another slot, so that nothing looked for is found.
  static Slot empty(unsigned i) { return {i == 0 ? 2U : 0U, nullptr}; }
};
// What a page's blocks need to be entered from others: the version that its code had when
// they were made, and the window that it is in.
struct Origin {
  Dispatch* dispatch = nullptr;  // Null for a page whose blocks are not.
  const std::uint32_t* current_version = nullptr;
  std::uint32_t version = 0;
  std::uint32_t window = 0;
  // Where to find the version instead, for a page that keeps blocks that a change to it missed.
  const std::uint32_t* version_at = nullptr;
};

// Fills in the block's `code`, `used` and `exits`, with its code in `memory`.
bool emit(std::span<const Operation> operations, Block& block, CodeMemory& memory);
// Fills in its `entry`.
void enter(Block& block, const Origin& origin, CodeMemory& memory);
// For a link that a jump of RV32 takes, which costs `extra` cycles more when the jump, at
// `address`, is not among the `remembered` in Results. It is then, in place of the oldest. If
// that would cost what is left to the hart, `extra` is 0, and the link refuses.
struct Jump {
  std::uint32_t address = 0;
  std::uint8_t extra = 0;
};
// Makes `from` go to whatever block Dispatch has for `target` when it leaves by `exit`.
void link_far(Block& from, unsigned exit, bool taken, std::uint32_t target, int delta,
              CodeMemory& memory, const Jump* jump = nullptr);
// Makes `from` jump to `to`, on the same page, when it leaves by `exit`. `delta` is what the Cortex-M4 pipeline adds between the two. Both blocks' code
// is in `memory`, and so is what this adds.
void link(Block& from, unsigned exit, bool taken, const Block& to, int delta, CodeMemory& memory,
          const Jump* jump = nullptr);

class Page {
 public:
  // `code` is the page's memory and `address` where it is, for literal loads and BL.
  // Without them neither is translated.
  explicit Page(unsigned& budget, Core core = Core::M4, const std::uint8_t* code = nullptr,
                std::uint32_t bytes = 0, Addr address = 0, const Origin& origin = {})
      : budget_(budget), core_(core), code_(code), bytes_(bytes), address_(address),
        origin_(origin) {}
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;
  ~Page();

  using Ops = std::array<Op, DirectWindow::kPageSize / 2>;
  // Whether any of its blocks has floating point.
  [[nodiscard]] bool floats() const { return floats_; }
  [[gnu::always_inline]] const Block* lookup(const Ops& ops, unsigned index) {
    const auto state = entries_[index];
    if (state >= kFirstBlock) return blocks_[state - kFirstBlock].get();
    if (state < kCold && ++entries_[index] == kCold) return compile(ops, index, entries_[index]);
    return nullptr;
  }
  // On the Cortex-M33, the block to run in place of one that lookup() found, after an
  // instruction that left `before`. Null if it is still to be made, or cannot be.
  [[gnu::always_inline]] const Block* entered(const Ops& ops, const Block& block,
                                              std::uint8_t before) {
    if (block.m33_entry == M33Entry::Any) return &block;
    const std::uint8_t state = m33_entry_state(before);
    const std::uint8_t fresh = (block.index & 1) != 0 ? kM33OddTarget : std::uint8_t{0};
    if (block.m33_entry == M33Entry::EvenTarget ? state != kM33OddTarget : state == fresh)
      return &block;
    return other(ops, block, state);
  }
  // The same on the Cortex-M4, with those of the kM4* bits that hold in `state`.
  [[gnu::always_inline]] const Block* entered_m4(const Ops& ops, const Block& block,
                                                 std::uint8_t state) {
    const std::uint8_t bit = state & block.m4_needs;
    return bit == block.m4_from ? &block : other(ops, block, bit);
  }
#ifdef FLUFFY_DBT_PROFILE
  bool failed(unsigned index) const { return entries_[index] == kCold; }
#endif
  // Once `to` has followed `from`, one of this page's, leaving that way, lets generated code
  // go from one to the other. Each way out is tried once. `ops` are of the page `to` is on.
  void link(const Ops& ops, const Block& from, bool taken, const Block& to) {
    if (from.exits[taken] != 0) connect(ops, const_cast<Block&>(from), taken, to);
  }
  // Releases the page's blocks and forgets its visits and failed starts, as a new page has
  // none. Not while one of its blocks runs.
  void clear();
  // The CPU could not run `access` of the block, which the first of the block's could not be
  // told from: a block made here from now on ends before that instruction, or if it is the
  // first, the interpreter runs it, as a start that failed to translate. Blocks already
  // linked to this one still reach it, and make its checks themselves.
  void split(const Block& block, unsigned access) {
    const unsigned at = block.accesses[access].at;
    splits_[block.index + at] = true;
    entries_[block.index] = at == 0 ? kCold : kCold - 1;
  }

 private:
  void connect(const Ops& ops, Block& from, bool taken, const Block& to);
  // Count visits, then remember either a failed translation or a block index.
  static constexpr unsigned kCold = 8;
  static constexpr unsigned kFirstBlock = kCold + 1;
  // Fills in `entry`, one of entries_ or of a block's `others`. `exact` is for a block that is
  // entered in exactly that state.
  static constexpr std::uint8_t kAnyState = 0xff;
  const Block* compile(const Ops& ops, unsigned index, std::uint8_t& entry,
                       std::uint8_t exact = kAnyState);
  const Block* other(const Ops& ops, const Block& block, std::uint8_t state);
  std::array<std::uint8_t, DirectWindow::kPageSize / 2> entries_{};
  std::bitset<DirectWindow::kPageSize / 2> splits_;  // Where no block goes on: split().
  bool floats_ = false;
  std::vector<std::unique_ptr<Block>> blocks_;  // Generated code has their addresses.
  CodeMemory memory_;
  unsigned& budget_;
  Core core_;
  const std::uint8_t* code_;
  std::uint32_t bytes_;
  Addr address_;
  Origin origin_;
};

}  // namespace fluffy::dbt
