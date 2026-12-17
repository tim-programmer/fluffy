// SPDX-License-Identifier: Apache-2.0
#include "core/config.hpp"

namespace fluffy {

std::string_view validate(const CoreConfig& config) noexcept {
  const bool m0plus = config.type == CoreType::CortexM0Plus;
  const bool m4 = config.type == CoreType::CortexM4;
  const bool m33 = config.type == CoreType::CortexM33;

  if (m0plus && config.fpu) return "Cortex-M0+ has no FPU";
  if (m0plus && config.dsp) return "Cortex-M0+ has no DSP extension";
  if (m4 && !config.dsp) return "Cortex-M4 always has the DSP extension";
  if (!m33 && config.trustzone) return "TrustZone requires Cortex-M33";
  if (!m33 && config.coprocessors) return "the coprocessor interface requires Cortex-M33";
  if (!m33 && config.custom_instructions) return "custom instructions require Cortex-M33";
  if (m0plus && config.irq_count > 32) return "Cortex-M0+ supports at most 32 interrupts";
  if (!m0plus && !config.unprivileged) return "only Cortex-M0+ can omit unprivileged mode";
  if (!m0plus && !config.vtor) return "only Cortex-M0+ can omit VTOR";
  if (config.vector_table % 256 != 0) return "the vector table must be aligned to 256 bytes";
  if (!m0plus && config.slow_multiplier) return "the 32-cycle multiplier requires Cortex-M0+";
  if (!m0plus && config.io_port_size != 0) return "the I/O port requires Cortex-M0+";
  return {};
}

}  // namespace fluffy
