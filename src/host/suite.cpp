// SPDX-License-Identifier: Apache-2.0
#include "host/suite.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

#include "board/gpio.hpp"
#include "board/serial_port.hpp"
#include "board/toml.hpp"
#include "host/bench.hpp"
#include "host/elf.hpp"
#include "host/firmware.hpp"
#include "host/semihosting.hpp"
#include "host/stale.hpp"

namespace fluffy {
namespace {

using std::runtime_error;
using std::string;
using std::string_view;
using toml::Value;

// Reject misspelled options, especially expectations that would silently
// turn a failing test into a check for a successful exit.
void keys(const Value& table, std::initializer_list<string_view> allowed) {
  const auto* entries = std::get_if<toml::Table>(&table.data);
  if (!entries) throw runtime_error("expected a table at line " + std::to_string(table.line));
  for (const auto& entry : *entries) {
    if (std::find(allowed.begin(), allowed.end(), entry.key) == allowed.end()) {
      throw runtime_error("unknown key " + entry.key + " at line " +
                          std::to_string(entry.value.line));
    }
  }
}

template <class T>
const T& get(const Value& table, string_view key) {
  if (const auto* value = table.find(key)) {
    if (const auto* data = std::get_if<T>(&value->data)) return *data;
  }
  throw runtime_error("missing or invalid " + string(key) + " in table at line " +
                      std::to_string(table.line));
}

string text(const Value& table, string_view key, string fallback = {}) {
  if (!table.find(key)) return fallback;
  const string& value = get<string>(table, key);
  if (value.empty() || value.find('\0') != string::npos)
    throw runtime_error("invalid " + string(key));
  return value;
}

template <class T = std::uint32_t>
T number(const Value& table, string_view key) {
  const auto value = get<std::int64_t>(table, key);
  if (value < 0 || static_cast<Cycle>(value) > std::numeric_limits<T>::max())
    throw runtime_error("out of range: " + string(key));
  return static_cast<T>(value);
}

struct Test {
  string name, firmware;
  Cycle limit = 100000000;
  unsigned timeout = 10000;
  std::uint32_t exit_code = 0;
  bool fail_on_stale = false;
  string uart, pass_uart, fail_uart, pass_symbol, fail_symbol;
  toml::Array events;
};

Test parse_case(const Value& root, const Value& table) {
  keys(table, {"name", "firmware", "max-cycles", "timeout-ms", "exit", "uart", "pass-uart",
               "fail-uart", "pass-symbol", "fail-symbol", "events", "fail-on-stale-data"});
  Test test;
  test.name = text(table, "name");
  for (const Value* source : {&root, &table}) {
    test.firmware = text(*source, "firmware", test.firmware);
    if (source->find("max-cycles")) test.limit = number<Cycle>(*source, "max-cycles");
    if (source->find("timeout-ms")) test.timeout = number(*source, "timeout-ms");
  }
  if (test.name.empty() || test.firmware.empty())
    throw runtime_error("test needs name and firmware");
  if (!test.limit || !test.timeout) throw runtime_error("limits must be positive");
  test.uart = text(table, "uart", "uart0");
  test.pass_uart = text(table, "pass-uart");
  test.fail_uart = text(table, "fail-uart");
  test.pass_symbol = text(table, "pass-symbol");
  test.fail_symbol = text(table, "fail-symbol");
  if (table.find("exit")) test.exit_code = number(table, "exit");
  if ((!test.pass_symbol.empty() && !test.pass_uart.empty()) ||
      (table.find("exit") && (!test.pass_symbol.empty() || !test.pass_uart.empty())))
    throw runtime_error("choose one of exit, pass-symbol and pass-uart");
  if (table.find("fail-on-stale-data")) test.fail_on_stale = get<bool>(table, "fail-on-stale-data");
  if (table.find("events")) test.events = get<toml::Array>(table, "events");
  return test;
}

template <class T>
T& peripheral(Board& board, const string& name) {
  auto* device = dynamic_cast<T*>(board.device(name));
  if (!device) throw runtime_error("missing peripheral or wrong type: " + name);
  return *device;
}

// An interrupt for an RV32 hart: a level, or on a board with an interrupt matrix, which can latch
// it, a pulse of one cycle.
std::function<void()> hart_interrupt(Board& board, const Value& event) {
  keys(event, {"at", "action", "core", "irq", "level"});
  const unsigned core = event.find("core") ? number(event, "core") : 0;
  const unsigned irq = number(event, "irq");
  if (core >= board.core_count() || irq >= board.interrupts(core))
    throw runtime_error("invalid interrupt or core");
  for (const PeripheralSpec& p : board.spec().peripherals) {
    if (std::find(p.irqs.begin(), p.irqs.end(), irq) != p.irqs.end() &&
        std::find(p.cores.begin(), p.cores.end(), core) != p.cores.end())
      throw runtime_error("interrupt " + std::to_string(irq) + " belongs to " + p.name);
  }
  if (event.find("level")) {
    return
        [&board, core, irq, level = get<bool>(event, "level")] { board.set_irq(core, irq, level); };
  }
  if (core != 0 || !board.has_interrupt_matrix())
    throw runtime_error("irq needs level on a hart without an interrupt matrix");
  auto end = std::make_shared<Event>([&board, irq] { board.set_irq(0, irq, false); });
  return [&board, irq, end] {
    board.set_irq(0, irq, true);
    if (!end->pending()) board.system().schedule(*end, 1);
  };
}

std::function<void()> action(Board& board, Semihosting& host, const Value& event) {
  const string kind = text(event, "action");
  if (kind == "uart") {
    keys(event, {"at", "action", "device", "text"});
    auto& uart = peripheral<SerialPort>(board, text(event, "device", "uart0"));
    return [&uart, bytes = get<string>(event, "text")] { uart.receive(bytes); };
  }
  if (kind == "gpio") {
    keys(event, {"at", "action", "device", "value", "mask"});
    auto& gpio = peripheral<Gpio>(board, text(event, "device", "gpio0"));
    const auto mask = event.find("mask") ? number(event, "mask") : ~0U;
    return [&gpio, mask, value = number(event, "value")] { gpio.drive(value, mask); };
  }
  auto& system = board.system();
  if (kind == "irq" && board.hart() != nullptr) return hart_interrupt(board, event);
  if (kind == "irq") {
    keys(event, {"at", "action", "core", "irq"});
    const unsigned core = event.find("core") ? number(event, "core") : 0;
    const unsigned irq = number(event, "irq");
    if (core >= board.cores() || irq >= core_config(board.spec(), core).irq_count)
      throw runtime_error("invalid interrupt or core");
    return [&, core, irq] { board.cpu(core).pend_irq(irq, system.now()); };
  }
  if (kind == "flip") {
    keys(event, {"at", "action", "address", "mask"});
    const Addr address = number(event, "address");
    const auto mask = number<std::uint8_t>(event, "mask");
    if (!mask) throw runtime_error("empty flip mask");
    return [&, address, mask] {
      std::array<std::uint8_t, 1> byte{};
      if (!system.debug_read(board.port(), address, byte))
        throw runtime_error("cannot read flip address");
      byte[0] ^= mask;
      if (!system.debug_write(board.port(), address, byte))
        throw runtime_error("cannot write flip address");
    };
  }
  if (kind == "bus-error") {
    keys(event, {"at", "action", "address", "size"});
    const Addr address = number(event, "address");
    const unsigned size = event.find("size") ? number(event, "size") : 4;
    if (address % 4 || !size || size % 4 || !system.mapped(board.port(), address, size))
      throw runtime_error("bus-error needs a mapped word-aligned range");
    return [&, address, size] { system.protect_all(address, size, 0); };
  }
  if (kind == "reset") {
    keys(event, {"at", "action"});
    return [&] {
      host.reset();
      board.reset();
    };
  }
  throw runtime_error("unknown event action: " + kind);
}

struct Result {
  string name, output, failure;
  Cycle cycles = 0;
  double seconds = 0;
  void log(string_view data) {
    constexpr std::size_t cap = 65536;
    output.append(data.substr(0, cap - output.size()));
  }
};

std::ofstream report(const string& path, string_view header) {
  std::ofstream file;
  if (!path.empty()) {
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(path);
    file << header;
  }
  return file;
}

string csv(string_view value) {
  string escaped = "\"";
  for (char c : value) {
    if (c == '"') escaped += '"';
    escaped += c;
  }
  return escaped + '"';
}

struct Reports {
  std::ofstream trace, coverage, profile;
  explicit Reports(const SuiteOptions& options)
      : trace(report(options.trace, "test,cycle,core,pc\n")),
        coverage(report(options.coverage, "test,core,pc,hits\n")),
        profile(report(options.profile, "test,core,function,instructions\n")) {}
};

class Analysis {
 public:
  Analysis(Reports& reports, Board& board, const string& name)
      : reports_(reports), name_(csv(name)), hits_(board.core_count()) {
    if (!reports.trace.is_open() && !reports.coverage.is_open() && !reports.profile.is_open())
      return;
    for (unsigned core = 0; core < board.core_count(); ++core) {
      board.core(core).trace_instructions([this, core](Cycle dispatch, Addr pc) {
        if (reports_.trace.is_open()) {
          // Two decimal integers (20 + 10 digits), a 32-bit hex PC and separators.
          char row[48];
          char* p = std::to_chars(row, row + 20, dispatch).ptr;
          *p++ = ',';
          p = std::to_chars(p, p + 10, core).ptr;
          *p++ = ',';
          *p++ = '0';
          *p++ = 'x';
          p = std::to_chars(p, p + 8, pc, 16).ptr;
          *p++ = '\n';
          reports_.trace << name_ << ',';
          reports_.trace.write(row, p - row);
        }
        if (reports_.coverage.is_open() || reports_.profile.is_open()) ++hits_[core][pc];
      });
    }
  }

