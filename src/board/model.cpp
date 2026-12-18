// SPDX-License-Identifier: Apache-2.0
//
// Loads vendor peripheral models from shared libraries, through include/fluffy/model.h.
#include <fluffy/model.h>

#if defined(FLUFFY_WITH_MODELS)
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>

#include "board/board.hpp"
#include "board/callback_coprocessor.hpp"

namespace fluffy {
struct Library {
  explicit Library(void* h) : handle(h) {}
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;
  void* handle;
  ~Library() {
#if defined(FLUFFY_WITH_MODELS)
    if (handle != nullptr) {
#if defined(_WIN32)
      FreeLibrary(static_cast<HMODULE>(handle));
#else
      dlclose(handle);
#endif
    }
#endif
  }
};
}  // namespace fluffy

#if defined(FLUFFY_WITH_MODELS)
struct fluffy_register {
  fluffy::Register* reg;
};

struct fluffy_event {
  explicit fluffy_event(fluffy::System& s) : system(s) {}
  fluffy::System& system;
  fluffy_event_fn callback = nullptr;
  void* user = nullptr;
  fluffy::Event event{[this] { callback(user); }};
};

// One loaded peripheral. Its library is closed only after everything else is gone.
struct fluffy_model final : fluffy::Peripheral {
  fluffy_model(fluffy::Board& b, const fluffy::PeripheralSpec& s,
               std::shared_ptr<fluffy::Library> lib)
      : fluffy::Peripheral(s.wait_states), library(std::move(lib)), board(b), spec(s) {
    for (std::size_t i = 0; i < spec.irqs.size(); ++i) outputs.emplace_back();
  }

  ~fluffy_model() override {
    if (instance.ops.destroy != nullptr) instance.ops.destroy(instance.state);
    detach_coprocessors();
  }

  void detach_coprocessors() {
    for (const auto& [core, number] : attached_coprocessors) {
      if (core < board.cores()) board.cpu(core).attach(number, nullptr);
    }
    attached_coprocessors.clear();
  }

  void on_reset() override {
    for (fluffy_event& event : events) event.system.cancel(event.event);
    for (fluffy::Signal& output : outputs) output.set(false);
    if (instance.ops.reset != nullptr) instance.ops.reset(instance.state);
  }

  fluffy_register* wrap(fluffy::Register& reg) {
    for (fluffy_register& existing : registers) {
      if (existing.reg == &reg) return &existing;
    }
    registers.push_back({&reg});
    return &registers.back();
  }

  using fluffy::Peripheral::add_register;
  using fluffy::Peripheral::find_register;

  std::shared_ptr<fluffy::Library> library;  // First, so it is destroyed last.
  fluffy::Board& board;
  fluffy::PeripheralSpec spec;
  std::deque<fluffy_register> registers;
  std::deque<fluffy_event> events;
  std::deque<fluffy::Signal> outputs;
  std::deque<fluffy::CallbackCoprocessor> coprocessors;
  std::vector<std::pair<unsigned, unsigned>> attached_coprocessors;
  fluffy_model_instance instance{};
};
#endif  // FLUFFY_WITH_MODELS

