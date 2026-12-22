// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_uart.hpp"

#include <algorithm>
#include <bit>
#include <string>
#include <utility>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

// Interrupts.
constexpr std::uint32_t kReceiveFull = 1U << 0;
constexpr std::uint32_t kTransmitEmpty = 1U << 1;
constexpr std::uint32_t kParityError = 1U << 2;
constexpr std::uint32_t kFrameError = 1U << 3;
constexpr std::uint32_t kOverflow = 1U << 4;
constexpr std::uint32_t kDsrChange = 1U << 5;
constexpr std::uint32_t kCtsChange = 1U << 6;
constexpr std::uint32_t kBreakFound = 1U << 7;
constexpr std::uint32_t kTimeout = 1U << 8;
constexpr std::uint32_t kXonFound = 1U << 9;
constexpr std::uint32_t kXoffFound = 1U << 10;
constexpr std::uint32_t kGlitch = 1U << 11;
constexpr std::uint32_t kBreakDone = 1U << 12;
constexpr std::uint32_t kRestDone = 1U << 13;
constexpr std::uint32_t kTransmitDone = 1U << 14;
constexpr std::uint32_t kClash = 1U << 17;
constexpr std::uint32_t kCommandFound = 1U << 18;
// CONF0.
constexpr std::uint32_t kOddParity = 1U << 0;
constexpr std::uint32_t kParity = 1U << 1;
constexpr std::uint32_t kSendBreak = 1U << 6;
constexpr std::uint32_t kLoopback = 1U << 12;
constexpr std::uint32_t kObeyCts = 1U << 13;
constexpr std::uint32_t kInvertReceive = 1U << 15;
constexpr std::uint32_t kInvertTransmit = 1U << 16;
constexpr std::uint32_t kDropBadBytes = 1U << 18;
constexpr std::uint32_t kSoftwareRts = 1U << 21;
constexpr std::uint32_t kReceiveReset = 1U << 22;
constexpr std::uint32_t kTransmitReset = 1U << 23;
// CONF1.
constexpr std::uint32_t kInvertCts = 1U << 16;
constexpr std::uint32_t kInvertDsr = 1U << 17;
constexpr std::uint32_t kInvertRts = 1U << 18;
constexpr std::uint32_t kInvertDtr = 1U << 19;
constexpr std::uint32_t kSoftwareDtr = 1U << 20;
// HWFC_CONF.
constexpr std::uint32_t kReceiverControlsRts = 1U << 8;
// SWFC_CONF0.
constexpr std::uint32_t kStillSend = 1U << 16;
constexpr std::uint32_t kSoftwareFlow = 1U << 17;
constexpr std::uint32_t kDeleteFlowBytes = 1U << 18;
constexpr std::uint32_t kForceXon = 1U << 19;
constexpr std::uint32_t kForceXoff = 1U << 20;
constexpr std::uint32_t kSendXon = 1U << 21;
constexpr std::uint32_t kSendXoff = 1U << 22;
// RS485_CONF.
constexpr std::uint32_t kRs485 = 1U << 0;
constexpr std::uint32_t kHearItself = 1U << 3;
constexpr std::uint32_t kSendWhileReceiving = 1U << 4;
constexpr std::uint32_t kReceiveDelay = 1U << 5;

}  // namespace

