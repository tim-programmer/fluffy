// SPDX-License-Identifier: Apache-2.0
//
// The C interface in include/fluffy/fluffy.h. No C++ exception leaves this file.
#include <fluffy/fluffy.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "board/board.hpp"
#include "board/callback_coprocessor.hpp"
#ifdef FLUFFY_DBT_PROFILE
#include "core/dbt.hpp"
#endif
#include "system/callback_device.hpp"

namespace {

enum class HookKind : std::uint8_t {
  Code,
  Access,
  Problem,
  Exception,
  ResetRequest,
  Fault,
  Trap,
  Stack,
  Stale
};

struct Hook {
  fluffy_hook id;
  HookKind kind;
  std::vector<std::uint64_t> core_ids = {};  // For code hooks, one on each core.
  fluffy::HookId system_id = 0;              // For bus access hooks.
  bool has_bus_hook = false;
  fluffy::Addr begin = 0;  // For system-space access hooks.
  std::uint64_t end = 0;
  std::uint32_t access_kinds = 0;
  fluffy_access_fn access_fn = nullptr;
  fluffy_problem_fn problem = nullptr;
  fluffy_exception_fn exception = nullptr;
  fluffy_reset_request_fn reset_request = nullptr;
  fluffy_fault_fn fault_fn = nullptr;
  fluffy_stale_fn stale_fn = nullptr;
  fluffy_trap_fn trap_fn = nullptr;
  fluffy_stack_fn stack_fn = nullptr;
  void* user = nullptr;
  bool removed = false;
};

std::uint32_t access_kind(bool write, bool instruction) {
  return write ? FLUFFY_ACCESS_WRITE : instruction ? FLUFFY_ACCESS_FETCH : FLUFFY_ACCESS_READ;
}

// Copies a structure from the caller, who may have an older or newer header. Fields past
// the caller's size keep their defaults; fields past ours must be zero.
template <typename T>
bool copy_in(const T* in, T& out) {
  out = T{};
  if (in == nullptr || in->size < sizeof(std::uint32_t) || in->size > 4096) return false;
  const auto* bytes = reinterpret_cast<const unsigned char*>(in);
  for (std::size_t i = sizeof(T); i < in->size; ++i) {
    if (bytes[i] != 0) return false;
  }
  std::memcpy(&out, in, std::min<std::size_t>(in->size, sizeof(T)));
  out.size = sizeof(T);
  return true;
}

// Copies a structure to the caller, as far as its size allows.
template <typename T>
bool copy_out(const T& in, T* out) {
  if (out == nullptr || out->size < sizeof(std::uint32_t)) return false;
  const std::uint32_t size = out->size;
  const std::size_t copied = std::min<std::size_t>(size, sizeof(T));
  std::memcpy(out, &in, copied);
  if (size > sizeof(T)) {
    std::memset(reinterpret_cast<unsigned char*>(out) + sizeof(T), 0, size - sizeof(T));
  }
  out->size = size;
  return true;
}

}  // namespace

struct fluffy_system {
  fluffy_options options{};
  std::string message;
  std::deque<Hook> hooks;
  std::deque<fluffy::CallbackCoprocessor> coprocessors;
  fluffy_hook next_hook = 1;
  int dispatching = 0;               // Hooks are being called, so removed ones stay until it ends.
  bool running = false;              // Inside fluffy_run(); blocks re-entrant run/reset.
  int in_code_hook = 0;              // Inside a code hook: fluffy_stop() finishes the instruction first.
  fluffy::DeviceResponse* active_mmio = nullptr;  // An MMIO callback's, while it runs.
  fluffy_timer_fn timer_fn = nullptr;
  void* timer_user = nullptr;
  bool in_timer = false;
  // Declared last so it is destroyed first, before options, hooks and coprocessors.
  std::unique_ptr<fluffy::Board> board;

  int fail(int error, const char* text) noexcept {
    try {
      message = text;
    } catch (const std::bad_alloc&) {
      message.clear();
    }
    return error;
  }

  fluffy::System& system() { return board->system(); }

  void forget_removed() {
    if (dispatching == 0) std::erase_if(hooks, [](const Hook& h) { return h.removed; });
  }

  fluffy::Resolution problem(const fluffy::AccessProblem& p) {
    const auto core = static_cast<std::uint32_t>(p.port);
    const fluffy_problem out{
        .size = sizeof(fluffy_problem),
        .kind = static_cast<std::uint32_t>(p.kind),
        .core = core,
        .access = access_kind(p.write, p.instruction),
        .address = p.addr,
        .bytes = static_cast<std::uint32_t>(p.size),
        .value = p.write ? p.data : 0,
        .faults = p.fault ? 1U : 0U,
        .cycle = system().now(),
        .pc = core < board->core_count() ? board->core(core).current_instruction() : 0U,
    };
    int result = FLUFFY_RESOLVE_DEFAULT;
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    {
      const Guard guard{*this};
      const std::size_t count = hooks.size();
      for (std::size_t i = 0; i < count && result == FLUFFY_RESOLVE_DEFAULT; ++i) {
        const Hook& hook = hooks[i];
        if (hook.kind == HookKind::Problem && !hook.removed)
          result = hook.problem(this, &out, hook.user);
      }
    }
    switch (result) {
      case FLUFFY_RESOLVE_FAULT:
        return fluffy::Resolution::Fault;
      case FLUFFY_RESOLVE_IGNORE:
        return fluffy::Resolution::Ignore;
      case FLUFFY_RESOLVE_RETRY:
        return fluffy::Resolution::Retry;
      default:
        return fluffy::Resolution::Default;
    }
  }

