// SPDX-License-Identifier: Apache-2.0
//
// Follows "GDB Remote Serial Protocol" in the GDB manual. Packets come from outside, so
// everything in them is checked.
#include "host/gdb_session.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <thread>
#include <utility>

namespace fluffy {
namespace {

constexpr Cycle kSlice = 1'000'000;             // Between checks for an interrupt from GDB.
constexpr std::uint32_t kLongestRead = 0x2000;  // In bytes.

// Registers as GDB numbers them for M-profile, then the ones from the m-system feature.
constexpr unsigned kXpsr = 16;
constexpr std::array<std::uint32_t, 4> kSpecials{8, 9, 16, 20};  // msp, psp, primask, control.
constexpr unsigned kRegisters = kXpsr + 1 + static_cast<unsigned>(kSpecials.size());
// Then, with an FPU, D0 to D15 and FPSCR. GDB makes S0 to S31 from the D registers.
constexpr unsigned kDoubles = 16;
constexpr unsigned kFpscr = kRegisters + kDoubles;

constexpr std::string_view kTargetDescription =
    R"(<?xml version="1.0"?><!DOCTYPE target SYSTEM "gdb-target.dtd"><target version="1.0">)"
    R"(<architecture>arm</architecture><feature name="org.gnu.gdb.arm.m-profile">)"
    R"(<reg name="r0" bitsize="32"/><reg name="r1" bitsize="32"/><reg name="r2" bitsize="32"/>)"
    R"(<reg name="r3" bitsize="32"/><reg name="r4" bitsize="32"/><reg name="r5" bitsize="32"/>)"
    R"(<reg name="r6" bitsize="32"/><reg name="r7" bitsize="32"/><reg name="r8" bitsize="32"/>)"
    R"(<reg name="r9" bitsize="32"/><reg name="r10" bitsize="32"/><reg name="r11" bitsize="32"/>)"
    R"(<reg name="r12" bitsize="32"/><reg name="sp" bitsize="32" type="data_ptr"/>)"
    R"(<reg name="lr" bitsize="32"/><reg name="pc" bitsize="32" type="code_ptr"/>)"
    R"(<reg name="xpsr" bitsize="32"/></feature><feature name="org.gnu.gdb.arm.m-system">)"
    R"(<reg name="msp" bitsize="32" type="data_ptr"/><reg name="psp" bitsize="32" type="data_ptr"/>)"
    R"(<reg name="primask" bitsize="32"/><reg name="control" bitsize="32"/></feature>)";
constexpr std::string_view kVfpFeature = R"(<feature name="org.gnu.gdb.arm.vfp">)";
constexpr std::string_view kTargetEnd = "</target>";

constexpr std::string_view kError = "E01";

std::string to_hex(const std::uint8_t* bytes, std::size_t count) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string hex;
  hex.reserve(count * 2);
  for (std::size_t i = 0; i < count; ++i) {
    hex.push_back(kDigits[bytes[i] >> 4]);
    hex.push_back(kDigits[bytes[i] & 15]);
  }
  return hex;
}

std::string to_hex(std::string_view text) {
  return to_hex(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

// Registers travel as bytes in memory order.
std::string word_to_hex(std::uint32_t word) {
  const std::array<std::uint8_t, 4> bytes{
      static_cast<std::uint8_t>(word), static_cast<std::uint8_t>(word >> 8),
      static_cast<std::uint8_t>(word >> 16), static_cast<std::uint8_t>(word >> 24)};
  return to_hex(bytes.data(), bytes.size());
}

std::optional<std::uint32_t> number(std::string_view hex) {
  std::uint32_t value = 0;
  const auto [end, error] = std::from_chars(hex.data(), hex.data() + hex.size(), value, 16);
  if (hex.empty() || error != std::errc{} || end != hex.data() + hex.size()) return std::nullopt;
  return value;
}

std::optional<std::vector<std::uint8_t>> from_hex(std::string_view hex) {
  if (hex.size() % 2 != 0) return std::nullopt;
  std::vector<std::uint8_t> bytes;
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const auto byte = number(hex.substr(i, 2));
    if (!byte) return std::nullopt;
    bytes.push_back(static_cast<std::uint8_t>(*byte));
  }
  return bytes;
}

// Splits at the first separator. The second part is empty if there is none.
std::pair<std::string_view, std::string_view> split(std::string_view text, char separator) {
  const std::size_t at = text.find(separator);
  if (at == std::string_view::npos) return {text, {}};
  return {text.substr(0, at), text.substr(at + 1)};
}

std::string thread_name(std::size_t core) {
  std::array<char, 8> digits{};
  const auto result = std::to_chars(digits.begin(), digits.end(), core + 1, 16);
  return {digits.begin(), result.ptr};
}

Cycle add_slice(Cycle now) { return now >= kNever - kSlice ? kNever : now + kSlice; }

}  // namespace

GdbSession::GdbSession(Target target) : target_(std::move(target)) {
  fpu_ = std::any_of(target_.cores.begin(), target_.cores.end(),
                     [](const Core& c) { return c.cpu->has_fpu(); });
  description_ = kTargetDescription;
  if (fpu_) {
    description_ += kVfpFeature;
    for (unsigned d = 0; d < kDoubles; ++d) {
      description_ +=
          "<reg name=\"d" + std::to_string(d) + "\" bitsize=\"64\" type=\"ieee_double\"/>";
    }
    description_ += R"(<reg name="fpscr" bitsize="32" group="float"/></feature>)";
  }
  description_ += kTargetEnd;
}

unsigned GdbSession::register_count() const { return fpu_ ? kFpscr + 1 : kRegisters; }

std::size_t GdbSession::register_size(unsigned number) {
  return number >= kRegisters && number < kFpscr ? 8 : 4;
}

void GdbSession::reset() {
  target_.reset();
  target_.cores.front().cpu->halt();
  stopped_ = selected_ = stepped_ = 0;
  // If the vector table is bad, the core never gets that far.
  target_.system.run(add_slice(target_.system.now()));
}

bool GdbSession::select(std::string_view thread, std::size_t& core) const {
  if (thread == "0" || thread == "-1") {  // Any, or all.
    core = stopped_;
    return true;
  }
  const auto id = number(thread);
  if (!id || *id == 0 || *id > target_.cores.size()) return false;
  core = *id - 1;
  return true;
}

std::string GdbSession::handle(std::string_view packet, const std::function<bool()>& interrupted) {
  if (packet.empty()) return {};
  const std::string_view rest = packet.substr(1);
  switch (packet[0]) {
    case '?':
      return stop_reply();
    case 'g':
      return read_registers();
    case 'G':
      return write_registers(rest);
    case 'p': {
      const auto n = number(rest);
      return n && *n < register_count() ? read_register(*n) : std::string(kError);
    }
    case 'P': {
      const auto [name, value] = split(rest, '=');
      const auto n = number(name);
      const auto bytes = from_hex(value);
      if (!n || *n >= register_count() || !bytes || bytes->size() != register_size(*n)) {
        return std::string(kError);
      }
      std::uint64_t word = 0;
      for (std::size_t i = bytes->size(); i-- > 0;) word = word << 8 | (*bytes)[i];
      return std::string(write_register(*n, word) ? "OK" : kError);
    }
    case 'm':
      return read_memory(rest);
    case 'M':
      return write_memory(rest, false);
    case 'X':
      return write_memory(rest, true);
    case 'Z':
    case 'z':
      return change_point(packet);
    case 'H': {
      if (rest.empty()) return std::string(kError);
      std::size_t& core = rest[0] == 'c' ? stepped_ : selected_;
      return std::string(select(rest.substr(1), core) ? "OK" : kError);
    }
    case 'T': {
      std::size_t core = 0;
      return std::string(select(rest, core) ? "OK" : kError);
    }
    case 'c':
      return resume("c", interrupted);
    case 's':
      return resume("s:" + thread_name(stepped_), interrupted);
    case 'D':
      finished_ = detached_ = true;
      for (const Point& p : points_) {
        constexpr std::array kKinds{Cpu::Watch::Write, Cpu::Watch::Read, Cpu::Watch::Access};
        for (const Core& core : target_.cores) {
          if (p.type <= '1') {
            core.cpu->remove_breakpoint(p.addr);
          } else {
            core.cpu->remove_watchpoint(p.addr, p.size,
                                        kKinds[static_cast<std::size_t>(p.type - '2')]);
          }
        }
      }
      points_.clear();
      for (const Core& core : target_.cores) core.cpu->resume();
      return "OK";
    case 'k':
      finished_ = true;
      return {};
    case 'q':
    case 'Q':
      return query(packet);
    case 'v':
      if (packet == "vCont?") return "vCont;c;C;s;S";
      if (packet.starts_with("vCont;")) return resume(packet.substr(6), interrupted);
      if (packet.starts_with("vKill")) {
        finished_ = true;
        return "OK";
      }
      return {};
    default:
      return {};  // Not supported.
  }
}

std::string GdbSession::query(std::string_view packet) {
  if (packet.starts_with("qSupported")) {
    return "PacketSize=4000;qXfer:features:read+;vContSupported+;QStartNoAckMode+;"
           "swbreak+;hwbreak+";
  }
  if (packet == "QStartNoAckMode") return "OK";
  if (packet == "qAttached") return "1";
  if (packet == "qC") return "QC" + thread_name(stopped_);
  if (packet == "qfThreadInfo") {
    std::string list = "m";
    for (std::size_t i = 0; i < target_.cores.size(); ++i) {
      if (i != 0) list += ',';
      list += thread_name(i);
    }
    return list;
  }
  if (packet == "qsThreadInfo") return "l";
  if (packet.starts_with("qThreadExtraInfo,")) {
    std::size_t core = 0;
    if (!select(split(packet, ',').second, core)) return std::string(kError);
    const bool locked_up = target_.cores[core].cpu->locked_up();
    return to_hex("core " + std::to_string(core) + (locked_up ? ", locked up" : ""));
  }
  if (packet.starts_with("qRcmd,")) {
    const auto bytes = from_hex(packet.substr(6));
    if (!bytes) return std::string(kError);
    return monitor({reinterpret_cast<const char*>(bytes->data()), bytes->size()});
  }
  constexpr std::string_view kFeatures = "qXfer:features:read:target.xml:";
  if (packet.starts_with(kFeatures)) {
    const auto [offset_text, size_text] = split(packet.substr(kFeatures.size()), ',');
    const auto offset = number(offset_text);
    const auto size = number(size_text);
    const std::string_view description = description_;
    if (!offset || !size || *offset > description.size()) return std::string(kError);
    const std::string_view part = description.substr(*offset, *size);
    const bool last = *offset + part.size() == description.size();
    return (last ? "l" : "m") + std::string(part);
  }
  return {};
}

std::string GdbSession::monitor(std::string_view command) {
  if (command == "reset" || command == "reset halt") {
    reset();
    return "OK";
  }
  if (command == "cycles") {
    return to_hex(std::to_string(target_.system.now()) + "\n");
  }
  return to_hex("commands: reset, cycles\n");
}

std::string GdbSession::resume(std::string_view actions, const std::function<bool()>& interrupted) {
  // Validate every action before mutating any core, applying GDB's first-match rule per core.
  std::vector<char> chosen(target_.cores.size(), '\0');
  std::string_view remaining = actions;
  while (!remaining.empty()) {
    const auto [action, others] = split(remaining, ';');
    remaining = others;
    const auto [what, thread] = split(action, ':');
    if (what.empty()) return std::string(kError);
    const char kind = what[0];
    if (kind == 'c' || kind == 's') {
      if (what.size() != 1) return std::string(kError);
    } else if (kind == 'C' || kind == 'S') {
      if (what.size() != 3 || !number(what.substr(1))) return std::string(kError);
    } else {
      return std::string(kError);
    }
    if (thread.empty() || thread == "-1" || thread == "0") {
      for (char& slot : chosen) {
        if (slot == '\0') slot = kind;
      }
    } else {
      std::size_t core = stopped_;
      if (!select(thread, core)) return std::string(kError);
      if (chosen[core] == '\0') chosen[core] = kind;
    }
  }
  for (std::size_t i = 0; i < target_.cores.size(); ++i) {
    target_.cores[i].cpu->resume();
    if (chosen[i] == 's' || chosen[i] == 'S') target_.cores[i].cpu->step();
  }
  return run(interrupted);
}

std::string GdbSession::run(const std::function<bool()>& interrupted) {
  for (;;) {
    const StopReason reason = target_.system.run(add_slice(target_.system.now()));
    for (std::size_t i = 0; i < target_.cores.size(); ++i) {
      if (target_.cores[i].cpu->halt_reason() == Cpu::HaltReason::None) continue;
      stopped_ = selected_ = stepped_ = i;
      return stop_reply();
    }
    if (reason == StopReason::Stopped || target_.exit_code()) return stop_reply();
    for (std::size_t i = 0; i < target_.cores.size(); ++i) {
      if (!target_.cores[i].cpu->locked_up()) continue;
      stopped_ = selected_ = stepped_ = i;
      return stop_reply();
    }
    if (interrupted()) return "T02thread:" + thread_name(stopped_) + ";";
    if (reason == StopReason::Asleep) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
}

std::string GdbSession::stop_reply() {
  if (const auto code = target_.exit_code()) {
    const auto byte = static_cast<std::uint8_t>(*code);
    return "W" + to_hex(&byte, 1);
  }
  const Cpu& cpu = *target_.cores[stopped_].cpu;
  const std::string thread = "thread:" + thread_name(stopped_) + ";";
  if (cpu.locked_up()) return "T0b" + thread;
  if (cpu.halt_reason() == Cpu::HaltReason::Breakpoint) return "T05" + thread + "swbreak:;";
  if (cpu.halt_reason() == Cpu::HaltReason::Watchpoint) {
    const std::string_view kind = cpu.watched_kind() == Cpu::Watch::Write  ? "watch:"
                                  : cpu.watched_kind() == Cpu::Watch::Read ? "rwatch:"
                                                                           : "awatch:";
    std::array<char, 8> digits{};
    const auto end = std::to_chars(digits.begin(), digits.end(), cpu.watched_address(), 16).ptr;
    return "T05" + thread + std::string(kind) + std::string(digits.begin(), end) + ";";
  }
  return "T05" + thread;
}

std::string GdbSession::read_register(unsigned n) {
  const Cpu& cpu = *target_.cores[selected_].cpu;
  if (n == 15) return word_to_hex(cpu.current_instruction());
  if (n < 15) return word_to_hex(cpu.reg(n));
  if (n == kXpsr) return word_to_hex(cpu.current_xpsr());
  if (n < kRegisters) return word_to_hex(cpu.special(kSpecials[n - kXpsr - 1]));
  if (!cpu.has_fpu()) return n == kFpscr ? word_to_hex(0) : word_to_hex(0) + word_to_hex(0);
  if (n == kFpscr) return word_to_hex(cpu.fpscr());
  const unsigned s = (n - kRegisters) * 2;  // The low half is the lower S register.
  return word_to_hex(cpu.fp_reg(s)) + word_to_hex(cpu.fp_reg(s + 1));
}

bool GdbSession::write_register(unsigned n, std::uint64_t value) {
  Cpu& cpu = *target_.cores[selected_].cpu;
  if (n >= register_count() || !cpu.between_instructions()) return false;
  const auto low = static_cast<std::uint32_t>(value);
  if (n < 16) {
    cpu.set_reg(n, low);
  } else if (n == kXpsr) {
    cpu.set_xpsr_flags(low);
  } else if (n < kRegisters) {
    cpu.set_special(kSpecials[n - kXpsr - 1], low);
  } else if (!cpu.has_fpu()) {
    return true;
  } else if (n == kFpscr) {
    cpu.set_fpscr(low);
  } else {
    const unsigned s = (n - kRegisters) * 2;
    cpu.set_fp_reg(s, low);
    cpu.set_fp_reg(s + 1, static_cast<std::uint32_t>(value >> 32));
  }
  return true;
}

std::string GdbSession::read_registers() {
  std::string all;
  for (unsigned n = 0; n < register_count(); ++n) all += read_register(n);
  return all;
}

std::string GdbSession::write_registers(std::string_view hex) {
  std::array<std::uint64_t, kFpscr + 1> values{};
  std::size_t at = 0;
  for (unsigned n = 0; n < register_count(); ++n) {
    const std::size_t size = register_size(n);
    const auto bytes = from_hex(hex.substr(at, size * 2));
    if (!bytes || bytes->size() != size) return std::string(kError);
    for (std::size_t i = size; i-- > 0;) values[n] = values[n] << 8 | (*bytes)[i];
    at += size * 2;
  }
  if (at != hex.size()) return std::string(kError);
  // Control decides which stack pointer is in use, so it goes first, and sp last.
  if (!write_register(kRegisters - 1, values[kRegisters - 1])) return std::string(kError);
  for (unsigned n = kRegisters; n < register_count(); ++n) write_register(n, values[n]);
  for (unsigned n = kRegisters - 1; n-- > 0;) write_register(n, values[n]);
  return "OK";
}

std::string GdbSession::read_memory(std::string_view arguments) {
  const auto [addr_text, size_text] = split(arguments, ',');
  const auto addr = number(addr_text);
  const auto size = number(size_text);
  if (!addr || !size || *size > kLongestRead) return std::string(kError);
  if (*size == 4 && (*addr & 3) == 0 && (*addr >> 20) == 0xE00) {
    std::uint32_t word = 0;
    if (target_.cores[selected_].cpu->peek_system(*addr, word)) return word_to_hex(word);
  }
  std::vector<std::uint8_t> bytes(*size);
  if (!target_.system.debug_read(target_.cores[selected_].port, *addr, bytes)) {
    return std::string(kError);
  }
  return to_hex(bytes.data(), bytes.size());
}

std::string GdbSession::write_memory(std::string_view arguments, bool binary) {
  const auto [where, data] = split(arguments, ':');
  const auto [addr_text, size_text] = split(where, ',');
  const auto addr = number(addr_text);
  const auto size = number(size_text);
  if (!addr || !size) return std::string(kError);
  std::vector<std::uint8_t> bytes;
  if (binary) {
    for (std::size_t i = 0; i < data.size(); ++i) {
      if (data[i] != '}') {
        bytes.push_back(static_cast<std::uint8_t>(data[i]));
      } else if (++i < data.size()) {
        bytes.push_back(static_cast<std::uint8_t>(data[i] ^ 0x20));
      } else {
        return std::string(kError);
      }
    }
  } else if (auto decoded = from_hex(data)) {
    bytes = std::move(*decoded);
  }
  if (bytes.size() != *size) return std::string(kError);
  if (bytes.empty()) return "OK";  // GDB asks this way whether X packets work.
  const PortId port = target_.cores[selected_].port;
  return std::string(target_.system.debug_write(port, *addr, bytes) ? "OK" : kError);
}

// Z and z packets: add or remove a breakpoint (types 0 and 1) or watchpoint (2 to 4).
std::string GdbSession::change_point(std::string_view packet) {
  const bool add = packet[0] == 'Z';
  const auto [type, where] = split(packet.substr(1), ',');
  const auto [addr_text, rest] = split(where, ',');
  const auto addr = number(addr_text);
  const auto size = number(split(rest, ';').first);
  if (type.size() != 1 || type[0] < '0' || type[0] > '4') return {};
  if (!addr || !size) return std::string(kError);
  if (type[0] >= '2' && *size == 0) return std::string(kError);
  const Addr normalized = type[0] <= '1' ? (*addr & ~1U) : *addr;
  const auto same = [&](const Point& p) {
    return p.type == type[0] && p.addr == normalized && p.size == *size;
  };
  const auto found = std::find_if(points_.begin(), points_.end(), same);
  if (add == (found != points_.end())) return "OK";  // GDB may repeat itself.
  if (add) {
    points_.push_back({type[0], normalized, *size});
  } else {
    points_.erase(found);
  }
  constexpr std::array kKinds{Cpu::Watch::Write, Cpu::Watch::Read, Cpu::Watch::Access};
  for (const Core& core : target_.cores) {
    if (type[0] <= '1') {
      if (add) {
        core.cpu->add_breakpoint(normalized);
      } else {
        core.cpu->remove_breakpoint(normalized);
      }
    } else {
      const Cpu::Watch kind = kKinds[static_cast<std::size_t>(type[0] - '2')];
      if (add) {
        core.cpu->add_watchpoint(normalized, *size, kind);
      } else {
        core.cpu->remove_watchpoint(normalized, *size, kind);
      }
    }
  }
  return "OK";
}

}  // namespace fluffy
