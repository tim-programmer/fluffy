// SPDX-License-Identifier: Apache-2.0
//
// What starts, stops and interrupts the ESP32-C6's low-power core, as a revision v0.1 chip
// behaves: hw/esp32c6/lp.c and lpwake.c measure it, and hw/esp32c6/README.md has the rules, under
// "LP core".
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "board/esp32c6_clocks.hpp"
#include "board/esp32c6_uart.hpp"
#include "core/riscv/hart.hpp"
#include "system/clocked_master.hpp"
#include "system/event_queue.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"
#include "system/system.hpp"

namespace fluffy::esp32c6 {

// The core's sleep and clock, which several blocks have a say in. It begins asleep and in reset.
class LpPower {
 public:
  LpPower(System& system, Clock& clock, riscv::Hart& hart, ClockedMaster& clocked, PortId port);

  // What may wake it. The bits are those of WAKEUP_EN in the PMU's PWR1.
  static constexpr std::uint32_t kByHp = 1U << 0;
  static constexpr std::uint32_t kByUart = 1U << 1;
  static constexpr std::uint32_t kByTimer = 1U << 4;

  void reset();
  void set_wake_source(std::uint32_t source, bool level);
  void set_wake_enable(std::uint32_t sources);
  // Asks for sleep. The settings are PWR0's when it is due.
  void request_sleep();
  // How it sleeps: whether it stops at once, or `wait` of its cycles later, and whether it is
  // reset, or else goes on where it stopped.
  struct Sleep {
    bool stall = false;
    bool reset = false;
    std::uint32_t wait = 0xFF;
  } sleep;

  // Waiting in WFI, or asleep in reset.
  [[nodiscard]] bool idle() const;
  void clocks_changed();

  // Whether it may use the bus, when it starts from reset. If not, it does nothing.
  std::function<bool()> allowed;
  std::function<void()> on_wake;

 private:
  enum class State : std::uint8_t { Asleep, Waking, Awake, Stopping };
  [[nodiscard]] std::uint64_t after(std::uint64_t cycles) const;  // On `clock_`.
  void check();
  void stop();
  void start();

  System& system_;
  Clock& clock_;
  riscv::Hart& hart_;
  ClockedMaster& clocked_;
  PortId port_;
  State state_ = State::Asleep;
  bool in_reset_ = true;
  std::uint64_t shown_ = 0;  // When PWR0 shows the sleep that was asked for.
  std::uint32_t sources_ = 0;
  std::uint32_t enabled_ = 0;
  Event stop_;
  Event start_;
};

// The PMU's part in it, at 0x600B0000: the LP core's sleep, and interrupts between the CPUs.
class Pmu final : public Peripheral {
 public:
  Pmu(LpPower& power, std::uint32_t wait_states = 0);

  void lp_exception();  // The LP core has taken one.
  Signal interrupt;     // To the HP CPU, source 13.
  Signal lp_interrupt;

 private:
  void on_reset() override;
  void update();

  LpPower& power_;
  Register* raw_ = nullptr;
  Register* enable_ = nullptr;
  Register* lp_raw_ = nullptr;
  Register* lp_enable_ = nullptr;
  Register* pwr0_ = nullptr;
  Register* pwr1_ = nullptr;
};

// The clocks of the LP domain, LP_CLKRST at 0x600B0400. It chooses those of the LP core, the LP
// UART and the LP timer. The rest holds what is written.
class LpClocks final : public Peripheral {
 public:
  explicit LpClocks(Clock& clock, std::uint32_t wait_states = 0);

  std::function<void()> on_fast;
  std::function<void()> on_uart;
  std::function<void(std::uint64_t period)> on_slow;  // On the board's Clock.

 private:
  void on_reset() override { update(); }
  void update();
  Clock& clock_;
  Register* conf_ = nullptr;
  Register* devices_ = nullptr;
};

// The LP timer, at 0x600B0C00: one counter of 48 bits, and a target for each CPU.
class LpTimer final : public Peripheral {
 public:
  explicit LpTimer(Clock& clock, std::uint32_t wait_states = 0);

  void set_period(std::uint64_t period);
  Signal interrupt;  // To the HP CPU, source 15.
  Signal lp_interrupt;
  std::function<void(bool)> on_wake;  // Whether the LP core's target has passed.