  void exception(unsigned core, unsigned number) {
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Exception && !hook.removed)
        hook.exception(this, core, number, hook.user);
    }
  }

  void reset_requested(unsigned core, fluffy::Board::ResetCause cause, fluffy::Addr pc,
                       fluffy::Cycle at) {
    const fluffy_reset_request out{
        .size = sizeof(fluffy_reset_request),
        .core = core,
        .cause = cause == fluffy::Board::ResetCause::SysResetReq ? FLUFFY_RESET_SYSRESETREQ
                                                                 : FLUFFY_RESET_LOCKUP,
        .pc = pc,
        .cycle = at,
    };
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::ResetRequest && !hook.removed)
        hook.reset_request(this, &out, hook.user);
    }
  }

  void fault_raised(unsigned core, fluffy::Cpu::Fault cause, fluffy::Addr addr, fluffy::Addr pc,
                    fluffy::Cycle at) {
    const fluffy_fault out{
        .size = sizeof(fluffy_fault),
        .core = core,
        .cause = static_cast<std::uint32_t>(cause),
        .address = addr,
        .pc = pc,
        .cycle = at,
    };
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Fault && !hook.removed) hook.fault_fn(this, &out, hook.user);
    }
  }

  void stale_found(const fluffy::m7::StaleData& stale) {
    const fluffy_stale_data out{
        .size = sizeof(fluffy_stale_data),
        .kind = static_cast<std::uint32_t>(stale.kind),
        .address = stale.addr,
        .pc = stale.pc,
        .other = stale.by.c_str(),
        .cycle = system().now(),
    };
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Stale && !hook.removed) hook.stale_fn(this, &out, hook.user);
    }
  }

  void trapped(unsigned core, const fluffy::riscv::Trap& trap, fluffy::Cycle at) {
    const fluffy_trap out{
        .size = sizeof(fluffy_trap),
        .core = core,
        .cause = trap.cause & ~fluffy::riscv::kInterruptBit,
        .interrupt = (trap.cause & fluffy::riscv::kInterruptBit) != 0 ? 1U : 0U,
        .pc = trap.pc,
        .value = trap.value,
        .cycle = board->system_cycle(core, at),
    };
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Trap && !hook.removed) hook.trap_fn(this, &out, hook.user);
    }
  }

  void left_stack(unsigned core, fluffy::Addr pc) {
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Stack && !hook.removed) hook.stack_fn(this, core, pc, hook.user);
    }
  }

  void system_accessed(unsigned core, fluffy::Addr addr, std::uint32_t size, bool write,
                       std::uint32_t value, bool fault, fluffy::Addr pc, fluffy::Cycle at) {
    const std::uint32_t kind = write ? FLUFFY_ACCESS_WRITE : FLUFFY_ACCESS_READ;
    const std::uint64_t end = std::uint64_t{addr} + size;
    const fluffy_access out{
        .size = sizeof(fluffy_access),
        .core = core,
        .kind = kind,
        .address = addr,
        .bytes = size,
        .value = value,
        .fault = fault ? 1U : 0U,
        .cycle = at,
        .pc = pc,
    };
    struct Guard {
      fluffy_system& self;
      ~Guard() {
        --self.dispatching;
        self.forget_removed();
      }
    };
    ++dispatching;
    const Guard guard{*this};
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Access && !hook.removed && hook.access_fn != nullptr &&
          (hook.access_kinds & kind) != 0 && addr < hook.end && end > hook.begin) {
        hook.access_fn(this, &out, hook.user);
      }
    }
  }

  void update_reset_hooks() {
    const bool any = std::any_of(hooks.begin(), hooks.end(), [](const Hook& h) {
      return h.kind == HookKind::ResetRequest && !h.removed;
    });
    if (any) {
      board->on_reset_request = [this](unsigned core, fluffy::Board::ResetCause cause,
                                       fluffy::Addr pc, fluffy::Cycle at) {
        reset_requested(core, cause, pc, at);
      };
    } else {
      board->on_reset_request = nullptr;
    }
  }

  // For functions that only Arm cores have.
  int arm_only() {
    return board->hart() == nullptr
               ? FLUFFY_OK
               : fail(FLUFFY_ERROR_UNSUPPORTED, "this is for Arm cores, not RV32 harts");
  }

  void update_fault_hooks() {
    const bool any = std::any_of(hooks.begin(), hooks.end(), [](const Hook& h) {
      return h.kind == HookKind::Fault && !h.removed;
    });
    for (unsigned core = 0; core < board->cores(); ++core) {
      if (any) {
        board->cpu(core).on_fault([this, core](fluffy::Cpu::Fault cause, fluffy::Addr addr,
                                               fluffy::Addr pc, fluffy::Cycle at) {
          fault_raised(core, cause, addr, pc, at);
        });
      } else {
        board->cpu(core).on_fault(nullptr);
      }
    }
  }

  void update_system_hooks() {
    // From the first to the last register that a hook covers.
    std::uint64_t begin = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t end = 0;
    for (const Hook& h : hooks) {
      if (h.kind != HookKind::Access || h.removed || h.access_fn == nullptr) continue;
      begin = std::min<std::uint64_t>(begin, h.begin);
      end = std::max(end, h.end);
    }
    for (unsigned core = 0; core < board->cores(); ++core) {
      if (end != 0) {
        board->cpu(core).on_system_access(
            [this, core](fluffy::Addr addr, std::uint32_t size, bool write, std::uint32_t value,
                         bool fault, fluffy::Addr pc, fluffy::Cycle at) {
              system_accessed(core, addr, size, write, value, fault, pc, at);
            },
            static_cast<fluffy::Addr>(begin),
            static_cast<fluffy::Addr>(std::min<std::uint64_t>(end, 0xFFFF'FFFF)));
      } else {
        board->cpu(core).on_system_access(nullptr);
      }
    }
  }

  void output(const char* text, std::size_t length) const {
    if (options.output != nullptr) options.output(options.output_user, text, length);
  }
};

namespace {

// Runs `body`, turning any exception into an error code.
template <typename Body>
int guarded(fluffy_system* f, Body&& body) noexcept {
  if (f == nullptr) return FLUFFY_ERROR_ARGUMENT;
  try {
    return body();
  } catch (const fluffy::BoardFileError& e) {
    return f->fail(FLUFFY_ERROR_BOARD, e.what());
  } catch (const fluffy::SvdError& e) {
    return f->fail(FLUFFY_ERROR_BOARD, e.what());
  } catch (const std::invalid_argument& e) {
    return f->fail(FLUFFY_ERROR_ARGUMENT, e.what());
  } catch (const std::bad_alloc&) {
    return f->fail(FLUFFY_ERROR_MEMORY, "out of memory");
  } catch (const std::exception& e) {
    return f->fail(FLUFFY_ERROR_INTERNAL, e.what());
  } catch (...) {
    return f->fail(FLUFFY_ERROR_INTERNAL, "unknown error");
  }
}

// The hart that `given` describes instead of an Arm core.
int build_hart(fluffy_system* f, const fluffy_options& given, fluffy::BoardSpec& spec) {
  fluffy_riscv_options r{};
  if (given.riscv == nullptr) {
    return f->fail(FLUFFY_ERROR_ARGUMENT, "FLUFFY_RISCV32 needs fluffy_options.riscv");
  }
  if (!copy_in(given.riscv, r)) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad riscv size");
  if (given.cores > 1)
    return f->fail(FLUFFY_ERROR_UNSUPPORTED, "several RV32 harts need a board file");
  if (given.features != 0 || given.irqs != 0 || given.vector_table != 0 ||
      given.coprocessors != 0 || given.custom_instructions != 0 || given.idau_count != 0 ||
      given.priority_bits != 0 || given.cpuid != 0 || given.systick_calib != 0 ||
      given.io_port_base != 0 || given.io_port_size != 0) {
    return f->fail(FLUFFY_ERROR_ARGUMENT, "an RV32 hart takes no options for Arm cores");
  }
  const auto config = fluffy::riscv::profile_named(r.profile == nullptr ? "generic" : r.profile);
  if (!config) return f->fail(FLUFFY_ERROR_ARGUMENT, "profile must be generic or esp32-c6-hp");
  fluffy::RiscvCoreSpec core{.config = *config, .elf_entry = false};
  core.config.reset_pc = r.reset_pc;
  if (r.extensions != nullptr) {
    if (r.extension_count > 32) return f->fail(FLUFFY_ERROR_ARGUMENT, "too many extensions");
    std::vector<std::string> names;
    for (std::uint32_t i = 0; i < r.extension_count; ++i) {
      if (r.extensions[i] == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "extension is null");
      names.emplace_back(r.extensions[i]);
    }
    const std::string wrong = fluffy::riscv::set_extensions(core.config, names);
    if (!wrong.empty()) return f->fail(FLUFFY_ERROR_ARGUMENT, wrong.c_str());
  } else if (r.extension_count != 0) {
    return f->fail(FLUFFY_ERROR_ARGUMENT, "extensions is null");
  }
  const std::string_view wrong = fluffy::riscv::validate(core.config);
  if (!wrong.empty()) return f->fail(FLUFFY_ERROR_ARGUMENT, std::string(wrong).c_str());
  spec.harts = {core};
  return FLUFFY_OK;
}

bool range_ok(std::uint32_t address, std::uint64_t size) {
  constexpr std::uint64_t kSpace = std::uint64_t{1} << 32;
  return size > 0 && address % 4 == 0 && size % 4 == 0 && size <= kSpace &&
         address <= kSpace - size;
}

void write_message(const fluffy_options& options, const char* text) {
  if (options.message == nullptr || options.message_size == 0) return;
  const std::size_t length = std::min(std::strlen(text), options.message_size - 1);
  std::memcpy(options.message, text, length);
  options.message[length] = '\0';
}

}  // namespace

extern "C" {

uint32_t fluffy_version(void) { return FLUFFY_API_VERSION; }

const char* fluffy_error_string(int error) {
  switch (error) {
    case FLUFFY_OK:
      return "no error";
    case FLUFFY_ERROR_ARGUMENT:
      return "bad argument";
    case FLUFFY_ERROR_UNMAPPED:
      return "no memory at that address";
    case FLUFFY_ERROR_BOARD:
      return "the board cannot be built";
    case FLUFFY_ERROR_UNSUPPORTED:
      return "not supported";
    case FLUFFY_ERROR_STATE:
      return "not allowed now";
    case FLUFFY_ERROR_NOT_FOUND:
      return "not found";
    case FLUFFY_ERROR_MEMORY:
      return "out of memory";
    case FLUFFY_ERROR_INTERNAL:
      return "internal error";
    default:
      return "unknown error";
  }
}

const char* fluffy_message(const fluffy_system* f) {
  return f == nullptr ? "" : f->message.c_str();
}

int fluffy_open(const fluffy_options* options, fluffy_system** out) {
  if (out == nullptr) return FLUFFY_ERROR_ARGUMENT;
  *out = nullptr;
  fluffy_options given{};
  if (!copy_in(options, given)) return FLUFFY_ERROR_ARGUMENT;
  std::unique_ptr<fluffy_system> f;
  try {
    f = std::make_unique<fluffy_system>();
  } catch (const std::bad_alloc&) {
    write_message(given, "out of memory");
    return FLUFFY_ERROR_MEMORY;
  } catch (...) {
    write_message(given, "internal error");
    return FLUFFY_ERROR_INTERNAL;
  }
  f->options = given;
  const auto build_core = [&](const fluffy_core_options& c, fluffy::CoreConfig& out_core) -> int {
    switch (c.core_type) {
      case FLUFFY_CORTEX_M0PLUS:
        out_core.type = fluffy::CoreType::CortexM0Plus;
        break;
      case FLUFFY_CORTEX_M4:
        out_core.type = fluffy::CoreType::CortexM4;
        break;
      case FLUFFY_CORTEX_M7:
        out_core.type = fluffy::CoreType::CortexM7;
        break;
      case FLUFFY_CORTEX_M33:
        out_core.type = fluffy::CoreType::CortexM33;
        break;
      case FLUFFY_RISCV32:
        return f->fail(FLUFFY_ERROR_UNSUPPORTED, "an RV32 hart cannot be one of several cores");
      default:
        return f->fail(FLUFFY_ERROR_ARGUMENT, "unknown core type");
    }
    constexpr uint32_t kKnownFeatures =
        FLUFFY_FEATURE_MPU | FLUFFY_FEATURE_FPU | FLUFFY_FEATURE_DSP | FLUFFY_FEATURE_TRUSTZONE |
        FLUFFY_FEATURE_SLOW_MULTIPLIER | FLUFFY_FEATURE_NO_VTOR | FLUFFY_FEATURE_NO_UNPRIVILEGED |
        FLUFFY_FEATURE_BITBAND;
    if ((c.features & ~kKnownFeatures) != 0) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "unknown feature flags");
    }
    out_core.mpu = (c.features & FLUFFY_FEATURE_MPU) != 0;
    out_core.fpu = (c.features & FLUFFY_FEATURE_FPU) != 0;
    // The M4 and M7 always have the DSP extension.
    out_core.dsp = (c.features & FLUFFY_FEATURE_DSP) != 0 ||
                   out_core.type == fluffy::CoreType::CortexM4 ||
                   out_core.type == fluffy::CoreType::CortexM7;
    out_core.trustzone = (c.features & FLUFFY_FEATURE_TRUSTZONE) != 0;
    out_core.slow_multiplier = (c.features & FLUFFY_FEATURE_SLOW_MULTIPLIER) != 0;
    out_core.vtor = (c.features & FLUFFY_FEATURE_NO_VTOR) == 0;
    out_core.unprivileged = (c.features & FLUFFY_FEATURE_NO_UNPRIVILEGED) == 0;
    out_core.bitband = (c.features & FLUFFY_FEATURE_BITBAND) != 0;
    if (c.irqs != 0) out_core.irq_count = c.irqs;
    out_core.priority_bits = c.priority_bits;
    out_core.vector_table = c.vector_table;
    out_core.cpuid = c.cpuid;
    out_core.systick_calib = c.systick_calib;
    if (std::uint64_t{c.io_port_base} + c.io_port_size > 0x1'0000'0000ULL) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "io-port does not fit in 4 GB");
    }
    out_core.io_port_base = c.io_port_base;
    out_core.io_port_size = c.io_port_size;
    if (c.coprocessors > 0xFF || c.custom_instructions > 0xFF) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "coprocessors are numbered 0 to 7");
    }
    out_core.coprocessors = static_cast<std::uint8_t>(c.coprocessors | c.custom_instructions);
    out_core.custom_instructions = static_cast<std::uint8_t>(c.custom_instructions);
    if (c.idau_count != 0) {
      if (c.idau == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "idau is null");
      if (!out_core.trustzone) {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "an IDAU needs FLUFFY_FEATURE_TRUSTZONE");
      }
      for (std::uint32_t i = 0; i < c.idau_count; ++i) {
        const fluffy_idau_region& r = c.idau[i];
        if (r.security > FLUFFY_EXEMPT || r.size == 0 || r.size > 0x1'0000'0000ULL ||
            r.base > 0x1'0000'0000ULL - r.size || r.region < -1 || r.region > 255) {
          return f->fail(FLUFFY_ERROR_ARGUMENT, "bad IDAU region");
        }
        out_core.idau.push_back({.base = r.base,
                                 .size = r.size,
                                 .security = static_cast<fluffy::Security>(r.security),
                                 .number = r.region});
      }
    }
    if (const std::string_view problem = fluffy::validate(out_core); !problem.empty()) {
      return f->fail(FLUFFY_ERROR_UNSUPPORTED, std::string(problem).c_str());
    }
    return FLUFFY_OK;
  };
  const int result = guarded(f.get(), [&]() -> int {
    fluffy::BoardSpec spec;
    if (given.riscv != nullptr && (given.board_file != nullptr || given.core_options_count != 0 ||
                                   given.core_type != FLUFFY_RISCV32)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT,
                     "riscv needs core_type FLUFFY_RISCV32, with no board file or core_options");
    }
    if (given.board_file != nullptr) {
      if (given.coprocessors != 0 || given.custom_instructions != 0 || given.idau_count != 0 ||
          given.core_options_count != 0 || given.core_options != nullptr ||
          given.priority_bits != 0 || given.cpuid != 0 || given.systick_calib != 0 ||
          given.io_port_base != 0 || given.io_port_size != 0) {
        return f->fail(FLUFFY_ERROR_ARGUMENT,
                       "a board file describes its own cores, coprocessors and IDAU");
      }
      spec = fluffy::load_board(given.board_file);
    } else if (given.core_options_count != 0) {
      if (given.core_options == nullptr) {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "core_options is null");
      }
      if (given.core_options_count > 8) {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "there can be 1 to 8 cores");
      }
      spec.cores = 1;
      spec.other_cores.reserve(given.core_options_count - 1);
      for (std::uint32_t i = 0; i < given.core_options_count; ++i) {
        fluffy_core_options entry{};
        if (!copy_in(&given.core_options[i], entry)) {
          return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core_options entry size");
        }
        fluffy::CoreConfig cfg;
        const int err = build_core(entry, cfg);
        if (err != FLUFFY_OK) return err;
        if (i == 0) {
          spec.core = std::move(cfg);
        } else {
          spec.other_cores.push_back(std::move(cfg));
        }
      }
    } else if (given.core_type == FLUFFY_RISCV32) {
      const int err = build_hart(f.get(), given, spec);
      if (err != FLUFFY_OK) return err;
    } else {
      spec.cores = given.cores == 0 ? 1 : given.cores;
      if (spec.cores > 8) return f->fail(FLUFFY_ERROR_ARGUMENT, "there can be 1 to 8 cores");
      fluffy_core_options single{};
      single.size = sizeof single;
      single.core_type = given.core_type;
      single.features = given.features;
      single.irqs = given.irqs;
      single.priority_bits = given.priority_bits;
      single.vector_table = given.vector_table;
      single.cpuid = given.cpuid;
      single.systick_calib = given.systick_calib;
      single.io_port_base = given.io_port_base;
      single.io_port_size = given.io_port_size;
      single.coprocessors = given.coprocessors;
      single.custom_instructions = given.custom_instructions;
      single.idau = given.idau;
      single.idau_count = given.idau_count;
      const int err = build_core(single, spec.core);
      if (err != FLUFFY_OK) return err;
    }
    fluffy_system* self = f.get();
    f->board = std::make_unique<fluffy::Board>(
        spec, fluffy::Board::Options{.uart_output = [self](char c) { self->output(&c, 1); },
                                     .log =
                                         [self](const std::string& text) {
                                           const std::string line = text + "\n";
                                           self->output(line.data(), line.size());
                                         }});
    if (given.core_slice_cycles != 0) f->board->system().set_slice(given.core_slice_cycles);
    f->board->on_problem = [self](const fluffy::AccessProblem& p) { return self->problem(p); };
    for (unsigned core = 0; core < f->board->cores(); ++core) {
      f->board->cpu(core).on_exception(
          [self, core](unsigned number, fluffy::Cycle) { self->exception(core, number); });
    }
    for (unsigned core = 0; f->board->hart(core) != nullptr; ++core) {
      f->board->hart(core)->on_trap(
          [self, core](const fluffy::riscv::Trap& trap, fluffy::Cycle at) {
            self->trapped(core, trap, at);
          });
      f->board->hart(core)->on_stack_left(
          [self, core](fluffy::Addr pc) { self->left_stack(core, pc); });
    }
    return FLUFFY_OK;
  });
  if (result != FLUFFY_OK) {
    write_message(given, f->message.c_str());
    return result;
  }
  *out = f.release();
  return FLUFFY_OK;
}

