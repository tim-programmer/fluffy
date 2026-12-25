// SPDX-License-Identifier: Apache-2.0
#include "system/peripheral.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace fluffy {
namespace {

constexpr std::uint32_t low_bits(unsigned count) {
  return count >= 32 ? ~std::uint32_t{0} : (std::uint32_t{1} << count) - 1;
}

constexpr std::uint32_t bytes(AccessSize size) { return static_cast<std::uint32_t>(size); }

}  // namespace

Register::Register(RegisterSpec spec) : spec_(std::move(spec)), value_(spec_.reset) {
  const unsigned bits = bytes(spec_.size) * 8;
  if (spec_.offset % bytes(spec_.size) != 0) {
    throw std::invalid_argument(spec_.name + ": register is not aligned to its size");
  }
  if ((spec_.reset & ~low_bits(bits)) != 0) {
    throw std::invalid_argument(spec_.name + ": reset value does not fit");
  }
  if (spec_.fields.empty()) read_write_ = low_bits(bits);
  std::uint32_t used = 0;
  for (const Field& field : spec_.fields) {
    if (field.width == 0 || field.width > bits || field.lsb > bits - field.width) {
      throw std::invalid_argument(spec_.name + ": field does not fit");
    }
    const std::uint32_t mask = low_bits(field.width) << field.lsb;
    if ((used & mask) != 0) throw std::invalid_argument(spec_.name + ": fields overlap");
    used |= mask;
    switch (field.access) {
      case FieldAccess::ReadWrite:
        read_write_ |= mask;
        break;
      case FieldAccess::ReadOnly:
        break;
      case FieldAccess::WriteOnly:
        read_write_ |= mask;
        write_only_ |= mask;
        break;
      case FieldAccess::WriteOneToClear:
        one_to_clear_ |= mask;
        break;
      case FieldAccess::WriteOneToSet:
        one_to_set_ |= mask;
        break;
      case FieldAccess::ReadToClear:
        read_to_clear_ |= mask;
        break;
    }
  }
}

Register& Register::on_read(ReadHandler handler) {
  read_handler_ = std::move(handler);
  return *this;
}

Register& Register::on_write(WriteHandler handler) {
  write_handler_ = std::move(handler);
  return *this;
}

std::uint32_t Register::read(std::uint32_t lanes) {
  const std::uint32_t result = read_handler_ ? read_handler_(value_) : value_;
  value_ &= ~(read_to_clear_ & lanes);
  return result & ~write_only_ & lanes;
}

void Register::write(std::uint32_t data, std::uint32_t lanes) {
  data &= lanes;
  const std::uint32_t previous = value_;
  const std::uint32_t replaced = read_write_ & lanes;
  value_ = (value_ & ~replaced) | (data & replaced);
  value_ &= ~(data & one_to_clear_);
  value_ |= data & one_to_set_;
  if (write_handler_) write_handler_(data, previous);
}

Register& Peripheral::add_register(RegisterSpec spec) {
  auto added = std::make_unique<Register>(std::move(spec));
  const std::uint64_t offset = added->spec().offset;
  const auto next = std::find_if(registers_.begin(), registers_.end(),
                                 [&](const auto& r) { return r->spec().offset >= offset; });
  const auto end = [](const Register& r) {
    return std::uint64_t{r.spec().offset} + bytes(r.spec().size);
  };
  if ((next != registers_.end() && end(*added) > (*next)->spec().offset) ||
      (next != registers_.begin() && end(**std::prev(next)) > offset)) {
    throw std::invalid_argument(added->spec().name + ": register overlaps another");
  }
  return **registers_.insert(next, std::move(added));
}

Register* Peripheral::find_register(std::string_view name) {
  const auto found = std::find_if(registers_.begin(), registers_.end(),
                                  [&](const auto& r) { return r->spec().name == name; });
  return found == registers_.end() ? nullptr : found->get();
}

DeviceResponse Peripheral::access(const BusRequest& request) {
  const BusRequest previous_request = request_;
  struct Restore {
    BusRequest& slot;
    BusRequest saved;
    ~Restore() { slot = saved; }
  };
  const Restore restore{request_, previous_request};
  request_ = request;
  DeviceResponse response{.wait_states = request.write ? write_wait_states_ : wait_states_};
  if (silent_) return response;
  const auto next =
      std::upper_bound(registers_.begin(), registers_.end(), request.addr,
                       [](std::uint32_t addr, const auto& r) { return addr < r->spec().offset; });
  const auto crosses_next = [&]() {
    return next != registers_.end() &&
           std::uint64_t{request.addr} + bytes(request.size) > (*next)->spec().offset;
  };
  if (next == registers_.begin()) {
    if (crosses_next()) {
      response.fault = true;
      return response;
    }
    return miss(request, response);
  }
  Register& target = **std::prev(next);
  const RegisterSpec& spec = target.spec();
  const std::uint32_t byte = request.addr - spec.offset;
  if (byte >= bytes(spec.size)) {
    if (crosses_next()) {
      response.fault = true;
      return response;
    }
    return miss(request, response);
  }
  response.fault = true;
  if (std::uint64_t{byte} + bytes(request.size) > bytes(spec.size)) return response;
  if (spec.privileged_only && !request.privileged) return response;
  if (spec.secure_only && !request.secure) return response;

  response.fault = false;
  const unsigned shift = byte * 8;
  const std::uint32_t lanes = low_bits(bytes(request.size) * 8) << shift;
  if (request.write) {
    target.write(request.data << shift, lanes);
  } else {
    response.data = target.read(lanes) >> shift;
  }
  response.wait_states += std::exchange(more_waits_, 0);
  return response;
}

DeviceResponse Peripheral::miss(const BusRequest& request, DeviceResponse response) {
  const std::size_t size = bytes(request.size);
  if (unmodelled_ == Unmodelled::Storage && request.addr + size <= storage_.size()) {
    if (request.write) {
      std::memcpy(storage_.data() + request.addr, &request.data, size);
    } else {
      std::memcpy(&response.data, storage_.data() + request.addr, size);
    }
    return response;
  }
  response.unmodelled = true;
  response.fault = unmodelled_ != Unmodelled::Warn;
  return response;
}

void Peripheral::set_unmodelled(Unmodelled policy, std::uint32_t span) {
  unmodelled_ = policy;
  storage_.assign(policy == Unmodelled::Storage ? span : 0, 0);
}

void Peripheral::reset() {
  for (const auto& r : registers_) r->set(r->spec().reset);
  std::fill(storage_.begin(), storage_.end(), 0);
  on_reset();
}

}  // namespace fluffy
