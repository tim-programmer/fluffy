// SPDX-License-Identifier: Apache-2.0
#include <sys/mman.h>

#include <cstddef>
#include <cstring>

#include "core/dbt.hpp"

namespace fluffy::dbt {
namespace {
constexpr std::size_t kCapacity = 4096;
static_assert(offsetof(Results, nz) == 0 && offsetof(Results, carry) == 4 &&
              offsetof(Results, overflow) == 5);

// System V x86-64. RDI points to the guest registers and RSI to Results.
// RDX is the checked data pointer for a word operation.
// EAX holds the last result. ECX preserves the result tested by BEQ/BNE.
// No guest address is a host code pointer.
class Writer {
 public:
  std::vector<std::uint8_t> bytes;

  // R8D..R11D are caller-saved. Allocate them to guest values that
  // survive a clobber of EAX. No mapping persists across block exits.
  struct Slot {
    std::uint8_t guest = kNone;
    const Operation* last_use = nullptr;
  };
  std::array<Slot, 4> live{};
  std::uint8_t cached = kNone;

  // Repeated reads before the first definition share an input register.
  void inputs(std::span<const Operation> ops) {
    unsigned defined = 0;
    unsigned seen = 0;
    unsigned used = 0;
    for (const auto& op : ops) {
      for (const auto r : {op.lhs, op.rhs}) {
        if (r == kNone || (defined & (1U << r))) continue;
        if (seen & (1U << r)) {
          unsigned i = 0;
          while (i < used && live[i].guest != r) ++i;
          if (i == used) {
            if (used == live.size()) continue;
            ++used;
            put({0x44, 0x8b, static_cast<std::uint8_t>(0x47 + 8 * i),
                 static_cast<std::uint8_t>(4 * r)});  // mov r8d+i,[rdi+disp8]
          }
          live[i] = {r, &op};
        }
        seen |= 1U << r;
      }
      if (op.dst != kNone) defined |= 1U << op.dst;
    }
  }

  // The next operation can consume EAX directly as its first input
  // (or the second input of a commutative operation).
  bool forwarded(const Operation& op, std::uint8_t r) const {
    if (op.kind == Kind::XorShift) return op.rhs == r && op.lhs != r;
    if (op.lhs == r && op.rhs == r) return false;
    return op.lhs == r || (op.kind != Kind::Sub && op.rhs == r);
  }

  void result(const Operation& op, std::span<const Operation> rest) {
    // Read operands before releasing their slots, including for rX = rX op rY.
    for (auto& slot : live) {
      if (slot.last_use == &op) slot = {};
    }
    cached = op.dst;
    if (op.dst == kNone) return;
    const Operation* last_use = nullptr;
    bool replaced = false;
    for (const auto& next : rest) {
      if (next.lhs == op.dst || next.rhs == op.dst) last_use = &next;
      if (next.dst == op.dst) {
        replaced = true;
        break;
      }
    }
    if (last_use && last_use == rest.data() && forwarded(*last_use, op.dst)) last_use = nullptr;
    if (last_use) {
      for (unsigned i = 0; i < live.size(); ++i) {
        if (live[i].guest != kNone) continue;
        live[i] = {op.dst, last_use};
        put({0x41, 0x89, static_cast<std::uint8_t>(0xc0 + i)});  // mov r8d+i,eax
        last_use = nullptr;
        break;
      }
    }
    // Write each final value to the register file. If all slots were
    // occupied, also spill the intermediate value for a later read.
    if (!replaced || last_use) put({0x89, 0x47, static_cast<std::uint8_t>(op.dst * 4)});
  }