void fluffy_close(fluffy_system* f) { delete f; }

int fluffy_coprocessor_attach(fluffy_system* f, uint32_t core, uint32_t number,
                              fluffy_coprocessor_fn handler, void* user) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (core >= f->board->cores() || number > 7) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such core or coprocessor number");
    }
    fluffy::Cpu& cpu = f->board->cpu(core);
    if ((cpu.config().coprocessors >> number & 1) == 0) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the core has no such coprocessor");
    }
    fluffy::Coprocessor* coprocessor = nullptr;
    if (handler != nullptr) coprocessor = &f->coprocessors.emplace_back(handler, user);
    cpu.attach(number, coprocessor);
    return FLUFFY_OK;
  });
}

int fluffy_reset(fluffy_system* f) {
  return guarded(f, [&]() -> int {
    if (f->running) return f->fail(FLUFFY_ERROR_STATE, "cannot reset during fluffy_run");
    f->board->reset();
    return FLUFFY_OK;
  });
}

int fluffy_set_reset_pc(fluffy_system* f, uint32_t core, uint32_t address) {
  return guarded(f, [&]() -> int {
    if (core >= f->board->core_count()) return f->fail(FLUFFY_ERROR_ARGUMENT, "no such core");
    fluffy::riscv::Hart* hart = f->board->hart(core);
    if (hart == nullptr) {
      return f->fail(FLUFFY_ERROR_UNSUPPORTED, "Arm cores start where their vector table says");
    }
    fluffy::riscv::Config config = hart->config();
    config.reset_pc = address;
    const std::string_view wrong = fluffy::riscv::validate(config);
    if (!wrong.empty()) return f->fail(FLUFFY_ERROR_ARGUMENT, std::string(wrong).c_str());
    hart->set_reset_pc(address);
    return FLUFFY_OK;
  });
}

