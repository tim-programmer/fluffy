// SPDX-License-Identifier: Apache-2.0
#include "board/stm32h7_usart.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "system/system.hpp"

namespace fluffy {
namespace {

// CR1
constexpr std::uint32_t kEnable = 1U << 0;
constexpr std::uint32_t kReceiver = 1U << 2;
constexpr std::uint32_t kTransmitter = 1U << 3;
constexpr std::uint32_t kParity = 1U << 10;
constexpr std::uint32_t kMute = 1U << 13;
constexpr std::uint32_t kOver8 = 1U << 15;
constexpr std::uint32_t kFifoEnable = 1U << 29;
// CR2
constexpr std::uint32_t kLin = 1U << 14;
constexpr std::uint32_t kClock = 1U << 11;
constexpr std::uint32_t kAutoBaud = 1U << 20;
constexpr std::uint32_t kTimeoutEnable = 1U << 23;
// CR3
constexpr std::uint32_t kInfrared = 1U << 1;
constexpr std::uint32_t kHalfDuplex = 1U << 3;
constexpr std::uint32_t kSmartcard = 1U << 5;
constexpr std::uint32_t kDmaReceive = 1U << 6;
constexpr std::uint32_t kDmaTransmit = 1U << 7;
constexpr std::uint32_t kFlow = 3U << 8;
constexpr std::uint32_t kNoOverrun = 1U << 12;
// ISR
constexpr std::uint32_t kOverrun = 1U << 3;
constexpr std::uint32_t kIdle = 1U << 4;
constexpr std::uint32_t kNotEmpty = 1U << 5;
constexpr std::uint32_t kSent = 1U << 6;
constexpr std::uint32_t kRoom = 1U << 7;
constexpr std::uint32_t kTimeout = 1U << 11;
constexpr std::uint32_t kBlockEnd = 1U << 12;
constexpr std::uint32_t kBusy = 1U << 16;
constexpr std::uint32_t kMatch = 1U << 17;
constexpr std::uint32_t kTransmitterOn = 1U << 21;
constexpr std::uint32_t kReceiverOn = 1U << 22;
constexpr std::uint32_t kTransmitEmpty = 1U << 23;
constexpr std::uint32_t kReceiveFull = 1U << 24;
constexpr std::uint32_t kReceiveLevel = 1U << 26;
constexpr std::uint32_t kTransmitLevel = 1U << 27;

// How full a FIFO has to be, by RXFTCFG, or how empty, by TXFTCFG.
constexpr std::array<unsigned, 8> kLevels{2, 4, 8, 12, 14, 16, 16, 16};
constexpr std::array<std::uint32_t, 16> kPrescalers{1,  2,  4,   6,   8,   10,  12,  16,
                                                    32, 64, 128, 256, 256, 256, 256, 256};

// How long after UE is set TEACK and REACK are.
constexpr Cycle kAcknowledge = 6;

}  // namespace

Stm32h7Usart::Stm32h7Usart(std::string name, Output output, std::uint32_t clock_cycles,
                           std::uint32_t wait_states)
    : Peripheral(wait_states),
      SerialPort(std::move(output)),
      name_(std::move(name)),
      clock_cycles_(clock_cycles),
      cr1_(add_register({.name = "CR1", .offset = 0x00})),
      cr2_(add_register({.name = "CR2", .offset = 0x04, .fields = {{0, 1}, {3, 4}, {8, 24}}})),
      cr3_(add_register({.name = "CR3", .offset = 0x08, .fields = {{0, 16}, {17, 15}}})),
      brr_(add_register({.name = "BRR", .offset = 0x0C, .fields = {{0, 16}}})),
      rtor_(add_register({.name = "RTOR", .offset = 0x14})),
      presc_(add_register({.name = "PRESC", .offset = 0x2C, .fields = {{0, 4}}})),
      transmit_done_([this] { sent(); }),
      receive_done_([this] { arrived(); }),
      idle_([this] { silent(); }),
      timeout_([this] { timed_out(); }) {
  cr1_.on_write([this](std::uint32_t, std::uint32_t previous) { controlled(previous); });
  cr2_.on_write([this](std::uint32_t, std::uint32_t) { controlled(cr1_.value()); });
  cr3_.on_write([this](std::uint32_t, std::uint32_t) { controlled(cr1_.value()); });
  add_register({.name = "GTPR", .offset = 0x10, .fields = {{0, 16}}});
  add_register({.name = "RQR", .offset = 0x18, .fields = {{0, 5, FieldAccess::WriteOnly}}})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((written & 8) != 0) receive_.clear();
        if ((written & 16) != 0) transmit_.clear();
        if ((written & 7) != 0 && log && !std::exchange(said_, true))
          log(name_ + ": breaks, mute mode and automatic baud rates are not modelled");
        update();
      });
  add_register({.name = "ISR", .offset = 0x1C, .fields = {{0, 32, FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) { return status(); });
  add_register({.name = "ICR", .offset = 0x20, .fields = {{0, 32, FieldAccess::WriteOnly}}})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if (!on(kEnable)) return;
        flags_ &= ~written;
        if ((written & kBlockEnd) != 0) block_ = 0;
        update();
      });
  add_register({.name = "RDR", .offset = 0x24, .fields = {{0, 9, FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) { return (request().addr & 3) == 0 ? read() : last_; });
  add_register({.name = "TDR", .offset = 0x28, .fields = {{0, 9}}})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((request().addr & 3) == 0) write(written);
      });
}

