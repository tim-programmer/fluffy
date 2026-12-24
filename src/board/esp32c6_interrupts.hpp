// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>

#include "core/riscv/hart.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"

namespace fluffy::esp32c6 {

// The interrupt path of the ESP32-C6's high-performance CPU, as a revision v0.1 chip behaves:
// hw/esp32c6/intc.c measures it, and hw/esp32c6/README.md lists the results.
//
//   peripherals -> InterruptMatrix -> 31 lines -> InterruptController -> the hart's mip

// The interrupt matrix, at 0x60010000. Each source has a register that names the CPU line it
// drives, at 4 times its number. Line 0 means none. Sources that share a line are ORed. The
// three status registers after them show the sources' own levels.
class InterruptMatrix final : public Peripheral {
 public:
  static constexpr unsigned kSources = 77;

  explicit InterruptMatrix(std::uint32_t wait_states = 0);

  // Told of the lines' levels, bit n for line n, on each change.
  std::function<void(std::uint32_t lines)> on_lines = [](std::uint32_t) {};

  void set_source(unsigned source, bool level);
  // Routes every source to line 0, as a reset by the clock registers does.
  void clear();

 private:
  void on_reset() override { update(); }
  void update();

  std::array<Register*, kSources> map_{};
  std::array<bool, kSources> levels_{};
  std::uint32_t lines_ = 0;
};

// Interrupt lines on their way to the hart, each change of which arrives `delay` cycles later.
class LineDelay {
 public:
  LineDelay(riscv::Hart& hart, Cycle delay)
      : hart_(hart), delay_(delay), event_([this] { arrive(); }) {}

  void set(System& system, unsigned line, bool level);
  // Takes a line from the hart at once, with any change of it on its way.
  void withdraw(unsigned line);
  // Drops what is on its way, and every line.
  void reset(System& system);

 private:
  struct Change {
    Cycle at;
    unsigned line;
    bool level;
  };
  void arrive();

  riscv::Hart& hart_;
  Cycle delay_;
  System* system_ = nullptr;
  std::uint32_t levels_ = 0;   // As last sent,
  std::uint32_t arrived_ = 0;  // and as the hart sees them.
  std::deque<Change> changes_;
  Event event_;
};

// The registers of one of the two sets below, with which the controller decides.
struct InterruptSettings {
  Register* enable = nullptr;
  Register* type = nullptr;
  Register* threshold = nullptr;
  Register* clear = nullptr;
  std::array<Register*, 32> priority{};
};

// INTPRI, at 0x600C5000: the controller that decides which lines reach the hart, and in what
// order, by its own registers or by those of the block below. It also has the four software
// interrupts, whose outputs are matrix sources.
//
//   0x00  ENABLE      One bit for each line.
//   0x04  TYPE        0 for level, 1 for edge.
//   0x08  EIP_STATUS  Lines that are enabled, active and at or above the threshold. Less
//                      those that mideleg delegates while the block below is selected.
//   0x0C  PRI         32 registers of four bits. Priority 0 is not special.
//   0x8C  THRESH      Eight bits.
//   0x90  FROM_CPU    Four software interrupts, bit 0 of each.
//   0xA8  CLEAR       Drops the latched edge of each line written as 1, if it is claimed or
//                     the line is disabled.
//
// An edge stays latched until firmware drops it. On an enabled line that needs a claim: the hart
// taking the interrupt, until a new edge arrives, or any access to the CLAIM register of the block
// below.
class InterruptController final : public Peripheral {
 public:
  explicit InterruptController(riscv::Hart& hart, std::uint32_t wait_states = 0);

  std::array<Signal, 4> software;

  // From the matrix.
  void set_lines(std::uint32_t lines);
  // The hart takes an interrupt: chooses the line, from those pending there. The CLINT's come
  // after all others, whatever their priorities, in the order 3, 7, 0 and 4.
  unsigned take(std::uint32_t pending);

  // For the CLAIM register. A read gives the line the hart would take, whatever the
  // threshold, or 0, and claims it. A write does too, and drops the latched edge of the line
  // written if it was claimed before.
  std::uint32_t claim();
  void complete(std::uint32_t line);
  // The settings that decide, instead of its own until null is given. They must outlive this.
  void select(const InterruptSettings* settings);
  // After a write to one of `settings`: to any but CLEAR, and to CLEAR.
  void changed(const InterruptSettings& settings);
  void cleared(const InterruptSettings& settings, std::uint32_t lines);
  // EIP_STATUS.
  [[nodiscard]] std::uint32_t pending() const;

 private:
  void on_reset() override;
  // `at_once` if a line that is no longer pending also goes from the hart at once.
  void update(bool at_once = false);
  void drop(std::uint32_t lines);
  [[nodiscard]] std::uint32_t active() const;
  // The lines that are enabled and have at least the threshold's priority.
  [[nodiscard]] std::uint32_t allowed() const;
  [[nodiscard]] unsigned highest(std::uint32_t lines) const;

  riscv::Hart& hart_;
  LineDelay delay_;
  InterruptSettings own_;
  const InterruptSettings* settings_ = &own_;
  std::uint32_t lines_ = 0;
  std::uint32_t latched_ = 0;  // Active lines. A level line follows its input.
  std::uint32_t claimed_ = 0;  // Edge lines only.
  std::uint32_t taken_ = 0;    // Those claimed by the hart taking them.
  std::uint32_t outputs_ = 0;  // As last given to the hart.
};

// The block at 0x20001000 that ESP-IDF calls the PLIC. Its CONF, 0 after a reset, selects whose
// settings decide: INTPRI's, or if it is 1 this block's, as the chip's ROM leaves it. The others
// then hold what is written and do nothing. hw/esp32c6/intc.c measures both.
//
//   0x000  ENABLE      0x004  TYPE      0x008  CLEAR     Of all lines but 0, 3, 4 and 7.
//   0x00C  EIP_STATUS  INTPRI's, less the lines that mideleg delegates.
//   0x010  PRI         32 registers of four bits.
//   0x090  THRESH      Four bits.
//   0x094  CLAIM       Works whichever is selected.
//   0x3FC  CONF        Bit 0. Bit 16 holds what is written.
//   0x7FC  User mode's CONF, which holds what is written.
class Plic final : public Peripheral {
 public:
  Plic(riscv::Hart& hart, InterruptController& controller, std::uint32_t wait_states = 0);

 private:
  InterruptSettings settings_;
};

}  // namespace fluffy::esp32c6