int fluffy_core_set_reset(fluffy_system* f, uint32_t core, int held) {
  return guarded(f, [&]() -> int {
    if (core >= f->board->core_count()) return f->fail(FLUFFY_ERROR_ARGUMENT, "no such core");
    const fluffy::PortId port = f->board->port(core);
    if (held != 0) {
      f->system().hold(port);
    } else {
      f->system().release(port);
    }
    return FLUFFY_OK;
  });
}

int fluffy_mem_map(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms) {
  return fluffy_mem_map_ex(f, address, size, perms, 0);
}

int fluffy_mem_map_ex(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                      uint32_t wait_states) {
  return guarded(f, [&]() -> int {
    if (!range_ok(address, size) || size > 0xFFFF'FFFC || perms > FLUFFY_PERM_ALL ||
        wait_states > 255) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad address, size, permissions or wait states");
    }
    if (f->system().mapped(fluffy::PortId{0}, address, size)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range overlaps something mapped");
    }
    auto& memory = f->system().add_device<fluffy::Memory>(
        static_cast<std::uint32_t>(size), fluffy::Memory::Options{.wait_states = wait_states});
    f->system().map_all(address, size, memory, 0, static_cast<std::uint8_t>(perms));
    return FLUFFY_OK;
  });
}

int fluffy_mem_map_ptr(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                       void* memory) {
  return fluffy_mem_map_ptr_ex(f, address, size, perms, memory, 0);
}

