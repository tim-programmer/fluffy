// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "core/cpu.hpp"
#include "core/debug.hpp"
#include "core/riscv/hart.hpp"

namespace fluffy {

// A core of either architecture, for hosts and debuggers to control. It owns nothing. What
// only one architecture has is reached through arm() or riscv(), one of which is null.
class CoreView {
  // First, so that its result is known below.
  template <typename F>
  decltype(auto) visit(F&& f) const {
    if (arm_ != nullptr) return f(*arm_);
    return f(*riscv_);
  }

 public:
  CoreView(Cpu* cpu) : arm_(cpu) {}              // NOLINT(google-explicit-constructor)
  CoreView(riscv::Hart* hart) : riscv_(hart) {}  // NOLINT(google-explicit-constructor)

  [[nodiscard]] Cpu* arm() const { return arm_; }
  [[nodiscard]] riscv::Hart* riscv() const { return riscv_; }

  void halt() const {
    visit([](auto& core) { core.halt(); });
  }
  void step() const {
    visit([](auto& core) { core.step(); });
  }
  void resume(bool only_after_breakpoint = false) const {
    visit([&](auto& core) { core.resume(only_after_breakpoint); });
  }
  void set_instruction_limit(std::uint64_t total) const {
    visit([&](auto& core) { core.set_instruction_limit(total); });
  }
  void add_breakpoint(Addr addr) const {
    visit([&](auto& core) { core.add_breakpoint(addr); });
  }
  void remove_breakpoint(Addr addr) const {
    visit([&](auto& core) { core.remove_breakpoint(addr); });
  }
  void add_watchpoint(Addr addr, std::uint32_t size, Watch kind) const {
    visit([&](auto& core) { core.add_watchpoint(addr, size, kind); });
  }
  void remove_watchpoint(Addr addr, std::uint32_t size, Watch kind) const {
    visit([&](auto& core) { core.remove_watchpoint(addr, size, kind); });
  }
  std::uint64_t add_code_hook(Addr begin, std::uint64_t end, std::function<void(Addr)> hook) const {
    return visit([&](auto& core) { return core.add_code_hook(begin, end, std::move(hook)); });
  }
  void remove_code_hook(std::uint64_t id) const {
    visit([&](auto& core) { core.remove_code_hook(id); });
  }
  // See each core's own for which instructions it reports, and when.
  void trace_instructions(std::function<void(Cycle, Addr)> trace) const {
    visit([&](auto& core) { core.trace_instructions(std::move(trace)); });
  }
  [[nodiscard]] HaltReason halt_reason() const {
    return visit([](const auto& core) { return core.halt_reason(); });
  }
  [[nodiscard]] Addr watched_address() const {
    return visit([](const auto& core) { return core.watched_address(); });
  }
  [[nodiscard]] Watch watched_kind() const {
    return visit([](const auto& core) { return core.watched_kind(); });
  }
  [[nodiscard]] bool between_instructions() const {
    return visit([](const auto& core) { return core.between_instructions(); });
  }
#ifdef FLUFFY_DBT
  [[nodiscard]] std::uint64_t translated_instructions() const {
    return visit([](const auto& core) { return core.translated_instructions(); });
  }
#endif
  [[nodiscard]] std::uint64_t instructions() const {
    return visit([](const auto& core) { return core.instructions(); });
  }
  // The instruction being run if there is one, or else the next.
  [[nodiscard]] Addr current_instruction() const {
    return arm_ != nullptr ? arm_->current_instruction() : riscv_->running_or_next();
  }
  // Only Arm cores have Lockup.
  [[nodiscard]] bool locked_up() const { return arm_ != nullptr && arm_->locked_up(); }

 private:
  Cpu* arm_ = nullptr;
  riscv::Hart* riscv_ = nullptr;
};

}  // namespace fluffy
