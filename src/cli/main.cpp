// SPDX-License-Identifier: Apache-2.0
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "board/generic_board.hpp"
#include "host/elf.hpp"
#include "host/semihosting.hpp"

namespace {

using namespace fluffy;

// Exit codes for runs that do not end with the firmware exiting. Firmware codes can be
// the same, so a message always goes to standard error as well.
constexpr int kLimitReached = 124;
constexpr int kCannotRun = 125;
constexpr int kFirmwareStuck = 126;

constexpr const char* kUsage =
    "usage: fluffy run [options] <firmware.elf>\n"
    "       fluffy --version | --help\n"
    "\n"
    "Runs firmware on a generic Cortex-M0+ board and exits with its exit code.\n"
    "\n"
    "  --max-cycles <n>  stop after this many cycles, with exit code 124\n"
    "  --stats           print instruction and cycle counts to standard error\n";

struct Options {
  std::string path;
  Cycle max_cycles = kNever;
  bool stats = false;
};

std::optional<Options> parse(const std::vector<std::string_view>& args) {
  Options options;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (arg == "--stats") {
      options.stats = true;
    } else if (arg == "--max-cycles" && i + 1 < args.size()) {
      const std::string_view text = args[++i];
      const auto [end, error] =
          std::from_chars(text.data(), text.data() + text.size(), options.max_cycles);
      if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    } else if (!arg.starts_with('-') && options.path.empty()) {
      options.path = arg;
    } else {
      return std::nullopt;
    }
  }
  if (options.path.empty()) return std::nullopt;
  return options;
}

int run(const Options& options) {
  std::ifstream stream(options.path, std::ios::binary);
  const std::vector<std::uint8_t> file{std::istreambuf_iterator<char>(stream), {}};
  if (!stream) {
    std::fprintf(stderr, "fluffy: cannot read %s\n", options.path.c_str());
    return kCannotRun;
  }
  const auto parsed = parse_elf(file);
  if (const auto* error = std::get_if<ElfError>(&parsed)) {
    std::fprintf(stderr, "fluffy: %s: %s\n", options.path.c_str(), error->message.c_str());
    return kCannotRun;
  }

  GenericBoard board({.core = {.mpu = true}, .uart_output = [](char c) { std::fputc(c, stdout); }});
  Semihosting semihosting(board.system(), board.port(), board.cpu(), [](std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
  });
  board.on_breakpoint = [&](std::uint32_t comment) { return semihosting.handle(comment); };
  const std::string problem = load_elf(std::get<ElfImage>(parsed), board.system(), board.port());
  if (!problem.empty()) {
    std::fprintf(stderr, "fluffy: %s: %s\n", options.path.c_str(), problem.c_str());
    return kCannotRun;
  }

  const auto started = std::chrono::steady_clock::now();
  const StopReason reason = board.system().run(options.max_cycles);
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
  std::fflush(stdout);

  const Cpu& cpu = board.cpu();
  if (options.stats) {
    std::fprintf(stderr, "%llu instructions, %llu cycles, %.1f million instructions per second\n",
                 static_cast<unsigned long long>(cpu.instructions()),
                 static_cast<unsigned long long>(cpu.cycle()),
                 static_cast<double>(cpu.instructions()) / elapsed.count() / 1e6);
  }
  if (const auto code = semihosting.exit_code()) return static_cast<int>(*code & 0xFF);
  if (reason == StopReason::Limit) {
    std::fprintf(stderr, "fluffy: cycle limit reached at pc 0x%08X\n", cpu.reg(15));
    return kLimitReached;
  }
  std::fprintf(stderr, "fluffy: firmware %s at pc 0x%08X\n",
               cpu.locked_up() ? "locked up" : "is asleep with nothing to wake it", cpu.reg(15));
  return kFirmwareStuck;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string_view> args(argv + 1, argv + argc);
  if (args.size() == 1 && args[0] == "--version") {
    std::puts("fluffy " FLUFFY_VERSION);
    return 0;
  }
  if (args.size() == 1 && args[0] == "--help") {
    std::fputs(kUsage, stdout);
    return 0;
  }
  if (!args.empty() && args[0] == "run") {
    if (const auto options = parse({args.begin() + 1, args.end()})) {
      try {
        return run(*options);
      } catch (const std::exception& e) {
        std::fprintf(stderr, "fluffy: %s\n", e.what());
        return kCannotRun;
      }
    }
  }
  std::fputs(kUsage, stderr);
  return 2;
}
