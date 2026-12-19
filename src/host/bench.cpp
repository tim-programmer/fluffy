// SPDX-License-Identifier: Apache-2.0
#include "host/bench.hpp"

#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace fluffy {
namespace {

void check(bool ok) {
  if (!ok) throw std::system_error(errno, std::generic_category(), "UART terminal");
}

}  // namespace

Bench::Bench(BenchOptions options) : options_(std::move(options)) {}

Bench::~Bench() {
  if (slave_ >= 0) close(slave_);
  if (master_ >= 0) close(master_);
}

void Bench::connect(Board::Options& options) {
  if (options_.terminal.empty()) return;
  master_ = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  check(master_ >= 0 && grantpt(master_) == 0 && unlockpt(master_) == 0);
  const char* path = ptsname(master_);
  check(path != nullptr);
  slave_ = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
  termios mode{};
  check(slave_ >= 0 && tcgetattr(slave_, &mode) == 0);
  cfmakeraw(&mode);
  check(tcsetattr(slave_, TCSANOW, &mode) == 0);
  std::fprintf(stderr, "fluffy: %s terminal %s\n", options_.terminal.c_str(), path);
  options.types["uart"] = [this](Board& board, const PeripheralSpec& spec) {
    const bool selected = spec.name == options_.terminal;
    auto output = board.options().uart_output;
    if (selected) {
      output = [this, send = output](char c) {
        check(write(master_, &c, 1) == 1);
        if (send) send(c);
      };
    }
    auto& uart = board.system().add_device<Uart>(std::move(output), spec.wait_states);
    if (selected) uart_ = &uart;
    return MadePeripheral{&uart, &uart, {&uart.receive_irq, &uart.transmit_irq}};
  };
}

RunEnd Bench::run(Board& board, Cycle until) {
  using namespace std::chrono;
  using Clock = steady_clock;
  System& system = board.system();
  if (master_ >= 0 && !uart_) throw std::runtime_error("unknown UART " + options_.terminal);
  const Cycle start = system.now();
  const auto origin = Clock::now();
  const auto deadline =
      options_.timeout_ms ? origin + milliseconds(options_.timeout_ms) : Clock::time_point::max();
  // Polling is an event so even a core asleep in WFI can receive input.
  const unsigned hz = options_.hz;
  const Cycle interval = hz ? std::clamp(hz / 1000, 1U, 16384U) : 16384;
  Event poll([&] {
    char bytes[256];
    const auto n = read(master_, bytes, sizeof bytes);
    if (n > 0) uart_->receive({bytes, static_cast<std::size_t>(n)});
    if (n < 0) check(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
    system.schedule(poll, interval);
  });
  if (uart_) system.schedule(poll, 1);
  for (;;) {
    Cycle end = until;
    if ((hz || options_.timeout_ms) && until > system.now() && until - system.now() > interval) {
      end = system.now() + interval;
    }
    const StopReason reason = system.run(end);
    if (hz) {
      const auto elapsed = duration<double>(static_cast<double>(system.now() - start) / hz);
      const auto target = origin + duration_cast<Clock::duration>(elapsed);
      std::this_thread::sleep_until(std::min(deadline, target));
    }
    if (options_.timeout_ms && Clock::now() >= deadline) return RunEnd::Timeout;
    if (reason == StopReason::Stopped) return RunEnd::Stopped;
    if (reason == StopReason::Asleep) return RunEnd::Asleep;
    if (end == until) return RunEnd::Limit;
  }
}

}  // namespace fluffy
