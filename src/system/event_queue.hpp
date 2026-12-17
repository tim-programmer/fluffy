// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "core/bus.hpp"

namespace fluffy {

class EventQueue;

// Something that happens at a future cycle. The owner keeps the object and can
// schedule it again and again without allocating. Destroying it cancels it.
class Event {
 public:
  explicit Event(std::function<void()> callback) : callback_(std::move(callback)) {}
  ~Event();
  Event(const Event&) = delete;
  Event& operator=(const Event&) = delete;

  [[nodiscard]] bool pending() const { return queue_ != nullptr; }
  [[nodiscard]] Cycle when() const { return pending() ? when_ : kNever; }

 private:
  friend class EventQueue;
  std::function<void()> callback_;
  EventQueue* queue_ = nullptr;
  std::size_t index_ = 0;
  Cycle when_ = 0;
  std::uint64_t sequence_ = 0;
};

// Events for the same cycle run in the order they were scheduled.
class EventQueue {
 public:
  EventQueue() = default;
  ~EventQueue();
  EventQueue(const EventQueue&) = delete;
  EventQueue& operator=(const EventQueue&) = delete;

  // Moves the event if it is already pending.
  void schedule(Event& event, Cycle when);
  void cancel(Event& event);

  [[nodiscard]] Cycle next() const { return heap_.empty() ? kNever : heap_.front()->when_; }

  // Runs the earliest event. The queue must not be empty.
  void run_next();

 private:
  static bool before(const Event& a, const Event& b);
  void place(std::size_t index, Event* event);
  void sift_up(std::size_t index);
  void sift_down(std::size_t index);

  std::vector<Event*> heap_;
  std::uint64_t next_sequence_ = 0;
};

}  // namespace fluffy
