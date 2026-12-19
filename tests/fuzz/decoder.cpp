// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "core/thumb.hpp"

using namespace fluffy;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (size < 4) return 0;
  const unsigned first = data[0] | (unsigned{data[1]} << 8);
  const unsigned second = data[2] | (unsigned{data[3]} << 8);
  const auto check = [&](const auto& decode) {
    const Op op = decode(second);
    if (op.kind == OpKind::NotDecoded || op.kind >= OpKind::Breakpoint) std::abort();
    // The halfword after a narrow instruction cannot affect its decoding.
    if (!is_wide(first)) {
      const Op other = decode(second ^ 0xFFFF);
      if (op.kind != other.kind || op.a != other.a || op.b != other.b || op.c != other.c ||
          op.imm != other.imm)
        std::abort();
    }
  };
  check([&](unsigned tail) { return decode_v6m(first, tail); });
  for (unsigned flags = 0; flags < 8; ++flags) {
    check([&](unsigned tail) { return decode_v7m(first, tail, flags & 1, flags & 2, flags & 4); });
  }
  return 0;
}