int fluffy_mem_map_ptr_ex(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                          void* memory, uint32_t wait_states) {
  return guarded(f, [&]() -> int {
    if (memory == nullptr || !range_ok(address, size) || size > 0xFFFF'FFFC ||
        perms > FLUFFY_PERM_ALL || wait_states > 255) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad memory, address, size, permissions or wait states");
    }
    if (f->system().mapped(fluffy::PortId{0}, address, size)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range overlaps something mapped");
    }
    auto& device = f->system().add_device<fluffy::Memory>(
        std::span<std::uint8_t>(static_cast<std::uint8_t*>(memory), size),
        fluffy::Memory::Options{.wait_states = wait_states});
    f->system().map_all(address, size, device, 0, static_cast<std::uint8_t>(perms));
    return FLUFFY_OK;
  });
}

int fluffy_mmio_map(fluffy_system* f, uint32_t address, uint64_t size, fluffy_mmio_read_fn read,
                    void* read_user, fluffy_mmio_write_fn write, void* write_user) {
  return guarded(f, [&]() -> int {
    if (!range_ok(address, size)) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad address or size");
    if (f->system().mapped(fluffy::PortId{0}, address, size)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range overlaps something mapped");
    }
    auto handler = [f, read, read_user, write,
                    write_user](const fluffy::BusRequest& req) -> fluffy::DeviceResponse {
      fluffy::DeviceResponse response{};
      const auto bytes = static_cast<std::uint32_t>(req.size);
      struct Guard {
        fluffy_system* self;
        fluffy::DeviceResponse* previous;
        ~Guard() { self->active_mmio = previous; }
      };
      const Guard guard{f, std::exchange(f->active_mmio, &response)};
      if (req.write) {
        if (write != nullptr) write(f, req.addr, bytes, req.data, write_user);
      } else if (read != nullptr) {
        response.data = read(f, req.addr, bytes, read_user);
      }
      return response;
    };
    auto& device = f->system().add_device<fluffy::CallbackDevice>(std::move(handler));
    f->system().map_all(address, size, device);
    return FLUFFY_OK;
  });
}

int fluffy_mmio_fault(fluffy_system* f) {
  return guarded(f, [&]() -> int {
    if (f->active_mmio == nullptr) {
      return f->fail(FLUFFY_ERROR_STATE, "fluffy_mmio_fault is allowed only in an MMIO callback");
    }
    f->active_mmio->fault = true;
    return FLUFFY_OK;
  });
}

int fluffy_mmio_wait(fluffy_system* f, uint32_t cycles) {
  return guarded(f, [&]() -> int {
    if (f->active_mmio == nullptr) {
      return f->fail(FLUFFY_ERROR_STATE, "fluffy_mmio_wait is allowed only in an MMIO callback");
    }
    f->active_mmio->wait_states = cycles;
    return FLUFFY_OK;
  });
}

int fluffy_mem_unmap(fluffy_system* f, uint32_t address, uint64_t size) {
  return guarded(f, [&]() -> int {
    if (!range_ok(address, size)) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad address or size");
    f->system().unmap_all(address, size);
    return FLUFFY_OK;
  });
}

int fluffy_mem_protect(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms) {
  return guarded(f, [&]() -> int {
    if (!range_ok(address, size) || perms > FLUFFY_PERM_ALL) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad address, size or permissions");
    }
    f->system().protect_all(address, size, static_cast<std::uint8_t>(perms));
    return FLUFFY_OK;
  });
}

int fluffy_mem_read(fluffy_system* f, uint32_t address, void* out, size_t size) {
  return guarded(f, [&]() -> int {
    if (size == 0) return FLUFFY_OK;
    if (out == nullptr || size > (std::uint64_t{1} << 32) ||
        address > (std::uint64_t{1} << 32) - size) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad buffer or range");
    }
    if (!f->system().debug_read(fluffy::PortId{0}, address,
                                {static_cast<std::uint8_t*>(out), size})) {
      return f->fail(FLUFFY_ERROR_UNMAPPED, "no memory there");
    }
    return FLUFFY_OK;
  });
}

int fluffy_mem_write(fluffy_system* f, uint32_t address, const void* in, size_t size) {
  return guarded(f, [&]() -> int {
    if (size == 0) return FLUFFY_OK;
    if (in == nullptr || size > (std::uint64_t{1} << 32) ||
        address > (std::uint64_t{1} << 32) - size) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad buffer or range");
    }
    if (!f->system().debug_write(fluffy::PortId{0}, address,
                                 {static_cast<const std::uint8_t*>(in), size})) {
      return f->fail(FLUFFY_ERROR_UNMAPPED, "no memory there");
    }
    return FLUFFY_OK;
  });
}