bool Stm32h7Usart::fifo() const { return on(kFifoEnable); }

void Stm32h7Usart::stop() {
  for (Event* event : {&transmit_done_, &receive_done_, &idle_, &timeout_}) {
    if (event->pending()) system().cancel(*event);
  }
  transmit_.clear();
  receive_.clear();
  flags_ = kSent;
  preamble_ = false;
  block_ = 0;
}

void Stm32h7Usart::on_reset() {
  stop();
  last_ = 0;
  update();
}

void Stm32h7Usart::controlled(std::uint32_t previous) {
  const std::uint32_t now = cr1_.value();
  if (log && !said_ && (now & kEnable) != 0 &&
      ((now & kMute) != 0 || (cr2_.value() & (kLin | kClock | kAutoBaud)) != 0 ||
       (cr3_.value() & (kInfrared | kSmartcard | kFlow)) != 0)) {
    said_ = true;
    log(name_ + " is set to a mode that is not modelled. It sends and receives as a plain UART");
  }
  if ((now & kEnable) == 0) {
    stop();
  } else {
    const bool was_on = (previous & kEnable) != 0;
    if (!was_on) enabled_ = system().now();
    if (!on(kReceiver)) {
      if (receive_done_.pending()) system().cancel(receive_done_);
      if (idle_.pending()) system().cancel(idle_);
    } else {
      // A line that is idle from the start is told of once.
      if (!was_on || (previous & kReceiver) == 0) system().schedule(idle_, cycles(half_bits()));
      next_arrival();
    }
    if (on(kTransmitter) && (!was_on || (previous & kTransmitter) == 0)) {
      preamble_ = true;
      next_character();
    }
  }
  update();
}

std::uint32_t Stm32h7Usart::data_mask() const {
  const bool nine = on(1U << 12);
  const bool seven = on(1U << 28);
  return seven && !nine ? 0x7F : nine && !seven ? 0x1FF : 0xFF;
}

std::uint64_t Stm32h7Usart::half_bits() const {
  constexpr std::array<std::uint64_t, 4> kStop{2, 1, 4, 3};
  const std::uint32_t mask = data_mask();
  return 2 * (1 + (mask == 0x7F ? 7U : mask == 0xFF ? 8U : 9U)) + kStop[cr2_.value() >> 12 & 3];
}

Cycle Stm32h7Usart::cycles(std::uint64_t half_bits) const {
  const std::uint32_t divider = brr_.value();
  // Twice how long a bit takes, in the kernel clock after the prescaler.
  const std::uint64_t twice =
      on(kOver8) ? (divider & 0xFFF0) | (divider & 7) << 1 : std::uint64_t{divider} * 2;
  return std::max<Cycle>(half_bits * twice * kPrescalers[presc_.value() & 15] * clock_cycles_ / 4,
                         1);
}

void Stm32h7Usart::write(std::uint32_t character) {
  if (!on(kEnable)) return;
  flags_ &= ~kSent;
  // One too many replaces the one that waits, or is lost if there is a FIFO.
  if (transmit_.size() < capacity()) {
    transmit_.push_back(character & 0x1FF);
  } else if (!fifo()) {
    transmit_.back() = character & 0x1FF;
  }
  next_character();
  update();
}

void Stm32h7Usart::next_character() {
  if (transmit_done_.pending() || !on(kEnable) || !on(kTransmitter)) return;
  if (preamble_) {
    system().schedule(transmit_done_, cycles(half_bits()));
    return;
  }
  if (transmit_.empty()) return;
  shifting_ = transmit_.front() & data_mask();
  transmit_.pop_front();
  started_ = system().now();
  system().schedule(transmit_done_, cycles(half_bits()));
  if ((cr3_.value() & kHalfDuplex) != 0 && idle_.pending()) system().cancel(idle_);
}

