// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

#include "board/board.hpp"

namespace fluffy {

struct BenchOptions {
  unsigned hz = 0;
  unsigned timeout_ms = 0;
  std::string terminal;
};

enum class RunEnd { Limit, Stopped, Asleep, Timeout };

// Optionally connect a named UART to a raw pseudo-terminal. The board must be
// constructed after the terminal so its UART can use the output callback.
class Bench {
 public:
  explicit Bench(BenchOptions options);
  ~Bench();
  Bench(const Bench&) = delete;
  Bench& operator=(const Bench&) = delete;

  void connect(Board::Options& options);
  RunEnd run(Board& board, Cycle until);

 private:
  BenchOptions options_;
  int master_ = -1;
  int slave_ = -1;
  Uart* uart_ = nullptr;
};

}  // namespace fluffy
