// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <utility>

#include "board/board.hpp"

namespace fluffy {

// Says what Board::on_stale tells, once for each instruction and DMA stream, as a buffer has many
// lines and a transfer may come again and again.
class StaleWarnings {
 public:
  using Print = std::function<void(const std::string&)>;

  StaleWarnings(Board& board, Print print) : print_(std::move(print)) {
    board.on_stale = [this, &board](const m7::StaleData& stale) {
      if (++count_[{stale.kind, stale.pc, stale.by}] == 1) print_(board.describe(stale));
    };
  }

  [[nodiscard]] bool any() const { return !count_.empty(); }
  // How often there was more of the same.
  void finish() const {
    unsigned long long more = 0;
    for (const auto& [what, count] : count_) more += count - 1;
    if (more != 0) print_(std::to_string(more) + " more cache lines like these");
  }

 private:
  Print print_;
  std::map<std::tuple<m7::StaleData::Kind, Addr, std::string>, unsigned long long> count_;
};

}  // namespace fluffy
