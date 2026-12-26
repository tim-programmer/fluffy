// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "board/board_spec.hpp"
#include "board/core_control.hpp"
#include "board/esp32c6_clint.hpp"
#include "board/esp32c6_clocks.hpp"
#include "board/esp32c6_interrupts.hpp"
#include "board/esp32c6_lp.hpp"
#include "board/esp32c6_systimer.hpp"
#include "board/esp32c6_uart.hpp"
#include "board/stm32_dma.hpp"
#include "board/stm32h7_dmamux.hpp"
#include "board/stm32h7_usart.hpp"
#include "board/svd.hpp"
#include "board/uart.hpp"
#include "core/core_view.hpp"
#include "core/cpu.hpp"
#include "core/riscv/hart.hpp"
#include "system/clocked_master.hpp"
#include "system/peripheral.hpp"
#include "system/signal.hpp"
#include "system/system.hpp"

namespace fluffy {

class Board;

// What a peripheral factory makes for one [[peripheral]] entry.
struct MadePeripheral {
  Device* device = nullptr;          // Added to the board's system. Mapped by the board.
  Peripheral* peripheral = nullptr;  // The same, if it is one: reset with the board.
  std::vector<Signal*> interrupts;   // Outputs, wired to the entry's irqs in order.
  std::vector<Signal*> requests{};   // The same for its dma-requests.
};

// Makes one kind of peripheral. Throws BoardFileError, or std::exception, if it cannot.
using PeripheralFactory = std::function<MadePeripheral(Board& board, const PeripheralSpec& spec)>;

// Loads a peripheral of type "model" from a shared library. See include/fluffy/model.h.
MadePeripheral make_model(Board& board, const PeripheralSpec& spec);

// Cores, memories and peripherals as a BoardSpec describes them. All cores share one map, and
// only the first runs until it starts the others, through a core-control peripheral.
class Board {
 public:
  struct Options {
    std::function<void(char)> uart_output = [](char) {};
    Cpu::Direct direct_memory = Cpu::Direct::CodeAndData;
    // Types of peripheral beyond the built-in ones, by name. They may replace built-in ones.
    std::map<std::string, PeripheralFactory> types = {};
    // Told about unmapped and unmodelled accesses that the board's policy says to warn of.
    std::function<void(const AccessProblem&)> warn = {};
    // Messages from peripheral models. Standard error if null.
    std::function<void(const std::string&)> log = {};
  };

  // Throws BoardFileError if the description cannot be built.
  Board(const BoardSpec& spec, Options options);
  virtual ~Board();
  Board(const Board&) = delete;
  Board& operator=(const Board&) = delete;

  enum class ResetCause : std::uint8_t { SysResetReq, Lockup };
  // Called when a core writes AIRCR.SYSRESETREQ or enters Lockup. While set, the board does
  // not reset itself on SYSRESETREQ; the core waits until reset() is called.
  std::function<void(unsigned core, ResetCause cause, Addr pc, Cycle at)> on_reset_request;

  // Handles BKPT instructions, for semihosting.
  std::function<bool(unsigned core, std::uint32_t comment)> on_breakpoint;
  // Handles EBREAK on an RV32 hart, for semihosting. Returns true if it was handled.
  std::function<bool(unsigned core)> on_ebreak;
  // Told when firmware on a Cortex-M7 does not maintain its caches around a DMA controller or code
  // that it writes, so that what it does can go wrong on the chip. Once for each cache line.
  std::function<void(const m7::StaleData&)> on_stale;
  // Drives an input of the board's DMA request multiplexer. False if there is no such input.
  bool set_dma_request(unsigned number, bool level);
  // Something that is not modelled here, called `by`, read or wrote memory at an address of the
  // first core's.
  void other_master(Addr addr, std::uint64_t size, bool write, const std::string& by);
  // Sees problem accesses before the board's policy. Return Resolution::Default to leave
  // them to it.
  System::ProblemHandler on_problem;

  // Resets the cores and peripherals, as a core can through AIRCR. Memory is left alone.
  void reset();

  [[nodiscard]] System& system() { return system_; }
  // Arm cores. A board with RV32 harts has none, and cpu() throws std::out_of_range.
  [[nodiscard]] Cpu& cpu(unsigned core = 0) { return *cpus_.at(core); }
  [[nodiscard]] unsigned cores() const { return static_cast<unsigned>(cpus_.size()); }
  // An RV32 hart, or null on a board of Arm cores or if there is no such hart.
  [[nodiscard]] riscv::Hart* hart(unsigned core = 0) {
    return core < harts_.size() ? harts_[core].get() : nullptr;
  }
  // The cores of either kind, numbered as their ports. core() throws std::out_of_range.
  [[nodiscard]] unsigned core_count() const {
    return harts_.empty() ? cores() : static_cast<unsigned>(harts_.size());
  }
  [[nodiscard]] CoreView core(unsigned core = 0) {
    if (!harts_.empty()) return harts_.at(core).get();
    return &cpu(core);
  }
  // The core's own cycle now, for its counters. It differs from the system's for a hart with a
  // clock of its own.
  [[nodiscard]] Cycle core_now(unsigned core) const;
  // The system's cycle in which one of the core's own begins.
  [[nodiscard]] Cycle system_cycle(unsigned core, Cycle own) const;
  // Drives an external interrupt of a core: on a board with an ESP32-C6's interrupt matrix, one
  // of its sources if it is core 0, and on another hart, a bit of mip. False if there is no such
  // interrupt on an RV32 board. Arm cores ignore it.
  bool set_irq(unsigned core, unsigned irq, bool level);
  // How many of those a hart has.
  [[nodiscard]] unsigned interrupts(unsigned core = 0) const {
    return interrupt_count(spec_, core);
  }
  [[nodiscard]] bool has_interrupt_matrix() const { return matrix_ != nullptr; }
  static constexpr PortId port(unsigned core = 0) { return PortId{core}; }
  [[nodiscard]] const BoardSpec& spec() const { return spec_; }
  // A peripheral or memory by name, or null.
  [[nodiscard]] Device* device(std::string_view name);
  // The name of whatever is at an address, with the offset into it, such as "uart0+0x10".
  [[nodiscard]] std::string describe(Addr addr) const;
  // What went wrong with the data cache, in words.
  [[nodiscard]] std::string describe(const m7::StaleData& stale) const;
  // For factories.
  [[nodiscard]] const Options& options() const { return options_; }
  // The registers of the SVD peripheral that `spec` names with its svd and peripheral keys.
  // Each file is read once.
  [[nodiscard]] std::vector<RegisterSpec> svd_registers(const PeripheralSpec& spec);

