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
// Transfers from and to a peripheral wait for its requests, which come through request(). The
// registers are as in RM0433 section 15.5, and what that leaves open as hw/stm32h723/stale.c and
// requests.c found on an STM32H723. How long a transfer takes is only about right.
//
// Not modelled: a peripheral that says how much there is (PFCTRL), and the errors for a memory
// that is too slow for the requests, as those wait here.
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

  // A stream's peripheral asks for a transfer, for as long as the level is high.
  void request(unsigned stream, bool level);
  // There is something that can ask, so nothing has to be said of streams that wait.
  void expect_requests() { requests_ = true; }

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
    bool peripheral_ = false;     // It is on that side.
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

    bool requested = false;

    // While it is enabled:
    Addr at_peripheral = 0;  // The next addresses.
    Addr at_memory = 0;
    std::uint32_t items = 0;    // To start with.
    std::uint32_t read = 0;     // Bytes, and
    std::uint32_t written = 0;  // of these.
    std::array<std::uint8_t, 16> data{};
    std::uint32_t beats = 0;  // Left of a burst,
    bool side = false;        // which is on the peripheral's side.
    unsigned level = 0;       // Bytes in the FIFO.
    bool drains = false;      // It has reached its threshold, and is written to memory,
    bool fills = false;       // or read from there, until it is empty or full.
    bool stopping = false;    // EN was cleared. What is in the FIFO is written first.

    // Starts from the addresses in the registers. Those of an item's own size are used, as on an
    // STM32H723.
    void rewind() {
      at_peripheral = peripheral->value() & ~(peripheral_bytes() - 1);
      at_memory = memory[double_buffer() ? field(19, 1) : 0]->value() & ~(memory_bytes() - 1);
      read = written = 0;
      beats = 0;
    }
    [[nodiscard]] bool enabled() const { return (control->value() & 1) != 0; }
    [[nodiscard]] std::uint32_t field(unsigned lsb, unsigned width) const {
      return control->value() >> lsb & ((1U << width) - 1);
    }
    [[nodiscard]] bool direct() const { return (fifo->value() & 4) == 0; }
    [[nodiscard]] bool copies() const { return field(6, 2) == 2; }  // From memory to memory.
    [[nodiscard]] bool to_peripheral() const { return field(6, 2) == 1; }
    [[nodiscard]] bool double_buffer() const { return field(18, 1) != 0; }
    [[nodiscard]] std::uint32_t peripheral_bytes() const { return 1U << field(11, 2); }
    [[nodiscard]] std::uint32_t memory_bytes() const {
      return direct() ? peripheral_bytes() : 1U << field(13, 2);
    }
    // Whether the peripheral's side has a request, or is in the middle of what one asked for.
    [[nodiscard]] bool served() const { return beats != 0 && side; }
    [[nodiscard]] std::uint32_t total() const { return items * peripheral_bytes(); }
    [[nodiscard]] std::uint32_t threshold() const { return 4 * ((fifo->value() & 3) + 1); }
  };
  // What a stream does next.
  enum class Next : std::uint8_t { Nothing, Peripheral, Memory, End };

  void on_reset() override;
  void controlled(unsigned n, std::uint32_t previous);
  void start(unsigned n);
  void stopped(unsigned n, std::uint32_t flags);
  void raise(unsigned n, std::uint32_t flags);
  void clear(unsigned half, std::uint32_t flags);
  void update(unsigned n);
  [[nodiscard]] std::uint32_t flags(unsigned n) const;
  void finished(unsigned n);
  [[nodiscard]] Next next(Stream& s) const;

  std::array<Register*, 2> status_{};
  std::array<Stream, kStreams> streams_;
  Engine engine_{*this};
  PortId port_{};
  bool requests_ = false;
};

}  // namespace fluffy
