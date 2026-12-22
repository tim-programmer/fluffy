// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <string_view>
#include <utility>

namespace fluffy {

// The host's end of a UART, whatever its registers are.
class SerialPort {
 public:
  using Output = std::function<void(char)>;

  explicit SerialPort(Output output) : output_(std::move(output)) {}
  virtual ~SerialPort() = default;
  SerialPort(const SerialPort&) = delete;
  SerialPort& operator=(const SerialPort&) = delete;

  // Queues characters to arrive one after another. Call it between runs or from events.
  virtual void receive(std::string_view text) = 0;

  // Where the characters sent go. Null discards them.
  [[nodiscard]] const Output& output() const { return output_; }
  void set_output(Output output) { output_ = std::move(output); }

 protected:
  void emit(char c) const {
    if (output_) output_(c);
  }

 private:
  Output output_;
};

}  // namespace fluffy
