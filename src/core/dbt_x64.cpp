// SPDX-License-Identifier: Apache-2.0
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <utility>
#ifdef FLUFFY_DBT_PROFILE
#include <unistd.h>

#include <cstdio>
#endif

#include "core/dbt.hpp"

namespace fluffy::dbt {
namespace {
constexpr std::size_t kCapacity = CodeMemory::kChunk;

void* map_code() {
#ifdef _WIN32
  return VirtualAlloc(nullptr, kCapacity, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
  void* mapping =
      mmap(nullptr, kCapacity, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return mapping == MAP_FAILED ? nullptr : mapping;
#endif
}

bool protect_code(void* mapping, bool executable) {
#ifdef _WIN32
  DWORD old = 0;
  return VirtualProtect(mapping, kCapacity, executable ? PAGE_EXECUTE_READ : PAGE_READWRITE,
                        &old) != 0;
#else
  return mprotect(mapping, kCapacity, PROT_READ | (executable ? PROT_EXEC : PROT_WRITE)) == 0;
#endif
}

void unmap_code(void* mapping) {
#ifdef _WIN32
  VirtualFree(mapping, 0, MEM_RELEASE);
#else
  munmap(mapping, kCapacity);
#endif
}
static_assert(offsetof(Results, nz) == 0 && offsetof(Results, carry) == 8 &&
              offsetof(Results, overflow) == 9 && offsetof(Results, q) == 10 &&
              offsetof(Results, budget) == 12 && offsetof(Results, cycles) == 16 &&
              offsetof(Results, count) == 20 && offsetof(Results, words) == 24 &&
              offsetof(Results, delta) == 29 && offsetof(Results, base) == 32 &&
              offsetof(Results, limit) == 36 && offsetof(Results, data) == 40 &&
              offsetof(Results, versions) == 48 && offsetof(Results, code_version) == 56 &&
              offsetof(Results, fp) == 64 && offsetof(Results, fp_ready) == 72 &&
              offsetof(Results, fp_on) == 73 && offsetof(Results, inexact) == 74 &&
              offsetof(Results, host_mxcsr) == 76 && offsetof(Results, mxcsr) == 80 &&
              offsetof(Results, target) == 84 && offsetof(Results, literals) == 88 &&
              offsetof(Results, literals_ran) == 89 && offsetof(Results, code_base) == 92 &&
              offsetof(Results, dispatch) == 96 && offsetof(Results, last) == 104 &&
              offsetof(Results, remembered) == 112 && sizeof(Dispatch::Slot) == 16 &&
              offsetof(Dispatch::Slot, entry) == 8);

// System V x86-64. RDI points to the guest registers and RSI to Results.
// RDX points to the checked host pointers of the block's loads and stores.
// RCX holds one of them during its access.
// EAX holds the last result. A conditional branch reads the flags from Results.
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
  int pointed_ = -1;  // The access whose pointer RCX holds.

  // Each S register that the block uses has one of XMM2 to XMM15 throughout. XMM0 has the
  // result being computed, and XMM1 is free.
  std::array<std::uint8_t, 32> xmm{};  // 0 for none.
  std::uint32_t changed = 0;           // S registers to write back.
  // A result to look at again, out of the way of those that are plainly right.
  struct Doubt {
    std::size_t from, back;
    bool product;  // Zero is right only if one of the factors, in XMM registers, is.
    std::uint8_t n, m;
  };
  std::vector<Doubt> doubts;
  std::vector<std::size_t> wrong;  // Jumps to be sent to where the block is undone.

  // `reg` and `rm` are XMM registers, or one of them a core register below R8.
  void sse(std::uint8_t prefix, std::uint8_t opcode, unsigned reg, unsigned rm) {
    if (prefix != 0) put({prefix});
    const auto rex = static_cast<std::uint8_t>(0x40 | (reg >> 3) << 2 | rm >> 3);
    if (rex != 0x40) put({rex});
    put({0x0f, opcode, static_cast<std::uint8_t>(0xc0 | (reg & 7) << 3 | (rm & 7))});
  }
  // MOVSS between an XMM register and [RCX+disp8].
  void move_float(bool store, unsigned reg, std::uint8_t at) {
    put({0xf3});
    if (reg > 7) put({0x44});
    put({0x0f, static_cast<std::uint8_t>(store ? 0x11 : 0x10),
         static_cast<std::uint8_t>(0x41 | (reg & 7) << 3), at});
  }
  // Gives each S register its host register, and loads those read before they are written.
  void floats(std::span<const Operation> ops) {
    unsigned next = 2;
    std::uint32_t loads = 0;
    const auto use = [&](unsigned s, bool read) {
      if (xmm[s] != 0) return;
      xmm[s] = static_cast<std::uint8_t>(next++);
      if (read) loads |= 1U << s;
    };
    for (const auto& op : ops) {
      switch (op.kind) {
        case Kind::Float: {
          const std::uint32_t what = op.imm & 255;
          if (what < kFloatCopy) use(op.imm >> 16 & 31, true);
          use(op.imm >> 24, true);
          use(op.imm >> 8 & 31, what >= kFloatMultiplyAdd && what < kFloatDivide);
          changed |= 1U << (op.imm >> 8 & 31);
          break;
        }
        case Kind::FloatConstant:
        case Kind::FloatFromCore:
        case Kind::FloatLoad:
          use(op.s, false);
          changed |= 1U << op.s;
          break;
        case Kind::FloatToCore:
        case Kind::FloatStore:
          use(op.s, true);
          break;
        case Kind::FloatSelect:
          use(op.imm & 31, true);
          use(op.imm >> 8 & 31, true);
          use(op.s, false);
          changed |= 1U << op.s;
          break;
        case Kind::FloatCompare:
          use(op.s, true);
          if (op.imm < 32) use(op.imm, true);
          break;
        default:
          break;
      }
    }
    move_floats(false, loads);
  }
  void move_floats(bool store, std::uint32_t which) {
    if (which != 0) put({0x48, 0x8b, 0x4e, 0x40});  // mov rcx,[rsi+64]
    for (; which != 0; which &= which - 1) {
      const auto s = static_cast<unsigned>(std::countr_zero(which));
      move_float(store, xmm[s], static_cast<std::uint8_t>(s * 4));
    }
  }
  // Leaves for later a result in XMM0 that is not a normal number above the smallest.
  void check(bool product, std::uint8_t n = 0, std::uint8_t m = 0) {
    put({0x66, 0x0f, 0x7e, 0xc1});  // movd ecx,xmm0
    put({0x8d, 0x8c, 0x09});        // lea ecx,[rcx+rcx-0x01000001]
    immediate(0U - 0x0100'0001U);
    put({0x81, 0xf9});  // cmp ecx,0xfdffffff
    immediate(0xfdff'ffff);
    put({0x0f, 0x83, 0, 0, 0, 0});  // jae
    doubts.push_back({bytes.size(), bytes.size(), product, n, m});
  }
  // Undoes the block if the condition holds, as in Jcc.
  void undo_if(std::uint8_t condition) {
    put({0x0f, condition, 0, 0, 0, 0});
    wrong.push_back(bytes.size());
  }
  // The host's compare tells what the core's does, but for the flags that a NaN sets.
  void compare_floats(std::uint8_t s, std::uint32_t with) {
    if (with >= 32) put({0x0f, 0x57, 0xc9});           // xorps xmm1,xmm1
    sse(0, 0x2e, xmm[s], with >= 32 ? 1 : xmm[with]);  // ucomiss
    undo_if(0x8a);                                     // jp
    put({0xb8});                                       // mov eax,imm32: greater
    immediate(0x2000'0000);
    put({0xb9});  // mov ecx,imm32: less
    immediate(0x8000'0000);
    put({0x0f, 0x42, 0xc1, 0xb9});  // cmovb eax,ecx; mov ecx,imm32: equal
    immediate(0x6000'0000);
    put({0x0f, 0x44, 0xc1, 0x81, 0xa6});  // cmove eax,ecx; and dword [rsi+disp32],imm32
    immediate(offsetof(Results, fp_status));
    immediate(0x0fff'ffff);
    put({0x09, 0x86});  // or [rsi+disp32],eax
    immediate(offsetof(Results, fp_status));
  }
  void convert(std::uint32_t what, std::uint8_t d, std::uint8_t m) {
    const auto rex = static_cast<std::uint8_t>(m >> 3);
    if (what < kFloatToInteger) {
      sse(0x66, 0x7e, m, 1);    // movd ecx,xmm
      put({0x0f, 0x57, 0xc0});  // xorps xmm0,xmm0
      // cvtsi2ss xmm0,ecx or, for one without a sign, rcx
      if (what == kFloatFromInteger) {
        put({0xf3, 0x0f, 0x2a, 0xc1});
      } else {
        put({0xf3, 0x48, 0x0f, 0x2a, 0xc1});
      }
      sse(0, 0x28, d, 0);
      return;
    }
    // cvttss2si or cvtss2si ecx or rcx,xmm
    const bool wide = ((what - kFloatToInteger) & 1) != 0;
    put({0xf3, static_cast<std::uint8_t>(0x40 | (wide ? 8 : 0) | rex), 0x0f,
         static_cast<std::uint8_t>(what >= kFloatToInteger + 2 ? 0x2d : 0x2c),
         static_cast<std::uint8_t>(0xc8 | (m & 7))});
    if (wide) {
      // Neither negative nor too large.
      put({0x48, 0x89, 0xc8, 0x48, 0xc1, 0xe8, 0x20});  // mov rax,rcx; shr rax,32
      undo_if(0x85);                                    // jnz
    } else {
      // What the host gives for one that does not fit.
      put({0x81, 0xf9});  // cmp ecx,0x80000000
      immediate(0x8000'0000);
      undo_if(0x84);  // je
    }
    sse(0x66, 0x6e, d, 1);  // movd xmm,ecx
  }
  void arithmetic(std::uint32_t imm) {
    const std::uint32_t what = imm & 255;
    const std::uint8_t d = xmm[imm >> 8 & 31], n = xmm[imm >> 16 & 31], m = xmm[imm >> 24];
    constexpr std::uint8_t kMove = 0x28, kMul = 0x59, kAdd = 0x58, kSub = 0x5c;
    // The sign bit alone, or all the others, in XMM1.
    const auto mask = [&](bool sign) {
      put({0x66, 0x0f, 0x76, 0xc9, 0x66, 0x0f, 0x72});  // pcmpeqd xmm1,xmm1; pslld or psrld
      put({static_cast<std::uint8_t>(sign ? 0xf1 : 0xd1),
           static_cast<std::uint8_t>(sign ? 31 : 1)});
    };
    const auto negate = [&] {
      mask(true);
      put({0x0f, 0x57, 0xc1});  // xorps xmm0,xmm1
    };
    if (what >= kFloatFromInteger) {
      convert(what, d, m);
      return;
    }
    if (what == kFloatRoot) {
      sse(0xf3, 0x51, 0, m);  // sqrtss
      check(false);
    } else if (what >= kFloatCopy) {
      sse(0, kMove, 0, m);
      if (what == kFloatNegate) negate();
      if (what == kFloatAbsolute) {
        mask(false);
        put({0x0f, 0x54, 0xc1});  // andps xmm0,xmm1
      }
    } else if (what >= kFloatMaximum) {
      const bool least = what == kFloatMinimum;
      sse(0, 0x2e, n, m);  // ucomiss
      undo_if(0x8a);       // jp
      sse(0, kMove, 0, n);
      sse(0xf3, least ? 0x5d : 0x5f, 0, m);  // minss or maxss, which leave the flags
      put({0x75, 0});                        // jne over
      const std::size_t from = bytes.size();
      // The same, or zeros of either sign.
      sse(0, kMove, 0, n);
      sse(0, least ? 0x56 : 0x54, 0, m);  // orps or andps
      bytes[from - 1] = static_cast<std::uint8_t>(bytes.size() - from);
    } else if (what == kFloatDivide) {
      // What it gives by zero is seen to be infinite.
      sse(0, kMove, 0, n);
      sse(0xf3, 0x5e, 0, m);  // divss
      check(true, n, m);
    } else if (what >= kFloatFused) {
      // As VFMA, VFMS, VFNMA and VFNMS: the product's sign, then the accumulator's.
      constexpr std::uint8_t opcodes[]{0xb9, 0xbd, 0xbf, 0xbb};
      sse(0, kMove, 0, d);
      // vfmadd231ss, vfnmadd231ss, vfnmsub231ss or vfmsub231ss xmm0,n,m
      put({0xc4, static_cast<std::uint8_t>(0xc2 | (m > 7 ? 0 : 0x20)),
           static_cast<std::uint8_t>((~n & 15) << 3 | 1), opcodes[what & 3],
           static_cast<std::uint8_t>(0xc0 | (m & 7))});
      check(true, n, m);
    } else if (what == kFloatAdd || what == kFloatSubtract) {
      sse(0, kMove, 0, n);
      sse(0xf3, what == kFloatAdd ? kAdd : kSub, 0, m);
      check(false);
    } else {
      sse(0, kMove, 0, n);
      sse(0xf3, kMul, 0, m);
      check(true, n, m);
      switch (what) {
        case kFloatMultiplyAdd:
          sse(0xf3, kAdd, 0, d);
          break;
        case kFloatMultiplySubtract:
          sse(0, kMove, 1, d);
          sse(0xf3, kSub, 1, 0);
          sse(0, kMove, 0, 1);
          break;
        case kFloatNegatedMultiplyAdd:  // The negated product, less Sd.
          negate();
          sse(0xf3, kSub, 0, d);
          break;
        case kFloatNegatedMultiplySubtract:
          sse(0xf3, kSub, 0, d);
          break;
        case kFloatNegatedMultiply:
          negate();
          break;
        default:
          break;
      }
      if (what >= kFloatMultiplyAdd) check(false);
    }
    sse(0, kMove, d, 0);
  }

  // Repeated reads before the first definition share an input register.
  void inputs(std::span<const Operation> ops) {
    unsigned defined = 0;
    unsigned seen = 0;
    unsigned used = 0;
    for (const auto& op : ops) {
      for (const auto r : {op.lhs, op.rhs, op.acc}) {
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
    // Multiply reads its operands from their slots or the register file, and
    // so does a conditional operation its old result.
    if (op.kind == Kind::Multiply || op.kind == Kind::MultiplyLong || op.kind == Kind::TopHalf ||
        op.kind == Kind::ShiftBy || op.kind == Kind::MultiplyHigh || op.kind == Kind::Divide ||
        op.cond != kNone)
      return false;
    if ((op.kind >= Kind::XorShift && op.kind <= Kind::Shift) || op.kind == Kind::AndNot)
      return op.rhs == r && op.lhs != r;
    if (op.lhs == r && op.rhs == r) return false;
    if (op.kind == Kind::SetLess || op.kind == Kind::SetBelow || op.kind == Kind::BranchCompare)
      return op.lhs == r;
    return op.lhs == r || (op.kind != Kind::Sub && op.kind != Kind::SubCarry && op.rhs == r);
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
      if (next.lhs == op.dst || next.rhs == op.dst || next.acc == op.dst) last_use = &next;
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
  // Leaves 1 in EAX if the flags in Results meet an ARM condition, or 0.
  // Conditions pair up as a test and its inverse.
  void condition(std::uint32_t cond) {
    const auto zero = [&](std::uint8_t setcc) {
      put({0x31, 0xc0, 0x83, 0x7e, 0x04, 0x00});  // xor eax,eax; cmp dword [rsi+4],0
      put({0x0f, setcc, 0xc0});                   // sete/setne al
    };
    const auto negative_is_overflow = [&] {
      put({0x8b, 0x06, 0xc1, 0xe8, 0x1f});        // mov eax,[rsi]; shr eax,31
      put({0x32, 0x46, 0x09, 0x83, 0xf0, 0x01});  // xor al,[rsi+9]; xor eax,1
    };
    switch (cond >> 1) {
      case 0:  // EQ
        zero(0x94);
        break;
      case 1:  // CS
        put({0x0f, 0xb6, 0x46, 0x08});  // movzx eax,byte [rsi+8]
        break;
      case 2:  // MI
        put({0x8b, 0x06, 0xc1, 0xe8, 0x1f});
        break;
      case 3:  // VS
        put({0x0f, 0xb6, 0x46, 0x09});
        break;
      case 4:  // HI
        zero(0x95);
        put({0x22, 0x46, 0x08});  // and al,[rsi+8]
        break;
      case 5:  // GE
        negative_is_overflow();
        break;
      default:  // GT
        negative_is_overflow();
        put({0x83, 0x7e, 0x04, 0x00, 0x0f, 0x95, 0xc1});  // cmp dword [rsi+4],0; setne cl
        put({0x20, 0xc8});                                // and al,cl
        break;
    }
    if (cond & 1) put({0x83, 0xf0, 0x01});  // xor eax,1
  }

  static bool shifter_carry(Kind kind) {
    return kind == Kind::XorShift || (kind >= Kind::AndShift && kind <= Kind::AndNotShift);
  }
  // `nz`, `c` and `v` say which of its flags a later reader needs.
  void operation(const Operation& op, bool nz, bool c, bool v, std::span<const Operation> rest) {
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
    // The words of one access follow each other, so RCX is loaded for the first.
    const int pointed = std::exchange(pointed_, -1);
    const auto pointer = [&](std::uint32_t slot) {
      pointed_ = static_cast<int>(slot & 255);
      if (pointed_ != pointed)
        put({0x48, 0x8b, 0x4a, static_cast<std::uint8_t>(pointed_ * 8)});  // mov rcx,[rdx+slot*8]
      return static_cast<std::uint8_t>((slot >> kWordShift) * 4);
    };
    // The host's CF for ADC, or for SBB, which subtracts it where ARM adds C.
    const auto carry_in = [&] {
      if (!takes_carry(op.kind)) return;
      put({0x0f, 0xba, 0x66, 0x08, 0x00});  // bt dword [rsi+8],0
      if (op.kind == Kind::SubCarry || op.kind == Kind::SubCarryShift) put({0xf5});  // cmc
    };
    const auto binary = [&](std::uint8_t reg, std::uint8_t imm) {
      if (op.kind != Kind::Sub && op.kind != Kind::SubCarry && op.rhs != kNone &&
          op.rhs == cached) {
        carry_in();
        operand(reg, op.lhs);
        return;
      }
      if (op.lhs == kNone && op.rhs != kNone && op.imm != 0) {
        put({0xb8});  // mov eax,imm32
        immediate(op.imm);
      } else if (op.lhs == kNone) {
        put({0x31, 0xc0});  // xor eax,eax
      } else {
        load(op.lhs);
      }
      carry_in();
      if (op.rhs == kNone) {
        put({imm});
        immediate(op.imm);
      } else {
        operand(reg, op.rhs);
      }
    };
    const auto to_ecx = [&](unsigned r) {
      for (unsigned i = 0; i < live.size(); ++i) {
        if (live[i].guest != r) continue;
        put({0x44, 0x89, static_cast<std::uint8_t>(0xc1 + 8 * i)});  // mov ecx,r8d+i
        return;
      }
      put({0x8b, 0x4f, offset(r)});  // mov ecx,[rdi+disp8]
    };
    // The second factor, or an amount, goes to ECX before EAX changes.
    const auto second = [&] { to_ecx(op.rhs); };
    // sar eax,16 or movsx eax,ax, then the same for ECX.
    const auto halves = [&] {
      if (op.imm & kMultiplyTopLhs) {
        put({0xc1, 0xf8, 0x10});
      } else {
        put({0x0f, 0xbf, 0xc0});
      }
      if (op.imm & kMultiplyTopRhs) {
        put({0xc1, 0xf9, 0x10});
      } else {
        put({0x0f, 0xbf, 0xc9});
      }
    };
    // Leaves whether EAX compares with the right operand in this way in EAX.
    const auto compare = [&](std::uint32_t how) {
      load(op.lhs);
      if (op.rhs == kNone) {
        put({0x3d});  // cmp eax,imm32
        immediate(op.imm);
      } else {
        operand(0x3b, op.rhs);
      }
      put({0x0f, static_cast<std::uint8_t>(0x90 | how), 0xc0, 0x0f, 0xb6,
           0xc0});  // setcc al; movzx eax,al
    };
    // Points a jump, whose displacement ends at `from`, to here.
    const auto here = [&](std::size_t from) {
      bytes[from - 1] = static_cast<std::uint8_t>(bytes.size() - from);
    };
    std::size_t skipped = 0;
    if (op.cond != kNone) {
      // Nothing between here and the choice below changes ECX.
      condition(op.cond);
      cached = kNone;
      if (op.dst == kNone) {         // A comparison, which is skipped.
        put({0x85, 0xc0, 0x74, 0});  // test eax,eax; jz
        skipped = bytes.size();
      } else {
        put({0x89, 0xc1});  // mov ecx,eax
      }
    }
    switch (op.kind) {
      case Kind::Load: {
        const std::uint8_t at = pointer(op.imm);
        const unsigned width = op.imm >> 8 & 7;
        if (width == 4) {
          put({0x8b, 0x41, at});  // mov eax,[rcx+disp8]
        } else {
          // movzx or movsx eax, byte or word [rcx]
          const unsigned opcode = (op.imm & kSignedLoad ? 0xbe : 0xb6) + (width == 2 ? 1 : 0);
          put({0x0f, static_cast<std::uint8_t>(opcode), 0x01});
        }
        break;
      }
      case Kind::Store: {
        load(op.lhs);
        // Later operations may follow a store, so keep the bookkeeping
        // that result() does for the others.
        cached = op.lhs;
        for (auto& slot : live) {
          if (slot.last_use == &op) slot = {};
        }
        const std::uint8_t at = pointer(op.imm);
        const unsigned width = op.imm >> 8 & 7;
        if (width == 2) put({0x66});
        // mov [rcx+disp8],eax/ax/al
        put({static_cast<std::uint8_t>(width == 1 ? 0x88 : 0x89), 0x41, at});
        return;
      }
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
      case Kind::AddCarry:
        binary(0x13, 0x15);
        break;
      case Kind::SubCarry:
        binary(0x1b, 0x1d);
        break;
      case Kind::AndNot:
        load(op.rhs);
        put({0xf7, 0xd0});  // not eax
        operand(0x23, op.lhs);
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
      case Kind::XorShift:
      case Kind::AddShift:
      case Kind::AndShift:
      case Kind::OrShift:
      case Kind::AndNotShift:
      case Kind::SubShift:
      case Kind::SubFromShift:
      case Kind::AddCarryShift:
      case Kind::SubCarryShift:
      case Kind::Shift: {
        load(op.rhs);
        constexpr std::uint8_t shifts[]{0xe0, 0xe8, 0xf8, 0xc8};  // shl, shr, sar, ror
        put({0xc1, shifts[op.imm & 3], static_cast<std::uint8_t>(op.imm >> 8)});
        // A logical operation's C is the last bit shifted out.
        if (c && shifter_carry(op.kind)) put({0x0f, 0x92, 0x46, 8});  // setc [rsi+8]
        switch (op.kind) {
          case Kind::XorShift:
            operand(0x33, op.lhs);
            break;
          case Kind::AddShift:
            operand(0x03, op.lhs);
            break;
          case Kind::OrShift:
            operand(0x0b, op.lhs);
            break;
          case Kind::AndNotShift:
            put({0xf7, 0xd0});  // not eax
            [[fallthrough]];
          case Kind::AndShift:
            operand(0x23, op.lhs);
            break;
          case Kind::SubShift:
            put({0x89, 0xc1});  // mov ecx,eax
            operand(0x8b, op.lhs);
            put({0x29, 0xc8});  // sub eax,ecx
            break;
          case Kind::AddCarryShift:
            carry_in();
            operand(0x13, op.lhs);
            break;
          case Kind::SubCarryShift:
            put({0x89, 0xc1});  // mov ecx,eax
            operand(0x8b, op.lhs);
            carry_in();
            put({0x19, 0xc8});  // sbb eax,ecx
            break;
          case Kind::SubFromShift:
            operand(0x2b, op.lhs);
            break;
          default:
            break;
        }
        break;
      }
      case Kind::LeadingZeros:
        load(op.lhs);
        // mov ecx,63; bsr eax,eax; cmovz eax,ecx; xor eax,31
        put({0xb9, 63, 0, 0, 0, 0x0f, 0xbd, 0xc0, 0x0f, 0x44, 0xc1, 0x83, 0xf0, 0x1f});
        break;
      case Kind::Multiply: {
        second();
        load(op.lhs);
        if (op.imm & kMultiplyDual) {
          if (op.imm & kMultiplyExchange) put({0xc1, 0xc9, 0x10});  // ror ecx,16
          // RDX is needed again afterwards. Each product fits 32 bits, but
          // their sum and `acc` need more.
          put({0x52, 0x89, 0xc2, 0xc1, 0xfa, 0x10});              // push rdx; mov edx,eax; sar edx,16
          put({0x0f, 0xbf, 0xc0, 0x51, 0x0f, 0xbf, 0xc9});        // movsx eax,ax; push rcx; movsx ecx,cx
          put({0x0f, 0xaf, 0xc1, 0x59, 0xc1, 0xf9, 0x10});        // imul eax,ecx; pop rcx; sar ecx,16
          put({0x0f, 0xaf, 0xd1, 0x48, 0x63, 0xc0, 0x48, 0x63, 0xd2});  // imul edx,ecx; movsxd rax,eax; movsxd rdx,edx
          put({0x48, static_cast<std::uint8_t>(op.imm & kMultiplySubtracts ? 0x29 : 0x01), 0xd0,
               0x5a});  // add or sub rax,rdx; pop rdx
          if (op.acc != kNone) {
            bool held = false;
            for (unsigned i = 0; i < live.size() && !held; ++i) {
              if (live[i].guest != op.acc) continue;
              put({0x49, 0x63, static_cast<std::uint8_t>(0xc8 + i)});  // movsxd rcx,r8d+i
              held = true;
            }
            if (!held) put({0x48, 0x63, 0x4f, offset(op.acc)});  // movsxd rcx,[rdi+disp8]
            put({0x48, 0x01, 0xc8});                             // add rax,rcx
          }
          put({0x48, 0x63, 0xc8, 0x48, 0x39, 0xc1});        // movsxd rcx,eax; cmp rcx,rax
          put({0x0f, 0x95, 0xc1, 0x08, 0x4e, 0x0a});        // setne cl; or [rsi+10],cl
          put({0x89, 0xc0});                                // mov eax,eax: later code needs RAX's top clear
          break;
        }
        if (op.imm & kMultiplyHalves) halves();
        put({0x0f, 0xaf, 0xc1});  // imul eax,ecx
        if (op.acc != kNone) operand(0x03, op.acc);
        if (op.imm & kMultiplySaturates) put({0x0f, 0x90, 0xc1, 0x08, 0x4e, 0x0a});  // seto cl; or [rsi+10],cl
        break;
      }
      case Kind::MultiplyLong:
        // 32-bit operations leave the top halves clear.
        second();
        load(op.lhs);
        if (op.imm & kMultiplyHalves) halves();
        if ((op.imm & kMultiplyUnsigned) == 0)
          put({0x48, 0x63, 0xc0, 0x48, 0x63, 0xc9});  // movsxd rax,eax; movsxd rcx,ecx
        put({0x48, 0x0f, 0xaf, 0xc1});                // imul rax,rcx
        if (op.acc != kNone) {
          to_ecx(op.acc);
          put({0x48, 0x01, 0xc8});  // add rax,rcx
        }
        // The high half stays in ECX for the next operation.
        put({0x48, 0x89, 0xc1, 0x48, 0xc1, 0xe9, 0x20});  // mov rcx,rax; shr rcx,32
        put({0x89, 0xc0});                                // mov eax,eax
        break;
      case Kind::TopHalf:
        put({0x89, 0xc8});  // mov eax,ecx
        if (op.lhs != kNone) operand(0x03, op.lhs);
        break;
      case Kind::Extract:
      case Kind::ExtractSigned: {
        load(op.lhs);
        const unsigned width = op.imm >> 8;
        put({0xc1, 0xe0, static_cast<std::uint8_t>(32 - width - (op.imm & 255))});
        put({0xc1, static_cast<std::uint8_t>(op.kind == Kind::Extract ? 0xe8 : 0xf8),
             static_cast<std::uint8_t>(32 - width)});
        break;
      }
      case Kind::Float:
        arithmetic(op.imm);
        if ((op.imm & 255) >= kFloatToInteger) cached = kNone;
        return;
      case Kind::FloatCompare:
        compare_floats(op.s, op.imm);
        cached = kNone;
        return;
      case Kind::FloatSelect: {
        condition(op.imm >> 16);
        sse(0, 0x28, 0, xmm[op.imm >> 8 & 31]);  // movaps
        put({0x85, 0xc0, 0x74, 0});              // test eax,eax; jz over
        const std::size_t from = bytes.size();
        sse(0, 0x28, 0, xmm[op.imm & 31]);
        bytes[from - 1] = static_cast<std::uint8_t>(bytes.size() - from);
        sse(0, 0x28, xmm[op.s], 0);
        cached = kNone;
        return;
      }
      case Kind::FloatStatus:
        // With the block before's inexact, which is kept apart.
        put({0x0f, 0xb6, 0x4e, 0x4a, 0xc1, 0xe1, 0x04});  // movzx ecx,byte [rsi+74]; shl ecx,4
        put({0x8b, 0x86});                                // mov eax,[rsi+disp32]
        immediate(offsetof(Results, fp_status));
        put({0x09, 0xc8});  // or eax,ecx
        break;
      case Kind::FloatFlags:
        put({0x8b, 0x86});  // mov eax,[rsi+disp32]
        immediate(offsetof(Results, fp_status));
        put({0x0f, 0xba, 0xe0, 0x1d, 0x0f, 0x92, 0x46, 0x08});  // bt eax,29; setc [rsi+8]
        put({0x0f, 0xba, 0xe0, 0x1c, 0x0f, 0x92, 0x46, 0x09});  // bt eax,28; setc [rsi+9]
        // Not 0 in the high half if Z is clear.
        put({0x89, 0xc1, 0xf7, 0xd1, 0x81, 0xe1});  // mov ecx,eax; not ecx; and ecx,imm32
        immediate(0x4000'0000);
        put({0x48, 0xc1, 0xe1, 0x20});              // shl rcx,32
        put({0x48, 0x09, 0xc1, 0x48, 0x89, 0x0e});  // or rcx,rax; mov [rsi],rcx
        cached = kNone;
        return;
      case Kind::FloatConstant:
        if (op.imm == 0) {
          sse(0, 0x57, xmm[op.s], xmm[op.s]);  // xorps
        } else {
          put({0xb9});  // mov ecx,imm32
          immediate(op.imm);
          sse(0x66, 0x6e, xmm[op.s], 1);  // movd xmm,ecx
        }
        return;
      case Kind::FloatFromCore:
        load(op.lhs);
        cached = op.lhs;
        for (auto& slot : live) {
          if (slot.last_use == &op) slot = {};
        }
        sse(0x66, 0x6e, xmm[op.s], 0);  // movd xmm,eax
        return;
      case Kind::FloatToCore:
        sse(0x66, 0x7e, xmm[op.s], 0);  // movd eax,xmm
        break;
      case Kind::FloatLoad:
      case Kind::FloatStore: {
        const std::uint8_t at = pointer(op.imm);
        move_float(op.kind == Kind::FloatStore, xmm[op.s], at);
        return;
      }
      case Kind::Branch:
        condition(op.imm);
        return;
      case Kind::BranchZero:
        load(op.lhs);
        put({0x85, 0xc0});  // test eax,eax
        put({0x0f, static_cast<std::uint8_t>(op.imm != 0 ? 0x95 : 0x94), 0xc0});  // setne/sete al
        put({0x0f, 0xb6, 0xc0});  // movzx eax,al
        return;
      case Kind::Target:
        load(op.lhs);
        cached = op.lhs;
        for (auto& slot : live) {
          if (slot.last_use == &op) slot = {};
        }
        put({0x89, 0x46, 0x54});  // mov [rsi+84],eax
        return;
      case Kind::LoadTarget: {
        const std::uint8_t at = pointer(op.imm);
        put({0x8b, 0x41, at, 0x89, 0x46, 0x54});  // mov eax,[rcx+disp8]; mov [rsi+84],eax
        cached = kNone;
        return;
      }
      case Kind::Jump:
        put({0xb8, 1, 0, 0, 0});
        return;
      case Kind::SetLess:
        compare(kCompareLess);
        break;
      case Kind::SetBelow:
        compare(kCompareBelow);
        break;
      case Kind::BranchCompare:
        compare(op.imm);
        return;
      case Kind::ShiftBy: {
        second();
        load(op.lhs);
        constexpr std::uint8_t shifts[]{0xe0, 0xe8, 0xf8, 0xc8};
        put({0xd3, shifts[op.imm & 3]});  // shl, shr, sar or ror eax,cl
        break;
      }
      case Kind::MultiplyHigh:
        // 32-bit operations leave the top halves clear.
        second();
        load(op.lhs);
        if (op.imm < 2) put({0x48, 0x63, 0xc0});                // movsxd rax,eax
        if (op.imm == 0) put({0x48, 0x63, 0xc9});               // movsxd rcx,ecx
        put({0x48, 0x0f, 0xaf, 0xc1, 0x48, 0xc1, 0xe8, 0x20});  // imul rax,rcx; shr rax,32
        break;
      case Kind::Divide: {
        second();
        load(op.lhs);
        const bool remainder = (op.imm & kDivideRemainder) != 0;
        std::vector<std::size_t> ends;
        const auto jump = [&](std::uint8_t opcode) {
          put({opcode, 0});
          return bytes.size();
        };
        // By zero: all ones, or the dividend.
        put({0x85, 0xc9});                                    // test ecx,ecx
        const std::size_t divides = jump(0x75);               // jnz
        if (!remainder) put({0xb8, 0xff, 0xff, 0xff, 0xff});  // mov eax,-1
        ends.push_back(jump(0xeb));
        here(divides);
        if ((op.imm & kDivideUnsigned) == 0) {
          // By -1, which overflows on the host for one dividend.
          put({0x83, 0xf9, 0xff});  // cmp ecx,-1
          const std::size_t other = jump(0x75);
          if (remainder) {
            put({0x31, 0xc0});  // xor eax,eax
          } else {
            put({0xf7, 0xd8});  // neg eax
          }
          ends.push_back(jump(0xeb));
          here(other);
          put({0x52, 0x99, 0xf7, 0xf9});  // push rdx; cdq; idiv ecx
        } else {
          put({0x52, 0x31, 0xd2, 0xf7, 0xf1});  // push rdx; xor edx,edx; div ecx
        }
        if (remainder) put({0x89, 0xd0});  // mov eax,edx
        put({0x5a});                       // pop rdx
        for (const std::size_t from : ends) here(from);
        break;
      }
      case Kind::TargetAdd:
        load(op.lhs);
        cached = kNone;
        for (auto& slot : live) {
          if (slot.last_use == &op) slot = {};
        }
        put({0x05});  // add eax,imm32
        immediate(op.imm);
        put({0x83, 0xe0, 0xfe, 0x89, 0x46, 0x54});  // and eax,~1; mov [rsi+84],eax
        return;
    }
    if (op.cond != kNone && op.dst != kNone) {
      // Keep the old value unless the condition held.
      put({0x85, 0xc9});  // test ecx,ecx
      bool slot = false;
      for (unsigned i = 0; i < live.size() && !slot; ++i) {
        if (live[i].guest != op.dst) continue;
        put({0x41, 0x0f, 0x44, static_cast<std::uint8_t>(0xc0 + i)});  // cmovz eax,r8d+i
        slot = true;
      }
      if (!slot) put({0x0f, 0x44, 0x47, offset(op.dst)});  // cmovz eax,[rdi+disp8]
    }
    result(op, rest);
    // ARM subtraction records no borrow, and a shift its last bit out as
    // the host does. MOV and SETcc preserve EFLAGS.
    const bool subtracts = op.kind == Kind::Sub || op.kind == Kind::SubCarry ||
                           op.kind == Kind::SubShift || op.kind == Kind::SubFromShift ||
                           op.kind == Kind::SubCarryShift;
    if (c && !shifter_carry(op.kind))
      put({0x0f, static_cast<std::uint8_t>(subtracts ? 0x93 : 0x92), 0x46, 8});
    if (v) put({0x0f, 0x90, 0x46, 9});  // seto [rsi+9]
    if (nz) {
      // One store of the result in both halves, after EFLAGS has been read.
      put({0x89, 0xc1, 0x48, 0xc1, 0xe1, 0x20});  // mov ecx,eax; shl rcx,32
      put({0x48, 0x09, 0xc1, 0x48, 0x89, 0x0e});  // or rcx,rax; mov [rsi],rcx
    }
    if (skipped != 0) here(skipped);
  }
};
}  // namespace

namespace {
void dispatch(Writer& w, const Block& from, bool taken, int delta, bool jumped = false);

// Host offsets of those in Results beyond the reach of a disp8.
constexpr std::uint32_t kUndo = offsetof(Results, undo),
                        kLastBefore = offsetof(Results, last_before),
                        kEdgeBefore = offsetof(Results, edge_before),
                        kFlagsBefore = offsetof(Results, flags_before),
                        kNzBefore = offsetof(Results, nz_before),
                        kStatus = offsetof(Results, fp_status),
                        kStatusBefore = offsetof(Results, fp_status_before),
                        kRegsBefore = offsetof(Results, regs_before);

// What a block with floating point has besides its operations: the S registers in host ones,
// what it takes to undo the block, and the results to look at again.
struct FloatBlock {
  Writer& w;
  std::span<const Operation> operations;
  bool rounds = false;      // It has arithmetic, whose results can be inexact.
  bool doubtful = false;    // It has something that may undo it.
  std::uint32_t saved = 0;  // Core registers that it changes before its last such result.
  bool flags = false;       // It changes those too.
  bool status = false;      // And FPSCR's.
  std::size_t set = 0, set_back = 0, inexact = 0, inexact_back = 0;

  // An instruction with [rsi+disp32], and EAX, RAX or RCX.
  void with_results(std::initializer_list<std::uint8_t> opcode, std::uint32_t at) const {
    w.put(opcode);
    w.immediate(at);
  }
  // Points the 32-bit displacement that ends at `from` to here, or to `to`.
  void aim(std::size_t from) const { aim(from, w.bytes.size()); }
  void aim(std::size_t from, std::size_t to) const {
    const auto offset = static_cast<std::uint32_t>(to - from);
    std::memcpy(w.bytes.data() + from - 4, &offset, 4);
  }
  void back(std::size_t to) const {
    w.put({0xe9, 0, 0, 0, 0});  // jmp
    aim(w.bytes.size(), to);
  }

  void begin() {
    std::size_t last = 0;
    for (std::size_t i = 0; i < operations.size(); ++i) {
      const auto& op = operations[i];
      const std::uint32_t what = op.imm & 255;
      const bool computes = op.kind == Kind::Float && (what < kFloatCopy || what > kFloatNegate);
      rounds = rounds || computes;
      if (op.kind == Kind::FloatCompare ||
          (computes && (what < kFloatFromInteger || what >= kFloatToInteger)))
        last = i + 1;
    }
    doubtful = last != 0;
    for (const auto& op : operations.first(last)) {
      status = status || op.kind == Kind::FloatCompare;
      if (op.dst != kNone) saved |= 1U << op.dst;
      flags = flags || op.flags != Flags::Keep || op.kind == Kind::Multiply;
    }
    if (rounds) {
      w.put({0x80, 0x7e, 0x49, 0x00, 0x0f, 0x84, 0, 0, 0, 0});  // cmp byte [rsi+73],0; je
      set = set_back = w.bytes.size();
    }
    keep(true);
    w.floats(operations);
  }
  // Core registers and flags, to Results or back.
  void keep(bool save) const {
    for (std::uint32_t left = saved; left != 0; left &= left - 1) {
      const auto r = static_cast<unsigned>(std::countr_zero(left));
      const auto at = static_cast<std::uint8_t>(r * 4);
      if (save) w.put({0x8b, 0x47, at});  // mov eax,[rdi+r*4]
      with_results({static_cast<std::uint8_t>(save ? 0x89 : 0x8b), 0x86}, kRegsBefore + r * 4);
      if (!save) w.put({0x89, 0x47, at});  // mov [rdi+r*4],eax
    }
    if (status) {
      with_results({0x8b, 0x86}, save ? kStatus : kStatusBefore);
      with_results({0x89, 0x86}, save ? kStatusBefore : kStatus);
    }
    if (!flags) return;
    if (save) {
      w.put({0x48, 0x8b, 0x06});           // mov rax,[rsi]
      with_results({0x48, 0x89, 0x86}, kNzBefore);  // mov [rsi+disp32],rax
      w.put({0x8b, 0x46, 0x08});           // mov eax,[rsi+8]
      with_results({0x89, 0x86}, kFlagsBefore);  // mov [rsi+disp32],eax
    } else {
      with_results({0x48, 0x8b, 0x86}, kNzBefore);
      w.put({0x48, 0x89, 0x06});
      with_results({0x8b, 0x86}, kFlagsBefore);
      w.put({0x89, 0x46, 0x08});
    }
  }
  // Every result is right. EAX has whether it branches.
  void finish() {
    w.move_floats(true, w.changed);
    if (!rounds) return;
    w.put({0x80, 0x7e, 0x4a, 0x00, 0x0f, 0x84, 0, 0, 0, 0});  // cmp byte [rsi+74],0; je
    inexact = inexact_back = w.bytes.size();
  }
  // What is seldom run, after the block's returns.
  void rest() const {
    if (rounds) rest_of_rounding();
    if (doubtful) undoing();
  }
  void rest_of_rounding() const {
    aim(set);
    w.put({0x0f, 0xae, 0x5e, 0x4c, 0x0f, 0xae, 0x56, 0x50});  // stmxcsr [rsi+76]; ldmxcsr [rsi+80]
    w.put({0xc6, 0x46, 0x49, 0x01});                          // mov byte [rsi+73],1
    back(set_back);
    aim(inexact);
    w.put({0x0f, 0xae, 0x5e, 0x50, 0xf6, 0x46, 0x50,
           0x20});                                // stmxcsr [rsi+80]; test byte [rsi+80],32
    w.put({0x74, 0x04, 0xc6, 0x46, 0x4a, 0x01});  // jz over; mov byte [rsi+74],1
    back(inexact_back);
  }
  void undoing() const {
    std::vector<std::size_t> undone = w.wrong;
    for (const auto& doubt : w.doubts) {
      aim(doubt.from);
      w.put({0x66, 0x0f, 0x7e, 0xc1, 0x01, 0xc9, 0x0f, 0x85, 0, 0, 0,
             0});  // movd ecx,xmm0; add ecx,ecx; jnz
      undone.push_back(w.bytes.size());
      if (!doubt.product) {
        back(doubt.back);  // A sum of zero is exact.
        continue;
      }
      for (const std::uint8_t factor : {doubt.n, doubt.m}) {
        w.sse(0x66, 0x7e, factor, 1);                 // movd ecx,xmm
        w.put({0x01, 0xc9, 0x0f, 0x84, 0, 0, 0, 0});  // add ecx,ecx; jz
        aim(w.bytes.size(), doubt.back);
      }
      w.put({0xe9, 0, 0, 0, 0});  // jmp
      undone.push_back(w.bytes.size());
    }
    for (const std::size_t from : undone) aim(from);
    keep(false);
    with_results({0x48, 0x8b, 0x8e}, kUndo);            // mov rcx,[rsi+disp32]
    w.put({0x48, 0x85, 0xc9, 0x74, 0x02, 0xff, 0xe1});  // test rcx,rcx; jz over; jmp rcx
    w.put({0xb8, Block::kUndone, 0, 0, 0, 0xc3});       // mov eax,kUndone; ret
  }
};
}  // namespace

bool host_fuses() {
  static const bool fuses = __builtin_cpu_supports("fma") != 0;
  return fuses;
}

bool emit(std::span<const Operation> operations, Block& block, CodeMemory& memory) {
  Writer writer;
  writer.put({0xf3, 0x0f, 0x1e, 0xfa});  // endbr64
  FloatBlock floating{writer, operations};
  if (block.fp) floating.begin();
  writer.inputs(operations);
  // Conditional operations and a terminal conditional branch read the flags
  // from Results, as does the caller afterwards. An operation stores a flag
  // unless another replaces it before any of those. Logical instructions
  // can replace NZ while leaving an earlier C or V live.
  const auto needed = [&](std::size_t from, Flags least) {
    for (std::size_t i = from + 1; i < operations.size(); ++i) {
      const auto& next = operations[i];
      if (next.cond != kNone || next.kind == Kind::Branch || takes_carry(next.kind) ||
          next.kind == Kind::FloatSelect)
        return true;
      if (next.flags >= least) return false;
    }
    return true;
  };
  const auto last = operations.back().kind;
  for (std::size_t i = 0; i < operations.size(); ++i) {
    const auto& op = operations[i];
    writer.operation(op, op.flags >= Flags::NZ && needed(i, Flags::NZ),
                     op.flags >= Flags::NZC && needed(i, Flags::NZC),
                     op.flags >= Flags::NZCV && needed(i, Flags::NZCV),
                     operations.subspan(i + 1));
  }
  if (block.fp) floating.finish();
  // The next block finds the FPU ready, or the CPU sees to it.
  if (block.indirect && block.fp_state.last() <= block.cycles + block.taken_extra) {
    // The block has left the address in Results. dispatch() is below.
    writer.put({0x8b, 0x46, 0x54});  // mov eax,[rsi+84]
    dispatch(writer, block, true, 0);
  }
  // Each way out is a jump to the return, which link() can redirect.
  if (last == Kind::Branch || last == Kind::BranchZero || last == Kind::BranchCompare) {
    writer.put({0x85, 0xc0, 0x0f, 0x85, 5, 0, 0, 0});  // test eax,eax; jnz return
    block.exits[1] = static_cast<std::uint16_t>(writer.bytes.size() - 4);
  } else if (last != Kind::Jump) {
    writer.put({0x31, 0xc0});  // fall through
  }
  writer.put({0xe9, 0, 0, 0, 0});  // jmp return
  block.exits[last == Kind::Jump] = static_cast<std::uint16_t>(writer.bytes.size() - 4);
  writer.put({0xc3});
  if (block.fp) floating.rest();
  if (writer.bytes.size() > kCapacity) return false;
  block.used = static_cast<std::uint16_t>(writer.bytes.size());
  if (block.indirect) block.exits = {};
  std::uint8_t* mapping = memory.allocate(writer.bytes.size());
  if (mapping != nullptr) std::memcpy(mapping, writer.bytes.data(), writer.bytes.size());
  // If the host will not make it executable again, the caller finds `memory` not sealed.
  if (!memory.seal() || mapping == nullptr) return false;
#ifdef FLUFFY_DBT_PROFILE
  ++profile.translations;
  profile.bytes += writer.bytes.size();
  // Let perf attribute samples in generated code.
  char name[64];
  std::snprintf(name, sizeof name, "/tmp/perf-%d.map", static_cast<int>(getpid()));
  if (std::FILE* map = std::fopen(name, "a")) {
    std::fprintf(map, "%llx %zx dbt_block\n",
                 static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(mapping)),
                 writer.bytes.size());
    std::fclose(map);
  }
#endif
  block.code = reinterpret_cast<Block::Code>(mapping);
  return true;
}

namespace {
constexpr std::uint8_t slot_of(unsigned i) { return static_cast<std::uint8_t>(i * 8); }

// Jumps to be sent to what follows, once that is reached.
struct Fails {
  Writer& w;
  std::vector<std::size_t> at;
  void operator()(std::uint8_t condition) {
    w.put({0x0f, condition, 0, 0, 0, 0});  // jcc
    at.push_back(w.bytes.size());
  }
  void here() {
    for (const auto from : at) {
      const auto offset = static_cast<std::uint32_t>(w.bytes.size() - from);
      std::memcpy(w.bytes.data() + from - 4, &offset, 4);
    }
  }
};

void pointer_immediate(Writer& w, const void* pointer) {
  const auto value = reinterpret_cast<std::uintptr_t>(pointer);
  w.immediate(static_cast<std::uint32_t>(value));
  w.immediate(static_cast<std::uint32_t>(value >> 32));
}

// See Jump. Whatever follows sees the cycles, and if that refuses, so does the hart.
void follow(Writer& w, const Jump& jump, Fails& fail) {
  std::array<std::size_t, 4> found{};
  for (unsigned i = 0; i < 4; ++i) {
    static_assert(offsetof(Results, remembered) == 0x70);
    w.put({0x81, 0x7e, static_cast<std::uint8_t>(0x70 + 4 * i)});  // cmp dword [rsi+112+i*4],imm32
    w.immediate(jump.address);
    if (i == 3 && jump.extra == 0) {
      fail(0x85);  // jne
    } else {
      w.put({0x74, 0});  // je
      found[i] = w.bytes.size();
    }
  }
  if (jump.extra != 0) {
    w.put({0x8b, 0x86});  // mov eax,[rsi+disp32]
    w.immediate(offsetof(Results, replaced));
    w.put({0x89, 0xc1, 0x83, 0xe1, 0x03, 0xc7, 0x44, 0x8e,
           0x70});  // mov ecx,eax; and ecx,3; mov dword [rsi+rcx*4+112],imm32
    w.immediate(jump.address);
    w.put({0xff, 0xc0, 0x89, 0x86});  // inc eax; mov [rsi+disp32],eax
    w.immediate(offsetof(Results, replaced));
    w.put({0x8b, 0x46, 0x14, 0x89, 0x86});  // mov eax,[rsi+20]; mov [rsi+disp32],eax
    w.immediate(offsetof(Results, jumped));
    w.put({0x83, 0x46, 0x10, jump.extra});  // add dword [rsi+16],imm8
  }
  for (const std::size_t from : found) {
    if (from != 0) w.bytes[from - 1] = static_cast<std::uint8_t>(w.bytes.size() - from);
  }
}

// The checks of a block's loads and stores, as Cpu::run_native makes them for a first block,
// which leave their host pointers. RAX, RCX and R8 are free between blocks.
void check_memory(Writer& w, const Block& to, Fails& fail) {
  for (unsigned i = 0; i < to.words; ++i) {
    const auto& access = to.accesses[i];
    if (access.word.base == kNone) {
      w.put({0x31, 0xc0});  // xor eax,eax
    } else {
      w.put({0x8b, 0x47, static_cast<std::uint8_t>(access.word.base * 4)});  // mov eax,[rdi+base]
    }
    if (access.word.index != kNone) {
      w.put({0x8b, 0x4f, static_cast<std::uint8_t>(access.word.index * 4)});  // mov ecx,[rdi+index]
      w.put({0xc1, 0xe1, access.word.shift, 0x01, 0xc8});                     // shl ecx,shift; add eax,ecx
    }
    if (access.word.index == kNone || access.word.offset != 0) {
      w.put({0x05});  // add eax,imm32
      w.immediate(access.word.offset);
    }
    w.put({0x2b, 0x46, 0x20});  // sub eax,[rsi+32]
    if (access.size > 1) {
      w.put({0xa8, static_cast<std::uint8_t>(access.size - 1)});  // test al,size-1
      fail(0x85);                                                 // jnz
    }
    if (access.count > 1) {
      // The last word must fit too, and all of them in one page.
      const auto more = static_cast<std::uint8_t>((access.count - 1) * 4);
      w.put({0x8d, 0x48, more, 0x3b, 0x4e, 0x24});  // lea ecx,[rax+more]; cmp ecx,[rsi+36]
      fail(0x83);                                   // jae
      w.put({0x31, 0xc1, 0x81, 0xe1, 0x00, 0xfc, 0xff, 0xff});  // xor ecx,eax; and ecx,~1023
      fail(0x85);                                               // jnz
    }
    w.put({0x3b, 0x46, 0x24});  // cmp eax,[rsi+36]
    fail(0x83);                 // jae
    if (access.store) {
      w.put({0x89, 0xc1, 0xc1, 0xe9, 0x0a});  // mov ecx,eax; shr ecx,10
      w.put({0x4c, 0x8b, 0x46, 0x30});        // mov r8,[rsi+48]
      w.put({0x4d, 0x8d, 0x04, 0x88});        // lea r8,[r8+rcx*4]
      w.put({0x4c, 0x3b, 0x46, 0x38});        // cmp r8,[rsi+56]
      fail(0x84);                             // je
    }
    w.put({0x48, 0x03, 0x46, 0x28});     // add rax,[rsi+40]
    w.put({0x48, 0x89, 0x42, slot_of(i)});  // mov [rdx+i*8],rax
  }
}

// Where a block with floating point goes if it has to be undone. The code for that is to begin
// where here() is given what this returns. It leaves `delta`, which matters only if the block
// before is one of two instructions and this one starts with a wide one that is not word
// aligned, and there is no link between those.
std::size_t set_undo(Writer& w) {
  w.put({0x48, 0x8d, 0x05, 0, 0, 0, 0});  // lea rax,[rip+disp32]
  const std::size_t from = w.bytes.size();
  w.put({0x48, 0x89, 0x86});  // mov [rsi+disp32],rax
  w.immediate(kUndo);
  return from;
}
void here(Writer& w, std::size_t from) {
  const auto offset = static_cast<std::uint32_t>(w.bytes.size() - from);
  std::memcpy(w.bytes.data() + from - 4, &offset, 4);
}

// What follows them, and the jump to the block, on this page or from another: its stores
// change their pages' versions.
void start(Writer& w, const Block& to) {
  if (to.literals) w.put({0xc6, 0x46, 0x59, 0x01});  // mov byte [rsi+89],1
  w.put({0x48, 0xb8});                               // mov rax,imm64
  pointer_immediate(w, &to);
  w.put({0x48, 0x89, 0x46, 0x68});  // mov [rsi+104],rax
  for (unsigned i = 0; i < to.words; ++i) {
    if (!to.accesses[i].store) continue;
    w.put({0x48, 0x8b, 0x42, slot_of(i)});            // mov rax,[rdx+i*8]
    w.put({0x48, 0x2b, 0x46, 0x28});               // sub rax,[rsi+40]
    w.put({0x48, 0xc1, 0xe8, 0x0a});               // shr rax,10
    w.put({0x48, 0x8b, 0x4e, 0x30, 0xff, 0x04, 0x81});  // mov rcx,[rsi+48]; inc dword [rcx+rax*4]
  }
  w.put({0x48, 0xb8});  // mov rax,imm64
  pointer_immediate(w, reinterpret_cast<const void*>(to.code));
  w.put({0xff, 0xe0});  // jmp rax
}

// Looks for the block at the target in EAX. R9D has the cycles that the block being left adds,
// R10D its instructions, and R11D its loads and stores, then what the pipeline adds, which is
// in the cycles, whether it branched, and kJumped for a jump that may be a remembered one. If
// there is none, returns as the block would.
constexpr std::uint32_t kJumped = 1U << 24;
void dispatch(Writer& w, const Block& from, bool taken, int delta, bool jumped) {
  w.put({0x41, 0xb9});  // mov r9d,imm32
  w.immediate(from.cycles + (taken ? from.taken_extra : 0U) + static_cast<std::uint32_t>(delta));
  w.put({0x41, 0xba});  // mov r10d,imm32
  w.immediate(from.count);
  w.put({0x41, 0xbb});  // mov r11d,imm32
  w.immediate(from.words | std::uint32_t{static_cast<std::uint8_t>(delta)} << 8 |
              (taken ? 1U : 0U) << 16 | (jumped ? kJumped : 0U));
  w.put({0x89, 0xc1, 0xd1, 0xe9, 0x81, 0xe1});  // mov ecx,eax; shr ecx,1; and ecx,imm32
  w.immediate(Dispatch::kSlots - 1);
  w.put({0xc1, 0xe1, 0x04});              // shl ecx,4
  w.put({0x48, 0x03, 0x4e, 0x60});        // add rcx,[rsi+96]
  w.put({0x3b, 0x01, 0x75, 0x03});        // cmp eax,[rcx]; jne over
  w.put({0xff, 0x61, 0x08});              // jmp [rcx+8]
  w.put({0xb8, static_cast<std::uint8_t>(taken ? 1 : 0), 0, 0, 0, 0xc3});  // mov eax,taken; ret
}
static_assert(offsetof(Dispatch, slots) == 0);

// Puts the code where there is room, and the jump at `exit` of the block to it.
void add(Block& from, unsigned exit, const Writer& w, CodeMemory& memory) {
  // The added code goes wherever there is room, and the block's jump at `exit` to it.
  auto* code = reinterpret_cast<std::uint8_t*>(from.code);
  if (std::uint8_t* added = memory.allocate(w.bytes.size()); added != nullptr) {
    const auto offset = static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(added)) -
                        static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(code + exit + 4));
    if (offset == static_cast<std::int32_t>(offset) && memory.open(code)) {
      std::memcpy(added, w.bytes.data(), w.bytes.size());
      const auto jump = static_cast<std::int32_t>(offset);
      std::memcpy(code + exit, &jump, 4);
    }
  }
  // The CPU must not run the page's blocks if this fails, and cannot.
  if (!memory.seal()) std::abort();
}

// That the block does not take SP outside its limits.
void check_stack(Writer& w, const Block& block, Fails& fail) {
  if (!block.moves_sp) return;
  if (!block.for_rv32) {
    w.put({0x8b, 0x47, 13 * 4, 0x05});  // mov eax,[rdi+52]; add eax,imm32
    w.immediate(static_cast<std::uint32_t>(block.sp_lowest));
    w.put({0x3b, 0x86});  // cmp eax,[rsi+disp32]
    w.immediate(offsetof(Results, stack_limit));
    fail(0x82);  // jb
    return;
  }
  for (const std::int32_t by : {block.sp_lowest, block.sp_highest}) {
    w.put({0x8b, 0x47, 2 * 4, 0x05});  // mov eax,[rdi+8]; add eax,imm32
    w.immediate(static_cast<std::uint32_t>(by));
    w.put({0x2b, 0x86});  // sub eax,[rsi+disp32]
    w.immediate(offsetof(Results, stack_limit));
    w.put({0x3b, 0x86});  // cmp eax,[rsi+disp32]
    w.immediate(offsetof(Results, stack_span));
    fail(0x87);  // ja
  }
}
}  // namespace

// The code added to `from` checks that `to` may run, as Cpu::run_native
// does for a first block, before it changes anything. If not, it returns
// as the unlinked block would.
void link(Block& from, unsigned exit, bool taken, const Block& to, int delta, CodeMemory& memory,
          const Jump* jump) {
  Writer w;
  Fails fail{w, {}};
  if (jump != nullptr) follow(w, *jump, fail);
  const std::uint32_t edge =
      from.cycles + (taken ? from.taken_extra : 0U) + static_cast<std::uint32_t>(delta);
  w.put({0x8b, 0x46, 0x10, 0x05});  // mov eax,[rsi+16]; add eax,imm32
  w.immediate(edge + to.cycles);
  w.put({0x3b, 0x46, 0x0c});  // cmp eax,[rsi+12]
  fail(0x8f);                 // jg
  if (to.literals) {
    w.put({0x80, 0x7e, 0x58, 0x00});  // cmp byte [rsi+88],0
    fail(0x84);                       // je
  }
  if (to.fp) {
    w.put({0x80, 0x7e, 0x48, 0x00});  // cmp byte [rsi+72],0
    fail(0x84);                       // je
  }
  check_stack(w, to, fail);
  check_memory(w, to, fail);
  std::size_t undo = 0;
  if (to.fp) {
    undo = set_undo(w);
  }
  w.put({0x81, 0x46, 0x10});  // add dword [rsi+16],imm32
  w.immediate(edge);
  w.put({0x81, 0x46, 0x14});  // add dword [rsi+20],imm32
  w.immediate(from.count);
  if (from.words != 0) {
    w.put({0x81, 0x46, 0x18});  // add dword [rsi+24],imm32
    w.immediate(from.words);
  }
  w.put({0xc6, 0x46, 0x1d, static_cast<std::uint8_t>(delta)});  // mov byte [rsi+29],delta
  start(w, to);
  if (to.fp) {
    here(w, undo);
    w.put({0xf3, 0x0f, 0x1e, 0xfa, 0x81, 0x6e, 0x10});  // endbr64; sub dword [rsi+16],imm32
    w.immediate(edge);
    w.put({0x81, 0x6e, 0x14});  // sub dword [rsi+20],imm32
    w.immediate(from.count);
    w.put({0x81, 0x6e, 0x18});  // sub dword [rsi+24],imm32
    w.immediate(from.words);
    w.put({0x48, 0xb8});  // mov rax,imm64
    pointer_immediate(w, static_cast<const Block*>(&from));
    w.put({0x48, 0x89, 0x46, 0x68});  // mov [rsi+104],rax
  }
  fail.here();
  w.put({0xb8, static_cast<std::uint8_t>(taken ? 1 : 0), 0, 0, 0, 0xc3});  // mov eax,taken; ret
  add(from, exit, w, memory);
}

void link_far(Block& from, unsigned exit, bool taken, std::uint32_t target, int delta,
              CodeMemory& memory, const Jump* jump) {
  Writer w;
  Fails fail{w, {}};
  if (jump != nullptr) follow(w, *jump, fail);
  w.put({0xb8});  // mov eax,imm32
  w.immediate(target);
  dispatch(w, from, taken, delta, jump != nullptr);
  if (jump != nullptr) {
    fail.here();
    w.put({0xb8, static_cast<std::uint8_t>(taken ? 1 : 0), 0, 0, 0, 0xc3});  // mov eax,taken; ret
  }
  add(from, exit, w, memory);
}

// The block's checks, with what the block before it adds in registers: see dispatch().
void enter(Block& block, const Origin& origin, CodeMemory& memory) {
  Writer w;
  Fails fail{w, {}};
  w.put({0xf3, 0x0f, 0x1e, 0xfa});  // endbr64
  w.put({0x49, 0xb8});              // mov r8,imm64
  pointer_immediate(w, origin.current_version);
  if (origin.version_at != nullptr) {
    w.put({0x48, 0xb9});  // mov rcx,imm64
    pointer_immediate(w, origin.version_at);
    w.put({0x8b, 0x09, 0x41, 0x3b, 0x08});  // mov ecx,[rcx]; cmp ecx,[r8]
  } else {
    w.put({0x41, 0x81, 0x38});  // cmp dword [r8],imm32
    w.immediate(origin.version);
  }
  fail(0x85);                                                                // jne
  if (block.lone_jump) {
    w.put({0x41, 0xf7, 0xc3});  // test r11d,imm32
    w.immediate(kJumped);
    fail(0x85);  // jne
  }
  if (block.entry_extra != 0) w.put({0x41, 0x83, 0xc1, block.entry_extra});  // add r9d,imm8
  w.put({0x4c, 0x89, 0x46, 0x38});        // mov [rsi+56],r8
  w.put({0x8b, 0x46, 0x10, 0x44, 0x01, 0xc8, 0x05});  // mov eax,[rsi+16]; add eax,r9d; add eax,imm32
  w.immediate(block.cycles);
  w.put({0x3b, 0x46, 0x0c});  // cmp eax,[rsi+12]
  fail(0x8f);                 // jg
  // In the window that the literals' check was for, for the blocks linked to this one too.
  w.put({0x81, 0x7e, 0x5c});  // cmp dword [rsi+92],imm32
  w.immediate(origin.window);
  fail(0x85);  // jne
  if (block.literals) {
    w.put({0x80, 0x7e, 0x58, 0x00});  // cmp byte [rsi+88],0
    fail(0x84);                       // je
  }
  std::size_t undo = 0;
  if (block.fp) {
    w.put({0x80, 0x7e, 0x48, 0x00});  // cmp byte [rsi+72],0
    fail(0x84);                       // je
  }
  if (block.for_rv32) check_stack(w, block, fail);
  check_memory(w, block, fail);
  if (block.fp) {
    w.put({0x48, 0x8b, 0x46, 0x68, 0x48, 0x89, 0x86});  // mov rax,[rsi+104]; mov [rsi+disp32],rax
    w.immediate(kLastBefore);
    for (unsigned i = 0; i < 3; ++i) {
      w.put({0x44, 0x89, static_cast<std::uint8_t>(0x8e + 8 * i)});  // mov [rsi+disp32],r9d+i
      w.immediate(kEdgeBefore + 4 * i);
    }
    undo = set_undo(w);
  }
  w.put({0x44, 0x01, 0x4e, 0x10});              // add [rsi+16],r9d
  w.put({0x44, 0x01, 0x56, 0x14});              // add [rsi+20],r10d
  w.put({0x41, 0x0f, 0xb6, 0xc3, 0x01, 0x46, 0x18});  // movzx eax,r11b; add [rsi+24],eax
  w.put({0x44, 0x89, 0xd8, 0xc1, 0xe8, 0x08, 0x88, 0x46, 0x1d});  // mov eax,r11d; shr eax,8; mov [rsi+29],al
  start(w, block);
  if (block.fp) {
    here(w, undo);
    w.put({0xf3, 0x0f, 0x1e, 0xfa});  // endbr64
    for (unsigned i = 0; i < 3; ++i) {
      w.put({0x44, 0x8b, static_cast<std::uint8_t>(0x8e + 8 * i)});  // mov r9d+i,[rsi+disp32]
      w.immediate(kEdgeBefore + 4 * i);
    }
    w.put({0x44, 0x29, 0x4e, 0x10, 0x44, 0x29, 0x56, 0x14});  // sub [rsi+16],r9d; sub [rsi+20],r10d
    w.put({0x41, 0x0f, 0xb6, 0xc3, 0x29, 0x46, 0x18});        // movzx eax,r11b; sub [rsi+24],eax
    w.put({0x48, 0x8b, 0x86});                                // mov rax,[rsi+disp32]
    w.immediate(kLastBefore);
    w.put({0x48, 0x89, 0x46, 0x68});  // mov [rsi+104],rax
  }
  fail.here();
  w.put({0x44, 0x89, 0xd8, 0xc1, 0xe8, 0x10, 0xc3});  // mov eax,r11d; shr eax,16; ret
  std::uint8_t* const code = memory.allocate(w.bytes.size());
  if (code != nullptr) {
    std::memcpy(code, w.bytes.data(), w.bytes.size());
    block.entry = code;
  }
  // The CPU must not run the page's blocks if this fails, and cannot.
  if (!memory.seal()) std::abort();
}

std::uint8_t* CodeMemory::allocate(std::size_t size) {
  if (size > kChunk) return nullptr;
  if (chunks_.empty() || chunks_.back().used + size > kChunk) {
    auto* base = static_cast<std::uint8_t*>(map_code());
    if (base == nullptr) return nullptr;
    chunks_.push_back({base, 0, true});
  }
  Chunk& chunk = chunks_.back();
  if (!chunk.writable && !protect_code(chunk.base, false)) return nullptr;
  chunk.writable = true;
  std::uint8_t* room = chunk.base + chunk.used;
  chunk.used += size;
  return room;
}

bool CodeMemory::open(const std::uint8_t* code) {
  for (Chunk& chunk : chunks_) {
    if (code < chunk.base || code >= chunk.base + kChunk) continue;
    if (!chunk.writable && !protect_code(chunk.base, false)) return false;
    chunk.writable = true;
    return true;
  }
  return false;
}

bool CodeMemory::seal() {
  bool ok = true;
  for (Chunk& chunk : chunks_) {
    if (!chunk.writable) continue;
    if (protect_code(chunk.base, true)) {
      chunk.writable = false;
    } else {
      ok = false;
    }
  }
  return ok;
}

bool CodeMemory::sealed() const {
  return std::none_of(chunks_.begin(), chunks_.end(), [](const Chunk& c) { return c.writable; });
}

void CodeMemory::clear() {
  for (const Chunk& chunk : chunks_) unmap_code(chunk.base);
  chunks_.clear();
}
}  // namespace fluffy::dbt
