// SPDX-License-Identifier: Apache-2.0
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "board/board.hpp"
#include "board/svd.hpp"
#include "host/bench.hpp"
#include "host/elf.hpp"
#include "host/firmware.hpp"
#include "host/gdb_session.hpp"
#include "host/semihosting.hpp"
#include "host/stale.hpp"
#include "host/suite.hpp"

namespace {

using namespace fluffy;

// Exit codes for runs that do not end with the firmware exiting. Firmware codes can be
// the same, so a message always goes to standard error as well.
constexpr int kLimitReached = 124;
constexpr int kCannotRun = 125;
constexpr int kFirmwareStuck = 126;

constexpr const char* kUsage =
    "usage: fluffy run [options] <firmware.elf>\n"
    "       fluffy test [options] <suite.toml>\n"
    "       fluffy svd <file.svd> [<peripheral> [<prefix>]] [-o <header.h>]\n"
    "       fluffy --version | --help\n"
    "\n"
    "Runs firmware and exits with its exit code. Without --board, the board is a generic\n"
    "one with Cortex-M0+ cores.\n"
    "\n"
    "  --board <file>    the board, described in a TOML file. See docs/BOARDS.md\n"
    "  --core <type>     the generic board's cores: cortex-m0plus (the default),\n"
    "                    cortex-m4 (single-precision FPU), experimental cortex-m7\n"
    "                    (double-precision FPU) or cortex-m33 (FPU and Security\n"
    "                    extension)\n"
    "  --cores <n>       number of cores on the generic board, from 1 to 8. The first one\n"
    "                    starts the others\n"
    "  --gdb <port>      wait for GDB on this local port, and let it control the run\n"
    "  --max-cycles <n>  stop after this many cycles, with exit code 124\n"
    "  --timeout-ms <n> stop after this much host time, with exit code 124\n"
    "  --terminal <uart> expose a UART as a host pseudo-terminal\n"
    "  --hz <n>          pace guest cycles at this frequency (run or test)\n"
    "  --slice <n>       let the cores take turns in slices of <n> cycles, as\n"
    "                    fluffy_options.core_slice_cycles does: faster, the same on\n"
    "                    every run, but no longer cycle-exact between cores\n"
    "  --stats           print instruction and cycle counts to standard error\n"
    "\n"
    "fluffy test runs a firmware suite. See docs/TESTING.md. Optional reports:\n"
    "  --junit <file>    JUnit XML results\n"
    "  --trace <file>    CSV instruction trace\n"
    "  --coverage <file> CSV instruction hit counts\n"
    "  --profile <file>  CSV function instruction counts\n"
    "\n"
    "fluffy svd lists the peripherals in an SVD file or, given one, writes a C header\n"
    "declaring its registers for include/fluffy/model.h. Names start with <prefix>, which\n"
    "is the peripheral's name and an underscore if not given.\n";

struct Options {
  std::string path;
  std::optional<Cycle> max_cycles;
  std::optional<unsigned> cores;
  std::optional<CoreType> core;
  std::optional<std::string> board;
  std::optional<std::uint16_t> gdb_port;
  Cycle slice = 0;
  bool stats = false;
  BenchOptions bench;
};

template <typename T>
bool parse_number(std::string_view text, T& value) {
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  return error == std::errc{} && end == text.data() + text.size();
}

std::optional<Options> parse(const std::vector<std::string_view>& args) {
  Options options;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (arg == "--stats") {
      options.stats = true;
    } else if (arg == "--max-cycles" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.max_cycles.emplace())) return std::nullopt;
    } else if (arg == "--hz" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.bench.hz) || !options.bench.hz) return std::nullopt;
    } else if (arg == "--timeout-ms" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.bench.timeout_ms) || !options.bench.timeout_ms)
        return std::nullopt;
    } else if (arg == "--terminal" && i + 1 < args.size()) {
      options.bench.terminal = args[++i];
      if (options.bench.terminal.empty()) return std::nullopt;
    } else if (arg == "--slice" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.slice) || options.slice == 0) return std::nullopt;
    } else if (arg == "--cores" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.cores.emplace())) return std::nullopt;
    } else if (arg == "--core" && i + 1 < args.size()) {
      const std::string_view type = args[++i];
      if (type == "cortex-m0plus") {
        options.core = CoreType::CortexM0Plus;
      } else if (type == "cortex-m4") {
        options.core = CoreType::CortexM4;
      } else if (type == "cortex-m7") {
        options.core = CoreType::CortexM7;
      } else if (type == "cortex-m33") {
        options.core = CoreType::CortexM33;
      } else {
        return std::nullopt;
      }
    } else if (arg == "--board" && i + 1 < args.size()) {
      options.board = std::string(args[++i]);
      if (options.board->empty()) return std::nullopt;
    } else if (arg == "--gdb" && i + 1 < args.size()) {
      if (!parse_number(args[++i], options.gdb_port.emplace())) return std::nullopt;
    } else if (!arg.starts_with('-') && options.path.empty()) {
      options.path = arg;
    } else {
      return std::nullopt;
    }
  }
  if (options.gdb_port &&
      (options.bench.hz || options.bench.timeout_ms || !options.bench.terminal.empty()))
    return std::nullopt;
  if (options.path.empty() || ((options.cores || options.core) && options.board)) {
    return std::nullopt;
  }
  return options;
}

