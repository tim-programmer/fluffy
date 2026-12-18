// SPDX-License-Identifier: Apache-2.0
#include "board/core_control.hpp"

#include <string>
#include <utility>

namespace fluffy {

CoreControl::CoreControl(std::vector<Core> cores, unsigned irq, std::uint32_t wait_states)
    : Peripheral(wait_states), cores_(std::move(cores)), irq_(irq) {
  const auto count = static_cast<std::uint32_t>(cores_.size());
  const std::vector<Field> one_per_core{{.width = count, .access = FieldAccess::WriteOneToSet}};
  add_register(
      {.name = "ID", .offset = 0x00, .fields = {{.width = 8, .access = FieldAccess::ReadOnly}}})
      .on_read([this](std::uint32_t) { return request().master; });
  add_register({.name = "COUNT",
                .offset = 0x04,
                .reset = count,
                .fields = {{.width = 8, .access = FieldAccess::ReadOnly}}});
  pending_ = &add_register({.name = "PENDING", .offset = 0x08, .fields = one_per_core});
  pending_->on_write([this](std::uint32_t written, std::uint32_t) { raise(written, true); });
  add_register({.name = "CLEAR",
                .offset = 0x0C,
                .fields = {{.width = count, .access = FieldAccess::WriteOnly}}})
      .on_write([this](std::uint32_t written, std::uint32_t) {
        pending_->set(pending_->value() & ~written);
        raise(written, false);
      });
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::string suffix = std::to_string(i);
    vectors_.push_back(&add_register({.name = "VECTORS" + suffix, .offset = 0x20 + 8 * i}));
    run_.push_back(&add_register({.name = "RUN" + suffix,
                                  .offset = 0x24 + 8 * i,
                                  .reset = i == 0 ? 1U : 0U,
                                  .fields = {{}}}));
    run_[i]->on_write([this, i](std::uint32_t written, std::uint32_t) {
      if ((request().addr & 3) != 0) return;
      system().hold(cores_[i].port);
      if ((written & 1) == 0) return;
      cores_[i].cpu->set_reset_vectors(vectors_[i]->value() & ~0x7FU);
      system().release(cores_[i].port);
    });
  }
}

void CoreControl::raise(std::uint32_t mask, bool level) {
  for (std::size_t i = 0; i < cores_.size(); ++i) {
    if ((mask >> i & 1) != 0) cores_[i].cpu->set_irq(irq_, level, system().now());
  }
}

void CoreControl::restart(Addr vectors) {
  const std::vector<Addr> per_core(cores_.size(), vectors);
  restart(per_core);
}

void CoreControl::restart(std::span<const Addr> vectors) {
  raise(~0U, false);
  reset();
  for (std::size_t i = 0; i < cores_.size(); ++i) {
    const Addr v = i < vectors.size() ? vectors[i] : 0;
    vectors_[i]->set(v);
    system().hold(cores_[i].port);
    cores_[i].cpu->set_reset_vectors(v);
  }
  system().release(cores_.front().port);
}

}  // namespace fluffy
