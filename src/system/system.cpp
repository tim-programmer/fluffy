// SPDX-License-Identifier: Apache-2.0
#include "system/system.hpp"

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <utility>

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
  if (size > kAddressSpace || base > kAddressSpace - size) {
    throw std::invalid_argument("region does not fit in the address space");
  }
}

}  // namespace

void System::map(PortId id, Addr base, std::uint64_t size, Device& device, std::uint32_t offset,
                 std::uint8_t permissions, ExtraWaits extra) {
  if (device.system_ != this) throw std::invalid_argument("device belongs to another system");
  check_range(base, size);
  if (offset % 4 != 0 || offset > kAddressSpace - size) {
    throw std::invalid_argument("device offset must be word-aligned and fit the address space");
  }
  auto& regions = port(id).regions;
  const auto next = std::find_if(regions.begin(), regions.end(),
                                 [&](const Region& region) { return region.base >= base; });
  const bool hits_next = next != regions.end() && base + size > next->base;
  const bool hits_previous =
      next != regions.begin() && std::prev(next)->base + std::prev(next)->size > base;
  if (hits_next || hits_previous) throw std::invalid_argument("region overlaps another");
  regions.insert(next, {base, size, &device, offset, permissions, extra});
  changed();
}

void System::map_all(Addr base, std::uint64_t size, Device& device, std::uint32_t offset,
                     std::uint8_t permissions) {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    map(PortId{i}, base, size, device, offset, permissions);
  }
}

void System::copy_map(PortId from, PortId to) {
  port(to).regions = port(from).regions;
  changed();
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
  for (std::size_t i = first; i < last; ++i) {
    std::uint8_t& old = regions[i].permissions;
    old = static_cast<std::uint8_t>(permissions | (old & kPrivilegedOnly));
  }
  // Coalesce adjacent regions that now share the same device, offset continuity, and permissions.
  for (std::size_t i = 0; i + 1 < regions.size();) {
    Region& a = regions[i];
    const Region& b = regions[i + 1];
    if (a.device == b.device && a.permissions == b.permissions && a.extra == b.extra &&
        std::uint64_t{a.base} + a.size == b.base && std::uint64_t{a.offset} + a.size == b.offset) {
      a.size += b.size;
      regions.erase(regions.begin() + static_cast<std::ptrdiff_t>(i + 1));
    } else {
      ++i;
    }
  }
  changed();
}

void System::protect_all(Addr base, std::uint64_t size, std::uint8_t permissions) {
  for (std::size_t i = 0; i < ports_.size(); ++i) protect(PortId{i}, base, size, permissions);
}