 private:
  struct Target {
    explicit Target(std::function<void()> reached) : event(std::move(reached)) {}
    Register* low = nullptr;
    Register* high = nullptr;
    Register* raw = nullptr;
    Register* enable = nullptr;
    bool armed = false;
    Event event;
  };
  void on_reset() override;
  [[nodiscard]] std::uint64_t count() const;
  void arm(Target& target);
  void reached(Target& target);
  void update();

  Clock& clock_;
  std::uint64_t period_;
  std::uint64_t base_ = 0;   // The count at `since_`.
  std::uint64_t since_ = 0;  // On `clock_`.
  std::array<Target, 2> targets_;
  std::array<Register*, 4> buffers_{};
};

// LPPERI, at 0x600B2800: which device interrupts the LP core, and the LP UART's clock, reset and
// wake-up.
class LpPeri final : public Peripheral {
 public:
  static constexpr std::uint32_t kUart = 1U << 2;
  static constexpr std::uint32_t kTimer = 1U << 3;
  static constexpr std::uint32_t kPmu = 1U << 5;

  explicit LpPeri(riscv::Hart& hart, std::uint32_t wait_states = 0);

  void set_source(std::uint32_t source, bool level);
  void set_uart(Uart& uart);

 private:
  void on_reset() override;
  Uart* uart_ = nullptr;
  Register* reset_ = nullptr;
  Register* memory_ = nullptr;
  riscv::Hart& hart_;
  std::uint32_t sources_ = 0;
};

// LP_AON, at 0x600B1000. Only the registers for the pads, for LP SRAM's mode and for the LP core
// are here, and the last does nothing.
class LpAon final : public Peripheral {
 public:
  explicit LpAon(std::uint32_t wait_states = 0);
  std::function<void()> on_pads;
  std::function<void()> on_sram_mode;
  // Whether LP_IO has the pad of this GPIO.
  // Whether LP SRAM is in the HP CPU's fast mode.
  [[nodiscard]] bool fast_sram() const { return (bus_->value() & 1U << 29) != 0; }
  [[nodiscard]] bool has_pad(unsigned pin) const { return (mux_->value() >> pin & 1) != 0; }

 private:
  void on_reset() override {
    if (on_pads) on_pads();
    if (on_sram_mode) on_sram_mode();
  }
  Register* mux_ = nullptr;
  Register* bus_ = nullptr;
};

// The pads of GPIO0 to 7 in LP_IO, at 0x600B2000. They only matter to the LP UART's receiver, on
// GPIO4.
class LpIo final : public Peripheral {
 public:
  explicit LpIo(std::uint32_t wait_states = 0);
  std::function<void()> on_pads;
  [[nodiscard]] bool input(unsigned pin) const { return (pads_[pin]->value() & 1U << 9) != 0; }
  // Its level with nothing connected, or an idle line. Its own weak resistor could pull it down.
  [[nodiscard]] bool level(unsigned pin) const { return (pads_[pin]->value() >> 7 & 3) != 1; }

 private:
  void on_reset() override {
    if (on_pads) on_pads();
  }
  std::array<Register*, 8> pads_{};
};

// What decides whether the LP core may use the bus: its mode, in LP_TEE at 0x600B3400, and the
// access permission controller in its way: LP_APM0 at 0x60099800 while LP SRAM is in the HP CPU's
// fast mode, and LP_APM at 0x600B3800 otherwise. As they are after a reset, their filters stop
// every mode but TEE, 0. Regions hold what is written, and are not modelled.
class LpTee final : public Peripheral {
 public:
  explicit LpTee(std::uint32_t wait_states = 0);
  [[nodiscard]] std::uint32_t mode() const { return mode_->value(); }

 private:
  Register* mode_ = nullptr;
};

class LpApm final : public Peripheral {
 public:
  // LP_APM has two filters and LP_APM0 one.
  LpApm(bool first, std::uint32_t wait_states = 0);
  [[nodiscard]] bool filters() const { return control_->value() != 0; }
  void refuse() { status_->set(1); }

 private:
  Register* control_ = nullptr;
  Register* status_ = nullptr;
};

}  // namespace fluffy::esp32c6
