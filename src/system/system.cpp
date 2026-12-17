// SPDX-License-Identifier: Apache-2.0
#include "system/system.hpp"

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace fluffy {
namespace {

constexpr std::uint64_t kAddressSpace = std::uint64_t{1} << 32;

// An error response takes one cycle longer than a normal one on AHB.
constexpr Cycle kUnmappedCycles = 2;

Cycle add_saturating(Cycle a, Cycle b) { return a > kNever - b ? kNever : a + b; }

}  // namespace

PortId System::add_master(Master& master, PortOptions options) {
  ports_.push_back({.master = &master,
                    .priority = options.priority,
                    .state = options.held ? State::Held : State::Ready,
                    .at = options.held ? kNever : now_});
  const PortId id{ports_.size() - 1};
  ports_.back().memory = std::make_unique<PortMemory>(*this, id);
  if (!options.held) master.reset(now_);
  return id;
}

void System::attach(std::unique_ptr<Device> device) {
  device->system_ = this;
  devices_.push_back(std::move(device));
  devices_.back()->attached();
}

System::Port& System::port(PortId id) { return ports_.at(static_cast<std::size_t>(id)); }

void System::map(PortId id, Addr base, std::uint64_t size, Device& device, std::uint32_t offset) {
  if (device.system_ != this) throw std::invalid_argument("device belongs to another system");
  if (size == 0 || base % 4 != 0 || size % 4 != 0 || offset % 4 != 0) {
    throw std::invalid_argument("regions must be word-aligned and not empty");
  }
  if (base + size > kAddressSpace || offset + size > kAddressSpace) {
    throw std::invalid_argument("region does not fit in the address space");
  }
  auto& regions = port(id).regions;
  const auto next = std::find_if(regions.begin(), regions.end(),
                                 [&](const Region& region) { return region.base >= base; });
  const bool hits_next = next != regions.end() && base + size > next->base;
  const bool hits_previous =
      next != regions.begin() && std::prev(next)->base + std::prev(next)->size > base;
  if (hits_next || hits_previous) throw std::invalid_argument("region overlaps another");
  regions.insert(next, {base, size, &device, offset});
}

void System::map_all(Addr base, std::uint64_t size, Device& device, std::uint32_t offset) {
  for (std::size_t i = 0; i < ports_.size(); ++i) map(PortId{i}, base, size, device, offset);
}

const System::Region* System::find(const Port& port, Addr addr, std::uint64_t size) {
  const auto next = std::upper_bound(port.regions.begin(), port.regions.end(), addr,
                                     [](Addr a, const Region& region) { return a < region.base; });
  if (next == port.regions.begin()) return nullptr;
  const Region& region = *std::prev(next);
  return addr - region.base + size <= region.size ? &region : nullptr;
}

DirectMemory& System::direct_memory(PortId id) { return *port(id).memory; }

DirectWindow System::PortMemory::window(Addr addr) {
  constexpr std::uint32_t kPage = DirectWindow::kPageSize;
  const Region* region = find(system_.port(port_), addr, 1);
  if (region == nullptr || region->base % kPage != 0 || region->offset % kPage != 0) return {};
  DirectWindow window = region->device->direct();
  if (window.data == nullptr || region->offset + (addr - region->base) >= window.size) return {};
  window.data += region->offset;
  window.versions += region->offset / kPage;
  window.size = std::min(window.size - region->offset, region->size);
  window.base = region->base;
  window.arbiters = region->device->arbiters_.data();
  window.bank_mask = static_cast<std::uint32_t>(region->device->arbiters_.size() - 1);
  window.port = static_cast<std::size_t>(port_);
  return window;
}

bool System::PortMemory::fetches_take_time() {
  if (system_.ports_.size() > 1) return true;
  const auto& regions = system_.port(port_).regions;
  return std::any_of(regions.begin(), regions.end(),
                     [](const Region& region) { return region.device->direct().wait_states != 0; });
}

void System::schedule(Event& event, Cycle delay) {
  events_.schedule(event, add_saturating(now_, std::max<Cycle>(delay, 1)));
}

void System::wake(PortId id) {
  Port& target = port(id);
  target.wake_at = now_ + 1;
  if (target.state == State::Asleep) {
    target.state = State::Ready;
    target.at = target.wake_at;
  }
}

void System::hold(PortId id) {
  Port& target = port(id);
  target.state = State::Held;
  target.at = kNever;
  ++target.holds;
}

void System::release(PortId id) {
  Port& target = port(id);
  if (target.state != State::Held) return;
  target.state = State::Ready;
  target.at = now_ + 1;
  target.wake_at = 0;
  target.master->reset(target.at);
}

StopReason System::run(Cycle until) {
  stop_requested_ = false;
  while (!stop_requested_) {
    Cycle next = events_.next();
    for (const Port& p : ports_) next = std::min(next, p.at);

    if (next >= until) {
      if (until == kNever) return StopReason::Asleep;
      now_ = std::max(now_, until);
      return StopReason::Limit;
    }

    now_ = next;
    if (events_.next() == now_) {
      events_.run_next();
      continue;
    }

    const auto ready = std::find_if(ports_.begin(), ports_.end(), [&](const Port& p) {
      return p.state == State::Ready && p.at == now_;
    });
    if (ready == ports_.end()) {
      arbitrate();
      continue;
    }

    // Nothing can reach this master before the next event, or before the cycle after
    // any other master's next step.
    const auto index = static_cast<std::size_t>(ready - ports_.begin());
    Cycle horizon = std::min(until, events_.next());
    for (std::size_t i = 0; i < ports_.size(); ++i) {
      if (i != index) horizon = std::min(horizon, add_saturating(ports_[i].at, 1));
    }
    Port& p = *ready;
    const Action action = p.master->advance(now_, horizon);
    p.at = action.at;
    switch (action.kind) {
      case Action::Kind::Yield:
        assert(action.at > now_ && action.at <= horizon);
        break;
      case Action::Kind::Request: {
        assert(action.at >= now_ && action.at < horizon);
        p.state = State::Requesting;
        p.request = action.request;
        const auto size = static_cast<Addr>(p.request.size);
        const Region* region = p.request.addr % size == 0 ? find(p, p.request.addr, size) : nullptr;
        p.device = region == nullptr ? nullptr : region->device;
        if (region != nullptr) {
          p.request.addr = p.request.addr - region->base + region->offset;
          auto& arbiters = p.device->arbiters_;
          p.arbiter = &arbiters[p.request.addr / 4 & (arbiters.size() - 1)];
        }
        p.request.master = static_cast<std::uint32_t>(index);
        if (size < 4) p.request.data &= (1U << (size * 8)) - 1;
        break;
      }
      case Action::Kind::Halt:
        assert(action.at == now_);
        return StopReason::Stopped;
      case Action::Kind::Sleep:
        assert(action.at >= now_ && action.at < horizon);
        // A wake the master had no chance to see must not be lost.
        if (p.wake_at > action.at) {
          p.at = p.wake_at;
        } else {
          p.state = State::Asleep;
          p.at = kNever;
        }
        break;
    }
  }
  return StopReason::Stopped;
}

// Every master with work in this cycle is now waiting on a request. Grants one per
// device and moves the rest to when that device is next free, where they compete
// again with any newcomers.
void System::arbitrate() {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    // Granting may hold or release other ports, so check each one afresh.
    if (ports_[i].state != State::Requesting || ports_[i].at != now_) continue;
    if (ports_[i].device == nullptr) {
      grant(i);
      continue;
    }
    Arbiter* arbiter = ports_[i].arbiter;
    if (arbiter->free_at > now_) {
      ports_[i].at = arbiter->free_at;
      continue;
    }
    std::size_t winner = i;
    for (std::size_t j = i + 1; j < ports_.size(); ++j) {
      const Port& other = ports_[j];
      if (other.state == State::Requesting && other.at == now_ && other.device != nullptr &&
          other.arbiter == arbiter && wins_over(j, winner, *arbiter)) {
        winner = j;
      }
    }
    grant(winner);
    if (winner != i && ports_[i].state == State::Requesting) ports_[i].at = arbiter->free_at;
  }
}

