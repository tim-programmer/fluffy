// SPDX-License-Identifier: Apache-2.0
//
// Follows "Semihosting for AArch32 and AArch64" from the Arm ABI documents.
#include "host/semihosting.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <span>

namespace fluffy {
namespace {

constexpr std::uint32_t kComment = 0xAB;
constexpr std::uint32_t kFailed = 0xFFFF'FFFF;

constexpr std::uint32_t kOpen = 0x01;
constexpr std::uint32_t kClose = 0x02;
constexpr std::uint32_t kWriteCharacter = 0x03;
constexpr std::uint32_t kWriteString = 0x04;
constexpr std::uint32_t kWrite = 0x05;
constexpr std::uint32_t kRead = 0x06;
constexpr std::uint32_t kIsTty = 0x09;
constexpr std::uint32_t kSeek = 0x0A;
constexpr std::uint32_t kFileLength = 0x0C;
constexpr std::uint32_t kClock = 0x10;
constexpr std::uint32_t kTime = 0x11;
constexpr std::uint32_t kErrno = 0x13;
constexpr std::uint32_t kCommandLine = 0x15;
constexpr std::uint32_t kHeapInfo = 0x16;
constexpr std::uint32_t kExit = 0x18;
constexpr std::uint32_t kExitExtended = 0x20;

constexpr std::uint32_t kApplicationExit = 0x20026;

// Handles.
constexpr std::uint32_t kConsole = 1;
constexpr std::uint32_t kFeatures = 2;

// Tells the firmware that exit codes are supported, and that it can open standard output and
// standard error separately. Newlib needs the second, or it never opens standard output.
constexpr std::string_view kFeaturesName = ":semihosting-features";
constexpr std::array<std::uint8_t, 5> kFeatureBytes{'S', 'H', 'F', 'B', 0x03};

// Time is measured in cycles at this nominal rate, so that runs are repeatable.
constexpr Cycle kNominalFrequency = 25'000'000;

constexpr std::uint32_t kLongestString = 1U << 16;

}  // namespace

bool Semihosting::handle(Cpu& cpu, PortId port, std::uint32_t comment) {
  if (comment != kComment) return false;
  port_ = port;
  cpu.set_reg(0, call(cpu.reg(0), cpu.reg(1)));
  return true;
}

std::optional<std::uint32_t> Semihosting::argument(std::uint32_t block, unsigned index) {
  std::array<std::uint8_t, 4> bytes{};
  if (!system_.debug_read(port_, block + index * 4, bytes)) return std::nullopt;
  std::uint32_t value = 0;
  std::memcpy(&value, bytes.data(), bytes.size());
  return value;
}

std::uint32_t Semihosting::call(std::uint32_t operation, std::uint32_t parameter) {
  switch (operation) {
    case kOpen:
      return open(parameter);
    case kClose:
      return 0;
    case kWriteCharacter: {
      std::array<std::uint8_t, 1> byte{};
      if (system_.debug_read(port_, parameter, byte)) {
        const char c = static_cast<char>(byte[0]);
        output_({&c, 1});
      }
      return 0;
    }
    case kWriteString: {
      std::string text;
      std::array<std::uint8_t, 1> byte{};
      while (text.size() < kLongestString && system_.debug_read(port_, parameter, byte) &&
             byte[0] != 0) {
        text.push_back(static_cast<char>(byte[0]));
        ++parameter;
      }
      output_(text);
      return 0;
    }
    case kWrite:
      return write(parameter);
    case kRead:
      return read(parameter);
    case kIsTty:
      return argument(parameter, 0) == kConsole ? 1 : 0;
    case kSeek: {
      const auto position = argument(parameter, 1);
      if (argument(parameter, 0) != kFeatures || !position || *position > kFeatureBytes.size()) {
        return kFailed;
      }
      features_position_ = *position;
      return 0;
    }
    case kFileLength:
      return argument(parameter, 0) == kFeatures ? static_cast<std::uint32_t>(kFeatureBytes.size())
                                                 : 0;
    case kClock:
      return static_cast<std::uint32_t>(system_.now() / (kNominalFrequency / 100));
    case kTime:
      return static_cast<std::uint32_t>(system_.now() / kNominalFrequency);
    case kErrno:
      return 0;
    case kCommandLine:
      return kFailed;
    case kHeapInfo: {
      // Zeros tell the C library to use the linker script's layout.
      const std::array<std::uint8_t, 16> zeros{};
      if (const auto block = argument(parameter, 0)) system_.debug_write(port_, *block, zeros);
      return 0;
    }
    case kExit:  // Carries a reason, not a code.
      exit(parameter == kApplicationExit ? 0 : 1);
      return 0;
    case kExitExtended: {
      const auto reason = argument(parameter, 0);
      const auto code = argument(parameter, 1);
      exit(reason == kApplicationExit && code ? *code : 1);
      return 0;
    }
    default:
      return kFailed;
  }
}

std::uint32_t Semihosting::open(std::uint32_t block) {
  const auto name_addr = argument(block, 0);
  const auto length = argument(block, 2);
  if (!name_addr || !length || *length > kFeaturesName.size()) return kFailed;
  std::array<std::uint8_t, kFeaturesName.size()> bytes{};
  if (!system_.debug_read(port_, *name_addr, std::span(bytes).first(*length))) return kFailed;
  const std::string name(bytes.begin(), bytes.begin() + *length);
  if (name == ":tt") return kConsole;
  if (name == kFeaturesName) {
    features_position_ = 0;
    return kFeatures;
  }
  return kFailed;
}

// Both of these return the number of bytes not transferred.
std::uint32_t Semihosting::write(std::uint32_t block) {
  const auto handle = argument(block, 0);
  const auto addr = argument(block, 1);
  const auto length = argument(block, 2);
  if (!handle || !addr || !length) return kFailed;
  if (*handle != kConsole) return *length;
  std::array<std::uint8_t, 256> chunk{};
  std::uint32_t done = 0;
  while (done < *length) {
    const std::size_t size = std::min<std::size_t>(chunk.size(), *length - done);
    const auto part = std::span(chunk).first(size);
    if (!system_.debug_read(port_, *addr + done, part)) break;
    output_(std::string(part.begin(), part.end()));
    done += static_cast<std::uint32_t>(size);
  }
  return *length - done;
}

std::uint32_t Semihosting::read(std::uint32_t block) {
  const auto handle = argument(block, 0);
  const auto addr = argument(block, 1);
  const auto length = argument(block, 2);
  if (!handle || !addr || !length) return kFailed;
  if (*handle != kFeatures) return *length;  // The console has no input.
  const std::size_t size =
      std::min<std::size_t>(*length, kFeatureBytes.size() - features_position_);
  const auto part = std::span(kFeatureBytes).subspan(features_position_, size);
  if (!system_.debug_write(port_, *addr, part)) return *length;
  features_position_ += size;
  return *length - static_cast<std::uint32_t>(size);
}

void Semihosting::exit(std::uint32_t code) {
  exit_code_ = code;
  system_.stop();
}

}  // namespace fluffy
