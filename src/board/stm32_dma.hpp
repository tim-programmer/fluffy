// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "system/peripheral.hpp"
#include "system/signal.hpp"
#include "system/system.hpp"

namespace fluffy {

// The DMA controller with eight streams of ST's STM32F2, F4, F7 and H7, as DMA1 and DMA2 there.
// Only transfers from memory to memory move anything. The others wait for a request from a
// peripheral, which never comes. The registers are as in RM0433 section 15.5, and what that leaves
// open as hw/stm32h723/stale.c found on an STM32H723. How long a transfer takes is only about
// right.
class Stm32Dma final : public Peripheral {
 public:
  static constexpr unsigned kStreams = 8;

  // Something a stream read or wrote.
  struct Transfer {
    const std::string& by;  // Such as "dma1 stream 0". Lives as long as the controller.
    Addr addr;
    std::uint32_t size;
    bool write;
  };

  Stm32Dma(const std::string& name, std::uint32_t wait_states = 0);

  // What moves the data. It has to be added to the system, with a map of its own.
  [[nodiscard]] Master& master() { return engine_; }
  void attach(PortId port) { port_ = port; }

  std::function<void(const Transfer&)> on_transfer;
  std::function<void(const std::string&)> log;  // For what is not modelled.

  std::array<Signal, kStreams> interrupts;

 private:
  // One access at a time. The chip has a port for each side, which can work side by side.
  class Engine final : public Master {
   public:
    explicit Engine(Stm32Dma& dma) : dma_(dma) {}
    void reset(Cycle at) override;
    Action advance(Cycle now, Cycle horizon) override;
    void complete(const BusResult& result) override;

   private:
    void finish();

    Stm32Dma& dma_;
    BusRequest request_{};
    unsigned stream_ = kStreams;  // Whose access it is, or kStreams for none.
    BusResult result_{};
    Cycle next_ = 0;  // When the next access can start.
  };

  struct Stream {
    Register* control = nullptr;
    Register* count = nullptr;
    Register* peripheral = nullptr;
    std::array<Register*, 2> memory{};
    Register* fifo = nullptr;
    std::string name;

    // While it is enabled:
    Addr from = 0;
    Addr to = 0;
    std::uint32_t items = 0;    // To start with.
    std::uint32_t written = 0;  // Bytes.
    std::array<std::uint8_t, 16> data{};
    std::uint32_t beats = 0;  // Left of a burst.
    unsigned level = 0;       // Bytes in the FIFO.
    bool drains = false;      // It has reached its threshold.
    bool stopping = false;    // EN was cleared. What is in the FIFO is written first.

    // Starts from the addresses in the registers. Those of an item's own size are used, as on an
    // STM32H723.
    void rewind() {
      from = peripheral->value() & ~(source_bytes() - 1);
      to = memory[0]->value() & ~(target_bytes() - 1);
      written = 0;
      beats = 0;
    }
    [[nodiscard]] bool enabled() const { return (control->value() & 1) != 0; }
    [[nodiscard]] std::uint32_t field(unsigned lsb, unsigned width) const {
      return control->value() >> lsb & ((1U << width) - 1);
    }
    [[nodiscard]] std::uint32_t source_bytes() const { return 1U << field(11, 2); }
    [[nodiscard]] std::uint32_t target_bytes() const { return 1U << field(13, 2); }
    [[nodiscard]] std::uint32_t threshold() const { return 4 * ((fifo->value() & 3) + 1); }
    [[nodiscard]] bool copies() const { return enabled() && field(6, 2) == 2; }
    // Whether it has an access to make.
    [[nodiscard]] bool busy() const { return copies() && (count->value() != 0 || level != 0); }
  };

  void on_reset() override;
  void controlled(unsigned n, std::uint32_t previous);
  void start(unsigned n);
  void stopped(unsigned n, std::uint32_t flags);
  void raise(unsigned n, std::uint32_t flags);
  void clear(unsigned half, std::uint32_t flags);
  void update(unsigned n);
  [[nodiscard]] std::uint32_t flags(unsigned n) const;
  [[nodiscard]] unsigned choose() const;

  std::array<Register*, 2> status_{};
  std::array<Stream, kStreams> streams_;
  Engine engine_{*this};
  PortId port_{};
};

}  // namespace fluffy
