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

// Runs a board, optionally paced, with a limit of host time, and with a named UART connected to a
// raw pseudo-terminal.
class Bench {
 public:
  explicit Bench(BenchOptions options);
  ~Bench();
  Bench(const Bench&) = delete;
  Bench& operator=(const Bench&) = delete;

  // Connects the terminal, if there is to be one. Its output still goes where it went before.
  // Throws if the board has no such UART.
  void connect(Board& board);
  RunEnd run(Board& board, Cycle until);

 private:
  BenchOptions options_;
  int master_ = -1;
  int slave_ = -1;
  SerialPort* uart_ = nullptr;
};

}  // namespace fluffy