std::optional<SuiteOptions> parse_suite(const std::vector<std::string_view>& args) {
  SuiteOptions options;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const auto arg = args[i];
    if (!arg.starts_with('-') && options.suite.empty()) {
      options.suite = arg;
      continue;
    }
    if (++i >= args.size() || args[i].empty()) return std::nullopt;
    if (arg == "--hz") {
      if (!parse_number(args[i], options.hz) || !options.hz) return std::nullopt;
    } else if (arg == "--junit")
      options.junit = args[i];
    else if (arg == "--trace")
      options.trace = args[i];
    else if (arg == "--coverage")
      options.coverage = args[i];
    else if (arg == "--profile")
      options.profile = args[i];
    else
      return std::nullopt;
  }
  if (options.suite.empty()) return std::nullopt;
  return options;
}

int exit_status(std::uint32_t code) {
  return code != 0 && (code & 0xFF) == 0 ? 1 : static_cast<int>(code & 0xFF);
}

// Lets GDB control the board's cores until it goes. Returns the exit status, or nothing if GDB
// has detached and the firmware is to run on.
std::optional<int> debug(std::uint16_t gdb_port, Board& board, Semihosting& semihosting) {
  GdbSession::Target target{.system = board.system(),
                            .cores = {},
                            .reset =
                                [&] {
                                  semihosting.reset();
                                  board.reset();
                                },
                            .exit_code = [&] { return semihosting.exit_code(); }};
  for (unsigned i = 0; i < board.core_count(); ++i)
    target.cores.push_back(
        {board.core(i), board.port(i), [&board, i] { return board.core_now(i); }});
  GdbSession session(std::move(target));
  session.reset();
  std::string failure;
  const bool served = serve_gdb(
      session, gdb_port,
      [](std::uint16_t port) {
        std::fprintf(stderr, "fluffy: waiting for GDB on localhost:%u\n", unsigned{port});
      },
      failure);
  std::fflush(stdout);
  if (!served) {
    std::fprintf(stderr, "fluffy: %s\n", failure.c_str());
    return kCannotRun;
  }
  const auto code = semihosting.exit_code();
  if (code || !session.detached()) return code ? exit_status(*code) : 0;
  std::fprintf(stderr, "fluffy: GDB has detached, so the firmware runs on\n");
  return std::nullopt;
}

// Runs the firmware loaded on a board's RV32 harts, of which `hart` is the first.
int run_riscv(const Options& options, Board& board, riscv::Hart& hart, Semihosting& semihosting,
              Bench& bench) {
  if (options.gdb_port) {
    if (const auto status = debug(*options.gdb_port, board, semihosting)) return *status;
  }

  const Cycle start = board.system().now();
  const Cycle until = !options.max_cycles || *options.max_cycles >= kNever - start
                          ? kNever
                          : start + *options.max_cycles;
  const auto started = std::chrono::steady_clock::now();
  const RunEnd reason = bench.run(board, until);
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
  std::fflush(stdout);
  if (options.stats) {
    std::uint64_t instructions = 0;
    for (unsigned i = 0; i < board.core_count(); ++i) instructions += board.hart(i)->instructions();
    const double mips =
        elapsed.count() > 0.0 ? static_cast<double>(instructions) / elapsed.count() / 1e6 : 0.0;
    std::fprintf(stderr, "%llu instructions, %llu cycles, %.1f million instructions per second\n",
                 static_cast<unsigned long long>(instructions),
                 static_cast<unsigned long long>(board.system().now()), mips);
#ifdef FLUFFY_DBT
    for (unsigned i = 0; i < board.core_count(); ++i) {
      const riscv::Hart& each = *board.hart(i);
      std::fprintf(stderr,
                   "hart translated %llu of %llu guest instructions (%llu word transfers)\n",
                   static_cast<unsigned long long>(each.translated_instructions()),
                   static_cast<unsigned long long>(each.instructions()),
                   static_cast<unsigned long long>(each.translated_words()));
    }
#endif
  }
  if (reason == RunEnd::Timeout) {
    std::fprintf(stderr, "fluffy: host timeout at pc 0x%08X\n", hart.pc());
    return kLimitReached;
  }
  if (const auto code = semihosting.exit_code()) return exit_status(*code);
  if (reason == RunEnd::Limit) {
    std::fprintf(stderr, "fluffy: cycle limit reached at pc 0x%08X\n", hart.pc());
    return kLimitReached;
  }
  std::fprintf(stderr, "fluffy: firmware is asleep with nothing to wake it at pc 0x%08X\n",
               hart.pc());
  return kFirmwareStuck;
}

