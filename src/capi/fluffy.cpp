// SPDX-License-Identifier: Apache-2.0
//
// The C interface in include/fluffy/fluffy.h. No C++ exception leaves this file.
#include <fluffy/fluffy.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "board/board.hpp"
#include "board/callback_coprocessor.hpp"
#include "system/callback_device.hpp"

namespace {

enum class HookKind : std::uint8_t { Code, Access, Problem, Exception };

struct Hook {
  fluffy_hook id;
  HookKind kind;
  std::vector<std::uint64_t> core_ids = {};  // For code hooks, one on each core.
  fluffy::HookId system_id = 0;              // For access hooks.
  fluffy_problem_fn problem = nullptr;
  fluffy_exception_fn exception = nullptr;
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
  if (in == nullptr || in->size < sizeof(std::uint32_t)) return false;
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
  std::memcpy(out, &in, std::min<std::size_t>(size, sizeof(T)));
  out->size = size;
  return true;
}

}  // namespace

struct fluffy_system {
  std::unique_ptr<fluffy::Board> board;
  fluffy_options options{};
  std::string message;
  std::deque<Hook> hooks;
  std::deque<fluffy::CallbackCoprocessor> coprocessors;
  fluffy_hook next_hook = 1;
  int dispatching = 0;  // Hooks are being called, so removed ones stay until it ends.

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
    const fluffy_problem out{
        .size = sizeof(fluffy_problem),
        .kind = static_cast<std::uint32_t>(p.kind),
        .core = static_cast<std::uint32_t>(p.port),
        .access = access_kind(p.write, p.instruction),
        .address = p.addr,
        .bytes = static_cast<std::uint32_t>(p.size),
        .value = p.write ? p.data : 0,
        .faults = p.fault ? 1U : 0U,
        .cycle = system().now(),
    };
    int result = FLUFFY_RESOLVE_DEFAULT;
    ++dispatching;
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count && result == FLUFFY_RESOLVE_DEFAULT; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Problem && !hook.removed)
        result = hook.problem(this, &out, hook.user);
    }
    --dispatching;
    forget_removed();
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
    ++dispatching;
    const std::size_t count = hooks.size();
    for (std::size_t i = 0; i < count; ++i) {
      const Hook& hook = hooks[i];
      if (hook.kind == HookKind::Exception && !hook.removed)
        hook.exception(this, core, number, hook.user);
    }
    --dispatching;
    forget_removed();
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