namespace fluffy {
#if defined(FLUFFY_WITH_MODELS)
namespace {

int add_register(fluffy_model* model, const fluffy_register_spec* spec, fluffy_register** out) {
  if (model == nullptr || spec == nullptr || spec->name == nullptr ||
      (spec->size != offsetof(fluffy_register_spec, fields) &&
       spec->size < sizeof(fluffy_register_spec)) ||
      (spec->bytes != 1 && spec->bytes != 2 && spec->bytes != 4)) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  const auto* bytes = reinterpret_cast<const unsigned char*>(spec);
  for (std::size_t i = sizeof(fluffy_register_spec); i < spec->size; ++i) {
    if (bytes[i] != 0) return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  fluffy_register_spec in{};
  std::memcpy(&in, spec, std::min<std::size_t>(spec->size, sizeof in));
  if ((in.flags & ~(FLUFFY_REGISTER_PRIVILEGED | FLUFFY_REGISTER_SECURE)) != 0) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  if (in.field_count != 0 && in.fields == nullptr) return FLUFFY_MODEL_ERROR_ARGUMENT;
  if (in.offset % in.bytes != 0 || std::uint64_t{in.offset} + in.bytes > model->spec.size) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  try {
    RegisterSpec r;
    r.name = in.name;
    r.offset = in.offset;
    r.reset = in.reset;
    r.size = static_cast<AccessSize>(in.bytes);
    r.privileged_only = (in.flags & FLUFFY_REGISTER_PRIVILEGED) != 0;
    r.secure_only = (in.flags & FLUFFY_REGISTER_SECURE) != 0;
    for (std::uint32_t i = 0; i < in.field_count; ++i) {
      const fluffy_field& f = in.fields[i];
      if (f.access > FLUFFY_FIELD_READ_TO_CLEAR || f.width == 0 ||
          std::uint32_t{f.lsb} + f.width > in.bytes * 8) {
        return FLUFFY_MODEL_ERROR_ARGUMENT;
      }
      r.fields.push_back({f.lsb, f.width, static_cast<FieldAccess>(f.access)});
    }
    fluffy_register* added = model->wrap(model->add_register(std::move(r)));
    if (out != nullptr) *out = added;
    return FLUFFY_MODEL_OK;
  } catch (const std::bad_alloc&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  } catch (const std::exception&) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
}

int find_register(fluffy_model* model, const char* name, fluffy_register** out) {
  if (model == nullptr || name == nullptr || out == nullptr) return FLUFFY_MODEL_ERROR_ARGUMENT;
  Register* reg = model->find_register(name);
  if (reg == nullptr) return FLUFFY_MODEL_ERROR_NOT_FOUND;
  try {
    *out = model->wrap(*reg);
  } catch (const std::bad_alloc&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

int on_read(fluffy_register* reg, fluffy_read_fn handler, void* user) {
  if (reg == nullptr) return FLUFFY_MODEL_ERROR_ARGUMENT;
  try {
    if (handler == nullptr) {
      reg->reg->on_read(nullptr);
    } else {
      reg->reg->on_read([handler, user](std::uint32_t stored) { return handler(user, stored); });
    }
  } catch (const std::bad_alloc&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

int on_write(fluffy_register* reg, fluffy_write_fn handler, void* user) {
  if (reg == nullptr) return FLUFFY_MODEL_ERROR_ARGUMENT;
  try {
    if (handler == nullptr) {
      reg->reg->on_write(nullptr);
    } else {
      reg->reg->on_write([handler, user](std::uint32_t written, std::uint32_t previous) {
        handler(user, written, previous);
      });
    }
  } catch (const std::bad_alloc&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

std::uint32_t get(const fluffy_register* reg) { return reg == nullptr ? 0 : reg->reg->value(); }

void set(fluffy_register* reg, std::uint32_t value) {
  if (reg != nullptr) reg->reg->set(value);
}

int set_irq(fluffy_model* model, std::uint32_t output, int level) {
  if (model == nullptr || output >= model->outputs.size()) return FLUFFY_MODEL_ERROR_ARGUMENT;
  model->outputs[output].set(level != 0);
  return FLUFFY_MODEL_OK;
}

std::uint64_t now(const fluffy_model* model) {
  return model == nullptr ? 0 : model->board.system().now();
}

int event_create(fluffy_model* model, fluffy_event_fn callback, void* user, fluffy_event** out) {
  if (model == nullptr || callback == nullptr || out == nullptr) return FLUFFY_MODEL_ERROR_ARGUMENT;
  try {
    fluffy_event& event = model->events.emplace_back(model->board.system());
    event.callback = callback;
    event.user = user;
    *out = &event;
  } catch (const std::bad_alloc&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

int event_schedule(fluffy_event* event, std::uint64_t delay) {
  if (event == nullptr || delay == 0) return FLUFFY_MODEL_ERROR_ARGUMENT;
  try {
    event->system.cancel(event->event);
    event->system.schedule(event->event, delay);
  } catch (const std::exception&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

void event_cancel(fluffy_event* event) {
  if (event != nullptr) event->system.cancel(event->event);
}

const char* options(const fluffy_model* model) {
  return model == nullptr ? "" : model->spec.options.c_str();
}

const char* name(const fluffy_model* model) {
  return model == nullptr ? "" : model->spec.name.c_str();
}

void log(fluffy_model* model, const char* message) {
  if (model == nullptr || message == nullptr) return;
  try {
    if (model->board.options().log) {
      model->board.options().log(model->spec.name + ": " + message);
    } else {
      std::fprintf(stderr, "fluffy: %s: %s\n", model->spec.name.c_str(), message);
    }
  } catch (...) {
  }
}

int add_coprocessor(fluffy_model* model, std::uint32_t number, fluffy_coprocessor_fn handler,
                    void* user) {
  if (model == nullptr || handler == nullptr || number >= 8) return FLUFFY_MODEL_ERROR_ARGUMENT;
  for (const unsigned n : model->spec.cores) {
    if (n >= model->board.cores() ||
        (model->board.cpu(n).config().coprocessors >> number & 1) == 0) {
      return FLUFFY_MODEL_ERROR_ARGUMENT;
    }
  }
  try {
    fluffy::CallbackCoprocessor& coprocessor = model->coprocessors.emplace_back(handler, user);
    for (const unsigned n : model->spec.cores) {
      model->board.cpu(n).attach(number, &coprocessor);
      model->attached_coprocessors.emplace_back(n, number);
    }
  } catch (const std::exception&) {
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  return FLUFFY_MODEL_OK;
}

constexpr fluffy_model_host kHost{
    .size = sizeof(fluffy_model_host),
    .version = FLUFFY_MODEL_VERSION,
    .add_register = add_register,
    .find_register = find_register,
    .on_read = on_read,
    .on_write = on_write,
    .get = get,
    .set = set,
    .set_irq = set_irq,
    .now = now,
    .event_create = event_create,
    .event_schedule = event_schedule,
    .event_cancel = event_cancel,
    .options = options,
    .name = name,
    .log = log,
    .add_coprocessor = add_coprocessor,
};

}  // namespace
#endif  // FLUFFY_WITH_MODELS

MadePeripheral make_model(Board& board, const PeripheralSpec& spec) {
#if !defined(FLUFFY_WITH_MODELS)
  (void)board;
  throw BoardFileError(spec.table.line,
                       spec.name + ": dynamically loaded peripheral models are disabled");
#else
  std::filesystem::path path = board.spec().directory.empty()
                                   ? std::filesystem::path(spec.library)
                                   : board.spec().directory / spec.library;
  if (path.is_relative() && !path.has_parent_path()) {
    path = std::filesystem::path(".") / path;
  }
  // Each instance opens the library again, which the loader counts, so that it stays loaded
  // while any instance is alive.
#if defined(_WIN32)
  HMODULE module = LoadLibraryA(path.string().c_str());
  auto library = std::make_shared<Library>(static_cast<void*>(module));
  if (library->handle == nullptr) {
    throw BoardFileError(spec.table.line, "cannot load " + path.string() + ": Windows error " +
                                              std::to_string(GetLastError()));
  }
  const FARPROC symbol = GetProcAddress(module, FLUFFY_MODEL_ENTRY);
  if (symbol == nullptr) {
    throw BoardFileError(spec.table.line,
                         path.string() + " has no " FLUFFY_MODEL_ENTRY " function");
  }
  fluffy_model_create_fn create = nullptr;
  std::memcpy(&create, &symbol, sizeof create);
#else
  auto library = std::make_shared<Library>(dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL));
  if (library->handle == nullptr) {
    const char* why = dlerror();
    throw BoardFileError(spec.table.line, "cannot load " + path.string() + ": " +
                                              (why != nullptr ? why : "unknown error"));
  }
  const auto create =
      reinterpret_cast<fluffy_model_create_fn>(dlsym(library->handle, FLUFFY_MODEL_ENTRY));
  if (create == nullptr) {
    throw BoardFileError(spec.table.line,
                         path.string() + " has no " FLUFFY_MODEL_ENTRY " function");
  }
#endif

  auto& model = board.system().add_device<fluffy_model>(board, spec, std::move(library));
  if (!spec.svd.empty()) {
    for (RegisterSpec r : board.svd_registers(spec)) {
      try {
        model.add_register(std::move(r));
      } catch (const std::invalid_argument& error) {
        throw BoardFileError(spec.table.line, spec.svd + ": " + error.what());
      }
    }
  }
  model.instance.size = sizeof(fluffy_model_instance);
  model.instance.ops.size = sizeof(fluffy_model_ops);
  const int result = create(&kHost, &model, &model.instance);
  if (result != FLUFFY_MODEL_OK) {
    model.instance = {};  // A model that failed is not told to destroy itself.
    for (fluffy_event& event : model.events) event.system.cancel(event.event);
    model.detach_coprocessors();
    throw BoardFileError(spec.table.line, spec.name + ": the model failed to start, with error " +
                                              std::to_string(result));
  }
  MadePeripheral made{&model, &model, {}};
  for (Signal& output : model.outputs) made.interrupts.push_back(&output);
  return made;
#endif
}

}  // namespace fluffy
