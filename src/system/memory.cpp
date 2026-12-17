// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

#include "system/device.hpp"

namespace fluffy {

static_assert(std::endian::native == std::endian::little, "big-endian hosts are not supported");

Memory::Memory(std::uint32_t size, Options options)
    : bytes_(size, options.fill),
      versions_((std::size_t{size} + DirectWindow::kPageSize - 1) / DirectWindow::kPageSize),
      options_(options) {
  if (size == 0 || size % 4 != 0) {
    throw std::invalid_argument("memory size must be a non-zero multiple of four");
  }
  if (!std::has_single_bit(options.banks) || options.banks > DirectWindow::kPageSize / 4) {
    throw std::invalid_argument("the number of banks must be a power of two, up to 256");
  }
  set_banks(options.banks);
}

DeviceResponse Memory::access(const BusRequest& request) {
  DeviceResponse response{.wait_states = options_.wait_states};
  const auto size = static_cast<std::size_t>(request.size);
  if (!contains(request.addr, size) || (request.write && !options_.writable)) {
    response.fault = true;
  } else if (request.write) {
    std::memcpy(bytes_.data() + request.addr, &request.data, size);
    touch(request.addr, size);
  } else {
    std::memcpy(&response.data, bytes_.data() + request.addr, size);
  }
  return response;
}

DirectWindow Memory::direct() {
  return {.data = bytes_.data(),
          .size = bytes_.size(),
          .writable = options_.writable,
          .wait_states = options_.wait_states,
          .versions = versions_.data()};
}

void Memory::touch(std::uint32_t offset, std::size_t size) {
  if (size == 0) return;
  const std::size_t last = (offset + size - 1) / DirectWindow::kPageSize;
  for (std::size_t page = offset / DirectWindow::kPageSize; page <= last; ++page) {
    ++versions_[page];
  }
}

bool Memory::debug_read(std::uint32_t offset, std::span<std::uint8_t> out) {
  if (!contains(offset, out.size())) return false;
  std::copy_n(bytes_.begin() + offset, out.size(), out.begin());
  return true;
}

bool Memory::debug_write(std::uint32_t offset, std::span<const std::uint8_t> in) {
  if (!contains(offset, in.size())) return false;
  std::copy(in.begin(), in.end(), bytes_.begin() + offset);
  touch(offset, in.size());
  return true;
}

}  // namespace fluffy