  void put(std::initializer_list<std::uint8_t> data) { bytes.insert(bytes.end(), data); }
  void immediate(std::uint32_t value) {
    for (unsigned i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(value >> i));
  }
  void operation(const Operation& op, bool nz, bool cv, bool conditional,
                 std::span<const Operation> rest) {
    const auto offset = [](unsigned r) { return static_cast<std::uint8_t>(r * 4); };
    const auto operand = [&](std::uint8_t opcode, unsigned r) {
      for (unsigned i = 0; i < live.size(); ++i) {
        if (live[i].guest == r) {
          put({0x41, opcode, static_cast<std::uint8_t>(0xc0 + i)});  // op eax,r8d+i
          return;
        }
      }
      put({opcode, 0x47, offset(r)});
    };
    const auto load = [&](unsigned r) {
      if (r != cached) operand(0x8b, r);
    };
    const auto binary = [&](std::uint8_t reg, std::uint8_t imm) {
      if (op.kind != Kind::Sub && op.rhs != kNone && op.rhs == cached) {
        operand(reg, op.lhs);
        return;
      }
      load(op.lhs);
      if (op.rhs == kNone) {
        put({imm});
        immediate(op.imm);
      } else {
        operand(reg, op.rhs);
      }
    };
    switch (op.kind) {
      case Kind::LoadWord:
        put({0x8b, 0x02});  // mov eax,[rdx]
        break;
      case Kind::StoreWord:
        load(op.lhs);
        put({0x89, 0x02});  // mov [rdx],eax
        return;
      case Kind::Move:
        if (op.rhs == kNone) {
          put({0xb8});
          immediate(op.imm);
        } else {
          load(op.rhs);
        }
        break;
      case Kind::Add:
        binary(0x03, 0x05);
        break;
      case Kind::Sub:
        binary(0x2b, 0x2d);
        break;
      case Kind::And:
        binary(0x23, 0x25);
        break;
      case Kind::Or:
        binary(0x0b, 0x0d);
        break;
      case Kind::Xor:
        binary(0x33, 0x35);
        break;
      case Kind::XorShift: {
        load(op.rhs);
        constexpr std::uint8_t shifts[]{0xe0, 0xe8, 0xf8, 0xc8};  // shl, shr, sar, ror
        put({0xc1, shifts[op.imm & 3], static_cast<std::uint8_t>(op.imm >> 8)});
        operand(0x33, op.lhs);
        break;
      }
      case Kind::Extract:
      case Kind::ExtractSigned: {
        load(op.lhs);
        const unsigned width = op.imm >> 8;
        put({0xc1, 0xe0, static_cast<std::uint8_t>(32 - width - (op.imm & 255))});
        put({0xc1, static_cast<std::uint8_t>(op.kind == Kind::Extract ? 0xe8 : 0xf8),
             static_cast<std::uint8_t>(32 - width)});
        break;
      }
      case Kind::Equal:
      case Kind::NotEqual:
        put({0x31, 0xc0, 0x85, 0xc9});  // xor eax,eax; test ecx,ecx
        put({0x0f, static_cast<std::uint8_t>(op.kind == Kind::Equal ? 0x94 : 0x95), 0xc0});
        return;
      case Kind::Jump:
        put({0xb8, 1, 0, 0, 0});
        return;
    }
    result(op, rest);
    if (nz) {
      put({0x89, 0x06});                   // mov [rsi],eax
      if (conditional) put({0x89, 0xc1});  // mov ecx,eax
    }
    if (cv) {
      // ARM subtraction records no borrow. MOV and SETcc preserve EFLAGS.
      put({0x0f, static_cast<std::uint8_t>(op.kind == Kind::Sub ? 0x93 : 0x92), 0x46, 4});
      put({0x0f, 0x90, 0x46, 5});  // seto [rsi+5]
    }
  }
};
}  // namespace

Block::Code emit(std::span<const Operation> operations) {
  Writer writer;
  writer.put({0xf3, 0x0f, 0x1e, 0xfa});  // endbr64
  writer.inputs(operations);
  // No operation reads status flags except a terminal conditional branch.
  // Logical instructions can replace NZ while leaving an earlier CV live.
  const Operation* nz = nullptr;
  const Operation* cv = nullptr;
  for (const auto& op : operations) {
    if (op.flags != Flags::Keep) nz = &op;
    if (op.flags == Flags::NZCV) cv = &op;
  }
  const auto last = operations.back().kind;
  const bool conditional = last == Kind::Equal || last == Kind::NotEqual;
  for (std::size_t i = 0; i < operations.size(); ++i) {
    const auto& op = operations[i];
    writer.operation(op, &op == nz, &op == cv, conditional, operations.subspan(i + 1));
  }
  if (last != Kind::Jump && last != Kind::Equal && last != Kind::NotEqual)
    writer.put({0x31, 0xc0});  // fall through
  writer.put({0xc3});
  if (writer.bytes.size() > kCapacity) return nullptr;
  void* mapping =
      mmap(nullptr, kCapacity, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return nullptr;
  std::memcpy(mapping, writer.bytes.data(), writer.bytes.size());
  if (mprotect(mapping, kCapacity, PROT_READ | PROT_EXEC) != 0) {
    munmap(mapping, kCapacity);
    return nullptr;
  }
  return reinterpret_cast<Block::Code>(mapping);
}

void release(Block::Code code) { munmap(reinterpret_cast<void*>(code), kCapacity); }
}  // namespace fluffy::dbt
