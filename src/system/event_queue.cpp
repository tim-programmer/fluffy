// SPDX-License-Identifier: Apache-2.0
#include "system/event_queue.hpp"

#include <cassert>

namespace fluffy {

Event::~Event() {
  if (queue_ != nullptr) queue_->cancel(*this);
}

EventQueue::~EventQueue() {
  for (Event* event : heap_) event->queue_ = nullptr;
}

void EventQueue::schedule(Event& event, Cycle when) {
  if (event.queue_ != nullptr) event.queue_->cancel(event);
  event.queue_ = this;
  event.when_ = when;
  event.sequence_ = next_sequence_++;
  heap_.push_back(&event);
  event.index_ = heap_.size() - 1;
  sift_up(event.index_);
}

void EventQueue::cancel(Event& event) {
  if (event.queue_ == nullptr) return;
  assert(event.queue_ == this);
  const std::size_t index = event.index_;
  Event* last = heap_.back();
  heap_.pop_back();
  event.queue_ = nullptr;
  if (last == &event) return;
  place(index, last);
  sift_up(index);
  sift_down(last->index_);
}

void EventQueue::run_next() {
  assert(!heap_.empty());
  Event& event = *heap_.front();
  cancel(event);  // First, so that the callback can schedule it again.
  event.callback_();
}

bool EventQueue::before(const Event& a, const Event& b) {
  return a.when_ != b.when_ ? a.when_ < b.when_ : a.sequence_ < b.sequence_;
}

void EventQueue::place(std::size_t index, Event* event) {
  heap_[index] = event;
  event->index_ = index;
}

void EventQueue::sift_up(std::size_t index) {
  Event* event = heap_[index];
  while (index > 0) {
    const std::size_t parent = (index - 1) / 2;
    if (!before(*event, *heap_[parent])) break;
    place(index, heap_[parent]);
    index = parent;
  }
  place(index, event);
}

void EventQueue::sift_down(std::size_t index) {
  Event* event = heap_[index];
  for (;;) {
    std::size_t child = 2 * index + 1;
    if (child >= heap_.size()) break;
    if (child + 1 < heap_.size() && before(*heap_[child + 1], *heap_[child])) ++child;
    if (!before(*heap_[child], *event)) break;
    place(index, heap_[child]);
    index = child;
  }
  place(index, event);
}

}  // namespace fluffy
