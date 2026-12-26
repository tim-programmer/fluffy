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
  for (const RiscvCoreSpec& core : spec_.harts) {
    harts_.push_back(std::make_unique<riscv::Hart>(core.config));
    Master* master = harts_.back().get();
    clocked_.push_back(core.clock_divider == 1
                           ? nullptr
                           : std::make_unique<ClockedMaster>(*master, 1, core.clock_divider));
    ClockedMaster* clocked = clocked_.back().get();
    if (clocked != nullptr) master = clocked;
    const PortId port = system_.add_master(*master, {.held = core.held});
    if (clocked != nullptr) clocked->attach(system_, port);
  }
  for (unsigned i = 0; i < (harts_.empty() ? fluffy::core_count(spec_) : 0); ++i) {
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
    const Waits waits{m.wait_states, m.wait_states, m.core_wait_states, m.core_wait_states};
    map(m.base, m.size, memory, permissions, m.visible_to, waits);
    for (const Addr alias : m.aliases) {
      map(alias, m.size, memory, permissions, m.visible_to, waits);
    }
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
        for (const unsigned core : p.cores) {
          if (!harts_.empty()) {
            made.interrupts[i]->connect(
                [this, core, irq](bool level) { set_irq(core, irq, level); });
            continue;
          }
          made.interrupts[i]->connect(
              [this, core, irq](bool level) { cpu(core).set_irq(irq, level, system_.now()); });
        }
      }
    }
    if (made.requests.size() < p.dma_requests.size()) {
      throw BoardFileError(
          p.table.line,
          p.name + " has only " + std::to_string(made.requests.size()) + " requests for DMA");
    }
    for (std::size_t i = 0; i < p.dma_requests.size(); ++i) {
      made.requests[i]->connect([this, number = p.dma_requests[i]](bool level) {
        if (dmamux_ != nullptr) dmamux_->request(number, level);
      });
    }
    if (made.peripheral != nullptr) {
      if (p.write_wait_states) made.peripheral->set_write_wait_states(*p.write_wait_states);
      const Unmodelled fallback = p.type == "registers" ? Unmodelled::Storage : spec_.unmodelled;
      made.peripheral->set_unmodelled(p.unmodelled.value_or(fallback), p.size);
      peripherals_.push_back(made.peripheral);
    }
    const auto permissions =
        static_cast<std::uint8_t>(kPermitAll | (p.privileged_only ? kPrivilegedOnly : 0));
    const Waits waits{p.wait_states, p.write_wait_states.value_or(p.wait_states),
                      p.core_wait_states, p.core_write_wait_states};
    map(p.base, p.size, *made.device, permissions, p.visible_to, waits);
    for (const Addr alias : p.aliases) {
      map(alias, p.size, *made.device, permissions, p.visible_to, waits);
    }
    named_.push_back({p.name, p.base, p.size, made.device});
  }

  connect_esp32c6_clocks();
  connect_esp32c6_lp();
  connect_dmas();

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
  connect_harts();
  system_.on_problem([this](const AccessProblem& p) { return problem(p); });
  reset();
}

Board::~Board() = default;

void Board::connect_harts() {
  for (unsigned i = 0; i < harts_.size(); ++i) {
    // The windows of direct memory are timed by the system's clock.
    if (options_.direct_memory != Cpu::Direct::None && clocked_[i] == nullptr) {
      harts_[i]->use_direct_memory(&system_.direct_memory(port(i)));
    }
    riscv::Hart::Hooks hooks{.wake = [this, i] { system_.wake(port(i)); },
                             .ebreak = [this, i] { return on_ebreak && on_ebreak(i); }};
    if (harts_.size() > 1) hooks.unlock = [this, i] { system_.unlock(port(i)); };
    if (i == 1 && pmu_ != nullptr) hooks.exception = [this] { pmu_->lp_exception(); };
    if (i == 0 && intpri_ != nullptr) {
      hooks.take_interrupt = [this](std::uint32_t pending) { return intpri_->take(pending); };
    }
    harts_[i]->connect(std::move(hooks));
  }
}

void Board::map(Addr base, std::uint64_t size, Device& device, std::uint8_t permissions,
                const std::vector<unsigned>& visible_to, const Waits& waits) {
  for (unsigned i = 0; i < core_count(); ++i) {
    if (!visible_to.empty() &&
        std::find(visible_to.begin(), visible_to.end(), i) == visible_to.end()) {
      continue;
    }
    const auto extra = [i](const std::vector<unsigned>& all, std::uint32_t own) {
      return all.empty() ? 0 : static_cast<int>(all.at(i)) - static_cast<int>(own);
    };
    system_.map(port(i), base, size, device, 0, permissions,
                {.read = extra(waits.core_read, waits.read),
                 .write = extra(waits.core_write, waits.write)});
  }
}

