// SPDX-License-Identifier: Apache-2.0
// Finds firmware that does not maintain a Cortex-M7's caches around another bus master, or around
// code that it writes.
// Memory always has the latest here, so such firmware works, but on the chip it can get old data.
//
// This is apart from m7::DataCache, which has the lines that are in the cache in time. Here a line
// that was cached stays so until it is maintained: which one makes room for another differs from
// run to run on the chip, so firmware cannot rely on a line having gone.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/bus.hpp"
#include "core/m7_cache.hpp"

namespace fluffy::m7 {

struct StaleData {
  enum class Kind : std::uint8_t {
    CoreReads,   // The core reads what another master wrote after the core cached the line.
    OtherReads,  // Another master reads what the core wrote and has not cleaned.
    BothWrote,   // Both wrote to a line, so one can undo what the other wrote.
    Dropped,     // Someone reads what the core wrote, but then invalidated and did not clean.
    OldCode,     // The core runs what was written after the instruction cache had the line.
    NewCode,     // The core runs what it wrote and has not cleaned from the data cache.
  };
  Kind kind;
  Addr addr;       // The first byte that is concerned.
  Addr pc;         // The instruction that read, or the last one that wrote. For code the latter,
                   // or 0 if that was another master.
  std::string by;  // The other master, or empty if it had no part in this.
};

class StaleLines {
 public:
  using Report = std::function<void(const StaleData&)>;

  // For a data cache of so many bytes.
  explicit StaleLines(std::uint32_t bytes)
      : sets_(std::max(bytes / 32 / kWays, 1U)), done_(sets_) {}

  Report report;

  // Whether core() has to know of a load.
  [[nodiscard]] bool wants_load(Addr addr, std::uint32_t size) const {
    return quiet_[(addr >> 5) % kQuiet] != addr >> 5 || (addr & 31) + size > 32;
  }
  // What the core loads or stores, if that is cached as `how` says.
  void core(Addr addr, std::uint32_t size, bool write, bool preload, Cacheable how, Addr pc) {
    if (size == 0) return;
    const Addr last = (addr + (size - 1)) >> 5;
    for (Addr number = addr >> 5; number <= last; ++number) {
      Line& line = at(number);
      const std::uint32_t bytes = mask(addr, size, number);
      if (write) {
        stores(line, number, bytes, how, pc);
      } else if (preload) {
        line.cached = true;
      } else {
        loads(line, number, bytes, pc);
      }
    }
  }
  // What it stores if the data cache has no part in that.
  void store(Addr addr, std::uint32_t size, Addr pc) {
    if (size == 0) return;
    for (Addr number = addr >> 5; number <= (addr + (size - 1)) >> 5; ++number) {
      if (Line* line = find(number); line != nullptr && line->code) {
        changes(*line, mask(addr, size, number), pc, nullptr);
        look_again(number);
      }
    }
  }

  // Whether run() has to know of an instruction.
  [[nodiscard]] bool wants(Addr pc, bool wide) const {
    return quiet_code_[(pc >> 5) % kQuiet] != pc >> 5 || (wide && (pc & 31) == 30);
  }
  // The core runs an instruction, which the instruction cache can have if `cached`.
  void run(Addr pc, bool wide, bool cached) {
    runs(pc >> 5, mask(pc, wide ? 4 : 2, pc >> 5), cached);
    if (wide && (pc & 31) == 30) runs((pc >> 5) + 1, 3, cached);
  }
  // The line at `addr` is no longer in the instruction cache,
  void maintain_code(Addr addr) {
    if (Line* line = find(addr >> 5)) drop_code(*line);
    look_again(addr >> 5);
  }
  // and none is.
  void forget_code() {
    for (auto& [number, page] : pages_) {
      for (Line& line : *page) drop_code(line);
    }
    look_again();
  }

