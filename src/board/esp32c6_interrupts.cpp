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

void LineDelay::withdraw(unsigned line) {
  std::erase_if(changes_, [line](const Change& change) { return change.line == line; });
  levels_ &= ~(1U << line);
  if ((arrived_ >> line & 1) == 0) return;
  arrived_ ^= 1U << line;
  hart_.set_interrupt(line, false);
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
  const auto written = [this](std::uint32_t, std::uint32_t) { changed(own_); };
  own_.enable = &add_register({.name = "ENABLE", .offset = 0x00}).on_write(written);
  own_.type = &add_register({.name = "TYPE", .offset = 0x04}).on_write(written);
  add_register({.name = "EIP_STATUS",
                .offset = 0x08,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) {
        return settings_ == &own_ ? pending() : pending() & ~delegated(hart_);
      });
  for (unsigned line = 0; line < 32; ++line) {
    own_.priority[line] = &add_register({.name = "PRI" + std::to_string(line),
                                         .offset = 0x0C + 4 * line,
                                         .fields = {{.width = 4}}})
                               .on_write(written);
  }
  own_.threshold =
      &add_register({.name = "THRESH", .offset = 0x8C, .fields = {{.width = 8}}}).on_write(written);
  for (unsigned n = 0; n < software.size(); ++n) {
    Register& request = add_register(
        {.name = "FROM_CPU" + std::to_string(n), .offset = 0x90 + 4 * n, .fields = {{.width = 1}}});
    request.on_write([this, n, &request](std::uint32_t, std::uint32_t) {
      software[n].set(request.value() != 0);
    });
  }
  own_.clear = &add_register({.name = "CLEAR", .offset = 0xA8});
  own_.clear->on_write([this](std::uint32_t lines, std::uint32_t) { cleared(own_, lines); });
}

void InterruptController::select(const InterruptSettings* settings) {
  settings_ = settings != nullptr ? settings : &own_;
  update(true);
}

void InterruptController::changed(const InterruptSettings& settings) {
  if (settings_ == &settings) update(true);
}

void InterruptController::cleared(const InterruptSettings& settings, std::uint32_t lines) {
  if (settings_ == &settings) drop(lines);
}

void InterruptController::on_reset() {
  settings_ = &own_;
  latched_ = claimed_ = taken_ = 0;
  for (Signal& signal : software) signal.set(false);
  update();
  delay_.reset(system());
}

void InterruptController::set_lines(std::uint32_t lines) {
  // An edge counts only while its line is enabled.
  const std::uint32_t edges =
      lines & ~lines_ & settings_->type->value() & settings_->enable->value();
  lines_ = lines;
  latched_ |= edges;
  claimed_ &= ~(edges & taken_);
  taken_ &= ~edges;
  update();
}

void InterruptController::update(bool at_once) {
  // A level line's latch follows it, so it stays if the line then becomes an edge line.
  const std::uint32_t type = settings_->type->value();
  latched_ = (latched_ & type) | (lines_ & settings_->enable->value() & ~type);
  // While a line is disabled, CLEAR drops its edge without a claim.
  latched_ &= ~(settings_->clear->value() & ~settings_->enable->value());
  claimed_ &= type;
  taken_ &= type;
  const std::uint32_t outputs = pending();
  const std::uint32_t changed = outputs ^ outputs_;
  outputs_ = outputs;
  for (unsigned line = 0; line < 32; ++line) {
    const bool level = (outputs >> line & 1) != 0;
    if (at_once && !level && ((changed | ~allowed()) >> line & 1) != 0) {
      delay_.withdraw(line);  // Also if its source has just fallen, and that is on its way.
    } else if ((changed >> line & 1) != 0) {
      delay_.set(system(), line, level);
    }
  }
}

std::uint32_t InterruptController::active() const {
  return latched_ & settings_->enable->value() & ~kReserved;
}

std::uint32_t InterruptController::pending() const { return active() & allowed(); }

std::uint32_t InterruptController::allowed() const {
  std::uint32_t lines = settings_->enable->value();
  for (unsigned line = 0; line < 32; ++line) {
    if (settings_->priority[line]->value() < settings_->threshold->value()) lines &= ~(1U << line);
  }
  return lines;
}

unsigned InterruptController::highest(std::uint32_t lines) const {
  unsigned best = 32;
  for (unsigned line = 0; line < 32; ++line) {
    if ((lines >> line & 1) == 0) continue;
    if (best == 32 || settings_->priority[line]->value() > settings_->priority[best]->value())
      best = line;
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
  const std::uint32_t bit = 1U << line & settings_->type->value();
  claimed_ |= bit;
  taken_ |= bit;
  return line;
}

std::uint32_t InterruptController::claim() {
  const std::uint32_t lines = active() & hart_.csr(kMie).value_or(0) & ~delegated(hart_);
  if (lines == 0) return 0;
  const unsigned line = highest(lines);
  const std::uint32_t bit = 1U << line & settings_->type->value();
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
  const auto written = [this, &controller](std::uint32_t, std::uint32_t) {
    controller.changed(settings_);
  };
  settings_.enable =
      &add_register({.name = "ENABLE", .offset = 0x00, .fields = lines}).on_write(written);
  settings_.type =
      &add_register({.name = "TYPE", .offset = 0x04, .fields = lines}).on_write(written);
  settings_.clear = &add_register({.name = "CLEAR", .offset = 0x08, .fields = lines});
  settings_.clear->on_write([this, &controller](std::uint32_t value, std::uint32_t) {
    controller.cleared(settings_, value);
  });
  add_register({.name = "EIP_STATUS",
                .offset = 0x0C,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}})
      .on_read([&](std::uint32_t) { return controller.pending() & ~delegated(hart); });
  for (unsigned line = 0; line < 32; ++line) {
    // The CPU's own interrupts have fixed priorities.
    const bool fixed = (kReserved >> line & 1) != 0;
    const std::uint32_t priority = line == 0 ? 1 : line == 3 ? 3 : line == 7 ? 2 : 0;
    settings_.priority[line] =
        &add_register(
             {.name = "PRI" + std::to_string(line),
              .offset = 0x10 + 4 * line,
              .reset = priority,
              .fields = {{.width = 4,
                          .access = fixed ? FieldAccess::ReadOnly : FieldAccess::ReadWrite}}})
             .on_write(written);
  }
  settings_.threshold =
      &add_register({.name = "THRESH", .offset = 0x90, .fields = {{.width = 4}}}).on_write(written);
  add_register({.name = "CLAIM", .offset = 0x94, .fields = {{.width = 32}}})
      .on_read([&](std::uint32_t) { return controller.claim(); })
      .on_write([&](std::uint32_t line, std::uint32_t) { controller.complete(line); });
  Register& conf = add_register({.name = "CONF", .offset = 0x3FC, .fields = {{0, 1}, {16, 1}}});
  conf.on_write([this, &controller, &conf](std::uint32_t, std::uint32_t) {
    controller.select((conf.value() & 1) != 0 ? &settings_ : nullptr);
  });
  add_register({.name = "UCONF", .offset = 0x7FC, .fields = {{0, 1}, {16, 1}}});
}

}  // namespace fluffy::esp32c6
