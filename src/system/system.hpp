// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/bus.hpp"
#include "system/device.hpp"
#include "system/event_queue.hpp"

namespace fluffy {

// Identifies one master's connection to the bus.
enum class PortId : std::size_t {};

// What a master may do with a region of its map.
enum Permission : std::uint8_t {
  kPermitRead = 1,
  kPermitWrite = 2,
  kPermitExecute = 4,
  kPermitAll = kPermitRead | kPermitWrite | kPermitExecute,
  // Not a permission of its own: unprivileged accesses read as zero and write nothing, with no
  // fault. protect() leaves it as it is. Such memory has no direct windows.
  kPrivilegedOnly = 8,
};

// An access that went wrong, as told to System::on_problem.
struct AccessProblem {
  enum class Kind : std::uint8_t {
    Unmapped,    // Nothing is mapped there.
    Forbidden,   // The region's permissions do not allow it.
    Unmodelled,  // The device has nothing modelled there, and its policy is to tell.
  };
  Kind kind;
  PortId port;
  Addr addr;
  AccessSize size;
  bool write;
  bool instruction;
  std::uint32_t data;  // Written data, for writes.
  bool fault;          // Whether it faults if the handler leaves it be.
};

// What the system does about an AccessProblem.
enum class Resolution : std::uint8_t {
  Default,  // What it would have done anyway: a bus error, or the device's policy.
  Fault,    // A bus error.
  Ignore,   // Reads give zero, and writes are dropped.
  Retry,    // Look the address up again, as the handler has changed the map.
};

// An access seen by an access hook, after it has been made.
struct HookedAccess {
  PortId port;
  Addr addr;
  AccessSize size;
  bool write;
  bool instruction;
  bool fault;
  std::uint32_t data;  // Written or read.
  Cycle at;            // Cycle in which it was granted.
};

using HookId = std::uint64_t;

enum class StopReason {
  Limit,    // Reached the requested cycle.
  Stopped,  // Something called System::stop, or a master halted for a debugger.
  Asleep,   // Every master is asleep or held, and nothing is scheduled.
};

// Masters, devices and the bus between them, sharing one deterministic clock.
//
// Within each cycle the order is: scheduled events, then masters running
// privately, then bus requests. A signal raised in one cycle is seen by masters in
// the next, so results do not depend on the order in which masters are visited.
//
// Setup errors, such as overlapping regions, throw std::invalid_argument.
class System {
 public:
  System() = default;
  System(const System&) = delete;
  System& operator=(const System&) = delete;

  struct PortOptions {
    // When masters want the same device in the same cycle, the highest priority
    // wins. Equal priorities take turns.
    unsigned priority = 0;
    // Held masters do nothing until released, like a secondary core in reset.
    bool held = false;
  };

  // The master must outlive the system's last run.
  PortId add_master(Master& master) { return add_master(master, PortOptions{}); }
  PortId add_master(Master& master, PortOptions options);

  template <typename T, typename... Args>
  T& add_device(Args&&... args) {
    auto device = std::make_unique<T>(std::forward<Args>(args)...);
    T& reference = *device;
    attach(std::move(device));
    return reference;
  }

  // Wait states that one master's accesses take beyond the device's own, or, if negative, fewer.
  // They are on that master's way to it: the device is not busy for those beyond its own.
  struct ExtraWaits {
    int read = 0;
    int write = 0;
    bool operator==(const ExtraWaits&) const = default;
  };

  // Makes part of a device visible to one master. Each master has its own map, and
  // a device may appear in any number of places. Allowed during a run.
  void map(PortId port, Addr base, std::uint64_t size, Device& device, std::uint32_t offset,
           std::uint8_t permissions, ExtraWaits extra);
  void map(PortId port, Addr base, std::uint64_t size, Device& device, std::uint32_t offset = 0,
           std::uint8_t permissions = kPermitAll) {
    map(port, base, size, device, offset, permissions, ExtraWaits{});
  }
  // The same, for every master added so far.
  void map_all(Addr base, std::uint64_t size, Device& device, std::uint32_t offset = 0,
               std::uint8_t permissions = kPermitAll);
  // Gives a master the map that another has now.
  void copy_map(PortId from, PortId to);
  // Removes whatever is mapped in a range, splitting regions that lie partly inside it.
  void unmap(PortId port, Addr base, std::uint64_t size);
  void unmap_all(Addr base, std::uint64_t size);
  // Changes the permissions of whatever is mapped in a range, splitting regions likewise.
  void protect(PortId port, Addr base, std::uint64_t size, std::uint8_t permissions);
  void protect_all(Addr base, std::uint64_t size, std::uint8_t permissions);
  // Whether anything is mapped in the range for this master.
  [[nodiscard]] bool mapped(PortId port, Addr base, std::uint64_t size) const;

