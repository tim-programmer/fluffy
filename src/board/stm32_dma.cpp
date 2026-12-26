// SPDX-License-Identifier: Apache-2.0
#include "board/stm32_dma.hpp"

#include <algorithm>

namespace fluffy {
namespace {

// CR
constexpr std::uint32_t kEnable = 1U << 0;
constexpr std::uint32_t kInterrupts = 0xF << 1;            // DMEIE, TEIE, HTIE and TCIE.
constexpr std::uint32_t kAnyTime = kInterrupts | 1U << 8;  // And CIRC.
// FCR
constexpr std::uint32_t kNotDirect = 1U << 2;
constexpr std::uint32_t kFifoInterrupt = 1U << 7;
// A stream's flags in LISR and HISR.
constexpr std::uint32_t kFifoError = 1U << 0;
constexpr std::uint32_t kTransferError = 1U << 3;
constexpr std::uint32_t kHalf = 1U << 4;
constexpr std::uint32_t kComplete = 1U << 5;
constexpr std::uint32_t kFlags = 0x3D;

// How long an access takes on the STM32H723, when the core and the buses have one clock, and what
// each after the first of a burst does.
constexpr Cycle kReads = 7;
constexpr Cycle kWrites = 9;
constexpr Cycle kBurst = 2;

constexpr std::uint32_t beats(std::uint32_t burst) { return burst == 0 ? 1 : 2U << burst; }

constexpr unsigned shift(unsigned stream) { return (stream & 1) * 6 + (stream & 2) * 8; }

}  // namespace

Stm32Dma::Stm32Dma(const std::string& name, std::uint32_t wait_states) : Peripheral(wait_states) {
  constexpr auto kReadOnly = FieldAccess::ReadOnly;
  constexpr auto kWriteOnly = FieldAccess::WriteOnly;
  for (unsigned half = 0; half < 2; ++half) {
    const std::string prefix = half == 0 ? "L" : "H";
    status_[half] =
        &add_register({.name = prefix + "ISR", .offset = 4 * half, .fields = {{0, 32, kReadOnly}}});
    add_register({.name = prefix + "IFCR", .offset = 8 + 4 * half, .fields = {{0, 32, kWriteOnly}}})
        .on_write([this, half](std::uint32_t written, std::uint32_t) { clear(half, written); });
  }
  for (unsigned n = 0; n < kStreams; ++n) {
    Stream& s = streams_[n];
    s.name = name + " stream " + std::to_string(n);
    const std::string prefix = "S" + std::to_string(n);
    const std::uint32_t base = 0x10 + 0x18 * n;
    // All but CR can only be written while the stream is disabled.
    const auto add = [&](const char* suffix, std::uint32_t offset, std::vector<Field> fields,
                         std::uint32_t reset = 0) {
      Register& r = add_register({.name = prefix + suffix,
                                  .offset = base + offset,
                                  .reset = reset,
                                  .fields = std::move(fields)});
      r.on_write([&s, &r](std::uint32_t, std::uint32_t previous) {
        if (s.enabled()) r.set(previous);
      });
      return &r;
    };
    s.control = &add_register({.name = prefix + "CR", .offset = base, .fields = {{0, 25}}});
    s.control->on_write(
        [this, n](std::uint32_t, std::uint32_t previous) { controlled(n, previous); });
    s.count = add("NDTR", 0x4, {{0, 16}});
    s.peripheral = add("PAR", 0x8, {});
    s.memory = {add("M0AR", 0xC, {}), add("M1AR", 0x10, {})};
    s.fifo = add("FCR", 0x14, {{0, 3}, {3, 3, kReadOnly}, {7, 1}}, 0x21);
    // The interrupt's enable bit can be written at any time.
    s.fifo->on_write([this, &s, n](std::uint32_t, std::uint32_t previous) {
      if (s.enabled())
        s.fifo->set((previous & ~kFifoInterrupt) | (s.fifo->value() & kFifoInterrupt));
      update(n);
    });
    s.fifo->on_read([&s](std::uint32_t stored) {
      const unsigned status = s.level == 0 ? 4 : s.level == 16 ? 5 : s.level / 4;
      return (stored & ~0x38U) | status << 3;
    });
  }
}

void Stm32Dma::on_reset() {
  for (unsigned n = 0; n < kStreams; ++n) {
    streams_[n].level = 0;
    streams_[n].drains = streams_[n].stopping = false;
    update(n);
  }
  system().hold(port_);
  system().release(port_);
}

void Stm32Dma::controlled(unsigned n, std::uint32_t previous) {
  Stream& s = streams_[n];
  const std::uint32_t now = s.control->value();
  if ((previous & kEnable) == 0) {
    if ((now & kEnable) != 0) start(n);
  } else {
    s.control->set((previous & ~kAnyTime) | (now & kAnyTime));
    if ((now & kEnable) == 0 && !s.stopping) {
      s.stopping = true;
      if (s.copies()) {
        system().wake(port_);
      } else {
        stopped(n, kComplete);
      }
    }
  }
  update(n);
}

void Stm32Dma::start(unsigned n) {
  Stream& s = streams_[n];
  if (!s.copies()) {
    if (log) log(s.name + " waits for a peripheral's request, which is not modelled");
    return;
  }
  // Bursts have to fill the FIFO to its threshold.
  if (s.field(11, 2) == 3 || s.field(13, 2) == 3 ||
      (s.field(23, 2) != 0 && s.threshold() % (beats(s.field(23, 2)) * s.target_bytes()) != 0)) {
    stopped(n, kFifoError);
    return;
  }
  s.fifo->set(s.fifo->value() | kNotDirect);
  s.items = s.count->value();
  s.level = 0;
  s.drains = false;
  s.rewind();
  if (s.busy()) system().wake(port_);
}

// The stream is off, and what is in its FIFO is gone.
void Stm32Dma::stopped(unsigned n, std::uint32_t flags) {
  Stream& s = streams_[n];
  s.control->set(s.control->value() & ~kEnable);
  s.level = 0;
  s.drains = s.stopping = false;
  raise(n, flags);
}

std::uint32_t Stm32Dma::flags(unsigned n) const {
  return status_[n / 4]->value() >> shift(n) & kFlags;
}

void Stm32Dma::raise(unsigned n, std::uint32_t flags) {
  Register& status = *status_[n / 4];
  status.set(status.value() | flags << shift(n));
  update(n);
}

void Stm32Dma::clear(unsigned half, std::uint32_t flags) {
  status_[half]->set(status_[half]->value() & ~flags);
  for (unsigned n = 4 * half; n < 4 * half + 4; ++n) update(n);
}

void Stm32Dma::update(unsigned n) {
  // The enable bits of CR are a place below their flags.
  const std::uint32_t enabled =
      (streams_[n].control->value() & kInterrupts) << 1 |
      ((streams_[n].fifo->value() & kFifoInterrupt) != 0 ? kFifoError : 0);
  interrupts[n].set((flags(n) & enabled) != 0);
}

// The stream whose turn it is: the one with the highest priority, and then the first.
unsigned Stm32Dma::choose() const {
  unsigned chosen = kStreams;
  for (unsigned n = 0; n < kStreams; ++n) {
    const Stream& s = streams_[n];
    if (!s.busy() && !(s.stopping && s.copies())) continue;
    if (chosen == kStreams || s.field(16, 2) > streams_[chosen].field(16, 2)) chosen = n;
  }
  return chosen;
}

void Stm32Dma::Engine::reset(Cycle at) {
  stream_ = kStreams;
  next_ = at;
}

Action Stm32Dma::Engine::advance(Cycle now, Cycle /*horizon*/) {
  finish();
  if (next_ > now) return Action::wait(next_);
  for (;;) {
    const unsigned n = dma_.choose();
    if (n == kStreams) return Action::sleep(now);
    Stream& s = dma_.streams_[n];
    const std::uint32_t left = s.stopping ? 0 : s.count->value();
    if (left == 0 && s.level == 0) {
      dma_.stopped(n, kComplete);
      continue;
    }
    if (left == 0 || s.level + s.source_bytes() > s.threshold()) s.drains = true;
    if (s.level == 0) s.drains = false;
    stream_ = n;
    request_ = {.addr = s.drains ? s.to : s.from,
                .size = static_cast<AccessSize>(s.drains ? s.target_bytes() : s.source_bytes()),
                .write = s.drains};
    if (s.drains) {
      // If less than an item is left, the rest of it is not good.
      for (unsigned i = 0; i < s.target_bytes() && i < s.level; ++i)
        request_.data |= std::uint32_t{s.data[i]} << (8 * i);
    }
    return Action::access(now, request_);
  }
}

void Stm32Dma::Engine::complete(const BusResult& result) {
  result_ = result;
  Stream& s = dma_.streams_[stream_];
  // The rest of a burst follows sooner.
  if (s.beats == 0) s.beats = beats(s.field(request_.write ? 23 : 21, 2));
  const bool more = --s.beats != 0;
  const Cycle takes = more ? kBurst : request_.write ? kWrites : kReads;
  next_ = std::max(result.done, result.granted + takes);
  if (!result.fault && dma_.on_transfer) {
    dma_.on_transfer({.by = dma_.streams_[stream_].name,
                      .addr = request_.addr,
                      .size = static_cast<std::uint32_t>(request_.size),
                      .write = request_.write});
  }
}

// The last access is over.
void Stm32Dma::Engine::finish() {
  if (stream_ == kStreams) return;
  const unsigned n = std::exchange(stream_, kStreams);
  Stream& s = dma_.streams_[n];
  if (!request_.write) s.count->set(s.count->value() - 1);
  if (result_.fault) {
    dma_.stopped(n, kTransferError);
    return;
  }
  const auto size = static_cast<std::uint32_t>(request_.size);
  if (!request_.write) {
    for (unsigned i = 0; i < size; ++i)
      s.data[s.level++] = static_cast<std::uint8_t>(result_.data >> (8 * i));
    // PINCOS makes it a word for each item, whatever its size.
    if (s.field(9, 1) != 0) s.from += s.field(15, 1) != 0 && s.field(21, 2) == 0 ? 4 : size;
    return;
  }
  const unsigned gone = std::min(size, s.level);
  std::copy(s.data.begin() + gone, s.data.begin() + s.level, s.data.begin());
  s.level -= gone;
  if (s.field(10, 1) != 0) s.to += size;
  const std::uint32_t half = s.items * s.source_bytes() / 2;
  const bool before = s.written < half;
  s.written += size;
  if (before && s.written >= half) dma_.raise(n, kHalf);
  if (s.level != 0 || s.count->value() != 0) return;
  if (s.field(8, 1) != 0 && !s.stopping) {  // CIRC, which the manual does not allow here.
    s.count->set(s.items);
    s.rewind();
    dma_.raise(n, kComplete);
  } else {
    dma_.stopped(n, kComplete);
  }
}

}  // namespace fluffy
