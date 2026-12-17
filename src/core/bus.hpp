// SPDX-License-Identifier: Apache-2.0
//
// The contract between anything that drives the bus (a CPU core, a DMA engine)
// and the system that surrounds it.
#pragma once

#include <cstdint>
#include <limits>

namespace fluffy {

using Addr = std::uint32_t;
using Cycle = std::uint64_t;

inline constexpr Cycle kNever = std::numeric_limits<Cycle>::max();

enum class AccessSize : std::uint8_t { Byte = 1, Half = 2, Word = 4 };

struct BusRequest {
  Addr addr = 0;
  std::uint32_t data = 0;  // Writes only, in the low bits.
  AccessSize size = AccessSize::Word;
  bool write = false;
  bool instruction = false;
  bool privileged = true;
  bool secure = false;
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
    Request,  // Present `request` to the bus in cycle `at`.
    Sleep,    // Stopped in cycle `at` until woken.
  };
  Kind kind = Kind::Yield;
  Cycle at = 0;
  BusRequest request{};

  static Action yield(Cycle at) { return {Kind::Yield, at, {}}; }
  static Action sleep(Cycle at) { return {Kind::Sleep, at, {}}; }
  static Action access(Cycle at, const BusRequest& request) { return {Kind::Request, at, request}; }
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
  // (now, horizon].
  virtual Action advance(Cycle now, Cycle horizon) = 0;

  // Delivers the result of the last request. The next call to advance() is for
  // cycle `result.done`.
  virtual void complete(const BusResult& result) = 0;
};

}  // namespace fluffy