  // Decides what happens to unmapped, forbidden and unmodelled accesses. Without a
  // handler, each gets its Resolution::Default.
  using ProblemHandler = std::function<Resolution(const AccessProblem&)>;
  void on_problem(ProblemHandler handler) { problem_handler_ = std::move(handler); }

  // Calls `hook` after each access over the bus by any master to [begin, end), of the kinds
  // given as Permission bits: kPermitRead for data reads, kPermitWrite for writes, kPermitExecute
  // for instruction fetches. Addresses with a hook are not accessed directly, so other addresses
  // keep their speed. Accesses to the core's own private space are not seen.
  using AccessHook = std::function<void(const HookedAccess&)>;
  HookId add_access_hook(Addr begin, std::uint64_t end, std::uint8_t kinds, AccessHook hook);
  void remove_access_hook(HookId id);

  // Fast access to memory for the master on this port. Lives as long as the system.
  DirectMemory& direct_memory(PortId port);

  // The host's timer: run() calls `alarm` once, on reaching `cycle` and before anything else
  // in it, as if the run had ended there and another begun. A null one cancels it. It is not
  // an event of the system's: run() still ends when every master is asleep. Not for a master
  // to call, which may be past the cycle already.
  using Alarm = void (*)(void* user);
  void set_alarm(Cycle cycle, Alarm alarm, void* user);
  // Runs all cycles before `until`.
  StopReason run(Cycle until = kNever);
  // Ends the current run once the current cycle's work allows. Safe from devices.
  void stop() { stop_requested_ = true; }

  [[nodiscard]] Cycle now() const { return now_; }
  // Requests granted so far. Direct accesses are not counted.
  [[nodiscard]] std::uint64_t bus_accesses() const { return bus_accesses_; }
  // Multi-core execution slice in cycles. Zero (the default) interleaves cores cycle-by-cycle;
  // a positive value lets each active core run up to the next slice boundary for faster
  // deterministic execution.
  void set_slice(Cycle cycles);
  [[nodiscard]] Cycle slice() const { return slice_; }

  // Schedules an event `delay` cycles from now. A delay of zero means one.
  void schedule(Event& event, Cycle delay);
  void cancel(Event& event) { events_.cancel(event); }

  // Wakes a sleeping master in the next cycle.
  void wake(PortId port);
  // Holds a master, abandoning any bus request it is waiting on.
  void hold(PortId port);
  // Resets a held master and starts it in the next cycle.
  void release(PortId port);
  // Moves the next step of a master that waits for cycle `at` instead, because its clock has
  // changed. The next cycle at the earliest. Does nothing if it is asleep, held or due now.
  void retime(PortId port, Cycle at);

  // Lets other masters at the memory that this one's last LoadReserved locked, if it still does.
  void unlock(PortId port);

  // Host access through one master's map. Fails unless the whole range is memory.
  bool debug_read(PortId port, Addr addr, std::span<std::uint8_t> out);
  bool debug_write(PortId port, Addr addr, std::span<const std::uint8_t> in);
  // Whether the whole range is mapped memory with the requested permission (for host services
  // acting on behalf of guest firmware, such as semihosting).
  [[nodiscard]] bool can_access_memory(PortId port, Addr addr, std::size_t size, bool write) const;

 private:
  class PortMemory final : public DirectMemory {
   public:
    PortMemory(System& system, PortId port) : system_(system), port_(port) {}
    DirectWindow window(Addr addr) override;
    bool fetches_take_time(bool contended) override;
    std::optional<Cycle> request(const BusRequest& request, Cycle at) override {
      return system_.grant_now(static_cast<std::size_t>(port_), request, at);
    }

