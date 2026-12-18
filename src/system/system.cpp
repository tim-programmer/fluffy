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

const System::Port& System::port(PortId id) const {
  return ports_.at(static_cast<std::size_t>(id));
}

namespace {

void check_range(Addr base, std::uint64_t size) {
  if (size == 0 || base % 4 != 0 || size % 4 != 0) {
    throw std::invalid_argument("regions must be word-aligned and not empty");
  }
  if (base + size > kAddressSpace) {
    throw std::invalid_argument("region does not fit in the address space");
  }
}

}  // namespace

void System::map(PortId id, Addr base, std::uint64_t size, Device& device, std::uint32_t offset,
                 std::uint8_t permissions) {
  if (device.system_ != this) throw std::invalid_argument("device belongs to another system");
  check_range(base, size);
  if (offset % 4 != 0 || offset + size > kAddressSpace) {
    throw std::invalid_argument("device offset must be word-aligned and fit the address space");
  }
  auto& regions = port(id).regions;
  const auto next = std::find_if(regions.begin(), regions.end(),
                                 [&](const Region& region) { return region.base >= base; });
  const bool hits_next = next != regions.end() && base + size > next->base;
  const bool hits_previous =
      next != regions.begin() && std::prev(next)->base + std::prev(next)->size > base;
  if (hits_next || hits_previous) throw std::invalid_argument("region overlaps another");
  regions.insert(next, {base, size, &device, offset, permissions});
  changed();
}

void System::map_all(Addr base, std::uint64_t size, Device& device, std::uint32_t offset,
                     std::uint8_t permissions) {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    map(PortId{i}, base, size, device, offset, permissions);
  }
}

std::pair<std::size_t, std::size_t> System::split(std::vector<Region>& regions, Addr base,
                                                  std::uint64_t size) {
  const std::uint64_t end = base + size;
  for (const std::uint64_t cut : {std::uint64_t{base}, end}) {
    const auto inside = std::find_if(regions.begin(), regions.end(), [&](const Region& r) {
      return r.base < cut && cut < r.base + r.size;
    });
    if (inside == regions.end()) continue;
    Region right = *inside;
    right.base = static_cast<Addr>(cut);
    right.size = inside->base + inside->size - cut;
    right.offset = static_cast<std::uint32_t>(inside->offset + (cut - inside->base));
    inside->size = cut - inside->base;
    regions.insert(std::next(inside), right);
  }
  const auto at_or_after = [&](std::uint64_t addr) {
    return static_cast<std::size_t>(std::find_if(regions.begin(), regions.end(),
                                                 [&](const Region& r) { return r.base >= addr; }) -
                                    regions.begin());
  };
  return {at_or_after(base), at_or_after(end)};
}

void System::unmap(PortId id, Addr base, std::uint64_t size) {
  check_range(base, size);
  auto& regions = port(id).regions;
  const auto [first, last] = split(regions, base, size);
  regions.erase(regions.begin() + static_cast<std::ptrdiff_t>(first),
                regions.begin() + static_cast<std::ptrdiff_t>(last));
  changed();
}

void System::unmap_all(Addr base, std::uint64_t size) {
  for (std::size_t i = 0; i < ports_.size(); ++i) unmap(PortId{i}, base, size);
}

void System::protect(PortId id, Addr base, std::uint64_t size, std::uint8_t permissions) {
  check_range(base, size);
  auto& regions = port(id).regions;
  const auto [first, last] = split(regions, base, size);
  for (std::size_t i = first; i < last; ++i) regions[i].permissions = permissions;
  changed();
}

void System::protect_all(Addr base, std::uint64_t size, std::uint8_t permissions) {
  for (std::size_t i = 0; i < ports_.size(); ++i) protect(PortId{i}, base, size, permissions);
}

bool System::mapped(PortId id, Addr base, std::uint64_t size) const {
  const auto& regions = port(id).regions;
  return std::any_of(regions.begin(), regions.end(), [&](const Region& r) {
    return r.base < base + size && base < r.base + r.size;
  });
}

HookId System::add_access_hook(Addr begin, std::uint64_t end, std::uint8_t kinds, AccessHook hook) {
  if (end <= begin || end > kAddressSpace) throw std::invalid_argument("bad hook range");
  if (kinds == 0) throw std::invalid_argument("a hook must watch something");
  hooks_.push_back({next_hook_, begin, end, kinds, std::move(hook)});
  changed();
  return next_hook_++;
}

void System::remove_access_hook(HookId id) {
  const auto found =
      std::find_if(hooks_.begin(), hooks_.end(), [&](const Hook& h) { return h.id == id; });
  if (found == hooks_.end()) return;
  if (calling_hooks_) {
    found->kinds = 0;  // Removed once the hooks have been called.
    return;
  }
  hooks_.erase(found);
  changed();
}

// Masters forget what they knew of the map, and requests waiting for the bus are looked up
// again.
void System::changed() {
  for (Port& p : ports_) {
    if (p.state == State::Requesting) route(p);
    p.master->map_changed();
  }
}