int fluffy_sysreg_read(fluffy_system* f, uint32_t core, uint32_t address, uint32_t* value) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (value == nullptr || core >= f->board->cores()) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core or pointer");
    }
    if (!f->board->cpu(core).peek_system(address, *value)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad system register address");
    }
    return FLUFFY_OK;
  });
}

int fluffy_sysreg_write(fluffy_system* f, uint32_t core, uint32_t address, uint32_t value) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (f->running && f->active_mmio == nullptr && !f->in_timer) {
      return f->fail(FLUFFY_ERROR_STATE,
                     "in a run, fluffy_sysreg_write is allowed only in an MMIO or timer callback");
    }
    if (core >= f->board->cores() || !f->board->cpu(core).poke_system(address, value)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core or system register address");
    }
    return FLUFFY_OK;
  });
}

int fluffy_on_unmodelled_system_register(fluffy_system* f, fluffy_system_register_fn handler,
                                         void* user) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    for (unsigned core = 0; core < f->board->cores(); ++core) {
      if (handler == nullptr) {
        f->board->cpu(core).on_unmodelled_system_register(nullptr);
        continue;
      }
      f->board->cpu(core).on_unmodelled_system_register(
          [f, core, handler, user](fluffy::Addr addr, std::uint32_t size, bool write,
                                   std::uint32_t& value, fluffy::Addr pc, fluffy::Cycle at) {
            fluffy_access access{.size = sizeof(fluffy_access),
                                 .core = core,
                                 .kind = write ? std::uint32_t{FLUFFY_ACCESS_WRITE}
                                               : std::uint32_t{FLUFFY_ACCESS_READ},
                                 .address = addr,
                                 .bytes = size,
                                 .value = value,
                                 .fault = 0,
                                 .cycle = at,
                                 .pc = pc};
            handler(f, &access, user);
            value = access.value;
          });
    }
    return FLUFFY_OK;
  });
}

namespace {

// The number MRS and MSR use, for registers that have one.
int special_number(std::uint32_t reg) {
  switch (reg) {
    case FLUFFY_REG_MSP:
      return 8;
    case FLUFFY_REG_PSP:
      return 9;
    case FLUFFY_REG_PRIMASK:
      return 16;
    case FLUFFY_REG_CONTROL:
      return 20;
    default:
      return -1;
  }
}

}  // namespace

int fluffy_reg_read(fluffy_system* f, uint32_t core, uint32_t reg, uint32_t* value) {
  return guarded(f, [&]() -> int {
    if (value == nullptr || core >= f->board->core_count()) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core or pointer");
    }
    if (const fluffy::riscv::Hart* hart = f->board->hart(core)) {
      if (reg == FLUFFY_REG_PC) {
        *value = hart->running_or_next();
      } else if (reg >= FLUFFY_REG_X0 && reg < FLUFFY_REG_X0 + 32) {
        *value = hart->reg(reg - FLUFFY_REG_X0);
      } else if (const auto csr = reg >= FLUFFY_REG_CSR(0)
                                      ? hart->csr(reg - FLUFFY_REG_CSR(0), f->board->core_now(core))
                                      : std::nullopt) {
        *value = *csr;
      } else {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "no such register");
      }
      return FLUFFY_OK;
    }
    const fluffy::Cpu& cpu = f->board->cpu(core);
    if (reg == FLUFFY_REG_PC) {
      *value = cpu.current_instruction();
    } else if (reg < FLUFFY_REG_PC) {
      *value = cpu.reg(reg);
    } else if (reg == FLUFFY_REG_XPSR) {
      *value = cpu.current_xpsr();
    } else if (const int number = special_number(reg); number >= 0) {
      *value = cpu.special(static_cast<std::uint32_t>(number));
    } else if (reg >= FLUFFY_REG_S0 && reg <= FLUFFY_REG_FPSCR && cpu.has_fpu()) {
      *value = reg == FLUFFY_REG_FPSCR ? cpu.fpscr() : cpu.fp_reg(reg - FLUFFY_REG_S0);
    } else {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such register");
    }
    return FLUFFY_OK;
  });
}

int fluffy_reg_write(fluffy_system* f, uint32_t core, uint32_t reg, uint32_t value) {
  return guarded(f, [&]() -> int {
    if (core >= f->board->core_count()) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core");
    if (fluffy::riscv::Hart* hart = f->board->hart(core)) {
      if (!hart->between_instructions()) {
        return f->fail(FLUFFY_ERROR_STATE, "the core is part-way through an instruction");
      }
      if (reg == FLUFFY_REG_PC) {
        if ((value & ((hart->config().extensions & fluffy::riscv::kC) != 0 ? 1U : 3U)) != 0) {
          return f->fail(FLUFFY_ERROR_ARGUMENT, "the address is not aligned");
        }
        hart->set_pc(value);
      } else if (reg >= FLUFFY_REG_X0 && reg < FLUFFY_REG_X0 + 32) {
        hart->set_reg(reg - FLUFFY_REG_X0, value);
      } else if (reg < FLUFFY_REG_CSR(0) ||
                 !hart->set_csr(reg - FLUFFY_REG_CSR(0), value, f->board->core_now(core))) {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "no such register, or it is read-only");
      }
      return FLUFFY_OK;
    }
    fluffy::Cpu& cpu = f->board->cpu(core);
    // Setting the PC of a core that has just been reset means starting there, instead of
    // where its vector table says.
    if (reg == FLUFFY_REG_PC) cpu.skip_reset_vectors();
    if (!cpu.between_instructions() && !cpu.awaiting_reset_vectors()) {
      return f->fail(FLUFFY_ERROR_STATE, "the core is part-way through an instruction");
    }
    if (reg <= FLUFFY_REG_PC) {
      cpu.set_reg(reg, value);
    } else if (reg == FLUFFY_REG_XPSR) {
      cpu.set_xpsr_flags(value);
    } else if (const int number = special_number(reg); number >= 0) {
      cpu.set_special(static_cast<std::uint32_t>(number), value);
    } else if (reg == FLUFFY_REG_FPSCR && cpu.has_fpu()) {
      cpu.set_fpscr(value);
    } else if (reg >= FLUFFY_REG_S0 && reg < FLUFFY_REG_FPSCR && cpu.has_fpu()) {
      cpu.set_fp_reg(reg - FLUFFY_REG_S0, value);
    } else {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such register");
    }
    return FLUFFY_OK;
  });
}