   private:
    [[nodiscard]] DirectWindow no_window(Addr addr) const;
    System& system_;
    PortId port_;
  };

  struct Region {
    Addr base;
    std::uint64_t size;
    Device* device;
    std::uint32_t offset;
    std::uint8_t permissions;
    ExtraWaits extra;
  };

  struct Hook {
    HookId id;
    Addr begin;
    std::uint64_t end;
    std::uint8_t kinds;
    AccessHook call;
  };

  enum class State : std::uint8_t { Ready, Requesting, Asleep, Held };

  struct Port {
    Master* master;
    unsigned priority;
    State state;
    Cycle at;                 // When this port next needs attention. kNever if it does not.
    std::uint64_t holds = 0;  // Times held, to spot requests that were abandoned.
    Cycle wake_at = 0;        // Latest wake, kept in case it races with falling asleep.
    BusRequest request{};
    Addr addr = 0;                  // Of the request, before translation into the device.
    Device* device = nullptr;       // Target of the request, or null if unmapped.
    bool forbidden = false;         // Mapped, but not with the needed permission.
    bool ignored = false;           // Unprivileged, where only privileged accesses count.
    int extra_waits = 0;            // For the request, beyond the device's.
    Arbiter* arbiter = nullptr;     // For the device, or the bank of it.
    std::vector<Region> regions{};  // Sorted by base.
    std::size_t found = 0;          // Where route() last found one.
    std::unique_ptr<PortMemory> memory{};
    // The page of memory that a LoadReserved reserved, by its version, and that version then.
    // Null if there is none, or if the device is not plain memory.
    const std::uint32_t* reserved = nullptr;
    std::uint32_t reserved_version = 0;
    // What a LoadReserved locked, or null, and when it is free for this port. Its own free_at is
    // kNever meanwhile, which keeps all others waiting.
    Arbiter* locked = nullptr;
    Cycle locked_free_at = 0;
    // When the memory that the request is for is free for it.
    [[nodiscard]] Cycle free_at() const {
      return arbiter == locked ? locked_free_at : arbiter->free_at;
    }
  };

  void attach(std::unique_ptr<Device> device);
  Port& port(PortId id);
  [[nodiscard]] const Port& port(PortId id) const;
  static const Region* find(const Port& port, Addr addr, std::uint64_t size);
  // Takes a master's request, for route() and grant().
  void present(std::size_t index, const BusRequest& request);
  // Points the port's request at its device, or records why it cannot be.
  static void route(Port& port);
  static DeviceResponse access_atomically(Port& port);
  // Cuts regions at both ends of the range, and returns the ones inside it.
  static std::pair<std::size_t, std::size_t> split(std::vector<Region>& regions, Addr base,
                                                   std::uint64_t size);
  void changed();
  void report(std::size_t index, const BusResult& result);
  void arbitrate();
  [[nodiscard]] bool wins_over(std::size_t challenger, std::size_t holder,
                               const Arbiter& arbiter) const;
  void grant(std::size_t index);
  [[nodiscard]] Cycle others_at(std::size_t index) const;
  [[nodiscard]] Cycle horizon(std::size_t index) const;
  std::optional<Cycle> grant_now(std::size_t index, const BusRequest& request, Cycle at);

  EventQueue events_;  // Declared first: devices own events that refer to it.
  std::vector<Port> ports_;  // Before devices_: device destructors may touch ports via signals.
  std::vector<std::unique_ptr<Device>> devices_;
  Cycle now_ = 0;
  Cycle slice_ = 0;
  bool stop_requested_ = false;
  Cycle until_ = kNever;    // Of the run.
  Cycle horizon_ = kNever;  // Of the master that is running.
  Cycle alarm_at_ = kNever;
  Alarm alarm_ = nullptr;
  void* alarm_user_ = nullptr;
  ProblemHandler problem_handler_;
  // A deque, so that a hook can add hooks without moving the one being called. Any with no
  // kinds are waiting to be removed.
  std::deque<Hook> hooks_;
  HookId next_hook_ = 1;
  int calling_hooks_ = 0;
  std::uint64_t bus_accesses_ = 0;
};

}  // namespace fluffy
