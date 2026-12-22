// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_interrupts.hpp"

#include <string>
#include <vector>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

// Lines that never become pending here. They are the CPU's own software and timer interrupts,
// from its CLINT.
constexpr std::uint32_t kReserved = 1U << 0 | 1U << 3 | 1U << 4 | 1U << 7;
constexpr unsigned kMie = 0x304;
constexpr unsigned kMideleg = 0x303;

std::uint32_t delegated(const riscv::Hart& hart) { return hart.csr(kMideleg).value_or(0); }

// Cycles from a source changing until the hart sees it, as hw/esp32c6/timing.py measures for a
// software interrupt.
constexpr Cycle kDelay = 14;

}  // namespace

InterruptMatrix::InterruptMatrix(std::uint32_t wait_states) : Peripheral(wait_states) {
  for (unsigned source = 0; source < kSources; ++source) {
    // As a reset halt leaves them, with UART0 on line 5, which is probably the ROM's doing.
    map_[source] = &add_register({.name = "MAP" + std::to_string(source),
                                  .offset = 4 * source,
                                  .reset = source == 43 ? 5U : 0U,
                                  .fields = {{.width = 5}}})
                        .on_write([this](std::uint32_t, std::uint32_t) { update(); });
  }
  for (unsigned word = 0; word < 3; ++word) {
    add_register({.name = "STATUS" + std::to_string(word),
                  .offset = 0x134 + 4 * word,
                  .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}})
        .on_read([this, word](std::uint32_t) {
          std::uint32_t value = 0;
          for (unsigned bit = 0; bit < 32 && 32 * word + bit < kSources; ++bit) {
            if (levels_[32 * word + bit]) value |= 1U << bit;
          }
          return value;
        });
  }
}

void InterruptMatrix::set_source(unsigned source, bool level) {
  levels_.at(source) = level;
  update();
}

void InterruptMatrix::clear() {
  for (Register* route : map_) route->set(0);
  update();
}

void InterruptMatrix::update() {
  std::uint32_t lines = 0;
  for (unsigned source = 0; source < kSources; ++source) {
    if (levels_[source]) lines |= 1U << map_[source]->value();
  }
  lines &= ~1U;
  if (lines == lines_) return;
  lines_ = lines;
  on_lines(lines);
}

void LineDelay::set(System& system, unsigned line, bool level) {
  if (level == ((levels_ >> line & 1) != 0)) return;
  levels_ ^= 1U << line;
  system_ = &system;
  changes_.push_back({system.now() + delay_, line, level});
  if (!event_.pending()) system.schedule(event_, delay_);
}

void LineDelay::arrive() {
  const Cycle now = system_->now();
  while (!changes_.empty() && changes_.front().at <= now) {
    const Change change = changes_.front();
    changes_.pop_front();
    arrived_ ^= 1U << change.line;
    hart_.set_interrupt(change.line, change.level);
  }
  if (!changes_.empty() && !event_.pending()) {
    system_->schedule(event_, changes_.front().at - now);
  }
}

void LineDelay::reset(System& system) {
  changes_.clear();
  if (event_.pending()) system.cancel(event_);
  for (unsigned line = 0; line < 32; ++line) {
    if (arrived_ >> line & 1) hart_.set_interrupt(line, false);
  }
  levels_ = arrived_ = 0;
}

InterruptController::InterruptController(riscv::Hart& hart, std::uint32_t wait_states)
    : Peripheral(wait_states), hart_(hart), delay_(hart, kDelay) {
  const auto changed = [this](std::uint32_t, std::uint32_t) { update(); };
  enable_ = &add_register({.name = "ENABLE", .offset = 0x00}).on_write(changed);
  type_ = &add_register({.name = "TYPE", .offset = 0x04}).on_write(changed);
  add_register({.name = "EIP_STATUS",
                .offset = 0x08,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) { return pending(); });
  for (unsigned line = 0; line < 32; ++line) {
    priority_[line] = &add_register({.name = "PRI" + std::to_string(line),
                                     .offset = 0x0C + 4 * line,
                                     .fields = {{.width = 4}}})
                           .on_write(changed);
  }
  threshold_ =
      &add_register({.name = "THRESH", .offset = 0x8C, .fields = {{.width = 8}}}).on_write(changed);
  for (unsigned n = 0; n < software.size(); ++n) {
    Register& request = add_register(
        {.name = "FROM_CPU" + std::to_string(n), .offset = 0x90 + 4 * n, .fields = {{.width = 1}}});
    request.on_write([this, n, &request](std::uint32_t, std::uint32_t) {
      software[n].set(request.value() != 0);
    });
  }
  clear_ = &add_register({.name = "CLEAR", .offset = 0xA8});
  clear_->on_write([this](std::uint32_t written, std::uint32_t) { drop(written); });
}