void System::route(Port& p) {
  const auto size = static_cast<Addr>(p.request.size);
  p.device = nullptr;
  p.arbiter = nullptr;
  p.forbidden = false;
  p.request.addr = p.addr;
  const Region* region = p.addr % size == 0 ? find(p, p.addr, size) : nullptr;
  if (region == nullptr) return;
  const std::uint8_t needed = p.request.instruction ? kPermitExecute
                              : p.request.write     ? kPermitWrite
                                                    : kPermitRead;
  if ((region->permissions & needed) == 0) {
    p.forbidden = true;
    return;
  }
  p.device = region->device;
  p.request.addr = p.addr - region->base + region->offset;
  auto& arbiters = p.device->arbiters_;
  p.arbiter = &arbiters[p.request.addr / 4 & (arbiters.size() - 1)];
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
  window.readable = (region->permissions & kPermitRead) != 0;
  window.writable = window.writable && (region->permissions & kPermitWrite) != 0;
  window.executable = (region->permissions & kPermitExecute) != 0;
  // Hooked accesses must go over the bus. A hook on the page holding `addr` stops the kinds
  // of direct access it watches. Others are kept out of the window.
  const std::uint64_t page = addr / kPage * kPage;
  for (const Hook& hook : system_.hooks_) {
    const std::uint64_t first = hook.begin / kPage * kPage;
    const std::uint64_t last = (hook.end + kPage - 1) / kPage * kPage;
    if (last <= window.base || first >= window.base + window.size) continue;
    if (first <= page && page < last) {
      if ((hook.kinds & kPermitRead) != 0) window.readable = false;
      if ((hook.kinds & kPermitWrite) != 0) window.writable = false;
      if ((hook.kinds & kPermitExecute) != 0) window.executable = false;
    } else if (last <= page) {
      const std::uint64_t cut = last - window.base;
      window.data += cut;
      window.versions += cut / kPage;
      window.base = static_cast<Addr>(last);
      window.size -= cut;
    } else {
      window.size = first - window.base;
    }
  }
  if (!window.readable && !window.writable && !window.executable) return {};
  window.arbiters = region->device->arbiters_.data();
  window.bank_mask = static_cast<std::uint32_t>(region->device->arbiters_.size() - 1);
  window.port = static_cast<std::size_t>(port_);
  return window;
}

bool System::PortMemory::fetches_take_time(bool contended) {
  if (contended && system_.ports_.size() > 1) return true;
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
        p.addr = p.request.addr;
        route(p);
        p.request.master = static_cast<std::uint32_t>(index);
        const auto size = static_cast<unsigned>(p.request.size);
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
  ++bus_accesses_;
  const std::uint64_t holds = p.holds;
  const auto problem = [&](AccessProblem::Kind kind, bool fault) {
    if (!problem_handler_) return Resolution::Default;
    return problem_handler_({.kind = kind,
                             .port = PortId{index},
                             .addr = p.addr,
                             .size = p.request.size,
                             .write = p.request.write,
                             .instruction = p.request.instruction,
                             .data = p.request.data,
                             .fault = fault});
  };
  if (p.device == nullptr) {
    const Resolution resolution =
        problem(p.forbidden ? AccessProblem::Kind::Forbidden : AccessProblem::Kind::Unmapped, true);
    if (resolution == Resolution::Retry) {
      route(p);
    } else if (resolution == Resolution::Ignore) {
      result = {.granted = now_, .done = now_ + 1};
    }
  }
  if (p.device != nullptr) {
    p.arbiter->last_granted = index;
    DeviceResponse response = p.device->access(p.request);
    if (response.unmodelled) {
      const Resolution resolution = problem(AccessProblem::Kind::Unmodelled, response.fault);
      if (resolution == Resolution::Fault) response.fault = true;
      if (resolution == Resolution::Ignore) response = {.wait_states = response.wait_states};
    }
    result.data = response.data;
    result.fault = response.fault;
    result.done = now_ + 1 + response.wait_states;
    p.arbiter->free_at = result.done;
  }
  if (!hooks_.empty()) report(index, result);
  // A master held by its own access never sees the result, even if already released.
  if (p.holds != holds) return;
  p.at = p.request.pipelined ? result.done - 1 : result.done;
  p.master->complete(result);
}

void System::report(std::size_t index, const BusResult& result) {
  const Port& p = ports_[index];
  const std::uint8_t kind = p.request.instruction ? kPermitExecute
                            : p.request.write     ? kPermitWrite
                                                  : kPermitRead;
  const HookedAccess access{.port = PortId{index},
                            .addr = p.addr,
                            .size = p.request.size,
                            .write = p.request.write,
                            .instruction = p.request.instruction,
                            .fault = result.fault,
                            .data = p.request.write ? p.request.data : result.data,
                            .at = now_};
  // A hook may add hooks, which wait for the next access, or remove them, which happens
  // afterwards.
  calling_hooks_ = true;
  const std::size_t count = hooks_.size();
  for (std::size_t i = 0; i < count; ++i) {
    const Hook& hook = hooks_[i];
    if ((hook.kinds & kind) != 0 && p.addr >= hook.begin && p.addr < hook.end) hook.call(access);
  }
  calling_hooks_ = false;
  if (std::any_of(hooks_.begin(), hooks_.end(), [](const Hook& h) { return h.kinds == 0; })) {
    std::erase_if(hooks_, [](const Hook& h) { return h.kinds == 0; });
    changed();
  }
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