Uart::Uart(Clock& clock, std::function<void(char)> output, std::uint32_t wait_states)
    : Peripheral(wait_states),
      SerialPort(std::move(output)),
      clock_(clock),
      sent_([this] { advance(); }),
      arrived_([this] { frame_arrived(); }),
      sample_([this] { sample(); }),
      idle_([this] {
        timed_out_ = true;
        update_interrupts();
      }),
      command_found_([this] {
        raise(kCommandFound);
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
        return static_cast<std::uint32_t>(received()) | std::uint32_t{dsr_} << 13 |
               std::uint32_t{cts_} << 14 | std::uint32_t{line_} << 15 |
               static_cast<std::uint32_t>(transmit_.size()) << 16 |
               std::uint32_t{data_terminal_ready()} << 29 | std::uint32_t{request_to_send()} << 30 |
               std::uint32_t{level_} << 31;
      });
  conf0_ = &add_register(
      {.name = "CONF0", .offset = 0x20, .reset = 0x0014'001C, .fields = {{.width = 24}}});
  conf1_ =
      &add_register({.name = "CONF1", .offset = 0x24, .reset = 0x6001, .fields = {{.width = 22}}});
  conf1_->on_write([this](std::uint32_t, std::uint32_t) { update(); });
  hardware_flow_ = &add_register({.name = "HWFC_CONF", .offset = 0x2C, .fields = {{.width = 9}}});
  add_register({.name = "SLEEP_CONF0", .offset = 0x30});
  add_register({.name = "SLEEP_CONF1", .offset = 0x34, .fields = {{.width = 8}}});
  add_register(
      {.name = "SLEEP_CONF2", .offset = 0x38, .reset = 0x0014'04F0, .fields = {{.width = 28}}});
  software_flow_ = &add_register(
      {.name = "SWFC_CONF0", .offset = 0x3C, .reset = 0x1311, .fields = {{.width = 23}}});
  flow_limits_ = &add_register(
      {.name = "SWFC_CONF1", .offset = 0x40, .reset = 0xE000, .fields = {{.width = 16}}});
  break_bits_ =
      &add_register({.name = "TXBRK_CONF", .offset = 0x44, .reset = 10, .fields = {{.width = 8}}});
  idle_bits_ = &add_register(
      {.name = "IDLE_CONF", .offset = 0x48, .reset = 0x4'0100, .fields = {{.width = 20}}});
  rs485_ = &add_register({.name = "RS485_CONF", .offset = 0x4C, .fields = {{.width = 10}}});
  command_before_ = &add_register(
      {.name = "AT_CMD_PRECNT", .offset = 0x50, .reset = 0x901, .fields = {{.width = 16}}});
  command_after_ = &add_register(
      {.name = "AT_CMD_POSTCNT", .offset = 0x54, .reset = 0x901, .fields = {{.width = 16}}});
  command_gap_ = &add_register(
      {.name = "AT_CMD_GAPTOUT", .offset = 0x58, .reset = 11, .fields = {{.width = 16}}});
  command_ = &add_register(
      {.name = "AT_CMD_CHAR", .offset = 0x5C, .reset = 0x32B, .fields = {{.width = 16}}});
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
  if (!incoming_.empty() && !stopped()) {
    clock_.schedule(arrived_, clock_.now() + half_bits(frame_halves()));
  }
}

void Uart::clock_changed() {
  if (stopped()) return;
  if (update_waits_) apply();
  update_waits_ = false;
  transmit_next();
  if (!arrived_.pending()) start_arrival();
}

void Uart::reset_module() {
  reset();
  enable_->set(0);
  divider_->set(0x2B6);
  conf0_->set(0x0010'001C);
  conf1_->set(0x6060);
  apply();
  raw_->set(kTransmitEmpty | kCtsChange);
}

void Uart::on_reset() {
  transmit_.clear();
  held_.reset();
  clear_received();
  incoming_.clear();
  for (Event* event : {&sent_, &arrived_, &sample_, &idle_, &command_found_}) {
    if (event->pending()) system().cancel(*event);
  }
  phase_ = Phase::Idle;
  level_ = line_ = true;
  sampling_ = false;
  cts_ = dsr_ = false;
  stopped_by_xoff_ = xon_wanted_ = xoff_wanted_ = false;
  asked_ = Asked::Nothing;
  commands_ = 0;
  last_received_ = 0;
  update_waits_ = false;
  apply();
}

void Uart::apply() {
  now_ = {.divider = divider_->value(),
          .conf0 = conf0_->value(),
          .timeout = timeout_->value(),
          .hardware_flow = hardware_flow_->value(),
          .software_flow = software_flow_->value(),
          .break_bits = break_bits_->value(),
          .idle = idle_bits_->value(),
          .rs485 = rs485_->value(),
          .command_before = command_before_->value(),
          .command_after = command_after_->value(),
          .command_gap = command_gap_->value(),
          .command = command_->value()};
  if ((now_.software_flow & kSendXon) != 0) xon_wanted_ = true;
  if ((now_.software_flow & kSendXoff) != 0) xoff_wanted_ = true;
  if ((now_.software_flow & kSoftwareFlow) == 0) {
    stopped_by_xoff_ = false;
    asked_ = Asked::Nothing;
  }
  line_changed();
  if (phase_ == Phase::Rest) rest();
  if ((now_.idle >> 10 & 0x3FF) == 0) raise(kRestDone);
  if ((now_.conf0 & kReceiveReset) != 0) clear_received();
  // A byte that flow control held back goes out even if the same update resets its FIFO.
  update();
  if ((now_.conf0 & kTransmitReset) != 0) transmit_.clear();
  start_timeout();
  update_interrupts();
}

void Uart::send(std::uint8_t byte) {
  if (transmit_.size() < kFifoSize && (now_.conf0 & kTransmitReset) == 0) transmit_.push_back(byte);
  update();
}

bool Uart::stopped_by_software() const {
  if ((now_.software_flow & kSoftwareFlow) == 0 || (now_.software_flow & kForceXon) != 0) {
    return false;
  }
  return stopped_by_xoff_ || (now_.software_flow & kForceXoff) != 0;
}

void Uart::transmit_next() {
  if (phase_ != Phase::Idle || stopped()) return;
  if ((now_.conf0 & kObeyCts) != 0 && !clear_to_send()) return;
  const bool stop = stopped_by_software();
  if (!stop || (now_.software_flow & kStillSend) != 0) {
    // XOFF goes before XON, and both before any data.
    const auto send_flow_byte = [this](bool& wanted, std::uint32_t request, unsigned shift) {
      wanted = false;
      software_flow_->set(software_flow_->value() & ~request);
      start_frame(static_cast<std::uint8_t>(now_.software_flow >> shift));
    };
    if (xoff_wanted_) return send_flow_byte(xoff_wanted_, kSendXoff, 8);
    if (xon_wanted_) return send_flow_byte(xon_wanted_, kSendXon, 0);
  }
  if (stop) return;
  if (held_) {
    const std::uint8_t byte = *held_;
    held_.reset();
    start_frame(byte);
  } else if (!transmit_.empty()) {
    const std::uint8_t byte = transmit_.front();
    transmit_.pop_front();
    start_frame(byte);
  }
}

void Uart::start_frame(std::uint8_t byte) {
  sending_ = byte;
  phase_ = Phase::Frame;
  phase_began_ = clock_.now();
  by_bit_ = looped();
  if (!by_bit_) {
    clock_.schedule(sent_, phase_began_ + half_bits(frame_halves()));
    return;
  }
  const std::uint32_t data = byte & ((1U << data_bits()) - 1);
  bits_ = data << 1;
  if (parity_bits() != 0) {
    const bool odd = (now_.conf0 & kOddParity) != 0;
    bits_ |= std::uint32_t{(std::popcount(data) % 2 != 0) != odd} << (1 + data_bits());
  }
  bit_ = 0;
  level_ = false;
  line_changed();
  clock_.schedule(sent_, phase_began_ + half_bits(2));
}

void Uart::advance() {
  switch (phase_) {
    case Phase::Idle:
      return;
    case Phase::Frame: {
      const unsigned stop = 1 + data_bits() + parity_bits();
      if (!by_bit_ || bit_ >= stop) return frame_sent();
      ++bit_;
      level_ = bit_ >= stop || (bits_ >> bit_ & 1) != 0;
      line_changed();
      clock_.schedule(sent_,
                      phase_began_ + half_bits(bit_ >= stop ? frame_halves() : 2 * (bit_ + 1)));
      return;
    }
    case Phase::Break:
      raise(kBreakDone);
      level_ = true;
      line_changed();
      phase_ = Phase::Rest;
      phase_began_ = clock_.now();
      rest();
      break;
    case Phase::Rest:
      raise(kRestDone);
      phase_ = Phase::Idle;
      break;
    case Phase::Turn:
      phase_ = Phase::Idle;
      break;
  }
  update();
}

void Uart::frame_sent() {
  phase_ = Phase::Idle;
  if (!by_bit_) emit(static_cast<char>(sending_));
  // The next byte leaves the FIFO whether or not flow control lets it go.
  if (!held_ && !transmit_.empty()) {
    held_ = transmit_.front();
    transmit_.pop_front();
  }
  if (!held_) {
    raise(kTransmitDone);
    if ((now_.conf0 & kSendBreak) != 0) {
      phase_ = Phase::Break;
      phase_began_ = clock_.now();
      level_ = false;
      line_changed();
      clock_.schedule(
          sent_, phase_began_ +
                     (now_.break_bits == 0 ? 0 : half_bits(2 * std::uint64_t{now_.break_bits})));
    }
  } else if ((now_.rs485 & (kRs485 | kHearItself | kSendWhileReceiving)) ==
             (kRs485 | kHearItself)) {
    phase_ = Phase::Turn;
    phase_began_ = clock_.now();
    clock_.schedule(sent_, phase_began_ + half_bits((now_.rs485 & kReceiveDelay) != 0 ? 5 : 1));
  }
  update();
}

// The idle time ends when a counter of ten bits, which counts bits from the end of the break,
// equals the setting. One that is shortened too late is waited for all round again.
void Uart::rest() {
  const std::uint64_t gone = (clock_.now() - phase_began_) / half_bits(2);
  std::uint64_t bits = now_.idle >> 10 & 0x3FF;
  if (bits < gone) bits += (gone - bits + 1023) / 1024 * 1024;
  clock_.schedule(sent_, phase_began_ + (bits == 0 ? 0 : half_bits(2 * bits)));
}

void Uart::frame_arrived() {
  const std::uint8_t byte = incoming_.front();
  incoming_.pop_front();
  edge_ = clock_.now() - half_bits(frame_halves());
  start_arrival();
  // In loopback the receiver listens to the transmitter instead of the pin.
  if (!looped()) store(byte);
  update();
}

void Uart::line_changed() {
  // In RS-485 mode the receiver hears nothing while the transmitter drives the line, unless told
  // to.
  const bool deaf =
      (now_.rs485 & (kRs485 | kHearItself)) == kRs485 && phase_ != Phase::Idle && looped();
  const bool level = deaf       ? true
                     : looped() ? level_ != ((now_.conf0 & kInvertTransmit) != 0)
                                : (now_.conf0 & kInvertReceive) == 0;
  if (level == line_) return;
  line_ = level;
  if (level || sampling_ || stopped()) return;
  sampling_ = true;
  edge_ = clock_.now();
  samples_ = 0;
  sample_count_ = 0;
  clock_.schedule(sample_, edge_ + half_bits(1));
}

// Half-way through each bit.
void Uart::sample() {
  if (sample_count_ == 0 && line_) {
    sampling_ = false;
    raise(kGlitch);
    update_interrupts();
    return;
  }
  samples_ |= std::uint32_t{line_} << sample_count_;
  ++sample_count_;
  const unsigned stops = (now_.conf0 >> 4 & 3) == 3 ? 2 : 1;
  if (sample_count_ < 1 + data_bits() + parity_bits() + stops) {
    clock_.schedule(sample_, edge_ + half_bits(2 * sample_count_ + 1));
    return;
  }
  sampling_ = false;
  frame_sampled();
  update();
}

void Uart::frame_sampled() {
  const std::uint32_t mask = (1U << data_bits()) - 1;
  const std::uint32_t data = samples_ >> 1 & mask;
  const unsigned first_stop = 1 + data_bits() + parity_bits();
  const bool stopped = samples_ >> first_stop == (1U << (sample_count_ - first_stop)) - 1;
  bool keep = true;
  if (!stopped) {
    // A frame with nothing high is a break.
    raise(samples_ == 0 ? kBreakFound : kFrameError);
    keep = (now_.conf0 & kDropBadBytes) == 0;
  }
  if (parity_bits() != 0 && samples_ != 0) {
    const bool odd = std::popcount(samples_ >> 1 & (mask << 1 | 1)) % 2 != 0;
    if (odd != ((now_.conf0 & kOddParity) != 0)) raise(kParityError);
  }
  if ((now_.rs485 & kRs485) != 0 && phase_ == Phase::Frame && data != (sending_ & mask))
    raise(kClash);
  if (keep) store(static_cast<std::uint8_t>(data));
}

void Uart::store(std::uint8_t byte) {
  if ((now_.conf0 & kReceiveReset) != 0) return;
  look_for_command(byte);
  if ((now_.software_flow & kSoftwareFlow) != 0) {
    const bool xon = byte == (now_.software_flow & 0xFF);
    const bool xoff = byte == (now_.software_flow >> 8 & 0xFF);
    if (xon || xoff) {
      raise(xon ? kXonFound : kXoffFound);
      stopped_by_xoff_ = !xon;
      if ((now_.software_flow & kDeleteFlowBytes) != 0) return;
    }
  }
  ring_[write_] = byte;
  write_ = (write_ + 1) % ring_.size();
  if (ring_count_ < ring_.size()) {
    ++ring_count_;
  } else {
    raise(kOverflow);
  }
  refill();
  timed_out_ = false;
  start_timeout();
}

// The set number of one character, with idle time before the first and after the last, and not
// too much between them.
void Uart::look_for_command(std::uint8_t byte) {
  const std::uint64_t idle = edge_ - std::min(edge_, last_received_);
  last_received_ = clock_.now();
  if (command_found_.pending()) system().cancel(command_found_);
  if (byte != (now_.command & 0xFF)) {
    commands_ = 0;
    return;
  }
  if (commands_ != 0 && idle <= half_bits(2 * std::uint64_t{now_.command_gap})) {
    ++commands_;
  } else {
    commands_ = idle >= half_bits(2 * std::uint64_t{now_.command_before}) ? 1 : 0;
  }
  if (commands_ != 0 && commands_ == (now_.command >> 8 & 0xFF)) {
    clock_.schedule(command_found_,
                    last_received_ + half_bits(2 * std::uint64_t{now_.command_after}));
  }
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
  update();
  return byte;
}

void Uart::start_timeout() {
  if (idle_.pending()) system().cancel(idle_);
  if ((now_.timeout & 1) == 0) timed_out_ = false;
  if ((now_.timeout & 1) == 0 || front_.empty() || timed_out_ || stopped()) return;
  clock_.schedule(idle_, clock_.now() + half_bits(2 * (now_.timeout >> 2)));
}

void Uart::update() {
  if ((now_.software_flow & kSoftwareFlow) != 0) {
    if (received() < (flow_limits_->value() & 0xFF) && asked_ != Asked::Xon) {
      xon_wanted_ = true;
      asked_ = Asked::Xon;
    } else if (received() > (flow_limits_->value() >> 8 & 0xFF) && asked_ != Asked::Xoff) {
      xoff_wanted_ = true;
      asked_ = Asked::Xoff;
    }
  }
  transmit_next();
  const bool cts = !clear_to_send();
  const bool dsr = data_set_ready();
  if (cts != cts_) raise(kCtsChange);
  if (dsr != dsr_) raise(kDsrChange);
  cts_ = cts;
  dsr_ = dsr;
  update_interrupts();
}

bool Uart::looped() const { return (now_.conf0 & kLoopback) != 0; }

bool Uart::request_to_send() const {
  if ((now_.hardware_flow & kReceiverControlsRts) != 0) {
    return received() >= (now_.hardware_flow & 0xFF);
  }
  return (now_.conf0 & kSoftwareRts) == 0;
}

bool Uart::data_terminal_ready() const { return (conf1_->value() & kSoftwareDtr) == 0; }

// In loopback the inputs are the outputs, and only the outputs' inversions matter.
bool Uart::clear_to_send() const {
  const bool level = looped() ? request_to_send() != ((conf1_->value() & kInvertRts) != 0)
                              : (conf1_->value() & kInvertCts) != 0;
  return !level;
}

// In RS-485 mode DTR is high while the transmitter drives the line.
bool Uart::data_set_ready() const {
  if (!looped()) return (conf1_->value() & kInvertDsr) != 0;
  const bool dtr = (now_.rs485 & kRs485) != 0 ? phase_ != Phase::Idle : data_terminal_ready();
  return dtr != ((conf1_->value() & kInvertDtr) != 0);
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

std::uint64_t Uart::half_bits(std::uint64_t count) const {
  // The divider counts sixteenths of the UART's clock.
  const std::uint64_t sixteenths =
      std::uint64_t{now_.divider & 0xFFF} * 16 + (now_.divider >> 20 & 0xF);
  return std::max<std::uint64_t>(
      1, count * sixteenths * clock_.uart0.numerator / (32 * clock_.uart0.denominator));
}

unsigned Uart::data_bits() const { return 5 + (now_.conf0 >> 2 & 3); }
unsigned Uart::parity_bits() const { return (now_.conf0 & kParity) != 0 ? 1 : 0; }

std::uint64_t Uart::frame_halves() const {
  std::uint32_t stop = std::max(2U, (now_.conf0 >> 4 & 3) + 1);
  // DL0_EN and DL1_EN each make the stop bit one bit longer.
  if ((now_.rs485 & kRs485) != 0) stop += 2 * ((now_.rs485 >> 1 & 1) + (now_.rs485 >> 2 & 1));
  return 2 * std::uint64_t{1 + data_bits() + parity_bits()} + stop;
}

}  // namespace fluffy::esp32c6