void InterruptController::on_reset() {
  latched_ = claimed_ = taken_ = 0;
  for (Signal& signal : software) signal.set(false);
  update();
  delay_.reset(system());
}

void InterruptController::set_lines(std::uint32_t lines) {
  // An edge counts only while its line is enabled.
  const std::uint32_t edges = lines & ~lines_ & type_->value() & enable_->value();
  lines_ = lines;
  latched_ |= edges;
  claimed_ &= ~(edges & taken_);
  taken_ &= ~edges;
  update();
}

void InterruptController::update() {
  // A level line's latch follows it, so it stays if the line then becomes an edge line.
  const std::uint32_t type = type_->value();
  latched_ = (latched_ & type) | (lines_ & enable_->value() & ~type);
  // While a line is disabled, CLEAR drops its edge without a claim.
  latched_ &= ~(clear_->value() & ~enable_->value());
  claimed_ &= type;
  taken_ &= type;
  const std::uint32_t outputs = pending();
  const std::uint32_t changed = outputs ^ outputs_;
  outputs_ = outputs;
  for (unsigned line = 0; line < 32; ++line) {
    if (changed >> line & 1) delay_.set(system(), line, (outputs >> line & 1) != 0);
  }
}

std::uint32_t InterruptController::active() const {
  return latched_ & enable_->value() & ~kReserved;
}

std::uint32_t InterruptController::pending() const {
  std::uint32_t lines = active();
  for (unsigned line = 0; line < 32; ++line) {
    if (priority_[line]->value() < threshold_->value()) lines &= ~(1U << line);
  }
  return lines;
}

unsigned InterruptController::highest(std::uint32_t lines) const {
  unsigned best = 32;
  for (unsigned line = 0; line < 32; ++line) {
    if ((lines >> line & 1) == 0) continue;
    if (best == 32 || priority_[line]->value() > priority_[best]->value()) best = line;
  }
  return best;
}

unsigned InterruptController::take(std::uint32_t pending) {
  if ((pending & ~kReserved) == 0) {
    for (const unsigned line : {3U, 7U, 0U}) {
      if ((pending >> line & 1) != 0) return line;
    }
    return 4;
  }
  pending &= ~kReserved;
  const unsigned line = highest(pending);
  const std::uint32_t bit = 1U << line & type_->value();
  claimed_ |= bit;
  taken_ |= bit;
  return line;
}

std::uint32_t InterruptController::claim() {
  const std::uint32_t lines = active() & hart_.csr(kMie).value_or(0) & ~delegated(hart_);
  if (lines == 0) return 0;
  const unsigned line = highest(lines);
  const std::uint32_t bit = 1U << line & type_->value();
  claimed_ |= bit;
  taken_ &= ~bit;
  return line;
}

void InterruptController::complete(std::uint32_t line) {
  const std::uint32_t done = line < 32 ? claimed_ & 1U << line : 0U;
  claim();
  drop(done);
}

void InterruptController::drop(std::uint32_t lines) {
  lines &= claimed_;
  latched_ &= ~lines;
  claimed_ &= ~lines;
  taken_ &= ~lines;
  update();
}

Plic::Plic(riscv::Hart& hart, InterruptController& controller, std::uint32_t wait_states)
    : Peripheral(wait_states) {
  // The lines that can be written: all but the reserved ones.
  const std::vector<Field> lines = {{1, 2}, {5, 2}, {8, 24}};
  add_register({.name = "ENABLE", .offset = 0x00, .fields = lines});
  add_register({.name = "TYPE", .offset = 0x04, .fields = lines});
  add_register({.name = "CLEAR", .offset = 0x08, .fields = lines});
  add_register({.name = "EIP_STATUS",
                .offset = 0x0C,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}})
      .on_read([&](std::uint32_t) { return controller.pending() & ~delegated(hart); });
  for (unsigned line = 0; line < 32; ++line) {
    // The CPU's own interrupts have fixed priorities.
    const bool fixed = (kReserved >> line & 1) != 0;
    const std::uint32_t priority = line == 0 ? 1 : line == 3 ? 3 : line == 7 ? 2 : 0;
    add_register({.name = "PRI" + std::to_string(line),
                  .offset = 0x10 + 4 * line,
                  .reset = priority,
                  .fields = {{.width = 4,
                              .access = fixed ? FieldAccess::ReadOnly : FieldAccess::ReadWrite}}});
  }
  add_register({.name = "THRESH", .offset = 0x90, .fields = {{.width = 4}}});
  add_register({.name = "CLAIM", .offset = 0x94, .fields = {{.width = 32}}})
      .on_read([&](std::uint32_t) { return controller.claim(); })
      .on_write([&](std::uint32_t written, std::uint32_t) { controller.complete(written); });
}

}  // namespace fluffy::esp32c6
