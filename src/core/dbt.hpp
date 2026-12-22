// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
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
  Sub,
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
  Shift,     // `rhs` shifted alone.
  Multiply,  // `lhs` times `rhs` plus `acc`, with the kMultiply* options in `imm`.
  Float,     // Single precision, on the S registers named in `imm`.
  Branch,  // On condition `imm`, from the flags in Results.
  BranchZero,  // If `lhs` is zero, or with `imm` 1 if it is not.
  Target,      // `lhs` is where the Jump that follows goes.
  LoadTarget,  // As Load, of the same.
  Jump
};
// Whose timing a page's blocks follow.
// - M0Plus: 16-bit instructions only, each taking its own cycles.
// - M4: a load or store overlaps what follows it.
// - M33: as the M4, but more can overlap a load, a 16-bit instruction can issue with the
//   one before it, and some results are written a cycle late.
enum class Core : std::uint8_t { M0Plus, M4, M33 };
// How a Cortex-M33 instruction issued, as Cpu::m33_before_ holds it.
inline constexpr std::uint8_t kM33Alone = 1;
inline constexpr std::uint8_t kM33Flags = 2;

enum class Flags { Keep, NZ, NZC, NZCV };
constexpr std::uint8_t kNone = 0xff;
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
// For Kind::Float, in `imm`: one of these, then Sd << 8, Sn << 16 and Sm << 24.
constexpr std::uint32_t kFloatMultiply = 0, kFloatAdd = 1, kFloatSubtract = 2;
struct Operation {
  Kind kind;
  Flags flags;
  std::uint8_t dst, lhs, rhs;  // kNone discards a result or selects an immediate.
  std::uint32_t imm;
  std::uint8_t acc = kNone;  // A third register that Multiply adds.
  // Inside an IT block: the condition for `dst` to change. `acc` is then
  // `dst`, whose old value is kept otherwise.
  std::uint8_t cond = kNone;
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
  std::uint8_t last = 0;     // The number of the block that ran last, if `count` is not 0.
  std::int8_t delta = 0;     // What the link into it added to `cycles`.
  std::uint32_t base = 0;    // The window's first guest address.
  std::uint32_t limit = 0;   // Offsets below this may hold a word. 0 for no window.
  std::uint8_t* data = nullptr;
  std::uint32_t* versions = nullptr;             // One per page of the window.
  const std::uint32_t* code_version = nullptr;   // Of the page being run: never stored to.

  // For a block with floating point. It runs with the host's default
  // rounding and no exception flags, and leaves the flags it raised in
  // `mxcsr`. `fp_bad` is set if a result was a NaN, an infinity, subnormal
  // or the smallest normal number, where the host and the core can differ.
  std::uint32_t* fp = nullptr;  // S0 to S31.
  std::uint8_t fp_bad = 0;
  std::uint32_t host_mxcsr = 0;
  std::uint32_t mxcsr = 0x1f80;
  std::uint32_t target = 0;  // Where a block that is `indirect` goes.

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

struct Block {
  static constexpr unsigned kAccesses = 8;
  // Returns 1 for a taken branch. The last argument has a host pointer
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
  bool run(std::uint32_t* regs, Results& results, std::uint8_t** host) const {
    return code(regs, &results, host) != 0;
  }

  Code code = nullptr;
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
  std::uint32_t displacement = 0;
  // It ends in BX, BLX or POP {pc}, which leave the address in Results.
  bool indirect = false;
  // It ends in a load of several words that an interrupt in its last cycle undoes.
  bool restartable = false;
  // Cortex-M4 timing with no wait states, fixed when the block is made.
  unsigned cycles = 0;              // For the block, without a taken branch's refill.
  std::uint8_t last_cycles = 0;     // For its last instruction, likewise.
  std::uint8_t last_words = 0;      // Not in that: the words of a PUSH, POP, STM or LDM.
  std::uint8_t earlier_cycles = 0;  // For the instruction before that.
  bool last_accesses = false;       // The last instruction is a load or store.
  std::uint8_t last_loaded = kNone;  // The register it loads, if a load.
  // It loads literals, as constants. The CPU checks that the code's memory could be read.
  bool literals = false;
  std::uint8_t words = 0;
  bool loads = false;  // Among its accesses.
  bool stores = false;
  // Floating point, timed as m4_fp_issue does when the FPU and every S
  // register are ready at entry. Cycles from entry, for those it writes.
  bool fp = false;
  std::uint8_t fp_free = 0;                 // When the FPU can start another.
  std::uint32_t fp_written = 0;             // A bit for each S register.
  std::array<std::uint8_t, 32> fp_ready{};  // When each new value is ready.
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

// Fills in the block's `code`, `used` and `exits`, with its code in `memory`.
bool emit(std::span<const Operation> operations, Block& block, CodeMemory& memory);
// Makes `from` jump to `to`, block `number` of the page, when it leaves by
// `exit`. `delta` is what the Cortex-M4 pipeline adds between the two. Both blocks' code
// is in `memory`, and so is what this adds.
void link(Block& from, unsigned exit, bool taken, const Block& to, unsigned number, int delta,
          CodeMemory& memory);

class Page {
 public:
  // `code` is the page's memory and `address` where it is, for literal loads and BL.
  // Without them neither is translated.
  explicit Page(unsigned& budget, Core core = Core::M4, const std::uint8_t* code = nullptr,
                std::uint32_t bytes = 0, Addr address = 0)
      : budget_(budget), core_(core), code_(code), bytes_(bytes), address_(address) {}
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;
  ~Page();

  using Ops = std::array<Op, DirectWindow::kPageSize / 2>;
  const Block* lookup(const Ops& ops, unsigned index) {
    const auto state = entries_[index];
    if (state >= kFirstBlock) return &blocks_[state - kFirstBlock];
    if (state < kCold && ++entries_[index] == kCold) return compile(ops, index);
    return nullptr;
  }
#ifdef FLUFFY_DBT_PROFILE
  bool failed(unsigned index) const { return entries_[index] == kCold; }
#endif
  const Block& block(unsigned number) const { return blocks_[number]; }
  unsigned number(const Block& block) const { return static_cast<unsigned>(&block - blocks_.data()); }
  // Once `to` has followed block `from` leaving that way, lets generated
  // code go from one to the other. Each way out is tried once.
  void link(const Ops& ops, unsigned from, bool taken, const Block& to) {
    if (blocks_[from].exits[taken] != 0) connect(ops, from, taken, to);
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
  void connect(const Ops& ops, unsigned from, bool taken, const Block& to);
  // Count visits, then remember either a failed translation or a block index.
  static constexpr unsigned kCold = 8;
  static constexpr unsigned kFirstBlock = kCold + 1;
  const Block* compile(const Ops& ops, unsigned index);
  std::array<std::uint8_t, DirectWindow::kPageSize / 2> entries_{};
  std::bitset<DirectWindow::kPageSize / 2> splits_;  // Where no block goes on: split().
  std::vector<Block> blocks_;
  CodeMemory memory_;
  unsigned& budget_;
  Core core_;
  const std::uint8_t* code_;
  std::uint32_t bytes_;
  Addr address_;
};

}  // namespace fluffy::dbt
