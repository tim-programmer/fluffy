// SPDX-License-Identifier: Apache-2.0
// Finds firmware that does not maintain a Cortex-M7's data cache around another bus master.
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
  };
  Kind kind;
  Addr addr;       // The first byte that is concerned.
  Addr pc;         // The instruction that read, or the last one that wrote.
  std::string by;  // The other master, or empty if it had no part in this.
};

class StaleLines {
 public:
  using Report = std::function<void(const StaleData&)>;

  // For a data cache of so many bytes.
  explicit StaleLines(std::uint32_t bytes) : sets_(bytes / 32 / kWays), done_(sets_) {}

  Report report;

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

  // What another master does.
  void other(Addr addr, std::uint32_t size, bool write, const std::string& by) {
    for (Addr number = addr >> 5; number <= (addr + (size - 1)) >> 5; ++number) {
      const auto page = pages_.find(number / kLines);
      if (page == pages_.end()) continue;
      Line& line = (*page->second)[number % kLines];
      const std::uint32_t bytes = mask(addr, size, number);
      if (write) {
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
    const auto page = pages_.find((addr >> 5) / kLines);
    if (page != pages_.end()) maintain((*page->second)[(addr >> 5) % kLines], cleans, invalidates);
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
    for (auto& [number, page] : pages_) {
      for (Addr n = 0; n < kLines; ++n) {
        if ((number * kLines + n) % sets_ == set) maintain((*page)[n], cleans, invalidates);
      }
    }
  }

  // The data cache was turned on or off. What it had is still there when it is off, and firmware
  // invalidates it before it turns it on again.
  void turned(bool on) {
    if (on) forget();
  }

  void forget() {
    pages_.clear();  // First, as lines point to names.
    names_.clear();
    std::fill(done_.begin(), done_.end(), Done{});
  }

 private:
  static constexpr Addr kLines = 32;  // In a page.
  static constexpr unsigned kWays = 4;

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
  };
  using Page = std::array<Line, kLines>;
  struct Done {
    std::uint8_t kind = 0;
    std::uint8_t ways = 0;
  };

  static std::uint32_t mask(Addr addr, std::uint32_t size, Addr number) {
    const Addr from = std::max(addr, number << 5);
    const Addr to = std::min(addr + (size - 1), number << 5 | 31);
    return static_cast<std::uint32_t>((std::uint64_t{2} << (to & 31)) -
                                      (std::uint64_t{1} << (from & 31)));
  }
  Line& at(Addr number) {
    std::unique_ptr<Page>& page = pages_[number / kLines];
    if (page == nullptr) page = std::make_unique<Page>();
    return (*page)[number % kLines];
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
  }
  void stores(Line& line, Addr number, std::uint32_t bytes, Cacheable how, Addr pc) {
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
};

}  // namespace fluffy::m7
