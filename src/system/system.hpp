// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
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

  // Makes part of a device visible to one master. Each master has its own map, and
  // a device may appear in any number of places.
  void map(PortId port, Addr base, std::uint64_t size, Device& device, std::uint32_t offset = 0);
  // The same, for every master added so far.
  void map_all(Addr base, std::uint64_t size, Device& device, std::uint32_t offset = 0);

  // Fast access to memory for the master on this port. Lives as long as the system.
  DirectMemory& direct_memory(PortId port);

  // Runs all cycles before `until`.
  StopReason run(Cycle until = kNever);
  // Ends the current run once the current cycle's work allows. Safe from devices.
  void stop() { stop_requested_ = true; }

  [[nodiscard]] Cycle now() const { return now_; }

  // Schedules an event `delay` cycles from now. A delay of zero means one.
  void schedule(Event& event, Cycle delay);
  void cancel(Event& event) { events_.cancel(event); }

  // Wakes a sleeping master in the next cycle.
  void wake(PortId port);
  // Holds a master, abandoning any bus request it is waiting on.
  void hold(PortId port);
  // Resets a held master and starts it in the next cycle.
  void release(PortId port);

  // Host access through one master's map. Fails unless the whole range is memory.
  bool debug_read(PortId port, Addr addr, std::span<std::uint8_t> out);
  bool debug_write(PortId port, Addr addr, std::span<const std::uint8_t> in);

 private:
  class PortMemory final : public DirectMemory {
   public:
    PortMemory(System& system, PortId port) : system_(system), port_(port) {}
    DirectWindow window(Addr addr) override;
    bool fetches_take_time() override;

   private:
    System& system_;
    PortId port_;
  };

  struct Region {
    Addr base;
    std::uint64_t size;
    Device* device;
    std::uint32_t offset;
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
    Device* device = nullptr;       // Target of the request, or null if unmapped.
    Arbiter* arbiter = nullptr;     // For the device, or the bank of it.
    std::vector<Region> regions{};  // Sorted by base.
    std::unique_ptr<PortMemory> memory{};
  };

  void attach(std::unique_ptr<Device> device);
  Port& port(PortId id);
  static const Region* find(const Port& port, Addr addr, std::uint64_t size);
  void arbitrate();
  [[nodiscard]] bool wins_over(std::size_t challenger, std::size_t holder,
                               const Arbiter& arbiter) const;
  void grant(std::size_t index);

  EventQueue events_;  // Declared first: devices own events that refer to it.
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<Port> ports_;
  Cycle now_ = 0;
  bool stop_requested_ = false;
};

}  // namespace fluffy
