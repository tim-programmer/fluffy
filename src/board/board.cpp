// SPDX-License-Identifier: Apache-2.0
#include "board/board.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

#include "board/gpio.hpp"
#include "board/mcxn_cpu_control.hpp"
#include "board/svd.hpp"
#include "board/uart.hpp"

namespace fluffy {
Board::Board(const BoardSpec& spec, Options options)
    : spec_(spec), options_(std::move(options)), reset_([this] { reset(); }) {
  std::vector<CoreControl::Core> cores;
  if (spec_.riscv) {
    hart_ = std::make_unique<riscv::Hart>(spec_.riscv->config);
    system_.add_master(*hart_);
  }
  for (unsigned i = 0; i < (hart_ ? 0 : fluffy::core_count(spec_)); ++i) {
    try {
      cpus_.push_back(std::make_unique<Cpu>(core_config(spec_, i)));
    } catch (const std::invalid_argument& error) {
      throw BoardFileError(0, std::string("[core]: ") + error.what());
    }
    cores.push_back({cpus_.back().get(), system_.add_master(*cpus_.back(), {.held = i != 0})});
  }

  for (const MemorySpec& m : spec_.memories) {
    Device& memory =
        system_.add_device<Memory>(m.size, Memory::Options{.writable = m.writable,
                                                           .wait_states = m.wait_states,
                                                           .fill = m.fill,
                                                           .banks = m.banks});
    const auto permissions =
        static_cast<std::uint8_t>(m.permissions | (m.privileged_only ? kPrivilegedOnly : 0));
    system_.map_all(m.base, m.size, memory, 0, permissions);
    for (const Addr alias : m.aliases) system_.map_all(alias, m.size, memory, 0, permissions);
    named_.push_back({m.name, m.base, m.size, &memory});
  }

  make_esp32c6_interrupts();
  for (const PeripheralSpec& p : spec_.peripherals) {
    MadePeripheral made;
    if (p.type == "core-control" && !options_.types.contains(p.type)) {
      if (control_ != nullptr)
        throw BoardFileError(p.table.line, "only one core-control is allowed");
      if (p.irqs.size() != 1) {
        throw BoardFileError(p.table.line, "core-control needs one interrupt, raised on any core");
      }
      control_ = &system_.add_device<CoreControl>(cores, p.irqs.front(), p.wait_states);
      made = {control_, control_, {}};
    } else if (p.type == "mcxn-cpu-control" && !options_.types.contains(p.type)) {
      if (cores.size() != 2) {
        throw BoardFileError(p.table.line, "mcxn-cpu-control needs a board with two cores");
      }
      auto& control =
          system_.add_device<McxnCpuControl>(cpu(0), cpu(1), cores[1].port, p.wait_states);
      made = {&control, &control, {}};
    } else {
      made = make(p);
      if (made.interrupts.size() < p.irqs.size()) {
        throw BoardFileError(
            p.table.line,
            p.name + " has only " + std::to_string(made.interrupts.size()) + " interrupt outputs");
      }
      for (std::size_t i = 0; i < p.irqs.size(); ++i) {
        if (made.interrupts[i] == nullptr) {
          throw BoardFileError(p.table.line, p.name + " has a null interrupt output");
        }
        const unsigned irq = p.irqs[i];
        if (matrix_ != nullptr) {
          made.interrupts[i]->connect([this, irq](bool level) { matrix_->set_source(irq, level); });
          continue;
        }
        if (hart_) {
          made.interrupts[i]->connect([this, irq](bool level) { hart_->set_interrupt(irq, level); });
          continue;
        }
        for (const unsigned core : p.cores) {
          made.interrupts[i]->connect(
              [this, core, irq](bool level) { cpu(core).set_irq(irq, level, system_.now()); });
        }
      }
    }
    if (made.peripheral != nullptr) {
      if (p.write_wait_states) made.peripheral->set_write_wait_states(*p.write_wait_states);
      const Unmodelled fallback = p.type == "registers" ? Unmodelled::Storage : spec_.unmodelled;
      made.peripheral->set_unmodelled(p.unmodelled.value_or(fallback), p.size);
      peripherals_.push_back(made.peripheral);
    }
    const auto permissions =
        static_cast<std::uint8_t>(kPermitAll | (p.privileged_only ? kPrivilegedOnly : 0));
    system_.map_all(p.base, p.size, *made.device, 0, permissions);
    for (const Addr alias : p.aliases) {
      system_.map_all(alias, p.size, *made.device, 0, permissions);
    }
    named_.push_back({p.name, p.base, p.size, made.device});
  }

  connect_esp32c6_clocks();

  for (unsigned i = 0; i < cores.size(); ++i) {
    cpu(i).use_direct_memory(system_.direct_memory(port(i)), options_.direct_memory);
    cpu(i).connect({.wake = [this, i] { system_.wake(port(i)); },
                    .breakpoint =
                        [this, i](std::uint32_t comment) {
                          return on_breakpoint && on_breakpoint(i, comment);
                        },
                    .system_reset =
                        [this, i] {
                          if (on_reset_request) {
                            on_reset_request(i, ResetCause::SysResetReq,
                                             cpu(i).current_instruction(), cpu(i).cycle());
                          } else {
                            system_.schedule(reset_, 1);
                          }
                        },
                    .lockup =
                        [this, i] {
                          if (on_reset_request) {
                            on_reset_request(i, ResetCause::Lockup, cpu(i).current_instruction(),
                                             cpu(i).cycle());
                          }
                        },
                    .send_event =
                        [this, i] {
                          for (unsigned other = 0; other < cpus_.size(); ++other) {
                            if (other != i) cpu(other).receive_event(system_.now());
                          }
                        }});
  }
  if (hart_) {
    if (options_.direct_memory != Cpu::Direct::None) {
      hart_->use_direct_memory(&system_.direct_memory(port(0)));
    }
    riscv::Hart::Hooks hooks{.wake = [this] { system_.wake(port(0)); },
                             .ebreak = [this] { return on_ebreak && on_ebreak(); }};
    if (intpri_ != nullptr) {
      hooks.take_interrupt = [this](std::uint32_t pending) { return intpri_->take(pending); };
    }
    hart_->connect(std::move(hooks));
  }
  system_.on_problem([this](const AccessProblem& p) { return problem(p); });
  reset();
}

Board::~Board() = default;

bool Board::set_irq(unsigned core, unsigned irq, bool level) {
  if (!hart_) {
    cpu(core).set_irq(irq, level, system_.now());
    return true;
  }
  if (core != 0 || irq >= interrupts()) return false;
  if (matrix_ != nullptr) {
    matrix_->set_source(irq, level);
  } else {
    hart_->set_interrupt(irq, level);
  }
  return true;
}

void Board::make_esp32c6_interrupts() {
  const auto find = [&](std::string_view type) -> const PeripheralSpec* {
    if (options_.types.contains(std::string(type))) return nullptr;
    const PeripheralSpec* found = nullptr;
    for (const PeripheralSpec& p : spec_.peripherals) {
      if (p.type != type) continue;
      if (found != nullptr) {
        throw BoardFileError(p.table.line, "only one " + p.type + " is allowed");
      }
      found = &p;
    }
    return found;
  };
  const PeripheralSpec* matrix = find("esp32c6-intmtx");
  const PeripheralSpec* intpri = find("esp32c6-intpri");
  const PeripheralSpec* plic = find("esp32c6-plic");
  const PeripheralSpec* clint = find("esp32c6-clint");
  const PeripheralSpec* any = nullptr;
  for (const PeripheralSpec* found : {matrix, intpri, plic, clint}) {
    if (any == nullptr) any = found;
  }
  if (any == nullptr) return;
  if (!hart_ || hart_->config().profile != riscv::Profile::Esp32C6Hp) {
    throw BoardFileError(any->table.line, any->type + " needs a hart with profile esp32-c6-hp");
  }
  if (matrix == nullptr || intpri == nullptr) {
    throw BoardFileError(any->table.line, "a board with " + any->type +
                                              " needs both esp32c6-intmtx and esp32c6-intpri");
  }
  matrix_ = &system_.add_device<esp32c6::InterruptMatrix>(matrix->wait_states);
  intpri_ = &system_.add_device<esp32c6::InterruptController>(*hart_, intpri->wait_states);
  matrix_->on_lines = [this](std::uint32_t lines) { intpri_->set_lines(lines); };
  if (plic != nullptr) {
    plic_ = &system_.add_device<esp32c6::Plic>(*hart_, *intpri_, plic->wait_states);
  }
  if (clint != nullptr) {
    clint_ = &system_.add_device<esp32c6::Clint>(*hart_, clint->wait_states);
  }
}

void Board::connect_esp32c6_clocks() {
  if (pcr_ == nullptr) return;
  if (uart0_ != nullptr) {
    pcr_->uart0 = {uart0_, [this] { uart0_->reset_module(); }, [this] { uart0_->clock_changed(); }};
  }
  if (timer_ != nullptr) {
    pcr_->timer = {timer_, [this] { timer_->reset(); }, [this] { timer_->clock_changed(); }};
  }
  if (matrix_ != nullptr) pcr_->matrix = {matrix_, [this] { matrix_->clear(); }, {}};
}

MadePeripheral Board::make(const PeripheralSpec& spec) {
  if (const auto found = options_.types.find(spec.type); found != options_.types.end()) {
    MadePeripheral made = found->second(*this, spec);
    if (made.device == nullptr) throw BoardFileError(spec.table.line, spec.name + " was not made");
    return made;
  }
  if (spec.type == "gpio") {
    auto& gpio = system_.add_device<Gpio>(spec.wait_states);
    return {&gpio, &gpio, {}};
  }
  if (spec.type == "uart") {
    auto& uart = system_.add_device<Uart>(options_.uart_output, spec.wait_states);
    return {&uart, &uart, {&uart.receive_irq, &uart.transmit_irq}};
  }
  if (spec.type == "esp32c6-intmtx") return {matrix_, matrix_, {}};
  if (spec.type == "esp32c6-intpri") {
    MadePeripheral made{intpri_, intpri_, {}};
    for (Signal& signal : intpri_->software) made.interrupts.push_back(&signal);
    return made;
  }
  if (spec.type == "esp32c6-plic") return {plic_, plic_, {}};
  if (spec.type == "esp32c6-clint") return {clint_, clint_, {}};
  if (spec.type == "esp32c6-pcr") {
    if (pcr_ != nullptr) throw BoardFileError(spec.table.line, "only one esp32c6-pcr is allowed");
    pcr_ = &system_.add_device<esp32c6::Pcr>(clock_, spec.wait_states);
    return {pcr_, pcr_, {}};
  }
  if (spec.type == "esp32c6-systimer") {
    auto& timer = system_.add_device<esp32c6::SystemTimer>(clock_, spec.wait_states);
    timer_ = &timer;
    MadePeripheral made{&timer, &timer, {}};
    for (Signal& signal : timer.interrupts) made.interrupts.push_back(&signal);
    return made;
  }
  if (spec.type == "esp32c6-uart") {
    auto& uart = system_.add_device<esp32c6::Uart>(clock_, options_.uart_output, spec.wait_states);
    uart0_ = &uart;
    return {&uart, &uart, {&uart.interrupt}};
  }
  if (spec.type == "model") return make_model(*this, spec);
  if (spec.type == "registers") {
    auto& registers = system_.add_device<RegisterBlock>(spec.wait_states);
    return {&registers, &registers, {}};
  }
  if (spec.type == "svd") {
    auto& registers = system_.add_device<RegisterBlock>(spec.wait_states);
    for (RegisterSpec r : svd_registers(spec)) {
      try {
        registers.add_register(std::move(r));
      } catch (const std::invalid_argument& error) {
        throw BoardFileError(spec.table.line, spec.svd + ": " + error.what());
      }
    }
    return {&registers, &registers, {}};
  }
  throw BoardFileError(spec.table.line, "unknown peripheral type '" + spec.type + "'");
}

std::vector<RegisterSpec> Board::svd_registers(const PeripheralSpec& spec) {
  const std::filesystem::path file = spec_.directory / spec.svd;
  auto loaded = svds_.find(file.string());
  if (loaded == svds_.end()) {
    try {
      loaded = svds_.emplace(file.string(), load_svd(file)).first;
    } catch (const SvdError& error) {
      throw BoardFileError(spec.table.line, error.what());
    }
  }
  const SvdPeripheral* peripheral = loaded->second.find(spec.svd_peripheral);
  if (peripheral == nullptr) {
    throw BoardFileError(spec.table.line,
                         "there is no peripheral " + spec.svd_peripheral + " in " + spec.svd);
  }
  return peripheral->registers;
}

Resolution Board::problem(const AccessProblem& p) {
  if (on_problem) {
    const Resolution resolution = on_problem(p);
    if (resolution != Resolution::Default) return resolution;
  }
  if (p.kind == AccessProblem::Kind::Unmapped && spec_.unmapped == Unmodelled::Warn) {
    if (options_.warn) options_.warn(p);
    return Resolution::Ignore;
  }
  if (p.kind == AccessProblem::Kind::Unmodelled && !p.fault && options_.warn) options_.warn(p);
  return Resolution::Default;
}

void Board::reset() {
  for (Peripheral* peripheral : peripherals_) {
    if (peripheral != control_) peripheral->reset();
  }
  if (hart_) {
    system_.hold(port(0));
    system_.release(port(0));  // Resets the hart, at its reset address.
    return;
  }
  if (control_ != nullptr) {
    std::vector<Addr> vectors;
    vectors.reserve(cores());
    for (unsigned i = 0; i < cores(); ++i) vectors.push_back(core_config(spec_, i).vector_table);
    control_->restart(vectors);
    return;
  }
  for (unsigned i = 0; i < cores(); ++i) {
    system_.hold(port(i));
    cpu(i).set_reset_vectors(core_config(spec_, i).vector_table);
  }
  system_.release(port(0));
}

Device* Board::device(std::string_view name) {
  const auto found =
      std::find_if(named_.begin(), named_.end(), [&](const Named& n) { return n.name == name; });
  return found == named_.end() ? nullptr : found->device;
}

std::string Board::describe(Addr addr) const {
  for (const Named& n : named_) {
    if (addr >= n.base && addr - n.base < n.size) {
      std::array<char, 16> offset{};
      std::snprintf(offset.data(), offset.size(), "+0x%X", addr - n.base);
      return n.name + offset.data();
    }
  }
  return "nothing";
}

BoardSpec GenericBoard::describe(const Options& options) {
  BoardSpec spec;
  spec.name = "generic";
  spec.core = options.core;
  spec.cores = options.cores;
  spec.memories = {
      {.name = "flash",
       .base = kFlash,
       .size = options.flash_size,
       .writable = false,
       .fill = 0xFF},
      {.name = "ram", .base = kRam, .size = options.ram_size, .banks = options.ram_banks},
  };
  PeripheralSpec uart;
  uart.name = "uart0";
  uart.type = "uart";
  uart.base = kUart;
  uart.irqs = {kUartReceiveIrq, kUartTransmitIrq};
  PeripheralSpec control;
  control.name = "cores";
  control.type = "core-control";
  control.base = kCoreControl;
  control.irqs = {kCoreIrq};
  spec.peripherals = {uart, control};
  return spec;
}

namespace {

const GenericBoard::Options& checked(const GenericBoard::Options& options) {
  if (options.cores == 0 || options.cores > GenericBoard::kMaxCores) {
    throw std::invalid_argument("the board can have 1 to 8 cores");
  }
  return options;
}

}  // namespace

GenericBoard::GenericBoard(Options options)
    : Board(describe(checked(options)), {.uart_output = std::move(options.uart_output),
                                         .direct_memory = options.direct_memory,
                                         .types = {},
                                         .warn = {},
                                         .log = {}}) {}

Uart& GenericBoard::uart() { return static_cast<Uart&>(*device("uart0")); }

}  // namespace fluffy
