// SPDX-License-Identifier: Apache-2.0
#include "board/board_spec.hpp"

#include <algorithm>
#include <bit>
#include <fstream>
#include <iterator>
#include <limits>
#include <utility>

#include "board/esp32c6_interrupts.hpp"

namespace fluffy {
namespace {

// Reads one table, insisting that every key in it is used.
class Reader {
 public:
  Reader(const toml::Value& table, std::string where) : table_(table), where_(std::move(where)) {}
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;

  // Validate before transferring ownership of the result to the caller.
  void finish() const {
    for (const toml::Entry& entry : std::get<toml::Table>(table_.data)) {
      if (std::find(used_.begin(), used_.end(), entry.key) == used_.end()) {
        throw BoardFileError(entry.value.line, "unknown key '" + entry.key + "' in " + where_);
      }
    }
  }

  const toml::Value* get(std::string_view key) {
    used_.emplace_back(key);
    return table_.find(key);
  }

  [[noreturn]] void wrong(const toml::Value& value, std::string_view key, std::string_view want) {
    throw BoardFileError(value.line, std::string(key) + " in " + where_ + " must be " +
                                         std::string(want) + ", not " + value.type_name());
  }

  template <typename T>
  void integer(std::string_view key, T& out, std::int64_t low = 0,
               std::int64_t high = std::numeric_limits<std::uint32_t>::max()) {
    const toml::Value* value = get(key);
    if (value == nullptr) return;
    const auto* number = std::get_if<std::int64_t>(&value->data);
    if (number == nullptr) wrong(*value, key, "an integer");
    if (*number < low || *number > high) {
      throw BoardFileError(value->line, std::string(key) + " in " + where_ + " must be from " +
                                            std::to_string(low) + " to " + std::to_string(high));
    }
    out = static_cast<T>(*number);
  }

  void boolean(std::string_view key, bool& out) {
    const toml::Value* value = get(key);
    if (value == nullptr) return;
    const auto* flag = std::get_if<bool>(&value->data);
    if (flag == nullptr) wrong(*value, key, "true or false");
    out = *flag;
  }

  void string(std::string_view key, std::string& out) {
    const toml::Value* value = get(key);
    if (value == nullptr) return;
    const auto* text = std::get_if<std::string>(&value->data);
    if (text == nullptr) wrong(*value, key, "a string");
    out = *text;
  }

  void integers(std::string_view key, std::vector<unsigned>& out, unsigned high) {
    const toml::Value* value = get(key);
    if (value == nullptr) return;
    const auto* items = std::get_if<toml::Array>(&value->data);
    if (items == nullptr) wrong(*value, key, "an array of integers");
    out.clear();
    for (const toml::Value& item : *items) {
      const auto* number = std::get_if<std::int64_t>(&item.data);
      if (number == nullptr || *number < 0 || *number > high) {
        throw BoardFileError(item.line, std::string(key) + " in " + where_ +
                                            " must hold integers from 0 to " +
                                            std::to_string(high));
      }
      out.push_back(static_cast<unsigned>(*number));
    }
  }

  void strings(std::string_view key, std::vector<std::string>& out) {
    const toml::Value* value = get(key);
    if (value == nullptr) return;
    const auto* items = std::get_if<toml::Array>(&value->data);
    if (items == nullptr) wrong(*value, key, "an array of strings");
    out.clear();
    for (const toml::Value& item : *items) {
      const auto* text = std::get_if<std::string>(&item.data);
      if (text == nullptr) wrong(item, key, "an array of strings");
      out.push_back(*text);
    }
  }

  // A string that must be one of `names`, giving the matching value.
  template <typename T>
  void choice(std::string_view key, T& out,
              std::initializer_list<std::pair<std::string_view, T>> names) {
    std::string text;
    string(key, text);
    if (!table_.find(key)) return;
    for (const auto& [name, value] : names) {
      if (name == text) {
        out = value;
        return;
      }
    }
    std::string list;
    for (const auto& [name, value] : names) list += (list.empty() ? "" : ", ") + std::string(name);
    throw BoardFileError(table_.find(key)->line,
                         std::string(key) + " in " + where_ + " must be one of " + list);
  }

  [[nodiscard]] int line() const { return table_.line; }

