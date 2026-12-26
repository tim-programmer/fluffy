// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "core/bus.hpp"

namespace fluffy {

// The memory protection unit, with eight regions, or 16 on some Cortex-M7s. It only answers
// questions. The core decides when to ask, since the system registers, vector fetches and (usually)
// HardFault are exempt.
//
// Armv6-M's regions (PMSAv6) are powers of two of at least 256 bytes, each split into eight
// subregions. Armv7-M's (PMSAv7) differ only in allowing regions of 32 bytes (without
// subregions below 256), in keeping the TEX bits, and in having aliases of RBAR and RASR.
// Armv8-M's (PMSAv8) run from a base to a limit, both multiples of 32 bytes, with memory
// attributes in MAIR0 and MAIR1. An address in more than one of them is never allowed.
class Mpu {
 public:
  enum class Pmsa : std::uint8_t { V6, V7, V8 };
  static constexpr unsigned kMaxRegions = 16;
  // `regions` is 8 or 16.
  explicit Mpu(Pmsa pmsa = Pmsa::V6, unsigned regions = 8)
      : pmsa_(pmsa), count_(static_cast<std::uint8_t>(regions)) {
    invalidate_allowed();
  }

  // Permissions never change within this many bytes, so one answer covers them all.
  static constexpr std::uint32_t kGranule = 32;

  enum class Access : std::uint8_t { Read, Write, Execute };

  void reset() { *this = Mpu{pmsa_, count_}; }
  // The size of the register block, from MPU_TYPE.
  [[nodiscard]] std::uint32_t register_bytes() const {
    switch (pmsa_) {
      case Pmsa::V6:
        return 0x14;
      case Pmsa::V7:
        return 0x2C;
      case Pmsa::V8:
        return 0x38;
    }
    return 0;
  }

  [[nodiscard]] bool enabled() const { return (control_ & 1) != 0; }
  // Whether it also applies to HardFault and NMI handlers.
  [[nodiscard]] bool covers_faults() const { return (control_ & 2) != 0; }

  // Only for use while enabled.
  [[nodiscard]] bool permits(Addr addr, Access access, bool privileged) {
    // Keep recent permitted granules separately for each access and
    // privilege. Instructions, stack and array accesses often alternate.
    const Addr granule = addr / kGranule;
    auto& entries = allowed_[(static_cast<std::size_t>(access) * 2) + (privileged ? 1 : 0)];
    Addr& known = entries[granule % entries.size()];
    if (known == granule) return true;
    if (!check(addr, access, privileged)) return false;
    known = granule;
    return true;
  }

  // Addresses next to each other that have the same answer.
  struct Span {
    Addr first = 1;  // Holds nothing, as it is.
    Addr last = 0;
    bool allowed = false;

    [[nodiscard]] bool holds(Addr addr) const { return addr >= first && addr <= last; }
  };
  // As permits(), for all of the addresses around `addr` with its answer. The last few are kept.
  [[nodiscard]] const Span& span(Addr addr, Access access, bool privileged) {
    auto& kept = spans_[(static_cast<std::size_t>(access) * 2) + (privileged ? 1 : 0)];
    for (Span& span : kept.spans) {
      if (span.holds(addr)) return span;
    }
    Span& span = kept.spans[kept.next];
    kept.next = (kept.next + 1) % kept.spans.size();
    return span = find_span(addr, access, privileged);
  }

  // For Armv8-M's TT: the one enabled region that holds `addr`, or -1 if there is none, or
  // -2 if there is more than one.
  [[nodiscard]] int region_of(Addr addr) const {
    int found = -1;
    for (unsigned i = 0; i < count_; ++i) {
      if (holds_v8(regions_[i], addr)) found = found == -1 ? static_cast<int>(i) : -2;
    }
    return found;
  }
  // Whether an access is allowed, without remembering the answer. For TT.
  [[nodiscard]] bool allows(Addr addr, Access access, bool privileged) const {
    return check(addr, access, privileged);
  }

