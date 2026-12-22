// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_uart.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

// Interrupts.
constexpr std::uint32_t kReceiveFull = 1U << 0;
constexpr std::uint32_t kTransmitEmpty = 1U << 1;
constexpr std::uint32_t kOverflow = 1U << 4;
constexpr std::uint32_t kTimeout = 1U << 8;
constexpr std::uint32_t kTransmitDone = 1U << 14;
// CONF0.
constexpr std::uint32_t kParity = 1U << 1;
constexpr std::uint32_t kLoopback = 1U << 12;
constexpr std::uint32_t kReceiveReset = 1U << 22;
constexpr std::uint32_t kTransmitReset = 1U << 23;
// STATUS with every pin idle, as a reset halt shows it.
constexpr std::uint32_t kIdlePins = 0xE000'8000;

}  // namespace

Uart::Uart(Clock& clock, std::function<void(char)> output, std::uint32_t wait_states)
    : Peripheral(wait_states),
      SerialPort(std::move(output)),
      clock_(clock),
      sent_([this] { frame_sent(); }),
      arrived_([this] { frame_arrived(); }),
      idle_([this] {
        timed_out_ = true;
        update_interrupts();
      }) {
  const std::vector<Field> read_only = {{.width = 32, .access = FieldAccess::ReadOnly}};
  const std::vector<Field> write_only = {{.width = 32, .access = FieldAccess::WriteOnly}};
  // The reset values are those of a reset halt, after the ROM has set up 115200 baud.
  add_register({.name = "FIFO", .offset = 0x00})
      .on_read([this](std::uint32_t) { return take(); })
      .on_write([this](std::uint32_t written, std::uint32_t) {
        send(static_cast<std::uint8_t>(written));
      });
  raw_ = &add_register({.name = "INT_RAW",
                        .offset = 0x04,
                        .reset = kTransmitDone | kTransmitEmpty,
                        .fields = read_only});
  add_register({.name = "INT_ST", .offset = 0x08, .fields = read_only})
      .on_read([this](std::uint32_t) { return raw_->value() & enable_->value(); });
  enable_ =
      &add_register({.name = "INT_ENA", .offset = 0x0C, .reset = 1, .fields = {{.width = 20}}});
  enable_->on_write([this](std::uint32_t, std::uint32_t) { update_interrupts(); });
  add_register({.name = "INT_CLR", .offset = 0x10, .fields = write_only})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        raw_->set(raw_->value() & ~written);
        update_interrupts();
      });
  divider_ = &add_register(
      {.name = "CLKDIV", .offset = 0x14, .reset = 0x0030'015B, .fields = {{0, 12}, {20, 4}}});
  add_register({.name = "RX_FILT", .offset = 0x18, .reset = 8, .fields = {{.width = 9}}});
  add_register({.name = "STATUS", .offset = 0x1C, .fields = read_only})
      .on_read([this](std::uint32_t) {
        return kIdlePins | static_cast<std::uint32_t>(received()) |
               static_cast<std::uint32_t>(transmit_.size()) << 16;
      });
  conf0_ = &add_register(
      {.name = "CONF0", .offset = 0x20, .reset = 0x0014'001C, .fields = {{.width = 24}}});
  conf1_ =
      &add_register({.name = "CONF1", .offset = 0x24, .reset = 0x6001, .fields = {{.width = 22}}});
  conf1_->on_write([this](std::uint32_t, std::uint32_t) { update_interrupts(); });
  add_register({.name = "HWFC_CONF", .offset = 0x2C, .fields = {{.width = 9}}});
  add_register({.name = "SLEEP_CONF0", .offset = 0x30});
  add_register({.name = "SLEEP_CONF1", .offset = 0x34, .fields = {{.width = 8}}});
  add_register(
      {.name = "SLEEP_CONF2", .offset = 0x38, .reset = 0x0014'04F0, .fields = {{.width = 28}}});
  add_register({.name = "SWFC_CONF0", .offset = 0x3C, .reset = 0x1311, .fields = {{.width = 23}}});
  add_register({.name = "SWFC_CONF1", .offset = 0x40, .reset = 0xE000, .fields = {{.width = 16}}});
  add_register({.name = "TXBRK_CONF", .offset = 0x44, .reset = 10, .fields = {{.width = 8}}});
  add_register({.name = "IDLE_CONF", .offset = 0x48, .reset = 0x4'0100, .fields = {{.width = 20}}});
  add_register({.name = "RS485_CONF", .offset = 0x4C, .fields = {{.width = 10}}});
  add_register(
      {.name = "AT_CMD_PRECNT", .offset = 0x50, .reset = 0x901, .fields = {{.width = 16}}});
  add_register(
      {.name = "AT_CMD_POSTCNT", .offset = 0x54, .reset = 0x901, .fields = {{.width = 16}}});
  add_register({.name = "AT_CMD_GAPTOUT", .offset = 0x58, .reset = 11, .fields = {{.width = 16}}});
  add_register({.name = "AT_CMD_CHAR", .offset = 0x5C, .reset = 0x32B, .fields = {{.width = 16}}});
  add_register({.name = "MEM_CONF", .offset = 0x60, .fields = {{25, 2}}});
  timeout_ = &add_register(
      {.name = "TOUT_CONF", .offset = 0x64, .reset = 0x28, .fields = {{.width = 12}}});
  // These show parts that are not modelled, and stay as they were.
  const std::pair<std::uint32_t, std::uint32_t> fixed[] = {
      {0x68, 0},     {0x6C, 0x1'0080}, {0x70, 0}, {0x74, 0xFFF}, {0x78, 0xFFF},
      {0x7C, 0xFFF}, {0x80, 0xFFF},    {0x84, 0}, {0x90, 0xA}};
  for (const auto& [offset, value] : fixed) {
    add_register({.name = "STATUS" + std::to_string(offset),
                  .offset = offset,
                  .reset = value,
                  .fields = read_only});
  }
  add_register({.name = "CLK_CONF", .offset = 0x88, .reset = 0x0300'0000, .fields = {{24, 4}}});
  add_register({.name = "DATE", .offset = 0x8C, .reset = 0x0220'1260});
  // The chip clears it once done. Here that is at once, if the UART has a clock.
  add_register({.name = "REG_UPDATE", .offset = 0x98, .fields = read_only})
      .on_read([this](std::uint32_t) { return update_waits_ ? 1U : 0U; })
      .on_write([this](std::uint32_t written, std::uint32_t) {
        if ((written & 1) == 0) return;
        update_waits_ = stopped();
        if (!update_waits_) apply();
      });
  add_register({.name = "ID", .offset = 0x9C, .reset = 0x500});
}

void Uart::receive(std::string_view text) {
  incoming_.insert(incoming_.end(), text.begin(), text.end());
  if (!arrived_.pending()) start_arrival();
}

void Uart::start_arrival() {
  if (!incoming_.empty() && !stopped()) clock_.schedule(arrived_, clock_.now() + frame_time());
}

void Uart::clock_changed() {
  if (stopped()) return;
  if (update_waits_) apply();
  update_waits_ = false;
  if (!sent_.pending()) start_frame();
  if (!arrived_.pending()) start_arrival();
}

void Uart::reset_module() {
  reset();
  enable_->set(0);
  divider_->set(0x2B6);
  conf0_->set(0x0010'001C);
  conf1_->set(0x6060);
  apply();
  raw_->set(kTransmitEmpty | 1U << 6);
}

void Uart::on_reset() {
  transmit_.clear();
  clear_received();
  incoming_.clear();
  for (Event* event : {&sent_, &arrived_, &idle_}) {
    if (event->pending()) system().cancel(*event);
  }
  update_waits_ = false;
  apply();
}

void Uart::apply() {
  divider_now_ = divider_->value();
  conf0_now_ = conf0_->value();
  timeout_now_ = timeout_->value();
  if ((conf0_now_ & kReceiveReset) != 0) clear_received();
  if ((conf0_now_ & kTransmitReset) != 0) transmit_.clear();
  start_timeout();
  update_interrupts();
}

void Uart::send(std::uint8_t byte) {
  if (transmit_.size() < kFifoSize && (conf0_now_ & kTransmitReset) == 0) transmit_.push_back(byte);
  if (!sent_.pending()) start_frame();
  update_interrupts();
}

void Uart::start_frame() {
  if (transmit_.empty() || stopped()) return;
  sending_ = transmit_.front();
  transmit_.pop_front();
  clock_.schedule(sent_, clock_.now() + frame_time());
}

void Uart::frame_sent() {
  if ((conf0_now_ & kLoopback) != 0) {
    store(sending_);
  } else {
    emit(static_cast<char>(sending_));
  }
  start_frame();
  if (!sent_.pending()) raw_->set(raw_->value() | kTransmitDone);
  update_interrupts();
}

void Uart::frame_arrived() {
  const std::uint8_t byte = incoming_.front();
  incoming_.pop_front();
  start_arrival();
  // In loopback the receiver listens to the transmitter instead of the pin.
  if ((conf0_now_ & kLoopback) == 0) store(byte);
  update_interrupts();
}

void Uart::store(std::uint8_t byte) {
  if ((conf0_now_ & kReceiveReset) != 0) return;
  ring_[write_] = byte;
  write_ = (write_ + 1) % ring_.size();
  if (ring_count_ < ring_.size()) {
    ++ring_count_;
  } else {
    raw_->set(raw_->value() | kOverflow);
  }
  refill();
  timed_out_ = false;
  start_timeout();
}

void Uart::refill() {
  while (ring_count_ != 0 && front_.size() < kFifoSize - ring_.size()) {
    front_.push_back(ring_[read_]);
    read_ = (read_ + 1) % ring_.size();
    --ring_count_;
  }
}

void Uart::clear_received() {
  front_.clear();
  write_ = read_ = ring_count_ = 0;
  timed_out_ = false;
}

std::uint32_t Uart::take() {
  if (front_.empty()) return 0;
  const std::uint8_t byte = front_.front();
  front_.pop_front();
  refill();
  if (front_.empty()) {
    timed_out_ = false;
    start_timeout();
  }
  update_interrupts();
  return byte;
}

void Uart::start_timeout() {
  if (idle_.pending()) system().cancel(idle_);
  if ((timeout_now_ & 1) == 0) timed_out_ = false;
  if ((timeout_now_ & 1) == 0 || front_.empty() || timed_out_ || stopped()) return;
  clock_.schedule(idle_, clock_.now() + half_bits(2 * (timeout_now_ >> 2)));
}

void Uart::update_interrupts() {
  // These are set again for as long as they hold.
  std::uint32_t raw = raw_->value();
  if (received() >= (conf1_->value() & 0xFF)) raw |= kReceiveFull;
  if (transmit_.size() <= (conf1_->value() >> 8 & 0xFF)) raw |= kTransmitEmpty;
  if (timed_out_) raw |= kTimeout;
  raw_->set(raw);
  interrupt.set((raw & enable_->value()) != 0);
}

std::uint64_t Uart::half_bits(std::uint32_t count) const {
  // The divider counts sixteenths of the UART's clock.
  const std::uint64_t sixteenths =
      std::uint64_t{divider_now_ & 0xFFF} * 16 + (divider_now_ >> 20 & 0xF);
  return std::max<std::uint64_t>(
      1, count * sixteenths * clock_.uart0.numerator / (32 * clock_.uart0.denominator));
}

std::uint64_t Uart::frame_time() const {
  const std::uint32_t data = 5 + (conf0_now_ >> 2 & 3);
  const std::uint32_t parity = (conf0_now_ & kParity) != 0 ? 1 : 0;
  const std::uint32_t stop_halves = std::max(2U, (conf0_now_ >> 4 & 3) + 1);
  return half_bits(2 * (1 + data + parity) + stop_halves);
}

}  // namespace fluffy::esp32c6