bool System::wins_over(std::size_t challenger, std::size_t holder, const Arbiter& arbiter) const {
  if (ports_[challenger].priority != ports_[holder].priority) {
    return ports_[challenger].priority > ports_[holder].priority;
  }
  // Round robin: the first port after the one granted last time.
  const std::size_t count = ports_.size();
  const auto distance = [&](std::size_t port) {
    return (port + count - arbiter.last_granted - 1) % count;
  };
  return distance(challenger) < distance(holder);
}

void System::grant(std::size_t index) {
  Port& p = ports_[index];
  BusResult result{.fault = true, .granted = now_, .done = now_ + kUnmappedCycles};
  // Settle the port first: the device may hold or wake this very master.
  p.state = State::Ready;
  const std::uint64_t holds = p.holds;
  if (p.device != nullptr) {
    p.arbiter->last_granted = index;
    const DeviceResponse response = p.device->access(p.request);
    result.data = response.data;
    result.fault = response.fault;
    result.done = now_ + 1 + response.wait_states;
    p.arbiter->free_at = result.done;
  }
  // A master held by its own access never sees the result, even if already released.
  if (p.holds != holds) return;
  p.at = p.request.pipelined ? result.done - 1 : result.done;
  p.master->complete(result);
}

bool System::debug_read(PortId id, Addr addr, std::span<std::uint8_t> out) {
  const Region* region = find(port(id), addr, out.size());
  return region != nullptr && region->device->debug_read(addr - region->base + region->offset, out);
}

bool System::debug_write(PortId id, Addr addr, std::span<const std::uint8_t> in) {
  const Region* region = find(port(id), addr, in.size());
  return region != nullptr && region->device->debug_write(addr - region->base + region->offset, in);
}

}  // namespace fluffy