  // For PMSAv7: TEX, S, C and B of the region that decides about `addr`, as RASR has them from bit
  // 16, or -1 if it is the default memory map.
  [[nodiscard]] int memory_type(Addr addr) const {
    if (!enabled()) return -1;
    const Region* const region = deciding(addr);
    return region == nullptr ? -1 : static_cast<int>(region->attributes >> 16 & 0x3F);
  }

  // Registers, by offset from MPU_TYPE.
  [[nodiscard]] std::uint32_t read(std::uint32_t offset) const {
    if (pmsa_ == Pmsa::V8) return read_v8(offset);
    if (pmsa_ == Pmsa::V7 && offset >= 0x14) offset = (offset & 4) != 0 ? 0xC : 0x10;  // The aliases.
    switch (offset) {
      case 0x0:
        return std::uint32_t{count_} << 8;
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
    invalidate_allowed();
    if (pmsa_ == Pmsa::V8) {
      write_v8(offset, value);
      return;
    }
    const bool v7 = pmsa_ == Pmsa::V7;
    if (v7 && offset >= 0x14) offset = (offset & 4) != 0 ? 0xC : 0x10;
    switch (offset) {
      case 0x4:
        control_ = value & 7;
        break;
      case 0x8:
        number_ = value & (count_ - 1U);
        break;
      case 0xC:
        if ((value & 0x10) != 0) number_ = value & (count_ - 1U);
        regions_[number_].base = value & (v7 ? ~0x1FU : ~0xFFU);
        break;
      case 0x10:
        regions_[number_].attributes = value & (v7 ? 0x173F'FF3F : 0x1707'FF3F);
        break;
      default:
        break;
    }
  }

 private:
  static constexpr Addr kNothing = ~Addr{0};  // Not the number of any granule.
  static constexpr unsigned kCacheEntries = 64;

  void invalidate_allowed() {
    for (auto& entries : allowed_) entries.fill(kNothing);
    spans_ = {};
  }

  // For PMSAv8, `base` is RBAR and `attributes` is RLAR.
  struct Region {
    Addr base = 0;
    std::uint32_t attributes = 0;
  };

  static bool holds_v8(const Region& region, Addr addr) {
    return (region.attributes & 1) != 0 && (addr & ~0x1FU) >= (region.base & ~0x1FU) &&
           (addr & ~0x1FU) <= (region.attributes & ~0x1FU);
  }

  // The region RBAR_An or RLAR_An reaches, for n from 0 (RBAR and RLAR) to 3.
  // RBAR and RLAR are region RNR's. Their aliases An are region n of RNR's group of four,
  // as measured on an MCXN947.
  [[nodiscard]] unsigned alias_v8(std::uint32_t offset) const {
    const unsigned n = (offset - 0xC) / 8;
    return n == 0 ? number_ : ((number_ & ~3U) + n) & (count_ - 1U);
  }

  [[nodiscard]] std::uint32_t read_v8(std::uint32_t offset) const {
    switch (offset) {
      case 0x0:
        return std::uint32_t{count_} << 8;
      case 0x4:
        return control_;
      case 0x8:
        return number_;
      case 0x30:
        return mair_[0];
      case 0x34:
        return mair_[1];
      default:
        if (offset >= 0xC && offset < 0x2C) {
          // RBAR and its aliases are at 0xC, 0x14, 0x1C and 0x24; RLAR and its at 0x10 to 0x28.
          const Region& region = regions_[alias_v8(offset)];
          return (offset & 4) != 0 ? region.base : region.attributes;
        }
        return 0;
    }
  }
  void write_v8(std::uint32_t offset, std::uint32_t value) {
    switch (offset) {
      case 0x4:
        control_ = value & 7;
        break;
      case 0x8:
        number_ = value & (count_ - 1U);
        break;
      case 0x30:
        mair_[0] = value;
        break;
      case 0x34:
        mair_[1] = value;
        break;
      default:
        if (offset >= 0xC && offset < 0x2C) {
          Region& region = regions_[alias_v8(offset)];
          if ((offset & 4) != 0) {
            region.base = value;
          } else {
            region.attributes = value & 0xFFFF'FFEFU;
          }
        }
        break;
    }
  }

  // Whether permission bits AP allow an access, as PMSAv8 has them.
  static bool allowed_v8(std::uint32_t ap, Access access, bool privileged) {
    if ((ap & 1) == 0 && !privileged) return false;  // Privileged only.
    return access != Access::Write || (ap & 2) == 0;  // Read-only.
  }

  // Before Armv8-M: the highest numbered region that has `addr`, if any does.
  [[nodiscard]] const Region* deciding(Addr addr) const {
    for (unsigned i = count_; i-- > 0;) {
      const Region& region = regions_[i];
      const std::uint32_t bits = region.attributes;
      if ((bits & 1) == 0) continue;
      const std::uint32_t log2 = region_log2(region);
      if (((std::uint64_t{addr} ^ region.base) >> log2) != 0) continue;
      const std::uint32_t subregion = addr >> (log2 - 3) & 7;
      if (log2 >= 8 && (bits >> (8 + subregion) & 1) != 0) continue;
      return &region;
    }
    return nullptr;
  }

  [[nodiscard]] bool check(Addr addr, Access access, bool privileged) const {
    if (pmsa_ == Pmsa::V8) {
      const int number = region_of(addr);
      if (number == -2) return false;
      if (number == -1) return privileged && (control_ & 4) != 0;
      const std::uint32_t rbar = regions_[static_cast<unsigned>(number)].base;
      if (access == Access::Execute && (rbar & 1) != 0) return false;
      return allowed_v8(rbar >> 1 & 3, access, privileged);
    }
    if (const Region* const region = deciding(addr)) {
      const std::uint32_t bits = region->attributes;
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

  // Permissions change only where a region or one of its subregions starts or ends.
  [[nodiscard]] Span find_span(Addr addr, Access access, bool privileged) const {
    std::array<std::uint64_t, kMaxRegions * 9 + 2> edges;
    std::size_t count = 0;
    edges[count++] = 0;
    edges[count++] = std::uint64_t{1} << 32;
    for (unsigned n = 0; n < count_; ++n) {
      const Region& region = regions_[n];
      if ((region.attributes & 1) == 0) continue;
      if (pmsa_ == Pmsa::V8) {
        edges[count++] = region.base & ~0x1FU;
        edges[count++] = std::uint64_t{region.attributes | 0x1F} + 1;
        continue;
      }
      const std::uint32_t log2 = region_log2(region);
      const std::uint64_t base = std::uint64_t{region.base} >> log2 << log2;
      const unsigned parts = log2 >= 8 ? 8 : 1;
      for (unsigned i = 0; i <= parts; ++i)
        edges[count++] = base + ((std::uint64_t{1} << log2) / parts * i);
    }
    const auto end = edges.begin() + static_cast<std::ptrdiff_t>(count);
    std::sort(edges.begin(), end);
    auto above = std::upper_bound(edges.begin(), end, std::uint64_t{addr});
    auto below = above - 1;
    const bool allowed = check(addr, access, privileged);
    while (*above >> 32 == 0 && check(static_cast<Addr>(*above), access, privileged) == allowed)
      ++above;
    while (*below != 0 && check(static_cast<Addr>(*below - 1), access, privileged) == allowed)
      --below;
    return {static_cast<Addr>(*below), static_cast<Addr>(*above - 1), allowed};
  }

  // Smaller sizes than allowed are treated as the smallest.
  [[nodiscard]] std::uint32_t region_log2(const Region& region) const {
    return std::max((region.attributes >> 1 & 0x1F) + 1, pmsa_ == Pmsa::V7 ? 5U : 8U);
  }

  Pmsa pmsa_ = Pmsa::V6;
  std::uint8_t count_ = 8;  // Regions.
  std::uint32_t control_ = 0;
  std::uint32_t number_ = 0;
  std::array<Region, kMaxRegions> regions_{};
  std::array<std::uint32_t, 2> mair_{};
  std::array<std::array<Addr, kCacheEntries>, 6> allowed_{};
  struct Spans {
    std::array<Span, 4> spans{};
    std::size_t next = 0;
  };
  std::array<Spans, 6> spans_{};  // As allowed_.
};

}  // namespace fluffy
