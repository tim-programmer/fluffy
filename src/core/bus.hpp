// SPDX-License-Identifier: Apache-2.0
//
// The contract between anything that drives the bus (a CPU core, a DMA engine)
// and the system that surrounds it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace fluffy {

using Addr = std::uint32_t;
using Cycle = std::uint64_t;

inline constexpr Cycle kNever = std::numeric_limits<Cycle>::max();

enum class AccessSize : std::uint8_t { Byte = 1, Half = 2, Word = 4 };

// What a request does to a word in one step, which no other access can come between. All but
// LoadReserved have `write` set.
enum class Atomic : std::uint8_t {
  None,              // An ordinary access.
  LoadReserved,      // Also remembers the word, for this master.
  StoreConditional,  // Writes only if nothing has written near the word since. Gives 0, or 1 if
                     // it did not write.
  Swap,              // This and the rest write a result made from the word and `data`, and give
  Add,               // the word as it was.
  Xor,
  And,
  Or,
  Min,
  Max,
  MinU,
  MaxU,
};

// What Swap and those after it write, for the word as it was.
inline std::uint32_t combine(Atomic operation, std::uint32_t old, std::uint32_t operand) {
  const auto signed_old = static_cast<std::int32_t>(old);
  const auto signed_operand = static_cast<std::int32_t>(operand);
  switch (operation) {
    case Atomic::Add:
      return old + operand;
    case Atomic::Xor:
      return old ^ operand;
    case Atomic::And:
      return old & operand;
    case Atomic::Or:
      return old | operand;
    case Atomic::Min:
      return signed_old < signed_operand ? old : operand;
    case Atomic::Max:
      return signed_old > signed_operand ? old : operand;
    case Atomic::MinU:
      return std::min(old, operand);
    case Atomic::MaxU:
      return std::max(old, operand);
    default:
      return operand;
  }
}

struct BusRequest {
  Addr addr = 0;
  std::uint32_t data = 0;  // Writes only, in the low bits.
  AccessSize size = AccessSize::Word;
  bool write = false;
  bool instruction = false;
  bool privileged = true;
  bool secure = false;
  // The master can go on in the last cycle of the access instead of after it, because it is
  // only fetching ahead. The next call to advance() is then for cycle `done - 1`.
  bool pipelined = false;
  // The master fetched this in an earlier cycle, over a bus of its own. The access takes only the
  // memory's wait states, and leaves the memory free.
  bool ahead = false;
  Atomic atomic = Atomic::None;
  // For LoadReserved: keeps the memory, or its bank, from all other masters until this one's next
  // access to data, or until it calls System::unlock(). A StoreConditional then always writes.
  bool locks = false;
  std::uint32_t master = 0;  // Which port the request came through. Set by the system.
};

struct BusResult {
  std::uint32_t data = 0;  // Reads only, zero-extended.
  bool fault = false;
  Cycle granted = 0;  // Cycle in which the request was accepted.
  Cycle done = 0;     // First cycle in which the master can use the result.
};

// What a master does next. See Master::advance.
struct Action {
  enum class Kind : std::uint8_t {
    Yield,    // Nothing needed from the bus before `at`.
    Wait,     // As Yield, but nothing that happens before `at` changes that, so it may be past
              // the horizon. For a master whose clock is slower than the system's.
    Request,  // Present `request` to the bus in cycle `at`.
    Sleep,    // Stopped in cycle `at` until woken.
    Halt,     // End the run now, in cycle `at`, for a debugger. `at` must be `now`.
  };
  Kind kind = Kind::Yield;
  Cycle at = 0;
  BusRequest request{};

  static Action yield(Cycle at) { return {Kind::Yield, at, {}}; }
  static Action wait(Cycle at) { return {Kind::Wait, at, {}}; }
  static Action sleep(Cycle at) { return {Kind::Sleep, at, {}}; }
  static Action halt(Cycle at) { return {Kind::Halt, at, {}}; }
  static Action access(Cycle at, const BusRequest& request) { return {Kind::Request, at, request}; }
};

// Decides which master uses a memory, or one bank of it, in each cycle.
struct Arbiter {
  Cycle free_at = 0;
  std::size_t last_granted = static_cast<std::size_t>(-1);  // So port 0 goes first.
};

// Memory that a master may access without making a request, to save time. An access in
// cycle `t` is allowed only if both of these hold:
//   - The memory is free, that is t >= arbiter(offset).free_at.
//   - It would complete strictly before the last cycle below the horizon, that is
//     t + 1 + wait_states < horizon. No other master can want the memory that soon.
// The result is then the same as for a request.
//
// The user of a window must record each access in `last_granted`, and increment the
// version of the page it writes to.
struct DirectWindow {
  static constexpr std::uint32_t kPageSize = 1024;

  // Null if there is no window. `base` and `size` may then give a range around the address
  // asked for that has no window anywhere in it, for the master to remember; size 0 if not.
  std::uint8_t* data = nullptr;
  Addr base = 0;  // A multiple of the page size, for a window.
  std::uint64_t size = 0;
  bool readable = true;    // Data may be read directly. Otherwise use the bus.
  bool writable = false;   // Data may be written directly.
  bool executable = true;  // Instructions may be fetched directly.
  std::uint32_t wait_states = 0;
  std::uint32_t* versions = nullptr;  // One per page, changed by every write.
  Arbiter* arbiters = nullptr;        // One per bank. Banks take turns, a word at a time.
  std::uint32_t bank_mask = 0;
  std::size_t port = 0;  // Value to store in `last_granted`.

  [[nodiscard]] Arbiter& arbiter(std::uint32_t offset) const {
    return arbiters[offset / 4 & bank_mask];
  }
};

class DirectMemory {
 public:
  virtual ~DirectMemory() = default;
  // The window holding `addr`. Once the map changes, the master is told through
  // Master::map_changed, and must ask again.
  virtual DirectWindow window(Addr addr) = 0;
  // Whether fetching instructions can take time: some memory has wait states, or, if
  // `contended`, there is another master to compete with. Like a window, this holds until the
  // map changes.
  virtual bool fetches_take_time(bool contended) = 0;
  // Makes a request in cycle `at`, for the master whose advance() calls this, if that is the
  // same as returning an Action. complete() has then been called, and the result is the horizon
  // from here on, which is after the request's `done`. Or it is 0: advance() must then return a
  // Yield at `done`, or anything if the master was held or reset. As between two calls of
  // advance(), the map can have changed, and memory that others write.
  virtual std::optional<Cycle> request(const BusRequest& request, Cycle at) = 0;
};

class Master {
 public:
  virtual ~Master() = default;

  // Returns to the reset state. Execution starts in cycle `at`.
  virtual void reset(Cycle at) = 0;

  // Runs privately from cycle `now`, stopping before cycle `horizon`, and reports
  // what happens next. Nothing outside the master can affect it before `horizon`,
  // so it should run as far as it can in one call. `horizon` is always above `now`.
  //
  // A Request or Sleep must fall in [now, horizon). A Yield must fall in
  // (now, horizon], and a Wait after now. A Halt leaves everything as it was, and the next run
  // calls again.
  virtual Action advance(Cycle now, Cycle horizon) = 0;

  // Delivers the result of the last request. The next call to advance() is for
  // cycle `result.done`.
  virtual void complete(const BusResult& result) = 0;

  // The memory map has changed, so any window or other knowledge of it is stale. May come
  // between advance() and complete(), from a device acting on a request.
  virtual void map_changed() {}
};

}  // namespace fluffy