bool System::mapped(PortId id, Addr base, std::uint64_t size) const {
  if (size == 0) return false;
  const std::uint64_t end = size > kAddressSpace || base > kAddressSpace - size
                                ? kAddressSpace
                                : std::uint64_t{base} + size;
  const auto& regions = port(id).regions;
  return std::any_of(regions.begin(), regions.end(), [&](const Region& r) {
    return r.base < end && base < r.base + r.size;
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
  if (calling_hooks_ > 0) {
    found->kinds = 0;  // Removed once the hooks have been called.
    return;
  }
  hooks_.erase(found);
  changed();
}

// Masters forget what they knew of the map, and requests waiting for the bus are looked up
// again.
void System::changed() {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    unlock(PortId{i});
    ports_[i].reserved = nullptr;
  }
  for (Port& p : ports_) {
    if (p.state == State::Requesting) route(p);
    p.master->map_changed();
  }
}

void System::present(std::size_t index, const BusRequest& request) {
  Port& p = ports_[index];
  p.request = request;
  p.addr = request.addr;
  route(p);
  p.request.master = static_cast<std::uint32_t>(index);
  const auto size = static_cast<unsigned>(request.size);
  if (size < 4) p.request.data &= (1U << (size * 8)) - 1;
}

void System::route(Port& p) {
  const auto size = static_cast<Addr>(p.request.size);
  p.device = nullptr;
  p.arbiter = nullptr;
  p.forbidden = false;
  p.request.addr = p.addr;
  if (p.addr % size != 0) return;
  // Accesses in a row are often to the same device. Regions do not overlap.
  const Region* region = p.found < p.regions.size() ? &p.regions[p.found] : nullptr;
  if (region == nullptr || p.addr - region->base + std::uint64_t{size} > region->size) {
    region = find(p, p.addr, size);
    if (region == nullptr) return;
    p.found = static_cast<std::size_t>(region - p.regions.data());
  }
  const std::uint8_t needed = p.request.instruction ? kPermitExecute
                              : p.request.write     ? kPermitWrite
                                                    : kPermitRead;
  const bool reads_too = p.request.atomic > Atomic::StoreConditional;
  if ((region->permissions & needed) == 0 ||
      (reads_too && (region->permissions & kPermitRead) == 0)) {
    p.forbidden = true;
    return;
  }
  p.ignored = (region->permissions & kPrivilegedOnly) != 0 && !p.request.privileged;
  p.device = region->device;
  p.extra_waits = (reads_too || !p.request.write ? region->extra.read : 0) +
                  (p.request.write ? region->extra.write : 0);
  p.request.addr = p.addr - region->base + region->offset;
  auto& arbiters = p.device->arbiters_;
  p.arbiter = &arbiters[p.request.addr / 4 & (arbiters.size() - 1)];
}

const System::Region* System::find(const Port& port, Addr addr, std::uint64_t size) {
  const auto next = std::upper_bound(port.regions.begin(), port.regions.end(), addr,
                                     [](Addr a, const Region& region) { return a < region.base; });
  if (next == port.regions.begin()) return nullptr;
  const Region& region = *std::prev(next);
  const std::uint64_t offset = addr - region.base;
  if (size == 0) return offset < region.size ? &region : nullptr;
  return offset <= region.size && size <= region.size - offset ? &region : nullptr;
}

DirectMemory& System::direct_memory(PortId id) { return *port(id).memory; }

// The range around `addr` whose devices offer no window, with the gaps between them: device
// registers. Nothing there can gain a window before the map changes.
DirectWindow System::PortMemory::no_window(Addr addr) const {
  const auto& regions = system_.port(port_).regions;
  const auto offers = [](const Region& region) { return region.device->direct().data != nullptr; };
  auto after = std::upper_bound(regions.begin(), regions.end(), addr,
                                [](Addr a, const Region& region) { return a < region.base; });
  auto before = after;
  while (before != regions.begin() && !offers(*std::prev(before))) --before;
  while (after != regions.end() && !offers(*after)) ++after;
  const std::uint64_t begin =
      before == regions.begin() ? 0 : std::prev(before)->base + std::prev(before)->size;
  const std::uint64_t end = after == regions.end() ? std::uint64_t{1} << 32 : after->base;
  if (addr < begin || addr >= end) return {};  // In a region that offers one, but not here.
  return {.base = static_cast<Addr>(begin), .size = end - begin};
}

DirectWindow System::PortMemory::window(Addr addr) {
  constexpr std::uint32_t kPage = DirectWindow::kPageSize;
  const Region* region = find(system_.port(port_), addr, 1);
  if (region == nullptr) return no_window(addr);
  if (region->base % kPage != 0 || region->offset % kPage != 0) return {};
  DirectWindow window = region->device->direct();
  if (window.data == nullptr) return no_window(addr);
  if ((region->permissions & kPrivilegedOnly) != 0) return {};
  if (window.versions == nullptr || region->offset + (addr - region->base) >= window.size) {
    return {};
  }
  window.data += region->offset;
  window.versions += region->offset / kPage;
  if (region->extra != ExtraWaits{}) {
    const int waits = static_cast<int>(window.wait_states) + region->extra.read;
    // With more waits than the device's own, it is free before the access ends, which a window
    // cannot say.
    if (region->extra.read != region->extra.write || region->extra.read > 0 || waits < 0) return {};
    window.wait_states = static_cast<std::uint32_t>(waits);
  }
  window.size = std::min(window.size - region->offset, region->size);
  window.base = region->base;
  window.readable = window.readable && (region->permissions & kPermitRead) != 0;
  window.writable = window.writable && (region->permissions & kPermitWrite) != 0;
  window.executable = window.executable && (region->permissions & kPermitExecute) != 0;
  // Hooked accesses must go over the bus. A hook on the page holding `addr` stops the kinds
  // of direct access it watches, clamped to the hooked pages so other pages stay fast.
  const std::uint64_t page = addr / kPage * kPage;
  for (const Hook& hook : system_.hooks_) {
    const std::uint64_t first = hook.begin / kPage * kPage;
    const std::uint64_t last = (hook.end + kPage - 1) / kPage * kPage;
    if (last <= window.base || first >= window.base + window.size) continue;
    if (first <= page && page < last) {
      if (first > window.base) {
        const std::uint64_t cut = first - window.base;
        window.data += cut;
        window.versions += cut / kPage;
        window.base = static_cast<Addr>(first);
        window.size -= cut;
      }
      if (last < window.base + window.size) {
        window.size = last - window.base;
      }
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
  if (contended && system_.ports_.size() > 1 && system_.slice_ == 0) return true;
  const auto& regions = system_.port(port_).regions;
  return std::any_of(regions.begin(), regions.end(), [](const Region& region) {
    return region.device->direct().wait_states != 0 || region.extra != ExtraWaits{};
  });
}

void System::set_slice(Cycle cycles) {
  slice_ = cycles;
  changed();
}

void System::schedule(Event& event, Cycle delay) {
  events_.schedule(event, add_saturating(now_, std::max<Cycle>(delay, 1)));
}

void System::wake(PortId id) {
  Port& target = port(id);
  target.wake_at = add_saturating(now_, 1);
  if (target.state == State::Asleep) {
    target.state = State::Ready;
    target.at = target.wake_at;
  }
}

void System::hold(PortId id) {
  Port& target = port(id);
  unlock(id);
  target.state = State::Held;
  target.at = kNever;
  ++target.holds;
}

void System::release(PortId id) {
  Port& target = port(id);
  if (target.state != State::Held) return;
  target.state = State::Ready;
  target.at = add_saturating(now_, 1);
  target.wake_at = 0;
  target.master->reset(target.at);
}

void System::retime(PortId id, Cycle at) {
  Port& target = port(id);
  if (target.at <= now_) return;
  if (target.state != State::Ready && target.state != State::Requesting) return;
  target.at = std::max(at, add_saturating(now_, 1));
}

void System::unlock(PortId id) {
  Port& owner = port(id);
  Arbiter* const arbiter = std::exchange(owner.locked, nullptr);
  if (arbiter == nullptr) return;
  arbiter->free_at = std::max(owner.locked_free_at, now_);
  for (Port& p : ports_) {
    if (p.state == State::Requesting && p.arbiter == arbiter && p.at == kNever) {
      p.at = arbiter->free_at;
    }
  }
}

void System::set_alarm(Cycle cycle, Alarm alarm, void* user) {
  alarm_at_ = alarm == nullptr ? kNever : std::max(cycle, now_);
  alarm_ = alarm;
  alarm_user_ = user;
}

StopReason System::run(Cycle until) {
  stop_requested_ = false;
  until_ = until;
  while (!stop_requested_) {
    Cycle next = events_.next();
    for (const Port& p : ports_) next = std::min(next, p.at);

    if (next == kNever) return StopReason::Asleep;
    next = std::min(next, alarm_at_);
    if (next >= until) {
      now_ = std::max(now_, until);
      return StopReason::Limit;
    }

    now_ = next;
    if (alarm_at_ == now_) {
      alarm_at_ = kNever;  // First, so that it can be set again.
      alarm_(alarm_user_);
      continue;
    }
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

    const auto index = static_cast<std::size_t>(ready - ports_.begin());
    horizon_ = horizon(index);
    Port& p = *ready;
    const std::uint64_t holds = p.holds;
    [[maybe_unused]] const Cycle began = now_;
    const Action action = p.master->advance(now_, horizon_);
    if (p.holds != holds) continue;  // Held or reset during advance().
    // A request granted during advance() may have moved now_, and may end after the horizon.
    [[maybe_unused]] const Cycle latest = std::max(horizon_, p.at);
    p.at = action.at;
    switch (action.kind) {
      case Action::Kind::Yield:
        assert(action.at > began && action.at <= latest);
        break;
      case Action::Kind::Wait:
        assert(action.at > began);
        break;
      case Action::Kind::Request: {
        assert(action.at >= now_ && action.at < horizon_);
        p.state = State::Requesting;
        present(index, action.request);
        break;
      }
      case Action::Kind::Halt:
        assert(action.at == now_);
        return StopReason::Stopped;
      case Action::Kind::Sleep:
        assert(action.at >= now_ && action.at < horizon_);
        // A wake the master had no chance to see must not be lost.
        if (p.wake_at > action.at) {
          p.at = p.wake_at;
        } else {
          p.state = State::Asleep;
          // The master may have run ahead of the system clock. Keep its
          // sleep cycle as a deadline until the scheduler reaches it.
          if (action.at == now_) p.at = kNever;
        }
        break;
    }
  }
  return StopReason::Stopped;
}

// No ready masters remain in this cycle. Retire sleep deadlines and grant one
// request per device, moving the rest to when that device is next free.
void System::arbitrate() {
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    // Granting may hold or release other ports, so check each one afresh.
    if (ports_[i].at != now_) continue;
    if (ports_[i].state == State::Asleep) {
      ports_[i].at = kNever;
      continue;
    }
    if (ports_[i].state != State::Requesting) continue;
    if (ports_[i].device == nullptr) {
      grant(i);
      continue;
    }
    Arbiter* arbiter = ports_[i].arbiter;
    if (ports_[i].free_at() > now_) {
      ports_[i].at = ports_[i].free_at();
      continue;
    }
    std::size_t winner = i;
    // With it locked, there is no contest.
    for (std::size_t j = i + 1; arbiter->free_at <= now_ && j < ports_.size(); ++j) {
      const Port& other = ports_[j];
      if (other.state == State::Requesting && other.at == now_ && other.device != nullptr &&
          other.arbiter == arbiter && wins_over(j, winner, *arbiter)) {
        winner = j;
      }
    }
    grant(winner);
    if (winner != i && ports_[i].state == State::Requesting && ports_[i].arbiter == arbiter) {
      ports_[i].at = arbiter->free_at;
    }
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

// Makes both halves of an atomic access. A read and a write take the device for as long as two
// ordinary accesses do.
DeviceResponse System::access_atomically(Port& p) {
  BusRequest request = p.request;
  const DirectWindow window = p.device->direct();
  const std::uint32_t* const version =
      window.versions != nullptr ? &window.versions[request.addr / DirectWindow::kPageSize]
                                 : nullptr;
  if (request.atomic == Atomic::LoadReserved) {
    const DeviceResponse response = p.device->access(request);
    p.reserved = response.fault ? nullptr : version;
    if (p.reserved != nullptr) p.reserved_version = *version;
    return response;
  }
  if (request.atomic == Atomic::StoreConditional) {
    const bool lost = version != nullptr && (p.locked == nullptr || p.locked != p.arbiter) &&
                      (p.reserved != version || p.reserved_version != *version);
    p.reserved = nullptr;
    if (lost) return {.data = 1, .wait_states = window.wait_states};
    DeviceResponse response = p.device->access(request);
    response.data = 0;
    return response;
  }
  request.write = false;
  const DeviceResponse read = p.device->access(request);
  if (read.fault) return read;
  request.write = true;
  request.data = p.request.data = combine(request.atomic, read.data, request.data);
  const DeviceResponse write = p.device->access(request);
  return {.data = read.data,
          .fault = write.fault,
          .wait_states = read.wait_states + 1 + write.wait_states,
          .unmodelled = read.unmodelled || write.unmodelled};
}

// When the first master but `index` acts next.
Cycle System::others_at(std::size_t index) const {
  Cycle at = kNever;
  for (std::size_t i = 0; i < ports_.size(); ++i) {
    if (i != index) at = std::min(at, ports_[i].at);
  }
  return at;
}

// How long the master may run from now_: until something may happen to it, so until the cycle
// after any other master's next step, or to the end of the slice.
Cycle System::horizon(std::size_t index) const {
  const Cycle limit = std::min({until_, events_.next(), alarm_at_});
  const Cycle others = others_at(index);
  if (slice_ == 0) return std::min(limit, add_saturating(others, 1));
  if (others >= limit) return limit;
  return std::min(limit, add_saturating(now_, slice_ - now_ % slice_));
}

// Grants a request of the master that is running, if run() would do nothing else before it.
std::optional<Cycle> System::grant_now(std::size_t index, const BusRequest& request, Cycle at) {
  Port& p = ports_[index];
  // Whether anything else is due by `cycle`. Hooks may have changed it since advance() was called.
  const auto due = [&](Cycle cycle) {
    return std::min({until_, events_.next(), alarm_at_, others_at(index)}) <= cycle;
  };
  if (stop_requested_ || p.state == State::Held || due(at)) return std::nullopt;
  present(index, request);
  if (p.device == nullptr || p.free_at() > at) return std::nullopt;
  now_ = p.at = at;
  const std::uint64_t holds = p.holds;
  grant(index);
  if (stop_requested_ || p.holds != holds || due(p.at)) return 0;
  now_ = p.at;  // As run() would before it called advance() again.
  return horizon_ = horizon(index);
}

void System::grant(std::size_t index) {
  Port& p = ports_[index];
  BusResult result{.fault = true, .granted = now_, .done = add_saturating(now_, kUnmappedCycles)};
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
    if (p.holds != holds) return;
    if (resolution == Resolution::Retry) {
      route(p);
      if (p.device != nullptr) {
        // Re-arbitrate against the newly mapped device's busy state and any peer requesters.
        --bus_accesses_;
        p.state = State::Requesting;
        p.at = std::max(now_, p.free_at());
        return;
      }
    } else if (resolution == Resolution::Ignore) {
      result = {.granted = now_, .done = add_saturating(now_, 1)};
    }
  }
  if (p.device != nullptr) {
    p.arbiter->last_granted = index;
    DeviceResponse response = p.ignored                          ? DeviceResponse{}
                              : p.request.atomic == Atomic::None ? p.device->access(p.request)
                                                                 : access_atomically(p);
    if (response.unmodelled) {
      const Resolution resolution = problem(AccessProblem::Kind::Unmodelled, response.fault);
      if (resolution == Resolution::Fault) response.fault = true;
      if (resolution == Resolution::Ignore) response = {.wait_states = response.wait_states};
    }
    if (p.extra_waits != 0 && !p.ignored) {
      response.wait_states = static_cast<std::uint32_t>(
          std::max(static_cast<int>(response.wait_states) + p.extra_waits, 0));
    }
    result.data = response.data;
    result.fault = response.fault;
    const bool ahead = p.request.ahead && !result.fault;
    result.done = add_saturating(now_, Cycle{ahead ? 0U : 1U} + response.wait_states);
    // Extra waits are on this master's way there, and the device is free for others meanwhile.
    const Cycle away =
        p.ignored ? 0
                  : std::min(static_cast<Cycle>(std::max(p.extra_waits, 0)), result.done - now_);
    if (!ahead) {
      (p.arbiter == p.locked ? p.locked_free_at : p.arbiter->free_at) = result.done - away;
    }
  }
  if (!hooks_.empty()) {
    const Atomic atomic = p.request.atomic;
    if (atomic > Atomic::StoreConditional && !result.fault) {
      p.request.write = false;
      report(index, result);
      p.request.write = true;
    }
    if (atomic != Atomic::StoreConditional || result.fault || result.data == 0) {
      report(index, result);
    }
  }
  // A master held by its own access never sees the result, even if already released.
  if (p.holds != holds) return;
  if (!p.request.instruction) {
    unlock(PortId{index});
    if (p.request.locks && p.device != nullptr && !result.fault) {
      p.locked = p.arbiter;
      p.locked_free_at = std::exchange(p.arbiter->free_at, kNever);
    }
  }
  p.at = p.request.pipelined && result.done > 0 ? result.done - 1 : result.done;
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
  const std::uint64_t end = std::uint64_t{p.addr} + static_cast<std::uint64_t>(p.request.size);
  struct Guard {
    System& self;
    ~Guard() {
      if (--self.calling_hooks_ == 0 &&
          std::any_of(self.hooks_.begin(), self.hooks_.end(),
                      [](const Hook& h) { return h.kinds == 0; })) {
        std::erase_if(self.hooks_, [](const Hook& h) { return h.kinds == 0; });
        self.changed();
      }
    }
  };
  ++calling_hooks_;
  const Guard guard{*this};
  const std::size_t count = hooks_.size();
  for (std::size_t i = 0; i < count; ++i) {
    const Hook& hook = hooks_[i];
    if ((hook.kinds & kind) != 0 && p.addr < hook.end && end > hook.begin) hook.call(access);
  }
}

bool System::debug_read(PortId id, Addr addr, std::span<std::uint8_t> out) {
  const Port& p = port(id);
  if (out.empty()) return find(p, addr, 0) != nullptr;
  if (out.size() > kAddressSpace || addr > kAddressSpace - out.size()) return false;
  std::size_t done = 0;
  while (done < out.size()) {
    const Addr cur = static_cast<Addr>(std::uint64_t{addr} + done);
    const Region* region = find(p, cur, 1);
    if (region == nullptr) return false;
    const std::uint64_t avail = region->size - (cur - region->base);
    const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(avail, out.size() - done));
    if (!region->device->debug_read(cur - region->base + region->offset, out.subspan(done, chunk))) {
      return false;
    }
    done += chunk;
  }
  return true;
}

bool System::debug_write(PortId id, Addr addr, std::span<const std::uint8_t> in) {
  const Port& p = port(id);
  if (in.empty()) return find(p, addr, 0) != nullptr;
  if (in.size() > kAddressSpace || addr > kAddressSpace - in.size()) return false;
  // Verify the whole span is covered by plain memory before mutating any part.
  std::size_t checked = 0;
  while (checked < in.size()) {
    const Addr cur = static_cast<Addr>(std::uint64_t{addr} + checked);
    const Region* region = find(p, cur, 1);
    if (region == nullptr || region->device->direct().data == nullptr) return false;
    const std::uint64_t avail = region->size - (cur - region->base);
    const auto chunk =
        static_cast<std::size_t>(std::min<std::uint64_t>(avail, in.size() - checked));
    if (std::uint64_t{cur - region->base + region->offset} + chunk > region->device->direct().size) {
      return false;
    }
    checked += chunk;
  }
  std::size_t done = 0;
  while (done < in.size()) {
    const Addr cur = static_cast<Addr>(std::uint64_t{addr} + done);
    const Region* region = find(p, cur, 1);
    const std::uint64_t avail = region->size - (cur - region->base);
    const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(avail, in.size() - done));
    if (!region->device->debug_write(cur - region->base + region->offset, in.subspan(done, chunk))) {
      return false;
    }
    done += chunk;
  }
  return true;
}

bool System::can_access_memory(PortId id, Addr addr, std::size_t size, bool write) const {
  if (size == 0) return true;
  if (size > kAddressSpace || addr > kAddressSpace - size) return false;
  const Port& p = port(id);
  const std::uint8_t needed = write ? kPermitWrite : kPermitRead;
  std::size_t done = 0;
  while (done < size) {
    const Addr cur = static_cast<Addr>(std::uint64_t{addr} + done);
    const Region* region = find(p, cur, 1);
    if (region == nullptr || (region->permissions & needed) == 0) return false;
    const DirectWindow w = region->device->direct();
    if (w.data == nullptr || !(write ? w.writable : w.readable)) return false;
    const std::uint64_t avail = region->size - (cur - region->base);
    done += static_cast<std::size_t>(std::min<std::uint64_t>(avail, size - done));
  }
  return true;
}

}  // namespace fluffy
