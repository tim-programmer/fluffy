// SPDX-License-Identifier: Apache-2.0
#include "board/svd.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>

#include "board/xml.hpp"

namespace fluffy {

const SvdPeripheral* SvdDevice::find(std::string_view peripheral_name) const {
  const auto found =
      std::find_if(peripherals.begin(), peripherals.end(),
                   [&](const SvdPeripheral& p) { return p.name == peripheral_name; });
  return found == peripherals.end() ? nullptr : &*found;
}

namespace {

using xml::Element;

// What registers inherit from the device, peripheral and clusters around them.
struct Properties {
  unsigned size = 32;
  std::string access = "read-write";
  std::string protection;
  std::uint32_t reset = 0;
  std::uint32_t reset_mask = 0xFFFF'FFFF;
};

std::uint64_t number(const Element& e) {
  std::string_view text = e.text;
  std::uint64_t scale = 1;
  if (!text.empty()) {
    switch (text.back()) {
      case 'k':
      case 'K':
        scale = 1ULL << 10;
        break;
      case 'm':
      case 'M':
        scale = 1ULL << 20;
        break;
      case 'g':
      case 'G':
        scale = 1ULL << 30;
        break;
      default:
        break;
    }
    if (scale != 1) text.remove_suffix(1);
  }
  int base = 10;
  std::string digits;
  if (text.starts_with("0x") || text.starts_with("0X")) {
    base = 16;
    text.remove_prefix(2);
  } else if (text.starts_with('#')) {
    base = 2;
    text.remove_prefix(1);
  } else if (text.starts_with("0b") || text.starts_with("0B")) {
    base = 2;
    text.remove_prefix(2);
  }
  for (const char c : text) digits.push_back(base == 2 && (c == 'x' || c == 'X') ? '0' : c);
  std::uint64_t value = 0;
  const auto [end, error] =
      std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
  if (digits.empty() || error != std::errc{} || end != digits.data() + digits.size() ||
      value > (~std::uint64_t{0}) / scale) {
    throw SvdError(e.line, "<" + e.name + "> must be a number, not '" + e.text + "'");
  }
  return value * scale;
}

std::uint32_t number32(const Element& e) {
  const std::uint64_t value = number(e);
  if (value > 0xFFFF'FFFF) throw SvdError(e.line, "<" + e.name + "> is too large");
  return static_cast<std::uint32_t>(value);
}

const Element& required(const Element& parent, std::string_view name) {
  const Element* child = parent.child(name);
  if (child == nullptr) {
    throw SvdError(parent.line, "<" + parent.name + "> needs <" + std::string(name) + ">");
  }
  return *child;
}

Properties inherit(const Element& e, Properties properties) {
  if (const Element* size = e.child("size")) properties.size = static_cast<unsigned>(number(*size));
  if (const Element* access = e.child("access")) properties.access = access->text;
  if (const Element* protection = e.child("protection")) properties.protection = protection->text;
  if (const Element* reset = e.child("resetValue")) properties.reset = number32(*reset);
  if (const Element* mask = e.child("resetMask")) properties.reset_mask = number32(*mask);
  return properties;
}

// The element with the children of `base` that `derived` does not replace. Children with
// a name that `derived` has are all replaced.
Element merged(const Element& base, const Element& derived) {
  Element result = derived;
  result.children.clear();
  for (const Element& child : base.children) {
    if (derived.child(child.name) == nullptr) result.children.push_back(child);
  }
  for (const Element& child : derived.children) result.children.push_back(child);
  return result;
}

// Resolves derivedFrom among siblings with the same element name.
Element resolved(const Element& e, const std::vector<Element>& siblings, int depth = 0) {
  const std::string* from = e.attribute("derivedFrom");
  if (from == nullptr) return e;
  if (depth > 8) throw SvdError(e.line, "derivedFrom goes round in a circle");
  const auto base = std::find_if(siblings.begin(), siblings.end(), [&](const Element& s) {
    const Element* name = s.child("name");
    return s.name == e.name && name != nullptr && name->text == *from;
  });
  if (base == siblings.end()) {
    throw SvdError(e.line, "derivedFrom names '" + *from + "', which is not found next to it");
  }
  return merged(resolved(*base, siblings, depth + 1), e);
}

struct Instance {
  std::string name;
  std::uint32_t offset;
};

// The names and offsets an element stands for, which is more than one for an array.
std::vector<Instance> instances(const Element& e, std::uint32_t offset) {
  const std::string& name = required(e, "name").text;
  const Element* dim = e.child("dim");
  if (dim == nullptr) {
    if (name.find("%s") != std::string::npos) {
      throw SvdError(e.line, "'" + name + "' has %s but no <dim>");
    }
    return {{name, offset}};
  }
  const std::uint64_t count = number(*dim);
  const std::uint64_t increment = number(required(e, "dimIncrement"));
  if (count == 0 || count > 1024) throw SvdError(dim->line, "<dim> must be from 1 to 1024");
  std::vector<std::string> indices;
  if (const Element* index = e.child("dimIndex")) {
    const std::string& text = index->text;
    const std::size_t dash = text.find('-');
    if (text.find(',') == std::string::npos && dash != std::string::npos && dash > 0) {
      const std::string first = text.substr(0, dash);
      const std::string last = text.substr(dash + 1);
      if (first.size() == 1 && last.size() == 1 &&
          std::isalpha(static_cast<unsigned char>(first[0]))) {
        for (char c = first[0]; c <= last[0] && indices.size() <= count; ++c) {
          indices.emplace_back(1, c);
        }
      } else {
        Element low = *index;
        low.text = first;
        Element high = *index;
        high.text = last;
        const std::uint64_t first_index = number(low);
        const std::uint64_t last_index = number(high);
        if (last_index < first_index || last_index - first_index >= count) {
          throw SvdError(index->line, "<dimIndex> must have <dim> entries");
        }
        for (std::uint64_t i = first_index; i <= last_index; ++i) {
          indices.push_back(std::to_string(i));
        }
      }
    } else {
      std::size_t start = 0;
      for (;;) {
        const std::size_t comma = text.find(',', start);
        std::string item = text.substr(start, comma - start);
        item.erase(std::remove_if(item.begin(), item.end(),
                                  [](unsigned char c) { return std::isspace(c); }),
                   item.end());
        indices.push_back(item);
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    }
    if (indices.size() != count) throw SvdError(index->line, "<dimIndex> must have <dim> entries");
  } else {
    for (std::uint64_t i = 0; i < count; ++i) indices.push_back(std::to_string(i));
  }
  std::vector<Instance> result;
  for (std::size_t i = 0; i < indices.size(); ++i) {
    std::string instance = name;
    if (const std::size_t at = instance.find("[%s]"); at != std::string::npos) {
      instance.replace(at, 4, indices[i]);
    } else if (const std::size_t plain = instance.find("%s"); plain != std::string::npos) {
      instance.replace(plain, 2, indices[i]);
    } else {
      throw SvdError(e.line, "'" + name + "' is an array, so it needs %s in its name");
    }
    const std::uint64_t at = offset + increment * i;
    if (at > 0xFFFF'FFFF) throw SvdError(e.line, "'" + name + "' runs past 4 GB");
    result.push_back({std::move(instance), static_cast<std::uint32_t>(at)});
  }
  return result;
}

struct AccessKind {
  bool readable = true;
  bool writable = true;
};

AccessKind access_kind(const std::string& access, int line) {
  if (access == "read-write" || access == "writeOnce" || access == "read-writeOnce") return {};
  if (access == "read-only") return {true, false};
  if (access == "write-only") return {false, true};
  throw SvdError(line, "unknown access '" + access + "'");
}

FieldAccess field_access(const Element* e, const std::string& access, int line) {
  const AccessKind kind = access_kind(access, line);
  std::string modified;
  std::string read_action;
  if (e != nullptr) {
    if (const Element* m = e->child("modifiedWriteValues")) modified = m->text;
    if (const Element* r = e->child("readAction")) read_action = r->text;
  }
  if (read_action == "clear") return FieldAccess::ReadToClear;
  if (!kind.writable) return FieldAccess::ReadOnly;
  if (modified == "oneToClear") return FieldAccess::WriteOneToClear;
  if (modified == "oneToSet") return FieldAccess::WriteOneToSet;
  if (!kind.readable) return FieldAccess::WriteOnly;
  return FieldAccess::ReadWrite;
}

Field field(const Element& e, const std::string& register_access, unsigned register_bits) {
  Field f;
  if (const Element* offset = e.child("bitOffset")) {
    f.lsb = static_cast<unsigned>(number(*offset));
    const Element* width = e.child("bitWidth");
    f.width = width == nullptr ? 1 : static_cast<unsigned>(number(*width));
  } else if (const Element* lsb = e.child("lsb")) {
    const unsigned msb = static_cast<unsigned>(number(required(e, "msb")));
    f.lsb = static_cast<unsigned>(number(*lsb));
    if (msb < f.lsb) throw SvdError(e.line, "<msb> is below <lsb>");
    f.width = msb - f.lsb + 1;
  } else if (const Element* range = e.child("bitRange")) {
    unsigned high = 0;
    unsigned low = 0;
    if (std::sscanf(range->text.c_str(), "[%u:%u]", &high, &low) != 2 || high < low) {
      throw SvdError(range->line, "<bitRange> must look like [7:0]");
    }
    f.lsb = low;
    f.width = high - low + 1;
  } else {
    throw SvdError(e.line, "a field needs bitOffset, lsb and msb, or bitRange");
  }
  if (f.width == 0 || f.lsb + f.width > register_bits) {
    throw SvdError(e.line, "field '" + required(e, "name").text + "' does not fit its register");
  }
  const Element* access = e.child("access");
  f.access = field_access(&e, access != nullptr ? access->text : register_access, e.line);
  return f;
}

// More than any real peripheral has, but few enough that arrays of arrays cannot use up
// the host's memory.
constexpr std::size_t kMaxRegisters = 65536;

class Reader {
 public:
  explicit Reader(SvdPeripheral& out) : out_(out) {}

  // Registers and clusters inside `parent`, whose own offset is `offset`.
  void contents(const Element& parent, std::uint32_t offset, const std::string& prefix,
                const Properties& properties, int depth = 0) {
    if (depth > 8) throw SvdError(parent.line, "clusters nested too deeply");
    for (const Element& child : parent.children) {
      if (child.name != "register" && child.name != "cluster") continue;
      const Element e = resolved(child, parent.children);
      const std::uint64_t at = std::uint64_t{offset} + number(required(e, "addressOffset"));
      if (at > 0xFFFF'FFFF) throw SvdError(e.line, "address offset past 4 GB");
      const Properties inner = inherit(e, properties);
      for (const Instance& instance : instances(e, static_cast<std::uint32_t>(at))) {
        if (child.name == "cluster") {
          contents(e, instance.offset, prefix + instance.name + ".", inner, depth + 1);
        } else {
          add(e, prefix + instance.name, instance.offset, inner);
        }
      }
    }
  }

 private:
  void add(const Element& e, std::string name, std::uint32_t offset, const Properties& p) {
    if (e.child("alternateRegister") != nullptr || e.child("alternateGroup") != nullptr) {
      out_.skipped.push_back(name + ": an alternate view of another register");
      return;
    }
    if (out_.registers.size() >= kMaxRegisters) {
      throw SvdError(e.line, "more than " + std::to_string(kMaxRegisters) + " registers");
    }
    RegisterSpec spec;
    spec.name = std::move(name);
    spec.offset = offset;
    spec.reset = p.reset & p.reset_mask;
    switch (p.size) {
      case 8:
        spec.size = AccessSize::Byte;
        break;
      case 16:
        spec.size = AccessSize::Half;
        break;
      case 32:
        spec.size = AccessSize::Word;
        break;
      default:
        out_.skipped.push_back(spec.name + ": " + std::to_string(p.size) + " bits wide");
        return;
    }
    if (offset % (p.size / 8) != 0) {
      out_.skipped.push_back(spec.name + ": not aligned to its size");
      return;
    }
    spec.privileged_only = p.protection == "p";
    spec.secure_only = p.protection == "s";
    if (const Element* fields = e.child("fields")) {
      for (const Element& child : fields->children) {
        if (child.name != "field") continue;
        spec.fields.push_back(field(resolved(child, fields->children), p.access, p.size));
      }
    }
    if (spec.fields.empty()) {
      const FieldAccess access = field_access(&e, p.access, e.line);
      if (access != FieldAccess::ReadWrite) spec.fields.push_back({0, p.size, access});
    }
    out_.registers.push_back(std::move(spec));
  }

  SvdPeripheral& out_;
};

std::uint32_t bytes(AccessSize size) { return static_cast<std::uint32_t>(size); }

SvdPeripheral peripheral(const Element& e, const Properties& device) {
  SvdPeripheral p;
  p.name = required(e, "name").text;
  if (const Element* description = e.child("description")) p.description = description->text;
  p.base = number32(required(e, "baseAddress"));
  std::uint64_t end = 0;
  for (const Element& block : e.children) {
    if (block.name != "addressBlock") continue;
    end = std::max(end, number(required(block, "offset")) + number(required(block, "size")));
  }
  if (end > 0) {
    if (end > 0xFFFF'FFFF || end % 4 != 0) {
      end = (end + 3) & ~std::uint64_t{3};
      if (end > 0xFFFF'FFFF) throw SvdError(e.line, "address block past 4 GB");
    }
    p.size = static_cast<std::uint32_t>(end);
  }
  for (const Element& interrupt : e.children) {
    if (interrupt.name != "interrupt") continue;
    p.interrupts.push_back({required(interrupt, "name").text,
                            static_cast<unsigned>(number(required(interrupt, "value")))});
  }
  const Properties properties = inherit(e, device);
  if (const Element* registers = e.child("registers")) {
    Reader(p).contents(*registers, 0, "", properties);
  }

  // Keep the first of any that overlap, as an SVD may describe one place several ways.
  std::stable_sort(
      p.registers.begin(), p.registers.end(),
      [](const RegisterSpec& a, const RegisterSpec& b) { return a.offset < b.offset; });
  std::vector<RegisterSpec> kept;
  for (RegisterSpec& spec : p.registers) {
    if (!kept.empty() && kept.back().offset + bytes(kept.back().size) > spec.offset) {
      p.skipped.push_back(spec.name + ": overlaps " + kept.back().name);
    } else if (spec.offset + std::uint64_t{bytes(spec.size)} > p.size) {
      p.skipped.push_back(spec.name + ": outside the address block");
    } else {
      kept.push_back(std::move(spec));
    }
  }
  p.registers = std::move(kept);
  return p;
}

}  // namespace

SvdDevice parse_svd(std::string_view text) {
  auto parsed = xml::parse(text);
  if (const auto* error = std::get_if<xml::Error>(&parsed))
    throw SvdError(error->line, error->message);
  const Element& root = std::get<Element>(parsed);
  if (root.name != "device") throw SvdError(root.line, "the root element must be <device>");
  SvdDevice device;
  if (const Element* name = root.child("name")) device.name = name->text;
  const Properties properties = inherit(root, {});
  const Element& peripherals = required(root, "peripherals");
  for (const Element& child : peripherals.children) {
    if (child.name != "peripheral") continue;
    device.peripherals.push_back(peripheral(resolved(child, peripherals.children), properties));
  }
  return device;
}

SvdDevice load_svd(const std::filesystem::path& file) {
  std::ifstream stream(file, std::ios::binary);
  if (!stream) throw SvdError(0, "cannot read it", file.string());
  const std::string text{std::istreambuf_iterator<char>(stream), {}};
  try {
    return parse_svd(text);
  } catch (const SvdError& error) {
    throw SvdError(error.line(), error.message(), file.string());
  }
}

namespace {

std::string identifier(std::string_view prefix, std::string_view name) {
  std::string result(prefix);
  for (const char c : name) result.push_back(std::isalnum(static_cast<unsigned char>(c)) ? c : '_');
  return result;
}

std::string hex(std::uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof text, "0x%Xu", value);
  return text;
}

}  // namespace

std::string svd_to_c(const SvdPeripheral& peripheral, std::string_view prefix) {
  constexpr const char* kAccess[] = {
      "FLUFFY_FIELD_READ_WRITE",       "FLUFFY_FIELD_READ_ONLY",
      "FLUFFY_FIELD_WRITE_ONLY",       "FLUFFY_FIELD_WRITE_ONE_TO_CLEAR",
      "FLUFFY_FIELD_WRITE_ONE_TO_SET", "FLUFFY_FIELD_READ_TO_CLEAR"};
  std::string out;
  out += "/* Registers of " + peripheral.name + ", generated by fluffy svd. Do not edit. */\n";
  out += "#pragma once\n\n#include <fluffy/model.h>\n\n";
  for (const std::string& skipped : peripheral.skipped) out += "/* Skipped " + skipped + " */\n";
  out += "#define " + identifier(prefix, "BASE") + " " + hex(peripheral.base) + "\n";
  out += "#define " + identifier(prefix, "SIZE") + " " + hex(peripheral.size) + "\n";
  for (const RegisterSpec& r : peripheral.registers) {
    out += "#define " + identifier(prefix, r.name) + "_OFFSET " + hex(r.offset) + "\n";
  }
  for (std::size_t i = 0; i < peripheral.interrupts.size(); ++i) {
    out += "#define " + identifier(prefix, peripheral.interrupts[i].name) + "_IRQ " +
           std::to_string(peripheral.interrupts[i].number) + "u\n";
  }
  out += "\n";
  for (const RegisterSpec& r : peripheral.registers) {
    if (r.fields.empty()) continue;
    out += "static const fluffy_field " + identifier(prefix, r.name) + "_fields[] = {\n";
    for (const Field& f : r.fields) {
      out += "    {" + std::to_string(f.lsb) + ", " + std::to_string(f.width) + ", " +
             kAccess[static_cast<int>(f.access)] + "},\n";
    }
    out += "};\n";
  }
  out += "\nstatic const fluffy_register_spec " + identifier(prefix, "registers") + "[] = {\n";
  for (const RegisterSpec& r : peripheral.registers) {
    std::string flags = "0";
    if (r.privileged_only) flags = "FLUFFY_REGISTER_PRIVILEGED";
    if (r.secure_only)
      flags = r.privileged_only ? "FLUFFY_REGISTER_PRIVILEGED | FLUFFY_REGISTER_SECURE"
                                : "FLUFFY_REGISTER_SECURE";
    const std::string fields = r.fields.empty() ? "0, 0"
                                                : identifier(prefix, r.name) + "_fields, " +
                                                      std::to_string(r.fields.size());
    out += "    {sizeof(fluffy_register_spec), \"" + r.name + "\", " + hex(r.offset) + ", " +
           hex(r.reset) + ", " + std::to_string(bytes(r.size)) + ", " + flags + ", " + fields +
           "},\n";
  }
  out += "};\n";
  out += "#define " + identifier(prefix, "REGISTER_COUNT") + " " +
         std::to_string(peripheral.registers.size()) + "u\n";
  return out;
}

}  // namespace fluffy