int run(const Options& options) {
  std::ifstream stream(options.path, std::ios::binary);
  const std::vector<std::uint8_t> file{std::istreambuf_iterator<char>(stream), {}};
  if (!stream) {
    std::fprintf(stderr, "fluffy: cannot read %s\n", options.path.c_str());
    return kCannotRun;
  }
  const unsigned cores = options.cores.value_or(1);
  if (cores == 0 || cores > GenericBoard::kMaxCores) {
    std::fprintf(stderr, "fluffy: --cores must be from 1 to %u\n", GenericBoard::kMaxCores);
    return kCannotRun;
  }
  Board* described = nullptr;  // For warnings, which can name what was accessed.
  Board::Options board_options{
      .uart_output = [](char c) { std::fputc(c, stdout); },
      .warn =
          [&](const AccessProblem& p) {
            const bool unmapped = p.kind == AccessProblem::Kind::Unmapped;
            std::fflush(stdout);
            std::fprintf(stderr, "fluffy: warning: %s %s of %u bytes at 0x%08X (%s), ignored\n",
                         unmapped ? "unmapped" : "unmodelled", p.write ? "write" : "read",
                         static_cast<unsigned>(p.size), p.addr,
                         described == nullptr ? "?" : described->describe(p.addr).c_str());
          }};
  Bench bench(options.bench);
  std::unique_ptr<Board> created;
  try {
    if (!options.board) {
      // The generic M4 and M7 match the priority width of QEMU's AN386 and AN500,
      // so BASEPRI masks the same exceptions. An M33 has all its options, as on
      // QEMU's AN505, and runs in Secure state.
      const CoreType type = options.core.value_or(CoreType::CortexM0Plus);
      const bool m4 = type == CoreType::CortexM4;
      const bool m7 = type == CoreType::CortexM7;
      const bool m33 = type == CoreType::CortexM33;
      const CoreConfig core{.type = type,
                            .mpu = true,
                            .fpu = m4 || m7 || m33,
                            .dsp = m4 || m7 || m33,
                            .trustzone = m33,
                            .priority_bits = (m4 || m7) ? 8U : 0U,
                            .bitband = m4};
      created = std::make_unique<Board>(GenericBoard::describe({.core = core, .cores = cores}),
                                        std::move(board_options));
    } else {
      created = std::make_unique<Board>(load_board(*options.board), std::move(board_options));
    }
  } catch (const BoardFileError& error) {
    std::fprintf(stderr, "fluffy: %s\n", error.what());
    return kCannotRun;
  }
  Board& board = *created;
  described = &board;
  StaleWarnings stale(board, [](const std::string& text) {
    std::fflush(stdout);
    std::fprintf(stderr, "fluffy: warning: %s\n", text.c_str());
  });
  bench.connect(board);
  const auto parsed = parse_firmware(file, board.spec());
  if (const auto* error = std::get_if<ElfError>(&parsed)) {
    std::fprintf(stderr, "fluffy: %s: %s\n", options.path.c_str(), error->message.c_str());
    return kCannotRun;
  }
  if (options.slice != 0) board.system().set_slice(options.slice);
  Semihosting semihosting(board.system(), [](std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
  });
  const std::string problem = install_firmware(board, std::get<ElfImage>(parsed), semihosting);
  if (!problem.empty()) {
    std::fprintf(stderr, "fluffy: %s: %s\n", options.path.c_str(), problem.c_str());
    return kCannotRun;
  }
  if (riscv::Hart* hart = board.hart()) {
    return run_riscv(options, board, *hart, semihosting, bench);
  }

  if (options.gdb_port) {
    if (const auto status = debug(*options.gdb_port, board, semihosting)) return *status;
  }

  const Cycle start = board.system().now();
  const Cycle until = !options.max_cycles || *options.max_cycles >= kNever - start
                          ? kNever
                          : start + *options.max_cycles;
  const auto started = std::chrono::steady_clock::now();
  const RunEnd reason = bench.run(board, until);
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
  std::fflush(stdout);
  stale.finish();

  const Cpu& cpu = board.cpu();
  if (options.stats) {
    std::uint64_t instructions = 0;
    for (unsigned i = 0; i < board.cores(); ++i) instructions += board.cpu(i).instructions();
    const double mips =
        elapsed.count() > 0.0 ? static_cast<double>(instructions) / elapsed.count() / 1e6 : 0.0;
    std::fprintf(stderr, "%llu instructions, %llu cycles, %.1f million instructions per second\n",
                 static_cast<unsigned long long>(instructions),
                 static_cast<unsigned long long>(board.system().now()), mips);
#ifdef FLUFFY_DBT
    for (unsigned i = 0; i < board.cores(); ++i) {
      const auto& core = board.cpu(i);
      if (core.config().type == CoreType::CortexM4) {
        std::fprintf(stderr,
                     "core %u translated %llu of %llu guest instructions (%llu word transfers)\n",
                     i, static_cast<unsigned long long>(core.translated_instructions()),
                     static_cast<unsigned long long>(core.instructions()),
                     static_cast<unsigned long long>(core.translated_words()));
      }
    }
#endif
  }
  if (reason == RunEnd::Timeout) {
    std::fprintf(stderr, "fluffy: host timeout at pc 0x%08X\n", cpu.reg(15));
    return kLimitReached;
  }
  if (const auto code = semihosting.exit_code()) return exit_status(*code);
  if (reason == RunEnd::Limit) {
    std::fprintf(stderr, "fluffy: cycle limit reached at pc 0x%08X\n", cpu.reg(15));
    return kLimitReached;
  }
  bool any_locked_up = false;
  Addr report_pc = cpu.reg(15);
  for (unsigned i = 0; i < board.cores(); ++i) {
    if (board.cpu(i).locked_up()) {
      any_locked_up = true;
      report_pc = board.cpu(i).reg(15);
      break;
    }
  }
  std::fprintf(stderr, "fluffy: firmware %s at pc 0x%08X\n",
               any_locked_up ? "locked up" : "is asleep with nothing to wake it", report_pc);
  return kFirmwareStuck;
}