int fluffy_hook_code(fluffy_system* f, uint32_t begin, uint64_t end, fluffy_code_fn hook,
                     void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr || end <= begin || end > (std::uint64_t{1} << 32)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook or range");
    }
    Hook added{.id = f->next_hook, .kind = HookKind::Code};
    try {
      for (unsigned core = 0; core < f->board->core_count(); ++core) {
        added.core_ids.push_back(
            f->board->core(core).add_code_hook(begin, end, [f, core, hook, user](fluffy::Addr at) {
              struct Guard {
                int& depth;
                ~Guard() { --depth; }
              };
              ++f->in_code_hook;
              const Guard guard{f->in_code_hook};
              hook(f, core, at, user);
            }));
      }
      f->hooks.push_back(std::move(added));
    } catch (...) {
      for (std::size_t core = 0; core < added.core_ids.size(); ++core) {
        f->board->core(static_cast<unsigned>(core)).remove_code_hook(added.core_ids[core]);
      }
      throw;
    }
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_access(fluffy_system* f, uint32_t kinds, uint32_t begin, uint64_t end,
                       fluffy_access_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    const std::uint32_t base_kinds = kinds & 7U;
    const bool system_space = (kinds & FLUFFY_ACCESS_SYSTEM) != 0;
    if (hook == nullptr || out == nullptr || end <= begin || end > (std::uint64_t{1} << 32) ||
        base_kinds == 0 || (kinds & ~15U) != 0) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook, kinds or range");
    }
    if (system_space) {
      if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    }
    Hook added{.id = f->next_hook, .kind = HookKind::Access, .user = user};
    if (!system_space || begin < 0xE000'0000ULL) {
      // The access kinds have the same bits as the permissions.
      added.system_id = f->system().add_access_hook(
          begin, end, static_cast<std::uint8_t>(base_kinds),
          [f, hook, user](const fluffy::HookedAccess& a) {
            const auto core = static_cast<std::uint32_t>(a.port);
            const fluffy_access access{
                .size = sizeof(fluffy_access),
                .core = core,
                .kind = access_kind(a.write, a.instruction),
                .address = a.addr,
                .bytes = static_cast<std::uint32_t>(a.size),
                .value = a.data,
                .fault = a.fault ? 1U : 0U,
                .cycle = a.at,
                .pc =
                    core < f->board->core_count() ? f->board->core(core).current_instruction() : 0U,
            };
            hook(f, &access, user);
          });
      added.has_bus_hook = true;
    }
    if (system_space && end > 0xE000'0000ULL) {
      added.begin = begin;
      added.end = end;
      added.access_kinds = base_kinds;
      added.access_fn = hook;
    }
    f->hooks.push_back(std::move(added));
    if (system_space && end > 0xE000'0000ULL) f->update_system_hooks();
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_problem(fluffy_system* f, fluffy_problem_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Problem, .problem = hook, .user = user});
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_trap(fluffy_system* f, fluffy_trap_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    if (f->board->hart() == nullptr) {
      return f->fail(FLUFFY_ERROR_UNSUPPORTED, "this is for RV32 harts, not Arm cores");
    }
    f->hooks.push_back({.id = f->next_hook, .kind = HookKind::Trap, .trap_fn = hook, .user = user});
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_stack(fluffy_system* f, fluffy_stack_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    if (f->board->hart() == nullptr) {
      return f->fail(FLUFFY_ERROR_UNSUPPORTED, "this is for RV32 harts, not Arm cores");
    }
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Stack, .stack_fn = hook, .user = user});
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_stack_bounds(fluffy_system* f, uint32_t core, uint32_t lowest, uint32_t highest) {
  return guarded(f, [&]() -> int {
    if (f->board->hart() == nullptr) {
      return f->fail(FLUFFY_ERROR_UNSUPPORTED, "this is for RV32 harts, not Arm cores");
    }
    fluffy::riscv::Hart* const hart = f->board->hart(core);
    if (hart == nullptr || lowest > highest) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such core, or no address between the bounds");
    }
    hart->set_stack_bounds(lowest, highest);
    return FLUFFY_OK;
  });
}

int fluffy_hook_exception(fluffy_system* f, fluffy_exception_fn hook, void* user,
                          fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Exception, .exception = hook, .user = user});
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_reset_request(fluffy_system* f, fluffy_reset_request_fn hook, void* user,
                              fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back({.id = f->next_hook,
                        .kind = HookKind::ResetRequest,
                        .reset_request = hook,
                        .user = user});
    f->update_reset_hooks();
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_fault(fluffy_system* f, fluffy_fault_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (const int error = f->arm_only(); error != FLUFFY_OK) return error;
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Fault, .fault_fn = hook, .user = user});
    f->update_fault_hooks();
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_stale_data(fluffy_system* f, fluffy_stale_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Stale, .stale_fn = hook, .user = user});
    f->board->on_stale = [f](const fluffy::m7::StaleData& stale) { f->stale_found(stale); };
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_note_dma(fluffy_system* f, uint32_t address, uint64_t size, int write,
                    const char* name) {
  return guarded(f, [&]() -> int {
    if (name == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "name is null");
    if (size > (std::uint64_t{1} << 32) - address)
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range goes beyond 4 GB");
    f->board->other_master(address, size, write != 0, name);
    return FLUFFY_OK;
  });
}

int fluffy_hook_remove(fluffy_system* f, fluffy_hook id) {
  return guarded(f, [&]() -> int {
    const auto found = std::find_if(f->hooks.begin(), f->hooks.end(),
                                    [&](const Hook& h) { return h.id == id && !h.removed; });
    if (found == f->hooks.end()) return f->fail(FLUFFY_ERROR_NOT_FOUND, "no such hook");
    const HookKind kind = found->kind;
    const bool had_system_hook = found->access_fn != nullptr;
    if (kind == HookKind::Code) {
      for (unsigned core = 0; core < f->board->core_count(); ++core) {
        f->board->core(core).remove_code_hook(found->core_ids[core]);
      }
    } else if (kind == HookKind::Access && found->has_bus_hook) {
      f->system().remove_access_hook(found->system_id);
    }
    found->removed = true;
    f->forget_removed();
    if (kind == HookKind::ResetRequest) f->update_reset_hooks();
    if (kind == HookKind::Fault) f->update_fault_hooks();
    if (kind == HookKind::Access && had_system_hook) f->update_system_hooks();
    return FLUFFY_OK;
  });
}