void Board::watch_stale() {
  if (stale_ != nullptr || cpus_.empty() || cpu(0).config().type != CoreType::CortexM7 ||
      (cpu(0).config().data_cache == 0 && cpu(0).config().instruction_cache == 0))
    return;
  stale_ = std::make_unique<m7::StaleLines>(cpu(0).config().data_cache);
  stale_->report = [this](const m7::StaleData& stale) {
    if (on_stale) on_stale(stale);
  };
  cpu(0).watch_stale(stale_.get());
}

bool Board::set_dma_request(unsigned number, bool level) {
  if (dmamux_ == nullptr || number == 0 || number >= Stm32h7Dmamux::kRequests) return false;
  dmamux_->request(number, level);
  return true;
}

void Board::other_master(Addr addr, std::uint64_t size, bool write, const std::string& by) {
  if (stale_ == nullptr) return;
  // A line at a time, as the size may be all there is.
  for (std::uint64_t at = addr; at < std::uint64_t{addr} + size; at = (at | 31) + 1) {
    const std::uint64_t end = std::min((at | 31) + 1, std::uint64_t{addr} + size);
    stale_->other(static_cast<Addr>(at), static_cast<std::uint32_t>(end - at), write, by);
  }
}

// Firmware that changes code goes wrong without DMA too, so all boards look for that.
// The controllers see what the first core does, but for the memory that is tightly coupled to a
// Cortex-M7.
void Board::connect_dmas() {
  watch_stale();
  // DMA1 comes before DMA2, there and in the multiplexer.
  std::sort(dmas_.begin(), dmas_.end());
  if (dmamux_ != nullptr) {
    for (const auto& [base, dma] : dmas_) dma->expect_requests();
    dmamux_->on_request = [this](unsigned channel, bool level) {
      const unsigned n = channel / Stm32Dma::kStreams;
      if (n < dmas_.size()) dmas_[n].second->request(channel % Stm32Dma::kStreams, level);
    };
  }
  for (const auto& [base, dma] : dmas_) {
    const PortId own = system_.add_master(dma->master(), {.held = true});
    dma->attach(own);
    system_.copy_map(port(0), own);
    if (stale_ != nullptr) {
      dma->on_transfer = [this](const Stm32Dma::Transfer& t) {
        stale_->other(t.addr, t.size, t.write, t.by);
      };
    }
    if (cpus_.empty() || cpu(0).config().type != CoreType::CortexM7) continue;
    system_.unmap(own, 0, 0x10000);
    system_.unmap(own, 0x2000'0000, 0x20000);
  }
}

void Board::log(const std::string& message) const {
  if (options_.log) {
    options_.log(message);
  } else {
    std::fprintf(stderr, "fluffy: %s\n", message.c_str());
  }
}

Cycle Board::core_now(unsigned core) const {
  const bool own = core < clocked_.size() && clocked_[core] != nullptr;
  return own ? clocked_[core]->own_cycle(system_.now()) : system_.now();
}

Cycle Board::system_cycle(unsigned core, Cycle own) const {
  return core < clocked_.size() && clocked_[core] != nullptr ? clocked_[core]->system_cycle(own)
                                                             : own;
}

bool Board::set_irq(unsigned core, unsigned irq, bool level) {
  if (harts_.empty()) {
    cpu(core).set_irq(irq, level, system_.now());
    return true;
  }
  if (core >= harts_.size() || irq >= interrupts(core)) return false;
  if (core == 0 && matrix_ != nullptr) {
    matrix_->set_source(irq, level);
  } else {
    harts_[core]->set_interrupt(irq, level);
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
  if (harts_.empty() || harts_[0]->config().profile != riscv::Profile::Esp32C6Hp) {
    throw BoardFileError(any->table.line,
                         any->type + " needs a first hart with profile esp32-c6-hp");
  }
  if (matrix == nullptr || intpri == nullptr) {
    throw BoardFileError(any->table.line, "a board with " + any->type +
                                              " needs both esp32c6-intmtx and esp32c6-intpri");
  }
  matrix_ = &system_.add_device<esp32c6::InterruptMatrix>(matrix->wait_states);
  intpri_ = &system_.add_device<esp32c6::InterruptController>(*harts_[0], intpri->wait_states);
  matrix_->on_lines = [this](std::uint32_t lines) { intpri_->set_lines(lines); };
  if (plic != nullptr) {
    plic_ = &system_.add_device<esp32c6::Plic>(*harts_[0], *intpri_, plic->wait_states);
  }
  if (clint != nullptr) {
    clint_ = &system_.add_device<esp32c6::Clint>(*harts_[0], clint->wait_states);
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

MadePeripheral Board::make_esp32c6_lp(const PeripheralSpec& spec) {
  const auto make = [&]<typename T>(T*& slot, auto&&... arguments) -> MadePeripheral {
    if (slot != nullptr) {
      throw BoardFileError(spec.table.line, "only one " + spec.type + " is allowed");
    }
    slot = &system_.add_device<T>(arguments..., spec.wait_states);
    return {slot, slot, {}};
  };
  // Those that act on the LP core.
  const auto core = [&]() -> riscv::Hart& {
    if (harts_.size() < 2 || harts_[1]->config().profile != riscv::Profile::Esp32C6Lp ||
        clocked_[1] == nullptr) {
      throw BoardFileError(spec.table.line, spec.type +
                                                " needs a second hart with profile esp32-c6-lp "
                                                "and a clock-divider");
    }
    return *harts_[1];
  };
  if (spec.type == "esp32c6-pmu") {
    lp_power_ = std::make_unique<esp32c6::LpPower>(system_, clock_, core(), *clocked_[1], port(1));
    MadePeripheral made = make(pmu_, *lp_power_);
    made.interrupts = {&pmu_->interrupt};
    return made;
  }
  if (spec.type == "esp32c6-lp-clkrst") return make(lp_clocks_, clock_);
  if (spec.type == "esp32c6-lp-timer") {
    MadePeripheral made = make(lp_timer_, clock_);
    made.interrupts = {&lp_timer_->interrupt};
    return made;
  }
  if (spec.type == "esp32c6-lpperi") return make(lp_peri_, core());
  if (spec.type == "esp32c6-lp-tee") return make(lp_tee_);
  if (spec.type == "esp32c6-lp-apm0") return make(lp_apm0_, true);
  if (spec.type == "esp32c6-lp-apm") return make(lp_apm_, false);
  if (spec.type == "esp32c6-lp-aon") return make(lp_aon_);
  if (spec.type == "esp32c6-lp-io") return make(lp_io_);
  if (spec.type == "esp32c6-lp-uart") {
    if (lp_uart_ != nullptr) {
      throw BoardFileError(spec.table.line, "only one " + spec.type + " is allowed");
    }
    lp_uart_ = &system_.add_device<esp32c6::Uart>(clock_, options_.uart_output, spec.wait_states,
                                                  esp32c6::Uart::Kind::Lp);
    return {lp_uart_, lp_uart_, {&lp_uart_->interrupt}};
  }
  return {};
}

void Board::connect_esp32c6_lp() {
  if (lp_uart_ != nullptr) {
    if (lp_peri_ != nullptr) {
      lp_peri_->set_uart(*lp_uart_);
      lp_uart_->interrupt.connect(
          [this](bool on) { lp_peri_->set_source(esp32c6::LpPeri::kUart, on); });
    }
    if (lp_power_ != nullptr) {
      lp_uart_->wake.connect(
          [this](bool on) { lp_power_->set_wake_source(esp32c6::LpPower::kByUart, on); });
    }
    if (lp_clocks_ != nullptr) lp_clocks_->on_uart = [this] { lp_uart_->clock_changed(); };
    if (lp_aon_ != nullptr && lp_io_ != nullptr) {
      constexpr unsigned kPin = 4;
      const auto pads = [this] {
        lp_uart_->set_pin(lp_aon_->has_pad(kPin) && lp_io_->input(kPin), lp_io_->level(kPin));
      };
      lp_aon_->on_pads = pads;
      lp_io_->on_pads = pads;
    }
  }
  if (lp_peri_ != nullptr) {
    using Source = esp32c6::LpPeri;
    if (pmu_ != nullptr) {
      pmu_->lp_interrupt.connect([this](bool on) { lp_peri_->set_source(Source::kPmu, on); });
    }
    if (lp_timer_ != nullptr) {
      lp_timer_->lp_interrupt.connect(
          [this](bool on) { lp_peri_->set_source(Source::kTimer, on); });
    }
  }
  if (lp_clocks_ != nullptr && lp_timer_ != nullptr) {
    lp_clocks_->on_slow = [this](std::uint64_t period) { lp_timer_->set_period(period); };
  }
  if (lp_aon_ != nullptr && harts_.size() > 1) {
    // The mode is LP SRAM's, where the LP core starts. Without it the HP CPU reaches it as slowly
    // as the LP devices.
    const Addr start = spec_.harts[1].config.reset_pc;
    const auto sram = std::find_if(
        spec_.memories.begin(), spec_.memories.end(),
        [&](const MemorySpec& m) { return start >= m.base && start - m.base < m.size; });
    const auto seen_by_hp = [](const MemorySpec& m) {
      return m.visible_to.empty() ||
             std::find(m.visible_to.begin(), m.visible_to.end(), 0U) != m.visible_to.end();
    };
    if (sram != spec_.memories.end() && seen_by_hp(*sram)) {
      constexpr int kSlowRead = 15;  // Wait states.
      constexpr int kSlowWrite = 19;
      lp_aon_->on_sram_mode = [this, sram, fast = true]() mutable {
        if (lp_aon_->fast_sram() == fast) return;
        fast = !fast;
        const auto permissions = static_cast<std::uint8_t>(
            sram->permissions | (sram->privileged_only ? kPrivilegedOnly : 0));
        const int own = static_cast<int>(sram->wait_states);
        const int quick =
            sram->core_wait_states.empty() ? own : static_cast<int>(sram->core_wait_states[0]);
        const int read = fast ? quick : kSlowRead;
        const int write = fast ? quick : kSlowWrite;
        system_.unmap(port(0), sram->base, sram->size);
        system_.map(port(0), sram->base, sram->size, *device(sram->name), 0, permissions,
                    {.read = read - own, .write = write - own});
      };
    }
  }
  if (lp_power_ == nullptr) return;
  clock_.on_cpu_period = [this] { lp_power_->clocks_changed(); };
  if (lp_clocks_ != nullptr) {
    lp_clocks_->on_fast = [this] { lp_power_->clocks_changed(); };
  }
  if (lp_timer_ != nullptr) {
    lp_timer_->on_wake = [this](bool on) {
      lp_power_->set_wake_source(esp32c6::LpPower::kByTimer, on);
    };
  }
  lp_power_->allowed = [this] {
    if (lp_tee_ == nullptr || lp_tee_->mode() == 0) return true;
    // It fetches from LP SRAM, whose mode says which controller is in the way.
    esp32c6::LpApm* apm = lp_aon_ != nullptr && !lp_aon_->fast_sram() ? lp_apm_ : lp_apm0_;
    if (apm == nullptr || !apm->filters()) return true;
    apm->refuse();
    return false;
  };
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
  if (spec.type == "stm32-dma") {
    auto& dma = system_.add_device<Stm32Dma>(spec.name, spec.wait_states);
    dma.log = [this](const std::string& message) { log(message); };
    dmas_.emplace_back(spec.base, &dma);
    MadePeripheral made{&dma, &dma, {}};
    for (Signal& signal : dma.interrupts) made.interrupts.push_back(&signal);
    return made;
  }
  if (spec.type == "stm32h7-dmamux") {
    if (dmamux_ != nullptr)
      throw BoardFileError(spec.table.line, "only one stm32h7-dmamux is allowed");
    dmamux_ = &system_.add_device<Stm32h7Dmamux>(spec.wait_states);
    dmamux_->log = [this](const std::string& message) { log(message); };
    return {dmamux_, dmamux_, {}};
  }
  if (spec.type == "stm32h7-usart") {
    auto& usart = system_.add_device<Stm32h7Usart>(spec.name, options_.uart_output,
                                                   spec.clock_cycles, spec.wait_states);
    usart.log = [this](const std::string& message) { log(message); };
    return {&usart, &usart, {&usart.interrupt}, {&usart.receive_request, &usart.transmit_request}};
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
  if (const MadePeripheral made = make_esp32c6_lp(spec); made.device != nullptr) return made;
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
  if (!harts_.empty()) {
    for (unsigned i = 0; i < harts_.size(); ++i) system_.hold(port(i));
    for (unsigned i = 0; i < harts_.size(); ++i) {
      if (!spec_.harts[i].held) system_.release(port(i));  // At its reset address.
    }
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

std::string Board::describe(const m7::StaleData& stale) const {
  using Kind = m7::StaleData::Kind;
  const auto hex = [](Addr value) {
    std::array<char, 12> text{};
    std::snprintf(text.data(), text.size(), "0x%08X", value);
    return std::string(text.data());
  };
  const std::string what = hex(stale.addr) + " (" + describe(stale.addr) + ")";
  const std::string at = " at pc " + hex(stale.pc);
  switch (stale.kind) {
    case Kind::CoreReads:
      return "the core reads " + what + at + ", which " + stale.by +
             " wrote while the data cache could have it: it has to be invalidated first";
    case Kind::OtherReads:
      return stale.by + " reads " + what + ", which the core wrote" + at +
             " and did not clean from the data cache";
    case Kind::OldCode:
      return "the core runs " + what + ", which " +
             (stale.by.empty() ? "it wrote" + at : stale.by + " wrote") +
             " while the instruction cache could have it: it has to be invalidated first";
    case Kind::NewCode:
      return "the core runs " + what + ", which it wrote" + at +
             " and did not clean from the data cache";
    case Kind::BothWrote:
      return stale.by + " and the core" + at + " both write to the cache line of " + what +
             ", so one can undo what the other wrote";
    default:
      if (stale.by.empty())
        return "the core reads " + what + at +
               ", which it wrote and then invalidated without a clean";
      return stale.by + " reads " + what + ", which the core wrote" + at +
             " and then invalidated without a clean";
  }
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
