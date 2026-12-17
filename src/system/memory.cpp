// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

#include "system/device.hpp"

namespace fluffy {

static_assert(std::endian::native == std::endian::little, "big-endian hosts are not supported");

Memory::Memory(std::uint32_t size, Options options)
    : bytes_(size, options.fill), options_(options) {
  if (size == 0 || size % 4 != 0) {
    throw std::invalid_argument("memory size must be a non-zero multiple of four");
  }
}

DeviceResponse Memory::access(const BusRequest& request) {
  DeviceResponse response{.wait_states = options_.wait_states};
  const auto size = static_cast<std::size_t>(request.size);
  if (!contains(request.addr, size) || (request.write && !options_.writable)) {
    response.fault = true;
  } else if (request.write) {
    std::memcpy(bytes_.data() + request.addr, &request.data, size);
  } else {
    std::memcpy(&response.data, bytes_.data() + request.addr, size);
  }
  return response;
}

bool Memory::debug_read(std::uint32_t offset, std::span<std::uint8_t> out) {
  if (!contains(offset, out.size())) return false;
  std::copy_n(bytes_.begin() + offset, out.size(), out.begin());
  return true;
}

bool Memory::debug_write(std::uint32_t offset, std::span<const std::uint8_t> in) {
  if (!contains(offset, in.size())) return false;
  std::copy(in.begin(), in.end(), bytes_.begin() + offset);
  return true;
}

}  // namespace fluffy
