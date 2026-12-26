// SPDX-License-Identifier: Apache-2.0
#include "core/config.hpp"

#include <bit>

namespace fluffy {

std::string_view validate(const CoreConfig& config) noexcept {
  const bool m0plus = config.type == CoreType::CortexM0Plus;
  const bool m4 = config.type == CoreType::CortexM4;
  const bool m7 = config.type == CoreType::CortexM7;
  const bool m33 = config.type == CoreType::CortexM33;

  if (m0plus && config.fpu) return "Cortex-M0+ has no FPU";
  if (m0plus && config.dsp) return "Cortex-M0+ has no DSP extension";
  if (m4 && !config.dsp) return "Cortex-M4 always has the DSP extension";
  if (m7 && !config.dsp) return "Cortex-M7 always has the DSP extension";
  if (!m33 && config.trustzone) return "TrustZone requires Cortex-M33";
  if (!m33 && config.coprocessors) return "the coprocessor interface requires Cortex-M33";
  if (!m33 && config.custom_instructions) return "custom instructions require Cortex-M33";
  if ((config.custom_instructions & ~config.coprocessors) != 0) {
    return "custom instructions use coprocessor numbers the core has";
  }
  if (m0plus && config.irq_count > 32) return "Cortex-M0+ supports at most 32 interrupts";
  if (m4 && config.irq_count > 240) return "Cortex-M4 supports at most 240 interrupts";
  if (m7 && config.irq_count > 240) return "Cortex-M7 supports at most 240 interrupts";
  if (m33 && config.irq_count > 480) return "Cortex-M33 supports at most 480 interrupts";
  if (m0plus && config.priority_bits != 0 && config.priority_bits != 2) {
    return "Cortex-M0+ has 2 priority bits";
  }
  if (!m0plus && config.priority_bits != 0 &&
      (config.priority_bits < 3 || config.priority_bits > 8)) {
    return "priorities must have 3 to 8 bits";
  }
  if (config.mpu_regions != 8 && !(m7 && config.mpu && config.mpu_regions == 16)) {
    return "an MPU has 8 regions, or 16 on a Cortex-M7";
  }
  if (!m7 && (config.instruction_cache != 0 || config.data_cache != 0)) {
    return "caches require Cortex-M7";
  }
  for (const std::uint32_t size : {config.instruction_cache, config.data_cache}) {
    if (size != 0 && (!std::has_single_bit(size) || size < 0x1000 || size > 0x1'0000)) {
      return "a cache has 4, 8, 16, 32 or 64 KB";
    }
  }
  if (!m7 && config.flash_wait_states >= 0) return "flash-wait-states requires Cortex-M7";
  if (!m7 && config.bus_divider != 1) return "bus-divider requires Cortex-M7";
  if (config.bus_divider != 1 && config.bus_divider != 2) return "bus-divider is 1 or 2";
  if (!m4 && config.bitband) return "bit-banding requires Cortex-M4";
  if (!m0plus && !config.unprivileged) return "only Cortex-M0+ can omit unprivileged mode";
  if (!m0plus && !config.vtor) return "only Cortex-M0+ can omit VTOR";
  if (config.vector_table % 256 != 0) return "the vector table must be aligned to 256 bytes";
  if (!m0plus && config.slow_multiplier) return "the 32-cycle multiplier requires Cortex-M0+";
  if (!m0plus && config.io_port_size != 0) return "the I/O port requires Cortex-M0+";
  return {};
}

unsigned priority_bits(const CoreConfig& config) noexcept {
  if (config.priority_bits != 0) return config.priority_bits;
  return config.type == CoreType::CortexM0Plus ? 2 : 4;
}

}  // namespace fluffy
