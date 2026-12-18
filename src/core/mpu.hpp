// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "core/bus.hpp"

namespace fluffy {

// The Armv6-M memory protection unit: eight regions of at least 256 bytes, each split into
// eight subregions. It only answers questions. The core decides when to ask, since the
// system registers, vector fetches and (usually) HardFault are exempt.
//
// The Armv7-M one differs only in allowing regions of 32 bytes (without subregions below
// 256), in keeping the TEX bits, and in having aliases of RBAR and RASR.
class MpuV6 {
 public:
  explicit MpuV6(bool armv7 = false) : armv7_(armv7) {}

  // Permissions never change within this many bytes, so one answer covers them all.
  static constexpr std::uint32_t kGranule = 32;

  enum class Access : std::uint8_t { Read, Write, Execute };

  void reset() { *this = MpuV6{armv7_}; }
  // The size of the register block, from MPU_TYPE.
  [[nodiscard]] std::uint32_t register_bytes() const { return armv7_ ? 0x2C : 0x14; }

  [[nodiscard]] bool enabled() const { return (control_ & 1) != 0; }
  // Whether it also applies to HardFault and NMI handlers.
  [[nodiscard]] bool covers_faults() const { return (control_ & 2) != 0; }

  // Only for use while enabled.
  [[nodiscard]] bool permits(Addr addr, Access access, bool privileged) {
    // Remembers the last granule allowed for each kind of access.
    Addr& known = allowed_[(static_cast<std::size_t>(access) * 2) + (privileged ? 1 : 0)];
    const Addr granule = addr / kGranule;
    if (known == granule) return true;
    if (!check(addr, access, privileged)) return false;
    known = granule;
    return true;
  }

  // Registers, by offset from MPU_TYPE.
  [[nodiscard]] std::uint32_t read(std::uint32_t offset) const {
    if (armv7_ && offset >= 0x14) offset = 0xC + (offset & 4);  // The aliases.
    switch (offset) {
      case 0x0:
        return 8U << 8;
      case 0x4:
        return control_;
      case 0x8:
        return number_;
      case 0xC:
        return regions_[number_].base | number_;
      case 0x10:
        return regions_[number_].attributes;
      default:
        return 0;
    }
  }
  void write(std::uint32_t offset, std::uint32_t value) {
    allowed_.fill(kNothing);
    if (armv7_ && offset >= 0x14) offset = 0xC + (offset & 4);
    switch (offset) {
      case 0x4:
        control_ = value & 7;
        break;
      case 0x8:
        number_ = value & 7;
        break;
      case 0xC:
        if ((value & 0x10) != 0) number_ = value & 7;
        regions_[number_].base = value & (armv7_ ? ~0x1FU : ~0xFFU);
        break;
      case 0x10:
        regions_[number_].attributes = value & (armv7_ ? 0x173F'FF3F : 0x1707'FF3F);
        break;
      default:
        break;
    }
  }

 private:
  static constexpr Addr kNothing = ~Addr{0};  // Not the number of any granule.

  struct Region {
    Addr base = 0;
    std::uint32_t attributes = 0;
  };

  // The highest numbered region that matches decides.
  [[nodiscard]] bool check(Addr addr, Access access, bool privileged) const {
    for (auto region = regions_.rbegin(); region != regions_.rend(); ++region) {
      const std::uint32_t bits = region->attributes;
      if ((bits & 1) == 0) continue;
      // Smaller sizes than allowed are treated as the smallest.
      const std::uint32_t log2 = std::max((bits >> 1 & 0x1F) + 1, armv7_ ? 5U : 8U);
      if (((std::uint64_t{addr} ^ region->base) >> log2) != 0) continue;
      const std::uint32_t subregion = addr >> (log2 - 3) & 7;
      if (log2 >= 8 && (bits >> (8 + subregion) & 1) != 0) continue;

      const std::uint32_t permission = bits >> 24 & 7;
      if (access == Access::Execute && (bits >> 28 & 1) != 0) return false;
      if (access == Access::Write)
        return permission == 3 || (privileged && (permission == 1 || permission == 2));
      return privileged ? permission != 0 && permission != 4
                        : permission == 2 || permission == 3 || permission >= 6;
    }
    // With no region, privileged code may fall back to the default memory map.
    return privileged && (control_ & 4) != 0;
  }

  bool armv7_ = false;
  std::uint32_t control_ = 0;
  std::uint32_t number_ = 0;
  std::array<Region, 8> regions_{};
  std::array<Addr, 6> allowed_{kNothing, kNothing, kNothing, kNothing, kNothing, kNothing};
};

}  // namespace fluffy
