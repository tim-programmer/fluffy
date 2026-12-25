// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/core_view.hpp"
#include "host/gdb_registers.hpp"
#include "system/system.hpp"

namespace fluffy {

// The debugger's side of a GDB connection: turns each remote protocol packet into actions on
// the system, and gives the reply. Each core is a thread, numbered from one. All cores stop
// and run together. Transport is left to the caller, so this can be tested without one.
class GdbSession {
 public:
  struct Core {
    CoreView core;
    PortId port;
    // The core's own cycle, for its counters. Null if its clock is the system's.
    std::function<Cycle()> now = {};
  };
  struct Target {
    System& system;
    std::vector<Core> cores;  // At least one, and all of one type.
    std::function<void()> reset;
    // Set once the firmware has exited.
    std::function<std::optional<std::uint32_t>()> exit_code;
  };

  explicit GdbSession(Target target);

  // Handles one packet, without its framing. For those that run the firmware, `interrupted`
  // is polled now and then, and stops it by returning true.
  std::string handle(std::string_view packet, const std::function<bool()>& interrupted);

  // Resets the target and stops before the first core's first instruction.
  void reset();
  // Whether GDB has detached or killed the target.
  [[nodiscard]] bool finished() const { return finished_; }
  // Whether it detached, leaving the firmware to run on. All cores are resumed.
  [[nodiscard]] bool detached() const { return detached_; }

 private:
  struct Point {
    char type;
    Addr addr;
    std::uint32_t size;
  };

  [[nodiscard]] Cycle now() const {  // Of the selected core.
    const Core& core = target_.cores[selected_];
    return core.now ? core.now() : target_.system.now();
  }
  std::string query(std::string_view packet);
  std::string monitor(std::string_view command);
  std::string resume(std::string_view actions, const std::function<bool()>& interrupted);
  std::string run(const std::function<bool()>& interrupted);
  std::string stop_reply();
  std::string read_registers();
  std::string write_registers(std::string_view hex);
  std::string read_register(unsigned number);
  bool write_register(unsigned number, std::uint64_t value);
  std::string read_memory(std::string_view arguments);
  std::string write_memory(std::string_view arguments, bool binary);
  std::string change_point(std::string_view packet);
  bool select(std::string_view thread, std::size_t& core) const;

  Target target_;
  std::unique_ptr<GdbRegisters> registers_;
  std::size_t selected_ = 0;  // Core for register accesses.
  std::size_t stepped_ = 0;   // Core for old-style single steps.
  std::size_t stopped_ = 0;   // Core that stopped last.
  std::vector<Point> points_;
  bool finished_ = false;
  bool detached_ = false;
};

// In-memory transport for tests. Returns framed replies, bounded to 128 KiB.
std::string replay_gdb(GdbSession& session, std::string_view bytes);

// Listens on the local machine only, and serves one GDB connection. Returns false, with a
// message, if it cannot listen. Calls `listening` with the port once it can be reached; port
// zero picks a free one.
bool serve_gdb(GdbSession& session, std::uint16_t port,
               const std::function<void(std::uint16_t)>& listening, std::string& problem);

}  // namespace fluffy
