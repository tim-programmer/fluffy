// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstdint>

namespace fluffy {

struct Shifted {
  std::uint32_t value;
  bool carry;
};

// Shift_C, for an amount from 0 to 255. Type 4 is RRX.
inline Shifted shift_c(std::uint32_t value, unsigned type, std::uint32_t amount, bool carry) {
  if (amount == 0 && type != 4) return {value, carry};
  switch (type) {
    case 0:
      if (amount < 32) return {value << amount, (value >> (32 - amount) & 1) != 0};
      return {0, amount == 32 && (value & 1) != 0};
    case 1:
      if (amount < 32) return {value >> amount, (value >> (amount - 1) & 1) != 0};
      return {0, amount == 32 && (value >> 31) != 0};
    case 2: {
      const auto s = static_cast<std::int32_t>(value);
      if (amount < 32) {
        return {static_cast<std::uint32_t>(s >> amount), (value >> (amount - 1) & 1) != 0};
      }
      return {static_cast<std::uint32_t>(s >> 31), (value >> 31) != 0};
    }
    case 3: {
      const std::uint32_t rotated = std::rotr(value, static_cast<int>(amount % 32));
      return {rotated, (rotated >> 31) != 0};
    }
    default:
      return {(carry ? 0x8000'0000U : 0U) | value >> 1, (value & 1) != 0};
  }
}

}  // namespace fluffy
