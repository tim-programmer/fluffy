// SPDX-License-Identifier: Apache-2.0
#include "board/stm32h7_dmamux.hpp"

namespace fluffy {
namespace {

constexpr std::uint32_t kEnable = 1U << 16;  // SE of a channel, and GE of a generator.

}  // namespace

Stm32h7Dmamux::Stm32h7Dmamux(std::uint32_t wait_states) : Peripheral(wait_states) {
  for (unsigned n = 0; n < kChannels; ++n) {
    channels_[n] = &add_register({.name = "C" + std::to_string(n) + "CR",
                                  .offset = 4 * n,
                                  .fields = {{0, 7}, {8, 2}, {16, 8}, {24, 3}}});
    channels_[n]->on_write([this, n](std::uint32_t, std::uint32_t previous) {
      if (log && (channels_[n]->value() & ~previous & kEnable) != 0)
        log("DMAMUX1 channel " + std::to_string(n) + " synchronizes, which is not modelled");
      update(n);
    });
  }
  // What they flag never happens here.
  add_register({.name = "CSR", .offset = 0x80, .fields = {{0, 16, FieldAccess::ReadOnly}}});
  add_register({.name = "CFR", .offset = 0x84, .fields = {{0, 16, FieldAccess::WriteOnly}}});
  for (unsigned n = 0; n < 8; ++n) {
    Register& generator = add_register({.name = "RG" + std::to_string(n) + "CR",
                                        .offset = 0x100 + 4 * n,
                                        .fields = {{0, 3}, {8, 1}, {16, 8}}});
    generator.on_write([this, n, &generator](std::uint32_t, std::uint32_t previous) {
      if (log && (generator.value() & ~previous & kEnable) != 0)
        log("DMAMUX1 request generator " + std::to_string(n) + " is not modelled");
    });
  }
  add_register({.name = "RGSR", .offset = 0x140, .fields = {{0, 8, FieldAccess::ReadOnly}}});
  add_register({.name = "RGCFR", .offset = 0x144, .fields = {{0, 8, FieldAccess::WriteOnly}}});
}

void Stm32h7Dmamux::on_reset() {
  for (unsigned n = 0; n < kChannels; ++n) update(n);
}

void Stm32h7Dmamux::request(unsigned number, bool level) {
  if (number == 0 || number >= kRequests) return;
  requests_[number] = level;
  for (unsigned n = 0; n < kChannels; ++n) {
    if ((channels_[n]->value() & (kRequests - 1)) == number) update(n);
  }
}

void Stm32h7Dmamux::update(unsigned channel) {
  const bool level = requests_[channels_[channel]->value() & (kRequests - 1)];
  if (level == outputs_[channel]) return;
  outputs_[channel] = level;
  if (on_request) on_request(channel, level);
}

}  // namespace fluffy