int svd(std::vector<std::string_view> args) {
  std::optional<std::string> output;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "-o") {
      if (output || i + 1 >= args.size() || args[i + 1].empty()) {
        std::fputs(kUsage, stderr);
        return 2;
      }
      output = std::string(args[i + 1]);
      args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
                 args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
      break;
    }
  }
  if (args.empty() || args.size() > 3 || (args.size() == 1 && output)) {
    std::fputs(kUsage, stderr);
    return 2;
  }
  try {
    const SvdDevice device = load_svd(std::string(args[0]));
    if (args.size() == 1) {
      for (const SvdPeripheral& p : device.peripherals) {
        std::printf("%-24s 0x%08X  %zu registers\n", p.name.c_str(), p.base, p.registers.size());
      }
      return 0;
    }
    const SvdPeripheral* peripheral = device.find(args[1]);
    if (peripheral == nullptr) {
      std::fprintf(stderr, "fluffy: there is no peripheral %.*s in %.*s\n",
                   static_cast<int>(args[1].size()), args[1].data(),
                   static_cast<int>(args[0].size()), args[0].data());
      return kCannotRun;
    }
    const std::string prefix = args.size() == 3 ? std::string(args[2]) : peripheral->name + "_";
    const std::string header = svd_to_c(*peripheral, prefix);
    if (!output) {
      std::fputs(header.c_str(), stdout);
      return 0;
    }
    std::ofstream file(*output, std::ios::binary);
    file << header;
    if (!file.flush()) {
      std::fprintf(stderr, "fluffy: cannot write %s\n", output->c_str());
      return kCannotRun;
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fluffy: %s\n", e.what());
    return kCannotRun;
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string_view> args =
      argc > 1 ? std::vector<std::string_view>(argv + 1, argv + argc)
               : std::vector<std::string_view>{};
  if (args.size() == 1 && args[0] == "--version") {
    std::puts("fluffy " FLUFFY_VERSION);
    return 0;
  }
  if (args.size() == 1 && args[0] == "--help") {
    std::fputs(kUsage, stdout);
    return 0;
  }
  if (!args.empty() && args[0] == "svd") return svd({args.begin() + 1, args.end()});
  try {
    if (!args.empty() && args[0] == "test") {
      if (const auto options = parse_suite(args)) return run_suite(*options);
    } else if (!args.empty() && args[0] == "run") {
      if (const auto options = parse({args.begin() + 1, args.end()})) return run(*options);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fluffy: %s\n", e.what());
    return kCannotRun;
  }
  std::fputs(kUsage, stderr);
  return 2;
}
