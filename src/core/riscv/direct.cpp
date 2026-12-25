// SPDX-License-Identifier: Apache-2.0
//
// Runs decoded instructions from plain memory. Hart::advance() does the same over the bus, one
// access at a time, and is the reference: tests/riscv_direct_test.cpp compares the two. What is
// rare or needs the system, such as traps, writes of CSRs, atomics and devices, is left to it.
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

#include "core/riscv/hart.hpp"

namespace fluffy::riscv {
namespace {

constexpr std::uint32_t kPage = DirectWindow::kPageSize;

std::int32_t as_signed(std::uint32_t value) { return static_cast<std::int32_t>(value); }
std::uint32_t as_unsigned(std::int32_t value) { return static_cast<std::uint32_t>(value); }

std::uint32_t read(const std::uint8_t* from, std::uint32_t size) {
  std::uint32_t value = 0;
  for (std::uint32_t i = 0; i < size; ++i) value |= std::uint32_t{from[i]} << (8 * i);
  return value;
}

// Uses the memory in cycle `t`, unless another master still does.
[[gnu::always_inline]] inline bool use(const DirectWindow& window, std::uint32_t offset, Cycle t) {
  Arbiter& arbiter = window.arbiter(offset);
  if (arbiter.free_at > t) return false;
  arbiter.last_granted = window.port;
  return true;
}

}  // namespace

void Hart::use_direct_memory(DirectMemory* memory) {
  direct_ = memory;
  map_changed();
}

void Hart::map_changed() {
  windows_.fill({});
  for (const auto& page : pages_) {
    if (!page) continue;
    page->base = 1;
#ifdef FLUFFY_DBT
    page->native.reset();
    native_last_ = nullptr;
#endif
  }
  page_ = nullptr;
}

const DirectWindow* Hart::window(Addr addr) {
  for (const DirectWindow& w : windows_) {
    if (addr - w.base < w.size) return w.data != nullptr ? &w : nullptr;
  }
  const DirectWindow found = permitted(direct_->window(addr), addr);
  if (found.size == 0) return nullptr;
  DirectWindow& slot = windows_[next_window_++ % windows_.size()];
  slot = found;
  return found.data != nullptr ? &slot : nullptr;
}

// The decoded page that holds `pc`, up to date, or null if its memory has no window.
Hart::CodePage* Hart::turn_page(Addr pc) {
  const Addr base = pc / kPage * kPage;
  if (pages_.empty()) pages_.resize(kPages);
  auto& slot = pages_[slot_of(base)];
  if (slot != nullptr && slot->base == base) {
    if (slot->version != *slot->current) {
      refresh(*slot);
    }
    return page_ = slot.get();
  }
  const DirectWindow found = permitted(direct_->window(pc), pc);
  if (found.data == nullptr || !found.executable) return page_ = nullptr;
  if (slot == nullptr) slot = std::make_unique<CodePage>();
  const std::uint32_t offset = base - found.base;
  slot->base = base;
  slot->bytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(kPage, found.size - offset));
  slot->data = found.data + offset;
  slot->current = &found.versions[offset / kPage];
  slot->version = *slot->current;
  slot->cost = Cycle{1} + found.wait_states;
  slot->window = found;
  slot->ops.fill({});
  std::memcpy(slot->code.data(), slot->data, slot->bytes);
#ifdef FLUFFY_DBT
  slot->native.reset();
  native_last_ = nullptr;
  if (found.bank_mask == 0) {
    if (dispatch_ == nullptr) dispatch_ = std::make_unique<dbt::Dispatch>();
    slot->native = std::make_unique<NativePage>(
        NativePage::Code{slot->data, slot->bytes, base, config_.extensions, slot->cost, timing_},
        dbt::Origin{.dispatch = dispatch_.get(),
                    .current_version = slot->current,
                    .window = found.base,
                    .version_at = &slot->version});
  }
#endif
  return page_ = slot.get();
}

void Hart::forget(CodePage& page, std::uint32_t begin, std::uint32_t end) {
  std::memcpy(page.code.data() + begin, page.data + begin, end - begin);
  // The instruction before may go on into the first halfword.
  for (std::uint32_t i = begin / 2 - (begin >= 2 ? 1 : 0); i <= (end - 1) / 2; ++i)
    page.ops[i] = {};
#ifdef FLUFFY_DBT
  if (page.native && page.native->changed(begin, end)) native_last_ = nullptr;
#endif
}

