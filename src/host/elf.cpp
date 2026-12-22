// SPDX-License-Identifier: Apache-2.0
#include "host/elf.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>

namespace fluffy {
namespace {

// Offsets and values from the System V ABI and the ELF for the Arm Architecture
// specification.
constexpr std::size_t kHeaderSize = 52;
constexpr std::size_t kProgramHeaderSize = 32;
constexpr std::array<std::uint8_t, 4> kMagic{0x7F, 'E', 'L', 'F'};
constexpr std::uint8_t kClass32 = 1;
constexpr std::uint8_t kLittleEndian = 1;
constexpr std::uint32_t kTypeExecutable = 2;
constexpr std::uint32_t kSegmentLoad = 1;

std::uint32_t read16(std::span<const std::uint8_t> file, std::size_t at) {
  return static_cast<std::uint32_t>(file[at] | (file[at + 1] << 8));
}

std::uint32_t read32(std::span<const std::uint8_t> file, std::size_t at) {
  return read16(file, at) | (read16(file, at + 2) << 16);
}

}  // namespace

std::variant<ElfImage, ElfError> parse_elf(std::span<const std::uint8_t> file,
                                           ElfMachine machine) {
  if (file.size() < kHeaderSize || !std::equal(kMagic.begin(), kMagic.end(), file.begin())) {
    return ElfError{"not an ELF file"};
  }
  if (file[4] != kClass32 || file[5] != kLittleEndian ||
      read16(file, 18) != static_cast<std::uint32_t>(machine)) {
    return ElfError{machine == ElfMachine::Arm ? "not a 32-bit little-endian Arm file"
                                               : "not a 32-bit little-endian RISC-V file"};
  }
  if (read16(file, 16) != kTypeExecutable) return ElfError{"not an executable"};
  const std::uint32_t flags = read32(file, 36);
  if (machine == ElfMachine::RiscV) {
    if ((flags & kElfRiscvFloatAbi) != 0) return ElfError{"needs a floating-point ABI"};
    if ((flags & kElfRiscvEmbedded) != 0) return ElfError{"needs the RV32E ABI"};
  }

  ElfImage image{.entry = read32(file, 24), .segments = {}, .machine = machine, .flags = flags};
  const std::uint64_t table = read32(file, 28);
  const std::size_t entry_size = read16(file, 42);
  const std::size_t count = read16(file, 44);
  if (count != 0 && entry_size != kProgramHeaderSize) {
    return ElfError{"unexpected program header size"};
  }
  if (table + count * kProgramHeaderSize > file.size()) {
    return ElfError{"program headers run past the end of the file"};
  }

  std::uint64_t total_bytes = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t header = static_cast<std::size_t>(table) + i * kProgramHeaderSize;
    if (read32(file, header) != kSegmentLoad) continue;
    const std::uint32_t file_size = read32(file, header + 16);
    const std::uint32_t mem_size = read32(file, header + 20);
    if (file_size > mem_size) return ElfError{"segment file size exceeds memory size"};
    const std::uint32_t load_addr = read32(file, header + 12);
    if (std::uint64_t{load_addr} + mem_size > (std::uint64_t{1} << 32)) {
      return ElfError{"segment runs past 4 GB"};
    }
    if (file_size == 0) continue;
    const std::uint64_t offset = read32(file, header + 4);
    if (offset + file_size > file.size()) {
      return ElfError{"segment runs past the end of the file"};
    }
    total_bytes += file_size;
    if (total_bytes > file.size()) {
      return ElfError{"loadable segments exceed the size of the file"};
    }
    const auto contents = file.subspan(static_cast<std::size_t>(offset), file_size);
    image.segments.push_back({.load_addr = load_addr, .bytes = {contents.begin(), contents.end()}});
  }
  if (image.segments.empty()) return ElfError{"nothing to load"};
  return image;
}

std::vector<CodeSymbol> code_symbols(std::span<const std::uint8_t> file) {
  std::vector<CodeSymbol> symbols;
  if (file.size() < kHeaderSize || read16(file, 46) != 40) return symbols;
  const std::uint64_t table = read32(file, 32);
  const unsigned count = read16(file, 48);
  if (table + count * 40 > file.size()) return symbols;
  auto section = [&](unsigned index) -> std::span<const std::uint8_t> {
    if (index >= count) return {};
    const auto header = static_cast<std::size_t>(table) + index * 40;
    const std::uint64_t offset = read32(file, header + 16);
    const unsigned length = read32(file, header + 20);
    if (offset + length > file.size()) return {};
    return file.subspan(static_cast<std::size_t>(offset), length);
  };
  for (unsigned i = 0; i < count; ++i) {
    const auto header = static_cast<std::size_t>(table) + i * 40;
    if (read32(file, header + 4) != 2 || read32(file, header + 36) != 16) continue;  // SHT_SYMTAB
    const auto strings = section(read32(file, header + 24));
    auto entries = section(i);
    while (entries.size() >= 16) {
      const auto sym = entries.first(16);
      entries = entries.subspan(16);
      const unsigned index = read16(sym, 14);
      if (index == 0 || index >= count ||
          (read32(file, static_cast<std::size_t>(table) + 40 * index + 8) & 4) == 0)
        continue;
      const unsigned name = read32(sym, 0);
      if (name >= strings.size() || strings[name] == '$') continue;
      auto text = strings.subspan(name, std::min<std::size_t>(strings.size() - name, 1024));
      const auto end = std::find(text.begin(), text.end(), 0);
      if (end == text.end() || end == text.begin()) continue;
      symbols.push_back({read32(sym, 4) & ~1U, read32(sym, 8), (sym[12] & 15) == 2,
                         std::string(text.begin(), end)});
    }
    break;
  }
  return symbols;
}

std::string load_elf(const ElfImage& image, System& system, PortId port) {
  for (const ElfSegment& segment : image.segments) {
    if (!system.debug_write(port, segment.load_addr, segment.bytes)) {
      std::array<char, 96> message{};
      std::snprintf(message.data(), message.size(), "no single memory holds %zu bytes at 0x%08X",
                    segment.bytes.size(), static_cast<unsigned>(segment.load_addr));
      return message.data();
    }
  }
  return {};
}

}  // namespace fluffy