  // What another master does.
  void other(Addr addr, std::uint32_t size, bool write, const std::string& by) {
    for (Addr number = addr >> 5; number <= (addr + (size - 1)) >> 5; ++number) {
      look_again(number);
      Line* const found = find(number);
      if (found == nullptr) continue;
      Line& line = *found;
      const std::uint32_t bytes = mask(addr, size, number);
      if (write) {
        if (line.code) changes(line, bytes, 0, &*names_.insert(by).first);
        if (line.dirty != 0 && !line.both) {
          line.both = true;
          tell(StaleData::Kind::BothWrote, number, bytes, line.pc, by);
        }
        if (line.cached) {
          line.stale |= bytes;
          line.by = &*names_.insert(by).first;
        }
        line.dropped &= ~bytes;
      } else if ((line.dirty & ~line.stale & bytes) != 0 && !line.read) {
        line.read = true;
        tell(StaleData::Kind::OtherReads, number, line.dirty & ~line.stale & bytes, line.pc, by);
      } else if ((line.dropped & bytes) != 0) {
        tell(StaleData::Kind::Dropped, number, line.dropped & bytes, line.pc, by);
        line.dropped = 0;
      }
    }
  }

  // The maintenance operations by address,
  void maintain(Addr addr, bool cleans, bool invalidates) {
    if (Line* line = find(addr >> 5)) maintain(*line, cleans, invalidates);
    look_again(addr >> 5);
  }
  // and by set and way. Once all ways of a set have been done it does all lines that can be there.
  void maintain_way(std::uint32_t value, bool cleans, bool invalidates) {
    const std::uint32_t set = (value >> 5) % sets_;
    Done& done = done_[set];
    const auto kind = static_cast<std::uint8_t>((cleans ? 1 : 0) | (invalidates ? 2 : 0));
    if (done.kind != kind) done = {kind, 0};
    done.ways = static_cast<std::uint8_t>(done.ways | 1U << (value >> 30));
    if (done.ways != (1U << kWays) - 1) return;
    done = {};
    look_again();
    for (auto& [number, page] : pages_) {
      for (Addr n = 0; n < kLines; ++n) {
        if ((number * kLines + n) % sets_ == set) maintain((*page)[n], cleans, invalidates);
      }
    }
  }

  // The data cache was turned on or off. What it had is still there when it is off, and firmware
  // invalidates it before it turns it on again.
  void turned(bool on) {
    if (!on) return;
    for (auto& [number, page] : pages_) {
      for (Line& line : *page) {
        const Line had = line;
        line = {};
        line.code = had.code;
        line.old = had.old;
        line.writer = had.writer;
        line.code_by = had.code_by;
      }
    }
    std::fill(done_.begin(), done_.end(), Done{});
    look_again();
  }

  void forget() {
    pages_.clear();  // First, as lines point to names.
    names_.clear();
    std::fill(done_.begin(), done_.end(), Done{});
    look_again();
  }

 private:
  static constexpr Addr kLines = 32;  // In a page.
  static constexpr unsigned kWays = 4;
  static constexpr Addr kNowhere = 0xFFFF'FFFF;
  static constexpr Addr kQuiet = 64;
  static constexpr std::array<Addr, kQuiet> nowhere() {
    std::array<Addr, kQuiet> all{};
    all.fill(kNowhere);
    return all;
  }

  // Each mask has a bit for each byte.
  struct Line {
    std::uint32_t dirty = 0;          // Written by the core and not cleaned.
    std::uint32_t stale = 0;          // Written by another since the line was cached.
    std::uint32_t dropped = 0;        // Written by the core, and then invalidated without a clean.
    Addr pc = 0;                      // The core's last store.
    const std::string* by = nullptr;  // Who made it stale.
    bool cached = false;
    bool both = false;  // What has been told already, until the line is maintained,
    bool read = false;  // or for this one, stored to again.

    // The instruction cache's side.
    bool code = false;                     // The line can be in it,
    bool fresh = false;                    // and what is `old` was in the data cache only.
    bool told = false;                     // That it is, until it is stored to again.
    std::uint32_t old = 0;                 // Written since then.
    Addr writer = 0;                       // By this instruction,
    const std::string* code_by = nullptr;  // or this other master.
  };
  using Page = std::array<Line, kLines>;
  struct Done {
    std::uint8_t kind = 0;
    std::uint8_t ways = 0;
  };