void Hart::refresh(CodePage& page) {
  constexpr std::uint32_t kStep = 32;
  for (std::uint32_t at = 0; at < page.bytes; at += kStep) {
    const std::uint32_t size = std::min(kStep, page.bytes - at);
    if (std::memcmp(page.code.data() + at, page.data + at, size) == 0) continue;
    std::uint32_t begin = at;
    std::uint32_t end = at + size;
    while (page.code[begin] == page.data[begin]) ++begin;
    while (page.code[end - 1] == page.data[end - 1]) --end;
    forget(page, begin, end);
  }
  page.version = *page.current;
}

bool Hart::wanted(Addr pc) const {
  return std::find(breakpoints_.begin(), breakpoints_.end(), pc) != breakpoints_.end() ||
         std::any_of(code_hooks_.begin(), code_hooks_.end(),
                     [pc](const HookRange& h) { return pc >= h.begin && pc < h.end; });
}

bool Hart::run_direct(Cycle now, Cycle horizon, Action& action) {
  if (direct_ == nullptr || watched_by_csrs() || stepping_ || trace_ || reservation_ ||
      !watchpoints_.empty() || interrupted() || outside_stack(x_[kSp])) {
    return false;
  }
  const bool checked = !breakpoints_.empty() || !code_hooks_.empty();
  if (timing_.pipeline) {
    return checked ? run_decoded<true, true>(now, horizon, action)
                   : run_decoded<false, true>(now, horizon, action);
  }
  return checked ? run_decoded<true, false>(now, horizon, action)
                 : run_decoded<false, false>(now, horizon, action);
}