void Stm32h7Usart::sent() {
  if (std::exchange(preamble_, false)) {
    next_character();
    update();
    return;
  }
  // The parity bit takes the place of the highest one.
  const std::uint32_t data = on(kParity) ? shifting_ & (data_mask() >> 1) : shifting_;
  emit(static_cast<char>(data & 0xFF));
  // In half-duplex mode the receiver sees what is sent.
  if ((cr3_.value() & kHalfDuplex) != 0 && on(kReceiver)) took(shifting_);
  if (transmit_.empty()) {
    flags_ |= kSent;
  } else {
    next_character();
  }
  update();
}

std::uint32_t Stm32h7Usart::read() {
  if (!receive_.empty()) {
    last_ = receive_.front();
    receive_.pop_front();
    update();
  }
  return last_;
}

void Stm32h7Usart::receive(std::string_view text) {
  incoming_.insert(incoming_.end(), text.begin(), text.end());
  next_arrival();
}

void Stm32h7Usart::next_arrival() {
  if (incoming_.empty() || receive_done_.pending() || !on(kEnable) || !on(kReceiver)) return;
  if (idle_.pending()) system().cancel(idle_);
  system().schedule(receive_done_, cycles(half_bits()));
}

void Stm32h7Usart::arrived() {
  if (incoming_.empty()) return;
  const auto character = static_cast<std::uint8_t>(incoming_.front());
  incoming_.pop_front();
  took(character & data_mask());
  next_arrival();
  update();
}

// A character has come in, up to its stop bits.
void Stm32h7Usart::took(std::uint32_t character) {
  if (receive_.size() < capacity()) {
    receive_.push_back(character);
  } else if ((cr3_.value() & kNoOverrun) != 0) {
    receive_.back() = character;
  } else {
    flags_ |= kOverrun;
  }
  if ((character & 0xFF) == cr2_.value() >> 24) flags_ |= kMatch;
  // The board sets EOBF outside smartcard mode too.
  if (++block_ == (rtor_.value() >> 24) + 4) flags_ |= kBlockEnd;
  system().schedule(idle_, cycles(half_bits()));
  if ((cr2_.value() & kTimeoutEnable) != 0)
    system().schedule(timeout_, cycles(std::uint64_t{2} * (rtor_.value() & 0xFF'FFFF)));
}

// Nothing came for as long as a character takes.
void Stm32h7Usart::silent() {
  flags_ |= kIdle;
  update();
}

void Stm32h7Usart::timed_out() {
  flags_ |= kTimeout;
  update();
}

std::uint32_t Stm32h7Usart::status() const {
  std::uint32_t status = flags_;
  if (transmit_.size() < capacity()) status |= kRoom;
  if (!receive_.empty()) status |= kNotEmpty;
  if (fifo()) {
    if (transmit_.empty()) status |= kTransmitEmpty;
    if (receive_.size() == kFifo) status |= kReceiveFull;
    if (receive_.size() >= kLevels[cr3_.value() >> 25 & 7]) status |= kReceiveLevel;
    if (kFifo - transmit_.size() >= kLevels[cr3_.value() >> 29]) status |= kTransmitLevel;
  }
  if (on(kEnable)) {
    const bool acknowledged = system().now() >= enabled_ + kAcknowledge * clock_cycles_;
    if (on(kTransmitter) && acknowledged) status |= kTransmitterOn;
    if (on(kReceiver) && acknowledged) status |= kReceiverOn;
    // From the middle of the start bit.
    if (receive_done_.pending() ||
        (transmit_done_.pending() && !preamble_ && (cr3_.value() & kHalfDuplex) != 0 &&
         system().now() >= started_ + cycles(1)))
      status |= kBusy;
  }
  return status;
}

void Stm32h7Usart::update() {
  const std::uint32_t now = status();
  const std::uint32_t one = cr1_.value();
  const std::uint32_t three = cr3_.value();
  const auto either = [&](std::uint32_t control, unsigned enable, std::uint32_t bits) {
    return (control >> enable & 1) != 0 && (now & bits) != 0;
  };
  interrupt.set(on(kEnable) &&
                (either(one, 4, kIdle) || either(one, 5, kNotEmpty | kOverrun) ||
                 either(one, 6, kSent) || either(one, 7, kRoom) || either(one, 14, kMatch) ||
                 either(one, 26, kTimeout) || either(one, 30, kTransmitEmpty) ||
                 either(one, 31, kReceiveFull) || either(three, 0, kOverrun) ||
                 either(three, 23, kTransmitLevel) || either(three, 28, kReceiveLevel)));
  receive_request.set(on(kEnable) && (three & kDmaReceive) != 0 && (now & kNotEmpty) != 0);
  transmit_request.set(on(kEnable) && on(kTransmitter) && (three & kDmaTransmit) != 0 &&
                       (now & kRoom) != 0);
}

}  // namespace fluffy
