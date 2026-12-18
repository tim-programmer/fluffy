// SPDX-License-Identifier: Apache-2.0
//
// Loads vendor peripheral models from shared libraries, through include/fluffy/model.h.
#include <dlfcn.h>
#include <fluffy/model.h>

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

namespace fluffy {
struct Library {
  explicit Library(void* h) : handle(h) {}
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;
  void* handle;
  ~Library() {
    if (handle != nullptr) dlclose(handle);
  }
};
}  // namespace fluffy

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

// A model's coprocessor, as one core sees it.
struct ModelCoprocessor final : fluffy::Coprocessor {
  ModelCoprocessor(fluffy_coprocessor_fn h, void* u) : handler(h), user(u) {}
  bool execute(fluffy::CoprocessorCall& call) override {
    fluffy_coprocessor_call out{
        .size = sizeof(fluffy_coprocessor_call),
        .kind = static_cast<std::uint32_t>(call.kind),
        .coprocessor = call.number,
        .flags = (call.two ? FLUFFY_CP_TWO : 0U) | (call.dual ? FLUFFY_CP_DUAL : 0U) |
                 (call.to_flags ? FLUFFY_CP_TO_FLAGS : 0U) | (call.secure ? FLUFFY_CP_SECURE : 0U) |
                 (call.privileged ? FLUFFY_CP_PRIVILEGED : 0U),
        .opc1 = call.opc1,
        .opc2 = call.opc2,
        .crd = call.crd,
        .crn = call.crn,
        .crm = call.crm,
        .imm = call.imm,
        .d = call.d,
        .n = call.n,
        .m = call.m,
        .stall = 0,
    };
    if (handler(user, &out) != FLUFFY_MODEL_OK) return false;
    call.d = out.d;
    call.stall = out.stall;
    return true;
  }
  fluffy_coprocessor_fn handler;
  void* user;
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
  }

  void on_reset() override {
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
  std::deque<ModelCoprocessor> coprocessors;
  fluffy_model_instance instance{};
};

namespace fluffy {
namespace {

int add_register(fluffy_model* model, const fluffy_register_spec* spec, fluffy_register** out) {
  if (model == nullptr || spec == nullptr || spec->size < offsetof(fluffy_register_spec, fields) ||
      spec->name == nullptr || (spec->bytes != 1 && spec->bytes != 2 && spec->bytes != 4)) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  fluffy_register_spec in{};
  std::memcpy(&in, spec, std::min<std::size_t>(spec->size, sizeof in));
  RegisterSpec r;
  r.name = in.name;
  r.offset = in.offset;
  r.reset = in.reset;
  r.size = static_cast<AccessSize>(in.bytes);
  r.privileged_only = (in.flags & FLUFFY_REGISTER_PRIVILEGED) != 0;
  r.secure_only = (in.flags & FLUFFY_REGISTER_SECURE) != 0;
  for (std::uint32_t i = 0; i < in.field_count; ++i) {
    const fluffy_field& f = in.fields[i];
    if (f.access > FLUFFY_FIELD_READ_TO_CLEAR || f.width == 0 || f.lsb + f.width > in.bytes * 8) {
      return FLUFFY_MODEL_ERROR_ARGUMENT;
    }
    r.fields.push_back({f.lsb, f.width, static_cast<FieldAccess>(f.access)});
  }
  if (r.offset % in.bytes != 0 || std::uint64_t{r.offset} + in.bytes > model->spec.size) {
    return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  try {
    fluffy_register* added = model->wrap(model->add_register(std::move(r)));
    if (out != nullptr) *out = added;
    return FLUFFY_MODEL_OK;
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
  event->system.cancel(event->event);
  event->system.schedule(event->event, delay);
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
  if (model->board.options().log) {
    model->board.options().log(model->spec.name + ": " + message);
  } else {
    std::fprintf(stderr, "fluffy: %s: %s\n", model->spec.name.c_str(), message);
  }
}

int add_coprocessor(fluffy_model* model, std::uint32_t number, fluffy_coprocessor_fn handler,
                    void* user) {
  if (model == nullptr || handler == nullptr || number >= 8) return FLUFFY_MODEL_ERROR_ARGUMENT;
  const CoreConfig& core = model->board.spec().core;
  if ((core.coprocessors >> number & 1) == 0) return FLUFFY_MODEL_ERROR_ARGUMENT;
  try {
    ModelCoprocessor& coprocessor = model->coprocessors.emplace_back(handler, user);
    for (const unsigned n : model->spec.cores) model->board.cpu(n).attach(number, &coprocessor);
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

MadePeripheral make_model(Board& board, const PeripheralSpec& spec) {
  const std::filesystem::path path = board.spec().directory / spec.library;
  // Each instance opens the library again, which the loader counts, so that it stays loaded
  // while any instance is alive.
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

  auto& model = board.system().add_device<fluffy_model>(board, spec, std::move(library));
  if (!spec.svd.empty()) {
    for (RegisterSpec r : board.svd_registers(spec)) model.add_register(std::move(r));
  }
  model.instance.size = sizeof(fluffy_model_instance);
  model.instance.ops.size = sizeof(fluffy_model_ops);
  const int result = create(&kHost, &model, &model.instance);
  if (result != FLUFFY_MODEL_OK) {
    model.instance = {};  // A model that failed is not told to destroy itself.
    throw BoardFileError(spec.table.line, spec.name + ": the model failed to start, with error " +
                                              std::to_string(result));
  }
  MadePeripheral made{&model, &model, {}};
  for (Signal& output : model.outputs) made.interrupts.push_back(&output);
  return made;
}

}  // namespace fluffy