#ifdef FLUFFY_DBT
template <bool Pipelined>
bool Hart::run_native(const Translated& block, Cycle horizon, Cycle& t, Addr& pc, Addr& last,
                      std::uint64_t& count) {
  Cycle start = t;
  if constexpr (Pipelined) {
    // An earlier result may still delay it. Only how it was reached can otherwise.
    if (pipeline_.late_until() > t) return false;
    if (block.lone_jump && pipeline_.after_remembered()) return false;
    start += pipeline_.stall(timing_, block.ops.front(), pc, t).cycles();
  }
  if (start + block.cycles >= horizon) return false;
  // The bus finds which instruction takes sp outside its bounds.
  if (block.moves_sp && (outside_stack(x_[kSp] + static_cast<std::uint32_t>(block.sp_lowest)) ||
                         outside_stack(x_[kSp] + static_cast<std::uint32_t>(block.sp_highest))))
    return false;
  Arbiter& code = page_->window.arbiters[0];
  if (code.free_at > t) return false;

  const DirectWindow* w =
      window(block.words != 0 ? block.accesses[0].word.address(x_.data()) : native_near_);
  const bool usable =
      w != nullptr && w->wait_states == 0 && w->bank_mask == 0 && w->arbiters[0].free_at <= t;
  std::array<std::uint8_t*, dbt::Block::kAccesses> host;
  std::array<std::uint32_t, dbt::Block::kAccesses> offsets;
  if (block.words != 0) {
    bool ok = usable && (w->readable || !block.loads) && (w->writable || !block.stores);
    bool elsewhere = !ok;
    unsigned refused = 0;
    for (unsigned i = 0; ok && i < block.words; ++i) {
      const auto& access = block.accesses[i];
      const Addr addr = access.word.address(x_.data());
      const std::uint32_t offset = addr - w->base;
      ok = std::uint64_t{offset} + access.size <= w->size;
      elsewhere = !ok;
      refused = i;
      // What changes the page being run is for the interpreter, which looks at what it was.
      ok = ok && addr % access.size == 0 &&
           !(access.store && &w->versions[offset / kPage] == page_->current);
      offsets[i] = offset;
      host[i] = w->data + offset;
    }
    if (!ok) {
      if (elsewhere && ++block.refused == dbt::Block::kRefusals)
        page_->native->split(block, refused);
      return false;
    }
    block.refused = 0;
    native_near_ = block.accesses[0].word.address(x_.data());
  }

  dbt::Results results{0, 0, 0};
  results.budget = static_cast<std::int32_t>(std::min<Cycle>(horizon - start - 1, 1U << 30));
  if (usable && w->readable && w->writable && w->size >= 4) {
    results.base = w->base;
    results.limit = static_cast<std::uint32_t>(std::min<std::uint64_t>(w->size, ~0U)) - 3;
    results.data = w->data;
    results.versions = w->versions;
  }
  results.code_version = page_->current;
  results.code_base = page_->window.base;
  results.dispatch = dispatch_.get();
  results.stack_limit = stack_lowest_;
  results.stack_span = stack_span_;
  if constexpr (Pipelined) {
    results.remembered = pipeline_.remembered();
    results.replaced = pipeline_.replaced();
    results.jumped = ~0U;
  }
  for (unsigned i = 0; i < block.words; ++i) {
    if (block.accesses[i].store) ++w->versions[offsets[i] / kPage];
  }
  const bool taken = block.run(x_.data(), results, host.data());
  code.last_granted = page_->window.port;

  const Translated* end = &block;
  if (results.count != 0) {
    // Linked blocks ran, and this is the last.
    end = static_cast<const Translated*>(results.last);
    page_ = pages_[slot_of(end->address)].get();
  }
  start += static_cast<Cycle>(results.cycles);  // With none, a jump that was followed can count.
  const std::uint32_t words = results.words + end->words;
  if (words != 0) w->arbiters[0].last_granted = w->port;
  count += results.count + end->count;
  translated_ += results.count + end->count;
  translated_words_ += words;
  t = start + end->cycles;
  last = end->address + end->last_offset;
  const Op& op = end->ops.back();
  pc = end->address + end->bytes;
  if (end->indirect) {
    pc = results.target;
  } else if (taken) {
    pc += end->displacement;
  }
  if constexpr (Pipelined) {
    for (const auto& late : end->pending) pipeline_.produce(late.reg, t, late.data, late.address);
    std::uint8_t came = Pipeline::kStraight;
    pipeline_.followed(came);
    if (results.replaced != pipeline_.replaced())
      pipeline_.remember(results.remembered, results.replaced);
    if (results.jumped == results.count) {
      // Its last jump took the cycle, which is in the sum and delays nothing that is late, and
      // then the block there refused.
      came = Pipeline::kLanded;
    } else if (end->ends_in_flow) {
      t += pipeline_.flow(timing_, op, last, pc, came);
    }
    pipeline_.followed(came);
  }
  native_last_ = end;
  native_taken_ = taken;
  return true;
}
#endif