 private:
  const toml::Value& table_;
  std::string where_;
  std::vector<std::string> used_;
};

const std::initializer_list<std::pair<std::string_view, Unmodelled>> kPolicies{
    {"fault", Unmodelled::Fault}, {"warn", Unmodelled::Warn}, {"storage", Unmodelled::Storage}};

std::uint8_t permissions(const toml::Value& value, std::string_view where) {
  const auto* text = std::get_if<std::string>(&value.data);
  std::uint8_t result = 0;
  if (text != nullptr) {
    for (const char c : *text) {
      const std::uint8_t bit = c == 'r'   ? kPermitRead
                               : c == 'w' ? kPermitWrite
                               : c == 'x' ? kPermitExecute
                                          : 0;
      if (bit == 0 || (result & bit) != 0) {
        text = nullptr;
        break;
      }
      result |= bit;
    }
  }
  if (text == nullptr) {
    throw BoardFileError(value.line, "access in " + std::string(where) +
                                         " must be letters from \"rwx\", such as \"rx\"");
  }
  return result;
}

void read_core(Reader& reader, CoreConfig& core, unsigned& count) {
  reader.choice("type", core.type,
                {{"cortex-m0plus", CoreType::CortexM0Plus},
                 {"cortex-m4", CoreType::CortexM4},
                 {"cortex-m33", CoreType::CortexM33},
                 {"cortex-m7", CoreType::CortexM7}});
  reader.integer("count", count, 1, 8);
  reader.boolean("mpu", core.mpu);
  reader.boolean("fpu", core.fpu);
  core.dsp = core.type == CoreType::CortexM4 || core.type == CoreType::CortexM7;
  reader.boolean("dsp", core.dsp);
  reader.boolean("trustzone", core.trustzone);
  // Coprocessor numbers, each from 0 to 7.
  const auto numbers = [&](std::string_view key, std::uint8_t& mask) {
    std::vector<unsigned> list;
    reader.integers(key, list, 7);
    for (const unsigned n : list) mask = static_cast<std::uint8_t>(mask | 1U << n);
  };
  numbers("coprocessors", core.coprocessors);
  numbers("custom-instructions", core.custom_instructions);
  core.coprocessors |= core.custom_instructions;
  reader.boolean("slow-multiplier", core.slow_multiplier);
  reader.boolean("unprivileged", core.unprivileged);
  reader.boolean("vtor", core.vtor);
  reader.integer("irqs", core.irq_count, 0, 480);
  reader.integer("priority-bits", core.priority_bits, 2, 8);
  reader.boolean("bitband", core.bitband);
  reader.integer("vector-table", core.vector_table);
  reader.integer("cpuid", core.cpuid);
  reader.integer("systick-calib", core.systick_calib);
  reader.integer("io-port-base", core.io_port_base);
  reader.integer("io-port-size", core.io_port_size);
  if (std::uint64_t{core.io_port_base} + core.io_port_size > (std::uint64_t{1} << 32)) {
    throw BoardFileError(reader.line(), "[core]: io-port does not fit in 4 GB");
  }
  reader.finish();
  if (const std::string_view problem = validate(core); !problem.empty()) {
    throw BoardFileError(reader.line(), "[core]: " + std::string(problem));
  }
}

// [core] with type = "riscv32". See docs/BOARDS.md.
void read_riscv_core(Reader& reader, BoardSpec& spec) {
  std::string type;
  reader.string("type", type);
  RiscvCoreSpec core;
  std::string profile = "generic";
  reader.string("profile", profile);
  if (profile == "esp32-c6-hp") {
    core.config = riscv::esp32c6_hp();
  } else if (profile != "generic") {
    throw BoardFileError(reader.line(), "[core]: profile must be generic or esp32-c6-hp");
  }
  if (const toml::Value* given = reader.get("extensions")) {
    if (profile != "generic") {
      throw BoardFileError(given->line, "[core]: the extensions of " + profile +
                                            " are fixed, so it takes no extensions key");
    }
    std::vector<std::string> names;
    reader.strings("extensions", names);
    // Without the key, a generic hart is RV32IMC. With it, the list is all there is.
    std::uint32_t extensions = 0;
    for (std::size_t i = 0; i < names.size(); ++i) {
      const std::string& name = names[i];
      if (std::find(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(i), name) !=
          names.begin() + static_cast<std::ptrdiff_t>(i)) {
        throw BoardFileError(given->line, "[core]: extension " + name + " is listed twice");
      }
      if (name == "m") {
        extensions |= riscv::kM;
      } else if (name == "a") {
        extensions |= riscv::kA;
      } else if (name == "c") {
        extensions |= riscv::kC;
      } else if (name != "zicsr" && name != "zifencei") {
        // Zicsr and Zifencei are always there: firmware needs them to set up its traps.
        throw BoardFileError(given->line, "[core]: unknown extension '" + name + "'");
      }
    }
    core.config.extensions = extensions;
  }
  std::string boot = "elf-entry";
  reader.string("boot", boot);
  if (boot != "elf-entry" && boot != "reset-pc") {
    throw BoardFileError(reader.line(), "[core]: boot must be elf-entry or reset-pc");
  }
  core.elf_entry = boot == "elf-entry";
  const bool has_reset_pc = reader.get("reset-pc") != nullptr;
  if (has_reset_pc != !core.elf_entry) {
    throw BoardFileError(reader.line(), core.elf_entry
                                            ? "[core]: reset-pc needs boot = \"reset-pc\""
                                            : "[core]: boot = \"reset-pc\" needs reset-pc");
  }
  reader.integer("reset-pc", core.config.reset_pc);
  reader.finish();
  if (const std::string_view problem = riscv::validate(core.config); !problem.empty()) {
    throw BoardFileError(reader.line(), "[core]: " + std::string(problem));
  }
  spec.riscv = core;
  spec.cores = 1;
  spec.core.irq_count = 32;  // The hart's mip lines.
}

MemorySpec read_memory(const toml::Value& table) {
  Reader reader(table, "[[memory]]");
  MemorySpec memory;
  memory.line = table.line;
  reader.string("name", memory.name);
  reader.integer("base", memory.base);
  reader.integer("size", memory.size, 4, 0xFFFF'FFFCLL);
  reader.boolean("writable", memory.writable);
  reader.integer("wait-states", memory.wait_states, 0, 255);
  reader.integer("fill", memory.fill, 0, 255);
  reader.integer("banks", memory.banks, 1, 256);
  if (!std::has_single_bit(memory.banks)) {
    throw BoardFileError(table.line, "[[memory]] banks must be a power of two");
  }
  std::vector<unsigned> aliases;
  reader.integers("aliases", aliases, 0xFFFF'FFFFU);
  memory.aliases.assign(aliases.begin(), aliases.end());
  if (const toml::Value* access = reader.get("access")) {
    memory.permissions = permissions(*access, "[[memory]]");
  }
  if (memory.name.empty() || table.find("base") == nullptr || table.find("size") == nullptr) {
    throw BoardFileError(table.line, "[[memory]] needs name, base and size");
  }
  reader.finish();
  return memory;
}

PeripheralSpec read_peripheral(const toml::Value& table, const std::string& type) {
  // Types the host adds may have keys of their own, so only built-in types are strict.
  const bool built_in =
      type == "uart" || type == "gpio" || type == "core-control" || type == "registers" ||
      type == "svd" || type == "model" || type == "mcxn-cpu-control" || type == "esp32c6-intmtx" ||
      type == "esp32c6-intpri" || type == "esp32c6-plic" || type == "esp32c6-clint" ||
      type == "esp32c6-systimer" || type == "esp32c6-uart";
  PeripheralSpec peripheral;
  peripheral.table = table;
  toml::Value checked{toml::Table{}, table.line};
  for (const toml::Entry& entry : std::get<toml::Table>(table.data)) {
    const std::string_view key = entry.key;
    const bool common = key == "name" || key == "type" || key == "base" || key == "size" ||
                        key == "irqs" || key == "cores" || key == "unmodelled" ||
                        key == "wait-states" || key == "svd" || key == "peripheral" ||
                        key == "library" || key == "options" || key == "aliases";
    if (built_in || common) std::get<toml::Table>(checked.data).push_back(entry);
  }
  Reader reader(checked, "[[peripheral]]");
  reader.string("name", peripheral.name);
  reader.string("type", peripheral.type);
  reader.integer("base", peripheral.base);
  reader.integer("size", peripheral.size, 4, 0xFFFF'FFFCLL);
  reader.integers("irqs", peripheral.irqs, 479);
  reader.integers("cores", peripheral.cores, 7);
  std::vector<unsigned> aliases;
  reader.integers("aliases", aliases, 0xFFFF'FFFFU);
  peripheral.aliases.assign(aliases.begin(), aliases.end());
  Unmodelled policy{};
  reader.choice("unmodelled", policy, kPolicies);
  if (table.find("unmodelled") != nullptr) peripheral.unmodelled = policy;
  reader.integer("wait-states", peripheral.wait_states, 0, 255);
  reader.string("svd", peripheral.svd);
  reader.string("peripheral", peripheral.svd_peripheral);
  reader.string("library", peripheral.library);
  reader.string("options", peripheral.options);
  if (peripheral.name.empty() || peripheral.type.empty() || table.find("base") == nullptr) {
    throw BoardFileError(table.line, "[[peripheral]] needs name, type and base");
  }
  if (peripheral.type == "svd" && (peripheral.svd.empty() || peripheral.svd_peripheral.empty())) {
    throw BoardFileError(table.line, "an svd peripheral needs svd and peripheral");
  }
  if (peripheral.type == "model" && peripheral.library.empty()) {
    throw BoardFileError(table.line, "a model peripheral needs library");
  }
  reader.finish();
  return peripheral;
}

// Two regions overlap.
bool overlap(Addr a, std::uint64_t a_size, Addr b, std::uint64_t b_size) {
  return a < b + b_size && b < a + a_size;
}

}  // namespace

BoardSpec parse_board(std::string_view text, std::filesystem::path directory) {
  const auto parsed = toml::parse(text);
  if (const auto* error = std::get_if<toml::Error>(&parsed)) {
    throw BoardFileError(error->line, error->message);
  }
  const toml::Value& root = std::get<toml::Value>(parsed);
  BoardSpec spec;
  spec.directory = std::move(directory);
  {
    Reader reader(root, "the board file");
    reader.string("name", spec.name);
    reader.choice("unmapped", spec.unmapped,
                  {{"fault", Unmodelled::Fault}, {"warn", Unmodelled::Warn}});
    reader.choice("unmodelled", spec.unmodelled, kPolicies);
    // [core] for cores that are all alike, or [[core]] tables for kinds that differ.
    if (const toml::Value* core = reader.get("core")) {
      const auto riscv = [](const toml::Value& table) {
        const toml::Value* type = table.find("type");
        const auto* name = type == nullptr ? nullptr : std::get_if<std::string>(&type->data);
        return name != nullptr && *name == "riscv32";
      };
      if (std::holds_alternative<toml::Table>(core->data)) {
        Reader core_reader(*core, "[core]");
        if (riscv(*core)) {
          read_riscv_core(core_reader, spec);
        } else {
          read_core(core_reader, spec.core, spec.cores);
        }
      } else if (const auto* kinds = std::get_if<toml::Array>(&core->data);
                 kinds != nullptr && !kinds->empty() &&
                 std::all_of(kinds->begin(), kinds->end(), [](const toml::Value& v) {
                   return std::holds_alternative<toml::Table>(v.data);
                 })) {
        for (std::size_t i = 0; i < kinds->size(); ++i) {
          if (riscv((*kinds)[i])) {
            throw BoardFileError((*kinds)[i].line,
                                 "an RV32 hart is the board's only core, in one [core] table");
          }
          Reader core_reader((*kinds)[i], "[[core]]");
          if (i == 0) {
            read_core(core_reader, spec.core, spec.cores);
            continue;
          }
          CoreConfig other;
          unsigned count = 1;
          read_core(core_reader, other, count);
          spec.other_cores.insert(spec.other_cores.end(), count, other);
        }
        if (core_count(spec) > 8) throw BoardFileError(core->line, "there can be 1 to 8 cores");
      } else {
        reader.wrong(*core, "core", "a table, or [[core]] tables");
      }
    }
    const auto list = [&](std::string_view key) -> const toml::Array* {
      const toml::Value* value = reader.get(key);
      if (value == nullptr) return nullptr;
      const auto* items = std::get_if<toml::Array>(&value->data);
      if (items == nullptr || std::any_of(items->begin(), items->end(), [](const toml::Value& v) {
            return !std::holds_alternative<toml::Table>(v.data);
          })) {
        reader.wrong(*value, key, "written as [[" + std::string(key) + "]] tables");
      }
      return items;
    };
    if (const toml::Array* memories = list("memory")) {
      for (const toml::Value& table : *memories) spec.memories.push_back(read_memory(table));
    }
    if (const toml::Array* regions = list("idau")) {
      for (const toml::Value& table : *regions) {
        Reader idau(table, "[[idau]]");
        IdauRegion region;
        idau.integer("base", region.base);
        idau.integer("size", region.size, 1, std::int64_t{1} << 32);
        idau.choice("security", region.security,
                    {{"non-secure", Security::NonSecure},
                     {"non-secure-callable", Security::NonSecureCallable},
                     {"secure", Security::Secure},
                     {"exempt", Security::Exempt}});
        idau.integer("region", region.number, 0, 255);
        if (table.find("base") == nullptr || table.find("size") == nullptr ||
            table.find("security") == nullptr) {
          throw BoardFileError(table.line, "[[idau]] needs base, size and security");
        }
        if (std::uint64_t{region.base} + region.size > (std::uint64_t{1} << 32)) {
          throw BoardFileError(table.line, "[[idau]] region does not fit in 4 GB");
        }
        // It belongs to the cores with the Security extension.
        bool any = false;
        const auto add = [&](CoreConfig& config) {
          if (!config.trustzone) return;
          config.idau.push_back(region);
          any = true;
        };
        idau.finish();
        add(spec.core);
        for (CoreConfig& config : spec.other_cores) add(config);
        if (!any) {
          throw BoardFileError(table.line, "[[idau]] needs a core with trustzone = true");
        }
      }
    }
    if (const toml::Array* peripherals = list("peripheral")) {
      for (const toml::Value& table : *peripherals) {
        const toml::Value* type = table.find("type");
        const auto* name = type == nullptr ? nullptr : std::get_if<std::string>(&type->data);
        spec.peripherals.push_back(read_peripheral(table, name == nullptr ? "" : *name));
      }
    }
    reader.finish();
  }
  // With the ESP32-C6's interrupt matrix, irqs are its sources rather than the hart's lines.
  if (spec.riscv &&
      std::any_of(spec.peripherals.begin(), spec.peripherals.end(),
                  [](const PeripheralSpec& p) { return p.type == "esp32c6-intmtx"; })) {
    spec.core.irq_count = esp32c6::InterruptMatrix::kSources;
  }

  // Names are unique, and nothing overlaps.
  struct Placed {
    const std::string* name;
    Addr base;
    std::uint64_t size;
    int line;
    bool alias = false;  // Shares its name with the memory it aliases.
  };
  std::vector<Placed> placed;
  for (const MemorySpec& m : spec.memories) {
    placed.push_back({&m.name, m.base, m.size, m.line});
    for (const Addr alias : m.aliases) {
      placed.push_back(
          {.name = &m.name, .base = alias, .size = m.size, .line = m.line, .alias = true});
    }
  }
  for (std::size_t i = 0; i < spec.peripherals.size(); ++i) {
    const PeripheralSpec& p = spec.peripherals[i];
    placed.push_back({&p.name, p.base, p.size, p.table.line});
    for (const Addr alias : p.aliases) {
      placed.push_back(
          {.name = &p.name, .base = alias, .size = p.size, .line = p.table.line, .alias = true});
    }
    if (spec.riscv && (p.type == "core-control" || p.type == "mcxn-cpu-control")) {
      throw BoardFileError(p.table.line, p.type + " starts Arm cores, and this board has an RV32 hart");
    }
    if (p.type == "core-control") {
      for (unsigned core = 0; core < core_count(spec); ++core) {
        const unsigned irqs = core_config(spec, core).irq_count;
        for (const unsigned irq : p.irqs) {
          if (irq >= irqs) {
            throw BoardFileError(p.table.line, p.name + " uses interrupt " + std::to_string(irq) +
                                                   ", but core " + std::to_string(core) +
                                                   " has " + std::to_string(irqs));
          }
        }
      }
    }
    for (const unsigned core : p.cores) {
      if (core >= core_count(spec)) {
        throw BoardFileError(p.table.line, p.name + " is wired to core " + std::to_string(core) +
                                               ", but there are only " +
                                               std::to_string(core_count(spec)));
      }
      const unsigned irqs = core_config(spec, core).irq_count;
      for (const unsigned irq : p.irqs) {
        if (irq >= irqs) {
          throw BoardFileError(p.table.line, p.name + " uses interrupt " + std::to_string(irq) +
                                                 ", but core " + std::to_string(core) +
                                                 " has " + std::to_string(irqs));
        }
      }
    }
  }
  for (std::size_t i = 0; i < placed.size(); ++i) {
    const Placed& a = placed[i];
    if (a.base % 4 != 0 || a.size % 4 != 0 || a.base + a.size > (std::uint64_t{1} << 32)) {
      throw BoardFileError(a.line, *a.name + " must be word-aligned and fit in 4 GB");
    }
    for (std::size_t j = 0; j < i; ++j) {
      const Placed& b = placed[j];
      if (*a.name == *b.name && !a.alias)
        throw BoardFileError(a.line, "the name " + *a.name + " is used twice");
      if (overlap(a.base, a.size, b.base, b.size)) {
        throw BoardFileError(a.line, *a.name + " overlaps " + *b.name);
      }
    }
  }
  return spec;
}

BoardSpec load_board(const std::filesystem::path& file) {
  std::ifstream stream(file, std::ios::binary);
  if (!stream) throw BoardFileError(0, "cannot read it", file.string());
  const std::string text{std::istreambuf_iterator<char>(stream), {}};
  if (stream.bad()) throw BoardFileError(0, "cannot read it", file.string());
  try {
    return parse_board(text, file.parent_path());
  } catch (const BoardFileError& error) {
    throw BoardFileError(error.line(), error.message(), file.string());
  }
}

}  // namespace fluffy