 private:
  struct Named {
    std::string name;
    Addr base;
    std::uint64_t size;
    Device* device;
  };

  // Puts something in the map of each core that sees it. `read` and `write` are its own wait
  // states, and the lists are empty or hold each core's.
  struct Waits {
    std::uint32_t read;
    std::uint32_t write;
    const std::vector<unsigned>& core_read;
    const std::vector<unsigned>& core_write;
  };
  void map(Addr base, std::uint64_t size, Device& device, std::uint8_t permissions,
           const std::vector<unsigned>& visible_to, const Waits& waits);
  void connect_harts();
  MadePeripheral make(const PeripheralSpec& spec);
  // Makes the ESP32-C6's interrupt devices, which know each other, if the board has them.
  void make_esp32c6_interrupts();
  void connect_esp32c6_clocks();
  // Makes one of the blocks around its LP core, or nothing if `spec` is something else.
  MadePeripheral make_esp32c6_lp(const PeripheralSpec& spec);
  void connect_esp32c6_lp();
  void connect_dmas();
  void log(const std::string& message) const;
  Resolution problem(const AccessProblem& problem);

  BoardSpec spec_;
  Options options_;
  std::vector<std::unique_ptr<Cpu>> cpus_;
  std::vector<std::unique_ptr<riscv::Hart>> harts_;
  std::vector<std::unique_ptr<ClockedMaster>> clocked_;  // For each hart, or null.
  System system_;
  std::vector<Named> named_;
  std::vector<Peripheral*> peripherals_;
  CoreControl* control_ = nullptr;
  std::vector<std::pair<Addr, Stm32Dma*>> dmas_;
  Stm32h7Dmamux* dmamux_ = nullptr;
  void watch_stale();
  std::unique_ptr<m7::StaleLines> stale_;
  esp32c6::Clock clock_{system_};
  esp32c6::Pcr* pcr_ = nullptr;
  esp32c6::SystemTimer* timer_ = nullptr;
  esp32c6::Uart* uart0_ = nullptr;
  esp32c6::InterruptMatrix* matrix_ = nullptr;  // Peripherals' irqs are then its sources.
  esp32c6::InterruptController* intpri_ = nullptr;
  esp32c6::Plic* plic_ = nullptr;
  esp32c6::Clint* clint_ = nullptr;
  std::unique_ptr<esp32c6::LpPower> lp_power_;
  esp32c6::Pmu* pmu_ = nullptr;
  esp32c6::LpClocks* lp_clocks_ = nullptr;
  esp32c6::LpTimer* lp_timer_ = nullptr;
  esp32c6::LpPeri* lp_peri_ = nullptr;
  esp32c6::Uart* lp_uart_ = nullptr;
  esp32c6::LpAon* lp_aon_ = nullptr;
  esp32c6::LpIo* lp_io_ = nullptr;
  esp32c6::LpTee* lp_tee_ = nullptr;
  esp32c6::LpApm* lp_apm0_ = nullptr;
  esp32c6::LpApm* lp_apm_ = nullptr;
  std::map<std::string, SvdDevice> svds_;
  Event reset_;
};

// One or more Cortex-M0+ cores with flash, RAM and a UART. The addresses match Arm's MPS2
// boards, so a single-core image also runs on other emulators of those.
class GenericBoard final : public Board {
 public:
  static constexpr Addr kFlash = 0x0000'0000;
  static constexpr Addr kRam = 0x2000'0000;
  static constexpr Addr kUart = 0x4000'4000;
  static constexpr Addr kCoreControl = 0x4001'F000;
  static constexpr unsigned kUartReceiveIrq = 0;
  static constexpr unsigned kUartTransmitIrq = 1;
  static constexpr unsigned kCoreIrq = 2;
  static constexpr unsigned kMaxCores = 8;

  struct Options {
    CoreConfig core{};
    unsigned cores = 1;
    std::uint32_t flash_size = 4U << 20;
    std::uint32_t ram_size = 4U << 20;
    std::size_t ram_banks = 1;  // See Device::set_banks.
    std::function<void(char)> uart_output = [](char) {};
    // For comparing the optimised paths with the plain one.
    Cpu::Direct direct_memory = Cpu::Direct::CodeAndData;
  };

  // Throws std::invalid_argument if the options are not valid.
  explicit GenericBoard(Options options);

  // The description of this board, for board files to start from.
  [[nodiscard]] static BoardSpec describe(const Options& options);

  [[nodiscard]] Uart& uart();
};

}  // namespace fluffy
