// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

#include "system/device.hpp"

namespace fluffy {

static_assert(std::endian::native == std::endian::little, "big-endian hosts are not supported");

namespace {

std::size_t checked(std::size_t size, std::size_t banks) {
  if (size == 0 || size % 4 != 0 || size > (std::uint64_t{1} << 32)) {
    throw std::invalid_argument("memory size must be a non-zero multiple of four");
  }
  if (!std::has_single_bit(banks) || banks > DirectWindow::kPageSize / 4) {
    throw std::invalid_argument("the number of banks must be a power of two, up to 256");
  }
  return size;
}

}  // namespace

Memory::Memory(std::uint32_t size, Options options)
    : owned_(checked(size, options.banks), options.fill),
      data_(owned_.data()),
      size_(owned_.size()),
      versions_((size_ + DirectWindow::kPageSize - 1) / DirectWindow::kPageSize),
      options_(options) {
  set_banks(options.banks);
}

Memory::Memory(std::span<std::uint8_t> host, Options options)
    : data_(host.data()),
      size_(checked(host.size(), options.banks)),
      versions_((size_ + DirectWindow::kPageSize - 1) / DirectWindow::kPageSize),
      options_(options) {
  if (data_ == nullptr) throw std::invalid_argument("host memory is missing");
  set_banks(options.banks);
}

DeviceResponse Memory::access(const BusRequest& request) {
  DeviceResponse response{.wait_states = options_.wait_states};
  const auto size = static_cast<std::size_t>(request.size);
  if (!contains(request.addr, size) || (request.write && !options_.writable)) {
    response.fault = true;
  } else if (request.write) {
    std::memcpy(data_ + request.addr, &request.data, size);
    touch(request.addr, size);
  } else {
    std::memcpy(&response.data, data_ + request.addr, size);
  }
  return response;
}

DirectWindow Memory::direct() {
  return {.data = data_,
          .size = size_,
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
  std::copy_n(data_ + offset, out.size(), out.begin());
  return true;
}

bool Memory::debug_write(std::uint32_t offset, std::span<const std::uint8_t> in) {
  if (!contains(offset, in.size())) return false;
  std::copy(in.begin(), in.end(), data_ + offset);
  touch(offset, in.size());
  return true;
}

}  // namespace fluffy
