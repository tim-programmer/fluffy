// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>

#include "board/esp32c6_interrupts.hpp"
#include "core/riscv/hart.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"

namespace fluffy::esp32c6 {

// The ESP32-C6 CPU's own interrupts, its CLINT, at 0x20001800, as a revision v0.1 chip behaves:
// hw/esp32c6/clint.c measures it. It drives lines 3 and 7 of the hart for machine mode, and 0
// and 4 for user mode, past the interrupt matrix and INTPRI.
//
//   0x000  MSIP      Bit 0 is the software interrupt.
//   0x004  MTIMECTL  Bit 0 runs the counter, 1 enables the interrupt, 2 is pending, and 3 is
//                    set when the counter overflows. Writing 0 to it clears it.
//   0x008  MTIME     64 bits. Counts CPU cycles.
//   0x010  MTIMECMP  64 bits, all ones from reset.
//   0x400  The same for user mode, with one counter for both. UTIME and the bit that runs the
//          counter are read-only.
//
// A timer interrupt is pending while the counter runs and is past the compare value, and the
// interrupt is enabled. Stopping the counter withdraws it.
class Clint final : public Peripheral {
 public:
  explicit Clint(riscv::Hart& hart, std::uint32_t wait_states = 0);

 private:
  struct Mode {
    unsigned software_line = 0;
    unsigned timer_line = 0;
    Register* software = nullptr;
    Register* control = nullptr;
    Register* compare_low = nullptr;
    Register* compare_high = nullptr;
  };

  void on_reset() override;
  [[nodiscard]] std::uint64_t time() const;
  void set_time(std::uint64_t value);
  [[nodiscard]] bool timer_pending(const Mode& mode) const;
  // Brings the hart's lines up to date, and has the event come when they next change.
  void update();

  LineDelay delay_;
  std::array<Mode, 2> modes_;  // Machine, then user.
  bool running_ = false;
  std::uint64_t base_ = 0;  // The count at `since_`.
  Cycle since_ = 0;
  Event event_;
};

}  // namespace fluffy::esp32c6
