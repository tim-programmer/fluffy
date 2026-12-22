// SPDX-License-Identifier: Apache-2.0
// What debuggers and hosts are told, whatever the core's architecture.
#pragma once

#include <cstdint>

namespace fluffy {

// Why a core ended the run.
enum class HaltReason : std::uint8_t {
  None,
  Requested,
  Breakpoint,
  Watchpoint,
  InstructionLimit,
};
enum class Watch : std::uint8_t { Write = 1, Read = 2, Access = 3 };

}  // namespace fluffy