int fluffy_run(fluffy_system* f, const fluffy_run_options* options, uint32_t* reason) {
  return guarded(f, [&]() -> int {
    if (f->running) return f->fail(FLUFFY_ERROR_STATE, "fluffy_run is already active");
    fluffy_run_options limits{};
    if (options != nullptr && !copy_in(options, limits)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad run options");
    }
    if ((limits.flags & ~FLUFFY_RUN_UNTIL) != 0) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "unknown run flags");
    }
    fluffy::Board& board = *f->board;
    fluffy::System& system = board.system();
    const bool until = (limits.flags & FLUFFY_RUN_UNTIL) != 0;
    struct RunGuard {
      fluffy_system& self;
      fluffy::Board& board;
      bool until;
      std::uint32_t until_addr;
      ~RunGuard() {
        for (unsigned core = 0; core < board.core_count(); ++core) {
          const fluffy::CoreView view = board.core(core);
          view.set_instruction_limit(fluffy::kNever);
          if (until) view.remove_breakpoint(until_addr);
        }
        self.running = false;
      }
    };
    f->running = true;
    const RunGuard guard{*f, board, until, limits.until};
    for (unsigned core = 0; core < board.core_count(); ++core) {
      const fluffy::CoreView view = board.core(core);
      // A run that ended at a breakpoint goes on past it. One that ended anywhere else stops
      // at once if it is at one, so that where runs end does not change what happens.
      view.resume(true);
      if (limits.max_instructions != 0) {
        const std::uint64_t done = view.instructions();
        const std::uint64_t target =
            limits.max_instructions >= fluffy::kNever - done ? fluffy::kNever
                                                             : done + limits.max_instructions;
        view.set_instruction_limit(target);
      }
      if (until) view.add_breakpoint(limits.until);
    }
    const fluffy::Cycle start = system.now();
    const fluffy::Cycle deadline =
        limits.max_cycles == 0 || limits.max_cycles >= fluffy::kNever - start
            ? fluffy::kNever
            : start + limits.max_cycles;
    // The host's clock is read only for a run with a limit of its time: a host that runs a
    // few instructions at a time would otherwise read it for each run.
    const bool timed = limits.max_host_ns != 0;
    const auto began =
        timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    constexpr fluffy::Cycle kSlice = 1'000'000;
    std::uint32_t stop = FLUFFY_STOP_REQUESTED;
    for (;;) {
      fluffy::Cycle slice_end = deadline;
      if (limits.max_host_ns != 0 && deadline - system.now() > kSlice)
        slice_end = system.now() + kSlice;
      const fluffy::StopReason result = system.run(slice_end);
      if (result == fluffy::StopReason::Asleep) {
        stop = FLUFFY_STOP_ASLEEP;
        break;
      }
      if (result == fluffy::StopReason::Stopped) {
        stop = FLUFFY_STOP_REQUESTED;
        for (unsigned core = 0; core < board.core_count(); ++core) {
          const auto why = board.core(core).halt_reason();
          if (why == fluffy::Cpu::HaltReason::InstructionLimit) stop = FLUFFY_STOP_INSTRUCTIONS;
          if (until && why == fluffy::Cpu::HaltReason::Breakpoint) stop = FLUFFY_STOP_UNTIL;
        }
        break;
      }
      if (system.now() >= deadline) {
        stop = FLUFFY_STOP_CYCLES;
        break;
      }
      if (timed) {
        const auto elapsed = std::chrono::steady_clock::now() - began;
        if (std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() <
            static_cast<std::int64_t>(std::min<std::uint64_t>(limits.max_host_ns, INT64_MAX))) {
          continue;
        }
      }
      stop = FLUFFY_STOP_HOST_TIME;
      break;
    }
    if (reason != nullptr) *reason = stop;
    return FLUFFY_OK;
  });
}

int fluffy_stop(fluffy_system* f) {
  return guarded(f, [&]() -> int {
    for (unsigned core = 0; core < f->board->core_count(); ++core) f->board->core(core).halt();
    if (f->in_code_hook == 0) f->system().stop();
    return FLUFFY_OK;
  });
}

int fluffy_set_timer(fluffy_system* f, uint64_t cycle, fluffy_timer_fn timer, void* user) {
  return guarded(f, [&]() -> int {
    if (f->running && f->active_mmio == nullptr && !f->in_timer) {
      return f->fail(FLUFFY_ERROR_STATE,
                     "in a run, fluffy_set_timer is allowed only in an MMIO or timer callback");
    }
    fluffy::System& system = f->system();
    f->timer_fn = timer;
    f->timer_user = user;
    constexpr auto call = [](void* of) {
      auto& self = *static_cast<fluffy_system*>(of);
      struct Guard {
        fluffy_system& self;
        ~Guard() { self.in_timer = false; }
      };
      self.in_timer = true;
      const Guard guard{self};
      self.timer_fn(&self, self.timer_user);
    };
    // From its own callback the next cycle at the earliest, so that time goes on.
    system.set_alarm(std::max(cycle, system.now() + (f->in_timer ? 1U : 0U)),
                     timer == nullptr ? nullptr : +call, f);
    return FLUFFY_OK;
  });
}

int fluffy_get_stats(const fluffy_system* f, fluffy_stats* stats) {
  if (f == nullptr || stats == nullptr) return FLUFFY_ERROR_ARGUMENT;
  fluffy_stats out{.size = sizeof(fluffy_stats),
                   .cycles = f->board->system().now(),
                   .instructions = 0,
                   .bus_accesses = f->board->system().bus_accesses(),
                   .translated_instructions = 0};
  for (unsigned core = 0; core < f->board->core_count(); ++core) {
    const fluffy::CoreView view = f->board->core(core);
    out.instructions += view.instructions();
#ifdef FLUFFY_DBT
    out.translated_instructions += view.translated_instructions();
#endif
  }
  return copy_out(out, stats) ? FLUFFY_OK : FLUFFY_ERROR_ARGUMENT;
}

uint64_t fluffy_cycles(const fluffy_system* f) {
  return f == nullptr ? 0 : f->board->system().now();
}

void fluffy_dbt_profile_print(void) {
#ifdef FLUFFY_DBT_PROFILE
  fluffy::dbt::profile.print();
#endif
}

int fluffy_dma_request(fluffy_system* f, uint32_t request, int level) {
  return guarded(f, [&]() -> int {
    if (!f->board->set_dma_request(request, level != 0))
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such DMA request");
    return FLUFFY_OK;
  });
}

int fluffy_irq_set(fluffy_system* f, uint32_t core, uint32_t irq, int level) {
  return guarded(f, [&]() -> int {
    if (core >= f->board->core_count()) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core");
    if (!f->board->set_irq(core, irq, level != 0)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "no such interrupt");
    }
    return FLUFFY_OK;
  });
}

}  // extern "C"
