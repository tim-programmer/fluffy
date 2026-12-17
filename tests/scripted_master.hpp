// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <utility>
#include <variant>
#include <vector>

#include "core/bus.hpp"

namespace fluffy::test {

struct Delay {
  Cycle cycles;
};
struct Sleep {};
using Step = std::variant<Delay, Sleep, BusRequest>;

inline BusRequest read(Addr addr, AccessSize size = AccessSize::Word) {
  return {.addr = addr, .size = size};
}
inline BusRequest write(Addr addr, std::uint32_t data, AccessSize size = AccessSize::Word) {
  return {.addr = addr, .data = data, .size = size, .write = true};
}

// Plays back a list of steps, then sleeps. Records every result.
class ScriptedMaster final : public Master {
 public:
  explicit ScriptedMaster(std::vector<Step> script) : script_(std::move(script)) {}

  void reset(Cycle at) override {
    next_ = 0;
    busy_until_ = 0;
    resets.push_back(at);
  }

  Action advance(Cycle now, Cycle horizon) override {
    ++advances;
    Cycle at = std::max(now, busy_until_);
    while (at < horizon) {
      if (next_ == script_.size()) return Action::sleep(at);
      const Step& step = script_[next_++];
      if (const auto* delay = std::get_if<Delay>(&step)) {
        at += delay->cycles;
        busy_until_ = at;
      } else if (const auto* request = std::get_if<BusRequest>(&step)) {
        return Action::access(at, *request);
      } else {
        return Action::sleep(at);
      }
    }
    return Action::yield(horizon);
  }

  void complete(const BusResult& result) override { results.push_back(result); }

  std::vector<BusResult> results;
  std::vector<Cycle> resets;
  int advances = 0;

 private:
  std::vector<Step> script_;
  std::size_t next_ = 0;
  Cycle busy_until_ = 0;
};

}  // namespace fluffy::test