// `Checked` looks for breakpoints and code hooks, and `Pipelined` is for a hart with a pipeline.
//
// Nothing outside the hart changes before `horizon`, and nothing here changes what interrupts
// it takes, so those are checked once, before. The bus would grant each access in the same
// cycle as here if the memory is free then, and if the access ends before the last cycle below
// the horizon: see DirectWindow.
template <bool Checked, bool Pipelined>
bool Hart::run_decoded(Cycle now, Cycle horizon, Action& action) {
  // The instruction that reaches a limit is run over the bus, which then stops.
  const std::uint64_t most = limit_left_ == kNever ? kNever : limit_left_ - 1;
  const Addr misaligned = has(kC) ? 1 : 3;
  std::uint64_t count = 0;
  Cycle t = now;
  Addr pc = pc_;
  Addr last = instruction_pc_;
  if ((pc & misaligned) != 0) return false;
  CodePage* page = page_;
#ifdef FLUFFY_DBT
  native_last_ = nullptr;  // What ran since may have changed the course.
#endif
  if (page != nullptr && page->version != *page->current) page = nullptr;
  auto& x = x_;

  // Leaves with the hart between instructions, `count` of them later.
  const auto leave = [&] {
    if (count == 0) return;
    pc_ = pc;
    at_ = t;
    instruction_pc_ = last;
    retired_ += count;
    if (limit_left_ != kNever) limit_left_ -= count;
    resume_at_.reset();
    hooks_ran_ = false;
  };

  for (;;) {
    if (count == most) break;
    if constexpr (Checked) {
      if (wanted(pc)) break;
    }
    if (page == nullptr || pc - page->base >= page->bytes) [[unlikely]] {
      page = turn_page(pc);
      if (page == nullptr) break;
    }
    const std::uint32_t at = pc - page->base;
#ifdef FLUFFY_DBT
    if constexpr (!Checked) {
      if (page->native != nullptr && most == kNever) {
        const Translated* const block = page->native->lookup(at / 2);
        if (block != nullptr) {
          // Generated code can go from the one before to this, now that both are known.
          if (native_last_ != nullptr) {
            CodePage& before = *pages_[slot_of(native_last_->address)];
            // By its address after an indirect jump, or from another page.
            if (native_last_->indirect || (native_taken_ && &before != page)) {
              dispatch_->set(block->address, block->entry);
            }
            before.native->link(*native_last_, native_taken_, *block);
            native_last_ = nullptr;
          }
          page_ = page;
          if (run_native<Pipelined>(*block, horizon, t, pc, last, count)) {
            page = page_;
            continue;
          }
        }
      }
      native_last_ = nullptr;
    }
#endif
    Op& op = page->ops[at / 2];
    if (op.kind <= OpKind::Slow) [[unlikely]] {
      if (op.kind == OpKind::Slow) break;
      // One that goes on past the page, or the memory, stays Slow.
      const std::uint32_t have = std::min<std::uint32_t>(page->bytes - at, 4);
      op = decode(have < 2 ? 0 : read(page->data + at, have), config_.extensions);
      if (op.length > have) op.kind = OpKind::Slow;
      if (op.kind == OpKind::Slow) break;
      op.extra = Pipelined ? extra_cycles(timing_, op) : 0;
    }
    // One that may take sp outside its bounds is run over the bus.
    if (stack_span_ != ~0U && writes(op, kSp)) [[unlikely]] break;
    // When the fetch and any wait end, and the instruction acts.
    const Cycle ready =
        Pipelined ? t + op.fetches * (page->cost - 1) +
                        pipeline_.stall(timing_, op, pc, t + op.fetches * (page->cost - 1)).cycles()
                  : t + op.fetches * page->cost;
    if (ready >= horizon) break;
    // Another master may use the memory in the last cycle, and then the bus chooses.
    if (Pipelined && t + 1 >= horizon) break;
    if (!use(page->window, pc - page->window.base, t)) break;
    if (op.fetches == 2 && !use(page->window, pc + 2 - page->window.base, t)) break;

    const std::uint32_t a = x[op.rs1];
    const std::uint32_t b = x[op.rs2];
    Addr next = pc + op.length;
    Cycle done = ready + (Pipelined ? 1 : 0);
    std::uint8_t came = Pipeline::kStraight;

    // Both leave the loop if the address is misaligned, or the PMP forbids an access that is not
    // direct, before anything has happened. Without
    // direct memory at the address, or time for the access before the horizon, the
    // instruction goes on over the bus from its access.
    const auto access = [&](Addr addr, std::uint32_t size, bool write,
                            const DirectWindow*& w) -> bool {
      w = window(addr);
      if (w == nullptr || !(write ? w->writable : w->readable)) return false;
      const std::uint32_t offset = addr - w->base;
      const Cycle end = ready + 1 + w->wait_states;
      if (std::uint64_t{offset} + size > w->size || end >= horizon) return false;
      if (!use(*w, offset, ready)) return false;
      done = end;
      return true;
    };
    const auto request = [&](const MemoryOp& memory) {
      leave();
      pc_ = instruction_pc_ = pc;
      length_ = op.length;
      memory_ = memory;
      phase_ = Phase::Waiting;
      at_ = ready;
      if constexpr (Pipelined) {
        op_ = op;
        begun_ = true;
        extra_ = 0;
      }
      action = Action::access(ready, next_request());
      return true;
    };

#define FLUFFY_LOAD(type)                                                                  \
  {                                                                                        \
    const Addr addr = a + op.imm;                                                          \
    if (addr % sizeof(type) != 0) goto out;                                                \
    const DirectWindow* w = nullptr;                                                       \
    if (!access(addr, sizeof(type), false, w)) {                                           \
      if (pmp_applies() && !pmp_allows(addr, kPmpRead)) goto out;                          \
      return request({.kind = MemoryOp::Kind::Load,                                        \
                      .rd = op.rd,                                                         \
                      .addr = addr,                                                        \
                      .bytes = sizeof(type),                                               \
                      .sign = std::numeric_limits<type>::is_signed || sizeof(type) == 4}); \
    }                                                                                      \
    type value;                                                                            \
    std::memcpy(&value, w->data + (addr - w->base), sizeof value);                         \
    x[op.rd] = static_cast<std::uint32_t>(value);                                          \
    if constexpr (Pipelined) {                                                             \
      pipeline_.produce(op.rd, done, timing_.load_to_data, timing_.load_to_address);       \
    }                                                                                      \
    break;                                                                                 \
  }
#define FLUFFY_STORE(type)                                                                   \
  {                                                                                          \
    const Addr addr = a + op.imm;                                                            \
    if (addr % sizeof(type) != 0) goto out;                                                  \
    const DirectWindow* w = nullptr;                                                         \
    if (!access(addr, sizeof(type), true, w)) {                                              \
      if (pmp_applies() && !pmp_allows(addr, kPmpWrite)) goto out;                           \
      return request(                                                                        \
          {.kind = MemoryOp::Kind::Store, .addr = addr, .bytes = sizeof(type), .store = b}); \
    }                                                                                        \
    const auto value = static_cast<type>(b);                                                 \
    const std::uint32_t offset = addr - w->base;                                             \
    std::memcpy(w->data + offset, &value, sizeof value);                                     \
    std::uint32_t& version = w->versions[offset / kPage];                                    \
    ++version;                                                                               \
    if (&version == page->current) [[unlikely]] {                                            \
      /* Data beside the code being run: forget only what could hold these bytes. */         \
      page->version = version;                                                               \
      const auto changed = static_cast<std::uint32_t>(w->data + offset - page->data);        \
      const Op self = op;                                                                    \
      forget(*page, changed, changed + std::uint32_t{sizeof(type)});                         \
      last = pc;                                                                             \
      pc += self.length;                                                                     \
      t = done;                                                                              \
      ++count;                                                                               \
      if constexpr (Pipelined) pipeline_.followed(came);                                     \
      continue;                                                                              \
    }                                                                                        \
    break;                                                                                   \
  }

    switch (op.kind) {
      case OpKind::NotDecoded:
      case OpKind::Slow:
        goto out;
      case OpKind::Lui:
        x[op.rd] = op.imm;
        break;
      case OpKind::Auipc:
        x[op.rd] = pc + op.imm;
        break;
      case OpKind::Jal:
      case OpKind::Jalr: {
        const Addr target = op.kind == OpKind::Jal ? pc + op.imm : (a + op.imm) & ~1U;
        if ((target & misaligned) != 0) goto out;
        x[op.rd] = next;
        next = target;
        if constexpr (Pipelined) done += pipeline_.flow(timing_, op, pc, next, came);
        break;
      }
#define FLUFFY_BRANCH(name, condition)                     \
  case OpKind::name:                                       \
    if (condition) {                                       \
      next = pc + op.imm;                                  \
      if ((next & misaligned) != 0) [[unlikely]]           \
        goto out;                                          \
    }                                                      \
    if constexpr (Pipelined) {                             \
      done += pipeline_.flow(timing_, op, pc, next, came); \
    }                                                      \
    break;
        FLUFFY_BRANCH(Beq, a == b)
        FLUFFY_BRANCH(Bne, a != b)
        FLUFFY_BRANCH(Blt, as_signed(a) < as_signed(b))
        FLUFFY_BRANCH(Bge, as_signed(a) >= as_signed(b))
        FLUFFY_BRANCH(Bltu, a < b)
        FLUFFY_BRANCH(Bgeu, a >= b)
#undef FLUFFY_BRANCH
      case OpKind::Lb:
        FLUFFY_LOAD(std::int8_t)
      case OpKind::Lh:
        FLUFFY_LOAD(std::int16_t)
      case OpKind::Lw:
        FLUFFY_LOAD(std::uint32_t)
      case OpKind::Lbu:
        FLUFFY_LOAD(std::uint8_t)
      case OpKind::Lhu:
        FLUFFY_LOAD(std::uint16_t)
      case OpKind::Sb:
        FLUFFY_STORE(std::uint8_t)
      case OpKind::Sh:
        FLUFFY_STORE(std::uint16_t)
      case OpKind::Sw:
        FLUFFY_STORE(std::uint32_t)
      case OpKind::Addi:
        x[op.rd] = a + op.imm;
        break;
      case OpKind::Slti:
        x[op.rd] = as_signed(a) < as_signed(op.imm);
        break;
      case OpKind::Sltiu:
        x[op.rd] = a < op.imm;
        break;
      case OpKind::Xori:
        x[op.rd] = a ^ op.imm;
        break;
      case OpKind::Ori:
        x[op.rd] = a | op.imm;
        break;
      case OpKind::Andi:
        x[op.rd] = a & op.imm;
        break;
      case OpKind::Slli:
        x[op.rd] = a << op.imm;
        break;
      case OpKind::Srli:
        x[op.rd] = a >> op.imm;
        break;
      case OpKind::Srai:
        x[op.rd] = as_unsigned(as_signed(a) >> op.imm);
        break;
      case OpKind::Add:
        x[op.rd] = a + b;
        break;
      case OpKind::Sub:
        x[op.rd] = a - b;
        break;
      case OpKind::Sll:
        x[op.rd] = a << (b & 31);
        break;
      case OpKind::Slt:
        x[op.rd] = as_signed(a) < as_signed(b);
        break;
      case OpKind::Sltu:
        x[op.rd] = a < b;
        break;
      case OpKind::Xor:
        x[op.rd] = a ^ b;
        break;
      case OpKind::Srl:
        x[op.rd] = a >> (b & 31);
        break;
      case OpKind::Sra:
        x[op.rd] = as_unsigned(as_signed(a) >> (b & 31));
        break;
      case OpKind::Or:
        x[op.rd] = a | b;
        break;
      case OpKind::And:
        x[op.rd] = a & b;
        break;
      case OpKind::Mul:
        x[op.rd] = a * b;
        if constexpr (Pipelined) pipeline_.produce(op.rd, done, 0, timing_.late_to_address);
        break;
      case OpKind::Mulh:
        x[op.rd] = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(std::int64_t{as_signed(a)} * as_signed(b)) >> 32);
        break;
      case OpKind::Mulhsu:
        x[op.rd] = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(std::int64_t{as_signed(a)} * std::int64_t{b}) >> 32);
        break;
      case OpKind::Mulhu:
        x[op.rd] = static_cast<std::uint32_t>(std::uint64_t{a} * b >> 32);
        break;
      case OpKind::Div:
        x[op.rd] = b == 0     ? ~0U
                   : b == ~0U ? 0U - a  // Also for the one that overflows.
                              : as_unsigned(as_signed(a) / as_signed(b));
        break;
      case OpKind::Divu:
        x[op.rd] = b == 0 ? ~0U : a / b;
        break;
      case OpKind::Rem:
        x[op.rd] = b == 0 ? a : b == ~0U ? 0 : as_unsigned(as_signed(a) % as_signed(b));
        break;
      case OpKind::Remu:
        x[op.rd] = b == 0 ? a : a % b;
        break;
      case OpKind::Fence:  // Accesses complete in order, and code that changes is seen at once.
        if constexpr (Pipelined) {
          came = Pipeline::kLanded;
          ++uncounted_;
        }
        break;
      case OpKind::ReadCsr: {  // Machine mode, which is all that runs here, may read each.
        const auto value = read_csr_after(count, op.imm, ready);
        if (!value) goto out;
        x[op.rd] = *value;
        if constexpr (Pipelined)
          pipeline_.produce(op.rd, done + op.extra, 0, timing_.late_to_address);
        break;
      }
    }
#undef FLUFFY_LOAD
#undef FLUFFY_STORE
    x[0] = 0;
    if constexpr (Pipelined) {
      if (op.extra != 0) [[unlikely]]
        done += op.extra;
      pipeline_.followed(came);
    }
    last = pc;
    pc = next;
    t = done;
    ++count;
  }
out:
  leave();
  if (t == now) return false;
  action = Action::yield(std::min(t, horizon));
  return true;
}

}  // namespace fluffy::riscv