  void look_again(Addr number) {
    quiet_[number % kQuiet] = quiet_code_[number % kQuiet] = kNowhere;
  }
  void look_again() { quiet_ = quiet_code_ = nowhere(); }
  static std::uint32_t mask(Addr addr, std::uint32_t size, Addr number) {
    const Addr from = std::max(addr, number << 5);
    const Addr to = std::min(addr + (size - 1), number << 5 | 31);
    return static_cast<std::uint32_t>((std::uint64_t{2} << (to & 31)) -
                                      (std::uint64_t{1} << (from & 31)));
  }
  [[nodiscard]] Line* find(Addr number) {
    const auto page = pages_.find(number / kLines);
    return page == pages_.end() ? nullptr : &(*page->second)[number % kLines];
  }
  Line& at(Addr number) {
    std::unique_ptr<Page>& page = pages_[number / kLines];
    if (page == nullptr) page = std::make_unique<Page>();
    return (*page)[number % kLines];
  }

  void changes(Line& line, std::uint32_t bytes, Addr pc, const std::string* by) {
    line.old |= bytes;
    line.fresh = false;
    line.writer = pc;
    line.code_by = by;
  }
  static void drop_code(Line& line) {
    line.code = line.fresh = false;
    line.old = 0;
  }
  void runs(Addr number, std::uint32_t bytes, bool cached) {
    if (!cached && find(number) == nullptr) {
      quiet_code_[number % kQuiet] = number;
      return;
    }
    Line& line = at(number);
    if (!line.code) {  // It comes from memory.
      line.old = line.dirty & ~line.stale;
      line.fresh = true;
      line.writer = line.pc;
      line.code_by = nullptr;
      line.code = cached;
    }
    if ((line.dropped & bytes) != 0) {
      tell(StaleData::Kind::Dropped, number, line.dropped & bytes,
           number << 5 | static_cast<Addr>(std::countr_zero(bytes)), {});
      line.dropped = 0;
    }
    if ((line.old & bytes) != 0 && !(line.fresh && line.told)) {
      tell(line.fresh ? StaleData::Kind::NewCode : StaleData::Kind::OldCode, number,
           line.old & bytes, line.writer, line.code_by == nullptr ? std::string{} : *line.code_by);
      line.told = line.fresh;
      line.old = 0;
    }
    // The rest of the line needs no look, if nothing in it is old.
    if (line.old == 0 && line.dropped == 0) quiet_code_[number % kQuiet] = number;
  }
  void loads(Line& line, Addr number, std::uint32_t bytes, Addr pc) {
    line.cached = true;
    if ((line.stale & bytes) != 0) {
      tell(StaleData::Kind::CoreReads, number, line.stale & bytes, pc, *line.by);
      line.stale &= ~bytes;
    }
    if ((line.dropped & bytes) != 0) {
      tell(StaleData::Kind::Dropped, number, line.dropped & bytes, pc, {});
      line.dropped = 0;
    }
    if (line.stale == 0 && line.dropped == 0) quiet_[number % kQuiet] = number;
  }
  void stores(Line& line, Addr number, std::uint32_t bytes, Cacheable how, Addr pc) {
    if (line.code) changes(line, bytes, pc, nullptr);
    quiet_code_[number % kQuiet] = kNowhere;
    line.told = false;
    line.dropped &= ~bytes;
    if (!line.cached && !how.writes) return;  // It goes to memory only.
    line.cached = true;
    line.stale &= ~bytes;
    if (!how.back) return;
    line.dirty |= bytes;
    line.pc = pc;
    line.read = false;
    if (line.stale != 0 && !line.both) {
      line.both = true;
      tell(StaleData::Kind::BothWrote, number, line.stale, pc, *line.by);
    }
  }
  static void maintain(Line& line, bool cleans, bool invalidates) {
    if (cleans && line.dirty != 0) line.dirty = line.stale = 0;  // Memory has what the cache does.
    if (invalidates) {
      line.dropped |= line.dirty & ~line.stale;
      line.dirty = line.stale = 0;
      line.cached = false;
    }
    line.both = line.read = false;
  }
  void tell(StaleData::Kind kind, Addr number, std::uint32_t bytes, Addr pc,
            const std::string& by) const {
    if (report) report({kind, number << 5 | static_cast<Addr>(std::countr_zero(bytes)), pc, by});
  }

  std::uint32_t sets_;
  std::vector<Done> done_;  // Of each set.
  std::unordered_map<Addr, std::unique_ptr<Page>> pages_;
  std::set<std::string> names_;
  // Lines whose loads change nothing here, and those that run without, each in one place.
  std::array<Addr, kQuiet> quiet_ = nowhere();
  std::array<Addr, kQuiet> quiet_code_ = nowhere();
};

}  // namespace fluffy::m7