  void finish(const std::vector<CodeSymbol>& symbols) {
    std::map<Addr, const CodeSymbol*> functions;
    if (reports_.profile.is_open()) {
      for (const auto& symbol : symbols) {
        if (symbol.function && symbol.size) functions[symbol.address] = &symbol;
      }
    }
    for (unsigned core = 0; core < hits_.size(); ++core) {
      std::map<string, Cycle> counts;
      for (const auto& [pc, hits] : hits_[core]) {
        if (reports_.coverage.is_open()) {
          reports_.coverage << name_ << ',' << core << ",0x" << std::hex << pc << std::dec << ','
                            << hits << '\n';
        }
        if (!reports_.profile.is_open()) continue;
        auto it = functions.upper_bound(pc);
        const auto* fn = it == functions.begin() ? nullptr : std::prev(it)->second;
        counts[fn && pc - fn->address < fn->size ? fn->name : "<unknown>"] += hits;
      }
      for (const auto& [function, hits] : counts)
        reports_.profile << name_ << ',' << core << ',' << csv(function) << ',' << hits << '\n';
    }
  }

 private:
  Reports& reports_;
  string name_;
  std::vector<std::map<Addr, Cycle>> hits_;
};

Addr resolve(const std::vector<CodeSymbol>& symbols, const string& name) {
  std::optional<Addr> address;
  for (const auto& symbol : symbols) {
    if (symbol.name != name) continue;
    if (address && *address != symbol.address) throw runtime_error("ambiguous symbol " + name);
    address = symbol.address;
  }
  if (!address) throw runtime_error("missing code symbol " + name);
  return *address;
}

// Where an RV32 hart is, and its last trap, which often says why it got there.
string state(const riscv::Hart& hart, const string& name) {
  const auto hex = [](std::uint32_t value) {
    std::array<char, 16> out{};
    std::snprintf(out.data(), out.size(), "0x%08X", value);
    return string(out.data());
  };
  string text = " (" + name + string(riscv::profile_name(hart.config().profile)) + " at pc " +
                hex(hart.running_or_next());
  if (const auto& trap = hart.last_trap()) {
    const bool interrupt = (trap->cause & riscv::kInterruptBit) != 0;
    text += string(", last trap ") + (interrupt ? "interrupt " : "cause ") +
            std::to_string(trap->cause & ~riscv::kInterruptBit) + " at " + hex(trap->pc);
    if (!interrupt) text += " value " + hex(trap->value);
  }
  return text + ")";
}

// Why a run that ended without a match on the UART failed, or nothing if it passed.
string outcome(const Test& test, Board& board, const Semihosting& host, RunEnd end,
               std::optional<Addr> pass, std::optional<Addr> fail) {
  bool locked_up = false;
  for (unsigned i = 0; i < board.core_count(); ++i) {
    const CoreView core = board.core(i);
    if (core.halt_reason() == HaltReason::Breakpoint) {
      const Addr at = core.current_instruction();
      if (fail == at) return "reached " + test.fail_symbol;
      return pass == at ? "" : "unexpected breakpoint";
    }
    locked_up |= core.locked_up();
  }
  if (locked_up) return "core locked up";
  if (const auto code = host.exit_code()) {
    if (pass || !test.pass_uart.empty()) return "exited before pass condition";
    if (*code == test.exit_code) return {};
    return "exit " + std::to_string(*code) + ", expected " + std::to_string(test.exit_code);
  }
  return end == RunEnd::Limit ? "guest cycle limit" : "stopped without a result";
}

void execute(const Test& test, const std::filesystem::path& directory, const BoardSpec& spec,
             unsigned hz, Reports& reports, Result& result) {
  std::ifstream input(directory / test.firmware, std::ios::binary);
  if (!input) throw runtime_error("cannot open " + test.firmware);
  const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
  const auto parsed = parse_firmware(bytes, spec);
  if (const auto* error = std::get_if<ElfError>(&parsed)) throw runtime_error(error->message);
  std::vector<CodeSymbol> symbols;
  if (reports.profile.is_open() || !test.pass_symbol.empty() || !test.fail_symbol.empty())
    symbols = code_symbols(bytes);
  std::optional<Addr> pass, fail;
  if (!test.pass_symbol.empty()) pass = resolve(symbols, test.pass_symbol);
  if (!test.fail_symbol.empty()) fail = resolve(symbols, test.fail_symbol);
  const bool match_uart = !test.pass_uart.empty() || !test.fail_uart.empty();
  bool matched = false;
  string recent;
  Board board(spec, {});
  StaleWarnings stale(board, [&](const string& text) { result.log("warning: " + text + "\n"); });
  auto& system = board.system();
  for (const PeripheralSpec& p : spec.peripherals) {
    auto* uart = dynamic_cast<SerialPort*>(board.device(p.name));
    if (uart == nullptr) continue;
    uart->set_output([&, selected = p.name == test.uart](char c) {
      result.log({&c, 1});
      if (!selected || !match_uart) return;
      recent += c;
      if (recent.size() > std::max(test.pass_uart.size(), test.fail_uart.size()))
        recent.erase(0, 1);
      if (!test.fail_uart.empty() && recent.ends_with(test.fail_uart)) {
        result.failure = "matched fail-uart";
        system.stop();
      } else if (!test.pass_uart.empty() && recent.ends_with(test.pass_uart)) {
        matched = true;
        system.stop();
      }
    });
  }
  if (match_uart) peripheral<SerialPort>(board, test.uart);
  Semihosting host(system, [&](string_view data) { result.log(data); });
  const string problem = install_firmware(board, std::get<ElfImage>(parsed), host);
  if (!problem.empty()) throw runtime_error(problem);
  for (unsigned i = 0; i < board.core_count(); ++i) {
    if (pass) board.core(i).add_breakpoint(*pass);
    if (fail) board.core(i).add_breakpoint(*fail);
  }
  Analysis analysis(reports, board, test.name);
  std::deque<std::function<void()>> callbacks;
  std::deque<Event> events;
  for (const auto& event : test.events) {
    const Cycle at = number<Cycle>(event, "at");
    if (at >= test.limit) throw runtime_error("event outside cycle limit");
    // Kept even if it runs now, as what it schedules may belong to it.
    auto& callback = callbacks.emplace_back(action(board, host, event));
    if (at == 0)
      callback();
    else
      system.schedule(events.emplace_back(callback), at);
  }
  Bench bench({.hz = hz, .timeout_ms = test.timeout, .terminal = {}});
  const RunEnd end = bench.run(board, test.limit);
  result.cycles = system.now();
  analysis.finish(symbols);
  stale.finish();
  if (end == RunEnd::Timeout) result.failure = "host timeout";
  if (result.failure.empty() && !matched)
    result.failure = outcome(test, board, host, end, pass, fail);
  if (result.failure.empty() && test.fail_on_stale && stale.any())
    result.failure = "the data cache was not maintained, see the warnings";
  if (!result.failure.empty() && board.hart() != nullptr) {
    for (unsigned i = 0; i < board.core_count(); ++i) {
      result.failure +=
          state(*board.hart(i), board.core_count() > 1 ? "core " + std::to_string(i) + ", " : "");
    }
  }
}

// UART and semihosting output may be arbitrary bytes, including XML control
// characters and invalid UTF-8. Keep these visible as hex escapes.
string xml(string_view data) {
  string escaped;
  for (char c : data) {
    const auto byte = static_cast<unsigned char>(c);
    switch (c) {
      case '&':
        escaped += "&amp;";
        break;
      case '<':
        escaped += "&lt;";
        break;
      case '>':
        escaped += "&gt;";
        break;
      case '"':
        escaped += "&quot;";
        break;
      default:
        if ((byte < 32 && c != '\n' && c != '\t') || byte >= 127) {
          constexpr char hex[] = "0123456789ABCDEF";
          escaped += "\\x";
          escaped += hex[byte >> 4];
          escaped += hex[byte & 15];
        } else
          escaped += c;
    }
  }
  return escaped;
}

void junit(const string& path, const string& name, const std::vector<Result>& results,
           unsigned failures) {
  auto file = report(path, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
  file << "<testsuite name=\"" << xml(name) << "\" tests=\"" << results.size() << "\" failures=\""
       << failures << "\" errors=\"0\">\n"
       << std::fixed;
  for (const auto& r : results) {
    file << "  <testcase classname=\"" << xml(name) << "\" name=\"" << xml(r.name) << "\" time=\""
         << r.seconds << "\">\n";
    if (!r.failure.empty()) file << "    <failure message=\"" << xml(r.failure) << "\"/>\n";
    file << "    <system-out>" << xml(r.output) << "</system-out>\n  </testcase>\n";
  }
  file << "</testsuite>\n";
  file.close();
}

}  // namespace

int run_suite(const SuiteOptions& options) {
  const std::filesystem::path path(options.suite);
  std::ifstream input(path);
  if (!input) throw runtime_error("cannot open " + options.suite);
  const string contents{std::istreambuf_iterator<char>(input), {}};
  auto parsed = toml::parse(contents);
  if (const auto* error = std::get_if<toml::Error>(&parsed))
    throw runtime_error(options.suite + ":" + std::to_string(error->line) + ": " + error->message);
  const auto& root = std::get<Value>(parsed);
  keys(root, {"name", "board", "firmware", "max-cycles", "timeout-ms", "test"});
  const auto name = text(root, "name", path.stem().string());
  const auto spec = root.find("board") ? load_board(path.parent_path() / text(root, "board"))
                                       : GenericBoard::describe({});
  const auto& cases = get<toml::Array>(root, "test");
  if (cases.empty()) throw runtime_error("empty test suite");
  std::set<string> names;
  std::vector<Test> tests;
  for (const auto& table : cases) {
    auto test = parse_case(root, table);
    if (!names.insert(test.name).second) throw runtime_error("duplicate test " + test.name);
    tests.push_back(std::move(test));
  }
  // Reject a report path that would truncate an input or another report.
  std::vector<std::filesystem::path> used{path};
  if (root.find("board")) used.push_back(path.parent_path() / text(root, "board"));
  for (const auto& test : tests) used.push_back(path.parent_path() / test.firmware);
  for (const auto* output : {&options.junit, &options.trace, &options.coverage, &options.profile}) {
    if (output->empty()) continue;
    const auto target = std::filesystem::weakly_canonical(std::filesystem::absolute(*output));
    for (const auto& file : used) {
      std::error_code ec;
      if (std::filesystem::weakly_canonical(std::filesystem::absolute(file)) == target ||
          std::filesystem::equivalent(file, target, ec))
        throw runtime_error("conflicting report path " + *output);
    }
    used.push_back(target);
  }
  Reports reports(options);
  unsigned failures = 0;
  std::vector<Result> results;
  for (const auto& test : tests) {
    auto& result = results.emplace_back();
    result.name = test.name;
    const auto start = std::chrono::steady_clock::now();
    try {
      execute(test, path.parent_path(), spec, options.hz, reports, result);
    } catch (const std::exception& error) {
      result.failure = error.what();
    }
    result.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const bool ok = result.failure.empty();
    if (!ok) ++failures;
    std::printf("%s %s (%llu cycles)%s%s\n", ok ? "PASS" : "FAIL", test.name.c_str(),
                static_cast<unsigned long long>(result.cycles), ok ? "" : ": ",
                result.failure.c_str());
  }
  for (auto* file : {&reports.trace, &reports.coverage, &reports.profile})
    if (file->is_open()) file->close();
  if (!options.junit.empty()) junit(options.junit, name, results, failures);
  return failures == 0 ? 0 : 1;
}

}  // namespace fluffy