bool range_ok(std::uint32_t address, std::uint64_t size) {
  return size > 0 && address % 4 == 0 && size % 4 == 0 &&
         address + size <= (std::uint64_t{1} << 32);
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
  std::unique_ptr<fluffy_system> f(new (std::nothrow) fluffy_system);
  if (f == nullptr) return FLUFFY_ERROR_MEMORY;
  f->options = given;
  const int result = guarded(f.get(), [&]() -> int {
    fluffy::BoardSpec spec;
    if (given.board_file != nullptr) {
      if (given.coprocessors != 0 || given.custom_instructions != 0 || given.idau_count != 0) {
        return f->fail(FLUFFY_ERROR_ARGUMENT,
                       "a board file describes its own coprocessors and IDAU");
      }
      spec = fluffy::load_board(given.board_file);
    } else {
      switch (given.core_type) {
        case FLUFFY_CORTEX_M0PLUS:
          spec.core.type = fluffy::CoreType::CortexM0Plus;
          break;
        case FLUFFY_CORTEX_M4:
          spec.core.type = fluffy::CoreType::CortexM4;
          break;
        case FLUFFY_CORTEX_M33:
          spec.core.type = fluffy::CoreType::CortexM33;
          break;
        default:
          return f->fail(FLUFFY_ERROR_ARGUMENT, "unknown core type");
      }
      spec.cores = given.cores == 0 ? 1 : given.cores;
      if (spec.cores > 8) return f->fail(FLUFFY_ERROR_ARGUMENT, "there can be 1 to 8 cores");
      spec.core.mpu = (given.features & FLUFFY_FEATURE_MPU) != 0;
      spec.core.fpu = (given.features & FLUFFY_FEATURE_FPU) != 0;
      // The M4 always has the DSP extension.
      spec.core.dsp = (given.features & FLUFFY_FEATURE_DSP) != 0 ||
                      spec.core.type == fluffy::CoreType::CortexM4;
      spec.core.trustzone = (given.features & FLUFFY_FEATURE_TRUSTZONE) != 0;
      if (given.irqs != 0) spec.core.irq_count = given.irqs;
      spec.core.vector_table = given.vector_table;
      if (given.coprocessors > 0xFF || given.custom_instructions > 0xFF) {
        return f->fail(FLUFFY_ERROR_ARGUMENT, "coprocessors are numbered 0 to 7");
      }
      spec.core.coprocessors = static_cast<std::uint8_t>(given.coprocessors | given.custom_instructions);
      spec.core.custom_instructions = static_cast<std::uint8_t>(given.custom_instructions);
      if (given.idau_count != 0) {
        if (given.idau == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "idau is null");
        if (!spec.core.trustzone) {
          return f->fail(FLUFFY_ERROR_ARGUMENT, "an IDAU needs FLUFFY_FEATURE_TRUSTZONE");
        }
        for (std::uint32_t i = 0; i < given.idau_count; ++i) {
          const fluffy_idau_region& r = given.idau[i];
          if (r.security > FLUFFY_EXEMPT || r.size == 0 || r.base + r.size > 0x1'0000'0000ULL) {
            return f->fail(FLUFFY_ERROR_ARGUMENT, "bad IDAU region");
          }
          spec.core.idau.push_back({.base = r.base,
                                    .size = r.size,
                                    .security = static_cast<fluffy::Security>(r.security),
                                    .number = r.region});
        }
      }
      if (const std::string_view problem = fluffy::validate(spec.core); !problem.empty()) {
        return f->fail(FLUFFY_ERROR_UNSUPPORTED, std::string(problem).c_str());
      }
    }
    fluffy_system* self = f.get();
    f->board = std::make_unique<fluffy::Board>(
        spec, fluffy::Board::Options{.uart_output = [self](char c) { self->output(&c, 1); },
                                     .log =
                                         [self](const std::string& text) {
                                           const std::string line = text + "\n";
                                           self->output(line.data(), line.size());
                                         }});
    f->board->on_problem = [self](const fluffy::AccessProblem& p) { return self->problem(p); };
    for (unsigned core = 0; core < f->board->cores(); ++core) {
      f->board->cpu(core).on_exception(
          [self, core](unsigned number, fluffy::Cycle) { self->exception(core, number); });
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
    f->board->reset();
    return FLUFFY_OK;
  });
}

int fluffy_mem_map(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms) {
  return guarded(f, [&]() -> int {
    if (!range_ok(address, size) || size > 0xFFFF'FFFC || perms > FLUFFY_PERM_ALL) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad address, size or permissions");
    }
    if (f->system().mapped(fluffy::PortId{0}, address, size)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range overlaps something mapped");
    }
    auto& memory = f->system().add_device<fluffy::Memory>(static_cast<std::uint32_t>(size),
                                                          fluffy::Memory::Options{});
    f->system().map_all(address, size, memory, 0, static_cast<std::uint8_t>(perms));
    return FLUFFY_OK;
  });
}

int fluffy_mem_map_ptr(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                       void* memory) {
  return guarded(f, [&]() -> int {
    if (memory == nullptr || !range_ok(address, size) || size > 0xFFFF'FFFC ||
        perms > FLUFFY_PERM_ALL) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad memory, address, size or permissions");
    }
    if (f->system().mapped(fluffy::PortId{0}, address, size)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "the range overlaps something mapped");
    }
    auto& device = f->system().add_device<fluffy::Memory>(
        std::span<std::uint8_t>(static_cast<std::uint8_t*>(memory), size),
        fluffy::Memory::Options{});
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
    fluffy::CallbackDevice::Read on_read;
    fluffy::CallbackDevice::Write on_write;
    if (read != nullptr) {
      on_read = [f, read, read_user](std::uint64_t offset, unsigned bytes) -> std::uint64_t {
        return read(f, static_cast<std::uint32_t>(offset), bytes, read_user);
      };
    }
    if (write != nullptr) {
      on_write = [f, write, write_user](std::uint64_t offset, unsigned bytes, std::uint64_t value) {
        write(f, static_cast<std::uint32_t>(offset), bytes, static_cast<std::uint32_t>(value),
              write_user);
      };
    }
    auto& device =
        f->system().add_device<fluffy::CallbackDevice>(std::move(on_read), std::move(on_write));
    f->system().map_all(address, size, device);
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
    if (out == nullptr || address + std::uint64_t{size} > (std::uint64_t{1} << 32)) {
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
    if (in == nullptr || address + std::uint64_t{size} > (std::uint64_t{1} << 32)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad buffer or range");
    }
    if (!f->system().debug_write(fluffy::PortId{0}, address,
                                 {static_cast<const std::uint8_t*>(in), size})) {
      return f->fail(FLUFFY_ERROR_UNMAPPED, "no memory there");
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
    if (value == nullptr || core >= f->board->cores()) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core or pointer");
    }
    const fluffy::Cpu& cpu = f->board->cpu(core);
    if (reg <= FLUFFY_REG_PC) {
      *value = cpu.reg(reg);
    } else if (reg == FLUFFY_REG_XPSR) {
      *value = cpu.xpsr();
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
    if (core >= f->board->cores()) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core");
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
    for (unsigned core = 0; core < f->board->cores(); ++core) {
      added.core_ids.push_back(f->board->cpu(core).add_code_hook(
          begin, end, [f, core, hook, user](fluffy::Addr at) { hook(f, core, at, user); }));
    }
    f->hooks.push_back(std::move(added));
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_access(fluffy_system* f, uint32_t kinds, uint32_t begin, uint64_t end,
                       fluffy_access_fn hook, void* user, fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr || end <= begin || end > (std::uint64_t{1} << 32) ||
        kinds == 0 || kinds > 7) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook, kinds or range");
    }
    // The access kinds have the same bits as the permissions.
    const fluffy::HookId id =
        f->system().add_access_hook(begin, end, static_cast<std::uint8_t>(kinds),
                                    [f, hook, user](const fluffy::HookedAccess& a) {
                                      const fluffy_access access{
                                          .size = sizeof(fluffy_access),
                                          .core = static_cast<std::uint32_t>(a.port),
                                          .kind = access_kind(a.write, a.instruction),
                                          .address = a.addr,
                                          .bytes = static_cast<std::uint32_t>(a.size),
                                          .value = a.data,
                                          .fault = a.fault ? 1U : 0U,
                                          .cycle = a.at,
                                      };
                                      hook(f, &access, user);
                                    });
    f->hooks.push_back({.id = f->next_hook, .kind = HookKind::Access, .system_id = id});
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

int fluffy_hook_exception(fluffy_system* f, fluffy_exception_fn hook, void* user,
                          fluffy_hook* out) {
  return guarded(f, [&]() -> int {
    if (hook == nullptr || out == nullptr) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad hook");
    f->hooks.push_back(
        {.id = f->next_hook, .kind = HookKind::Exception, .exception = hook, .user = user});
    *out = f->next_hook++;
    return FLUFFY_OK;
  });
}

int fluffy_hook_remove(fluffy_system* f, fluffy_hook id) {
  return guarded(f, [&]() -> int {
    const auto found = std::find_if(f->hooks.begin(), f->hooks.end(),
                                    [&](const Hook& h) { return h.id == id && !h.removed; });
    if (found == f->hooks.end()) return f->fail(FLUFFY_ERROR_NOT_FOUND, "no such hook");
    if (found->kind == HookKind::Code) {
      for (unsigned core = 0; core < f->board->cores(); ++core) {
        f->board->cpu(core).remove_code_hook(found->core_ids[core]);
      }
    } else if (found->kind == HookKind::Access) {
      f->system().remove_access_hook(found->system_id);
    }
    found->removed = true;
    f->forget_removed();
    return FLUFFY_OK;
  });
}

int fluffy_run(fluffy_system* f, const fluffy_run_options* options, uint32_t* reason) {
  return guarded(f, [&]() -> int {
    fluffy_run_options limits{};
    if (options != nullptr && !copy_in(options, limits)) {
      return f->fail(FLUFFY_ERROR_ARGUMENT, "bad run options");
    }
    fluffy::Board& board = *f->board;
    fluffy::System& system = board.system();
    const bool until = (limits.flags & FLUFFY_RUN_UNTIL) != 0;
    for (unsigned core = 0; core < board.cores(); ++core) {
      fluffy::Cpu& cpu = board.cpu(core);
      // A run that ended at a breakpoint goes on past it. One that ended anywhere else stops
      // at once if it is at one, so that where runs end does not change what happens.
      cpu.resume(true);
      if (limits.max_instructions != 0) {
        cpu.set_instruction_limit(cpu.instructions() + limits.max_instructions);
      }
      if (until) cpu.add_breakpoint(limits.until);
    }
    const fluffy::Cycle start = system.now();
    const fluffy::Cycle deadline =
        limits.max_cycles == 0 || limits.max_cycles >= fluffy::kNever - start
            ? fluffy::kNever
            : start + limits.max_cycles;
    const auto began = std::chrono::steady_clock::now();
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
        for (unsigned core = 0; core < board.cores(); ++core) {
          const auto why = board.cpu(core).halt_reason();
          if (why == fluffy::Cpu::HaltReason::InstructionLimit) stop = FLUFFY_STOP_INSTRUCTIONS;
          if (until && why == fluffy::Cpu::HaltReason::Breakpoint) stop = FLUFFY_STOP_UNTIL;
        }
        break;
      }
      if (system.now() >= deadline) {
        stop = FLUFFY_STOP_CYCLES;
        break;
      }
      const auto elapsed = std::chrono::steady_clock::now() - began;
      if (std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() >=
          static_cast<std::int64_t>(std::min<std::uint64_t>(limits.max_host_ns, INT64_MAX))) {
        stop = FLUFFY_STOP_HOST_TIME;
        break;
      }
    }
    for (unsigned core = 0; core < board.cores(); ++core) {
      fluffy::Cpu& cpu = board.cpu(core);
      cpu.set_instruction_limit(fluffy::kNever);
      if (until) cpu.remove_breakpoint(limits.until);
    }
    if (reason != nullptr) *reason = stop;
    return FLUFFY_OK;
  });
}

int fluffy_stop(fluffy_system* f) {
  return guarded(f, [&]() -> int {
    f->system().stop();
    return FLUFFY_OK;
  });
}

int fluffy_get_stats(const fluffy_system* f, fluffy_stats* stats) {
  if (f == nullptr || stats == nullptr) return FLUFFY_ERROR_ARGUMENT;
  fluffy_stats out{.size = sizeof(fluffy_stats),
                   .cycles = f->board->system().now(),
                   .instructions = 0,
                   .bus_accesses = f->board->system().bus_accesses()};
  for (unsigned core = 0; core < f->board->cores(); ++core) {
    out.instructions += f->board->cpu(core).instructions();
  }
  return copy_out(out, stats) ? FLUFFY_OK : FLUFFY_ERROR_ARGUMENT;
}

int fluffy_irq_set(fluffy_system* f, uint32_t core, uint32_t irq, int level) {
  return guarded(f, [&]() -> int {
    if (core >= f->board->cores()) return f->fail(FLUFFY_ERROR_ARGUMENT, "bad core");
    f->board->cpu(core).set_irq(irq, level != 0, f->system().now());
    return FLUFFY_OK;
  });
}

}  // extern "C"
