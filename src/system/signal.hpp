// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <vector>

namespace fluffy {

// A wire between devices, such as an interrupt line. Connect receivers during setup.
// They are told about changes only, in the order they were connected.
class Signal {
 public:
  using Receiver = std::function<void(bool level)>;

  void connect(Receiver receiver) { receivers_.push_back(std::move(receiver)); }

  void set(bool level) {
    if (level == level_) return;
    level_ = level;
    for (const Receiver& receiver : receivers_) receiver(level);
  }

  [[nodiscard]] bool level() const { return level_; }

 private:
  std::vector<Receiver> receivers_;
  bool level_ = false;
};

}  // namespace fluffy
