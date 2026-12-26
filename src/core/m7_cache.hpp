// SPDX-License-Identifier: Apache-2.0
// The Cortex-M7's caches in time, as measured on an STM32H723 with hw/stm32h723/lab/k2.py to
// k7.py.
// They hold no data, as memory always has the latest here. What is in them costs what the tightly
// coupled memories do, so the pipeline takes it for that. This finds out what is, and what an
// access has to wait for if it is not.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "core/m7_pipeline.hpp"

namespace fluffy::m7 {

// How the MPU, or the default memory map, has a line cached.
struct Cacheable {
  bool reads = false;   // A load puts it in the cache,
  bool writes = false;  // and so does a store.
  bool back = false;    // What is stored stays in the cache until the line has to go.
};

// Which lines of 32 bytes are in a cache. Its oldest line makes room for a new one. On the board,
// which one goes varies from run to run.
class Tags {
 public:
  Tags(std::uint32_t bytes, unsigned ways)
      : ways_(ways), lines_(bytes / 32), oldest_(bytes / 32 / ways) {}

  struct Line {
    Addr number = kNowhere;
    bool dirty = false;
  };
  [[nodiscard]] Line* find(Addr number) {
    if (lines_.empty()) return nullptr;
    Line* const set = &lines_[set_of(number) * ways_];
    for (unsigned way = 0; way < ways_; ++way) {
      if (set[way].number == number) return &set[way];
    }
    return nullptr;
  }
  // Returns whether what had to go was dirty.
  bool put(Addr number, bool dirty) {
    const std::size_t set = set_of(number);
    Line* const first = &lines_[set * ways_];
    Line* place =
        std::find_if(first, first + ways_, [](const Line& x) { return x.number == kNowhere; });
    if (place == first + ways_) {
      place = first + oldest_[set];
      oldest_[set] = static_cast<std::uint8_t>((oldest_[set] + 1) % ways_);
    }
    const bool was = place->number != kNowhere && place->dirty;
    *place = {number, dirty};
    return was;
  }
  // By the set and way, as the maintenance operations have them.
  [[nodiscard]] Line* at(std::uint32_t value) {
    if (lines_.empty()) return nullptr;
    return &lines_[set_of(value >> 5) * ways_ + (value >> 30) % ways_];
  }
  void clear() { std::fill(lines_.begin(), lines_.end(), Line{}); }

 private:
  [[nodiscard]] std::size_t set_of(Addr number) const { return number % oldest_.size(); }

  unsigned ways_;
  std::vector<Line> lines_;
  std::vector<std::uint8_t> oldest_;  // Of each set.
};

// What is stored to lines that are in the data cache, until it is there. There are places for four
// doublewords. A whole one goes at once. For another the rest has to be read first, so it stays in
// case more of it is stored. If all places are taken, it has to go if it is one of the two oldest.
class StoreBuffer {
 public:
  // Stores some bytes of a doubleword at `t`, or once there is a place, and returns when.
  Cycle put(Addr doubleword, std::uint8_t bytes, Cycle t) {
    Place* place = find(doubleword, t);
    if (place == nullptr) {
      place =
          &*std::min_element(places_.begin(), places_.end(), [](const Place& a, const Place& b) {
            return a.free != b.free ? a.free < b.free : a.at < b.at;
          });
      if (place->free == kNever) goes(*place, t);
      const bool waits = place->free >= t;
      t = std::max(t, place->free);
      // One that had to wait for the place takes a cycle longer.
      *place = {doubleword, 0, t + (waits ? 1 : 0), kNever};
      ++stay_;
    }
    place->bytes |= bytes;
    if (place->bytes == 0xFF) {
      if (place->free == kNever) {
        --stay_;
        place->free = std::max({place->at + kWhole, t + 1, empty_ + 1});
        empty_ = place->free;
      } else {
        place->free = std::min(place->free, t + kWhole);
      }
    }
    if (stay_ != 0 &&
        std::all_of(places_.begin(), places_.end(), [t](const Place& p) { return p.free > t; })) {
      const auto old = by_age();
      if (old[0]->free == kNever) goes(*old[0], t);
      if (old[1]->free == kNever) goes(*old[1], t);
    }
    return t;
  }
  // A load that hits, at `t`. The cache is busy with it, so what is stored has to wait.
  void load(Cycle t) {
    if (t >= empty_) return;
    for (Place& p : places_) {
      if (p.free != kNever && t < p.free && t >= p.at + 2) empty_ = std::max(empty_, ++p.free);
    }
  }
  // When all of it is there, if it has to be from `t` on.
  Cycle drain(Cycle t) {
    if (stay_ != 0) {
      for (Place* p : by_age()) {
        if (p->free == kNever) goes(*p, t);
      }
    }
    return empty_;
  }
  [[nodiscard]] bool idle(Cycle t) const { return stay_ == 0 && empty_ <= t; }

 private:
  static constexpr Cycle kWhole = 6;  // How long a doubleword keeps its place if it is whole,
  static constexpr Cycle kReads = 9;  // and at least if it is not.
  static constexpr Cycle kGoes = 4;   // From when one that stays has to go until its place is free.

  struct Place {
    Addr doubleword = kNowhere;
    std::uint8_t bytes = 0;  // Those stored.
    Cycle at = 0;            // When it was,
    Cycle free = 0;          // and when its place is free. Not known while it stays.
  };
  [[nodiscard]] Place* find(Addr doubleword, Cycle t) {
    for (Place& p : places_) {
      if (p.doubleword == doubleword && p.free > t) return &p;
    }
    return nullptr;
  }
  void goes(Place& p, Cycle t) {
    --stay_;
    p.free = std::max({p.at + kReads, t + kGoes, empty_ + 2});
    empty_ = p.free;
  }
  [[nodiscard]] std::array<Place*, 4> by_age() {
    std::array<Place*, 4> old{};
    for (std::size_t n = 0; n < old.size(); ++n) old[n] = &places_[n];
    std::sort(old.begin(), old.end(), [](const Place* a, const Place* b) { return a->at < b->at; });
    return old;
  }

  std::array<Place, 4> places_{};
  unsigned stay_ = 0;  // How many of them stay.
  Cycle empty_ = 0;    // When the last of the others has gone.
};

// As slow_bus, for what the data cache reads and writes.
namespace slow_cache {
constexpr int kWaits = -3;
constexpr int kMiss = 3;
constexpr int kFills = 4;
constexpr int kFilled = 9;
constexpr int kArrives = 1;
constexpr int kPushes = 10;
constexpr int kWhole = 6;
// A load of two lines, and one of several registers that starts with the last word of a line.
constexpr int kCrosses = 6;
constexpr int kOdd = 2;
}  // namespace slow_cache

class DataCache {
 public:
  // `flash_waits` are the wait states of flash.
  explicit DataCache(std::uint32_t bytes, int flash_waits = -1, unsigned bus = 1)
      : tags_(bytes, 4),
        bus_(bus),
        waits_(bus * (static_cast<unsigned>(std::max(flash_waits, 1)) - 1)) {}

  // An access to AXI SRAM that is about to issue, not before `now`. Returns before when it cannot,
  // and gives it an address of its own, at which the pipeline takes it for one that hits, but
  // `later` if it does not. `next` is whether
  // it comes right after the last store. One that does not go to the cache is left as it is.
  template <class How>
  Cycle issues(Access& x, Cycle now, bool preload, bool next, const How& how) {
    loads_ = 0;
    const Addr first = x.addr >> 5;
    const Addr last = (x.addr + x.size - 1) >> 5;
    if (first == quiet_ && last == first && !x.write && now >= settled_) {
      hits(x);
      return 0;
    }
    return x.write ? stores(x, first, last, now, how)
                   : loads(x, first, last, now, preload, next, how);
  }
  // It did, at `t`.
  void issued(const Access& x, Cycle t) {
    if (x.write) {
      stored_[1] = stored_[0];
      stored_[0] = {x.addr - kInCache, x.size, t};
      for (Pending& p : pending_) {
        if (p.last == kNever) p.last = t;
      }
      settled_ = std::max(settled_, t + kForwards + 1);
      if (hit_) {
        Cycle first = 0;
        static_cast<void>(put(buffer_, x, t - x.later, first));
      }
    } else {
      buffer_.load(t);
    }
    for (unsigned n = 0; n < loads_; ++n) {
      const Asked& asked = asks_[n];
      fill_ = {asked.line, asked.doubleword, t};
      port_ = std::max(port_, t + block(asked.line));
      if (asked.pushes) pushed_out(t);
      settled_ = std::max(settled_, t + 4 * bus_);
    }
    loads_ = 0;
  }

  // An exception frame of `size` bytes, stored at `t`. Returns how many of its lines were not
  // there, or nothing if it does not go to the cache, and in `wait` how much longer it takes.
  template <class How>
  std::optional<unsigned> stacked(Addr addr, std::uint8_t size, Cycle t, const How& how,
                                  Cycle& wait) {
    const unsigned missing = missing_of(addr, size);
    Access x{.addr = addr, .size = size, .write = true, .multiple = true};
    static_cast<void>(issues(x, t, false, false, how));
    if (!in_cache(x.addr)) return std::nullopt;
    issued(x, t);
    wait = std::min<Cycle>(kStaysLonger, x.later);
    frame_ = addr;
    return missing;
  }
  // The same for a return that loads one. Unless a DSB came between, the last one can still be read
  // back, even if all of a line was stored so that it did not go to the cache.
  template <class How>
  std::optional<unsigned> unstacks(Addr addr, std::uint8_t size, Cycle t, const How& how) {
    if (std::exchange(frame_, kNowhere) == addr) return 0;
    Access x{.addr = addr, .size = size, .multiple = true};
    requests(t);
    const unsigned missing = missing_of(addr, size);
    static_cast<void>(issues(x, t, false, false, how));
    if (!in_cache(x.addr)) return std::nullopt;
    issued(x, t);
    return missing;
  }

  // When a DSB that could issue at `now` does.
  [[nodiscard]] Cycle drained(Cycle now) {
    while (waiting_ != 0) request();
    frame_ = kNowhere;
    Cycle t = now;
    if (done_[0] != 0) t = std::max(t, done_[0] - kDrains);
    if (evicted_[0] > now) t = std::max(t, evicted_[0]);
    const Cycle empty = buffer_.drain(now + 1);
    return empty > now ? std::max(t, empty + 1) : t;
  }

  // The maintenance operations. One by address is for a line, and the others for a set and way.
  void drop(Tags::Line* line) {
    if (line != nullptr) *line = {};
    quiet_ = kNowhere;
    frame_ = kNowhere;
  }
  void clean(Tags::Line* line) {
    if (line != nullptr) line->dirty = false;
  }
  void settle() {
    while (waiting_ != 0) request();
  }
  [[nodiscard]] Tags& tags() { return tags_; }

  void reset() {
    tags_.clear();
    pending_ = {};
    waiting_ = 0;
    stored_ = {};
    done_ = {};
    evicted_ = {};
    buffer_ = {};
    fill_ = {};
    port_ = settled_ = asked_ = 0;
    quiet_ = frame_ = kNowhere;
    loads_ = 0;
  }

 private:
  static constexpr Cycle kMiss = 5;      // How much longer a load that misses takes.
  static constexpr Cycle kWaits = 5;     // From the last store to a line until that is asked for,
  static constexpr Cycle kArrives = 8;   // from then until it is there,
  static constexpr Cycle kFilled = 12;   // and until another can be, if two are on their way.
  static constexpr Cycle kFills = 6;     // How long each takes.
  static constexpr Cycle kDrains = 2;    // How long before the last is over a DSB can issue.
  static constexpr Cycle kPushes = 10;   // How long it takes to write a dirty line.
  static constexpr Cycle kForwards = 2;  // From a store to a load of it.
  static constexpr Cycle kStaysLonger = 4;  // The most a frame waits for room in the store buffer.
  static constexpr Cycle kWhole = 8;        // How long a line that was stored to as a whole takes.

  // A line that was stored to and is not in the cache. If all of it is before it is asked for, it
  // goes to memory instead.
  struct Pending {
    Addr line = kNowhere;
    std::uint32_t mask = 0;
    Cycle last = 0;  // The last store to it. Not known until that has issued.
    bool back = false;
  };
  struct Stored {
    Addr addr = 0;
    std::uint32_t size = 0;
    Cycle at = 0;
  };
  // A line that a load missed. It starts with the doubleword that was asked for.
  struct Fill {
    Addr line = kNowhere;
    unsigned doubleword = 0;
    Cycle at = 0;
  };
  struct Asked {
    Addr line = 0;
    unsigned doubleword = 0;
    bool pushes = false;
  };

  // Lines of the first 128 KB of AXI SRAM follow each other a cycle of the bus later.
  [[nodiscard]] Cycle block(Addr line) const {
    return bus_ != 1 && (line << 5) - 0x2400'0000 < 0x20000 ? 2 : 0;
  }
  // How much longer something takes if a cycle of the bus is two of the core's.
  [[nodiscard]] Cycle slow(int more) const { return bus_ == 1 ? 0 : static_cast<Cycle>(more); }
  static Addr place(Addr addr) { return (addr & 0x7F'FFFF) | (in_flash(addr) ? kFlashInCache : 0); }
  static void hits(Access& x) {
    x.addr = place(x.addr) | kInCache;
    x.flash = 0;
  }
  static std::uint32_t bytes_of(const Access& x, Addr line) {
    const Addr from = std::max(x.addr, line << 5);
    const Addr to = std::min(x.addr + x.size - 1, line << 5 | 31);
    return static_cast<std::uint32_t>((std::uint64_t{2} << (to & 31)) -
                                      (std::uint64_t{1} << (from & 31)));
  }
  [[nodiscard]] unsigned missing_of(Addr addr, std::uint32_t size) {
    unsigned missing = 0;
    for (Addr line = addr >> 5; line <= (addr + size - 1) >> 5; ++line)
      missing += tags_.find(line) == nullptr ? 1 : 0;
    return missing;
  }
  [[nodiscard]] Pending* pending(Addr line) {
    for (unsigned n = 0; n < waiting_; ++n) {
      if (pending_[n].line == line) return &pending_[n];
    }
    return nullptr;
  }
  void remove(const Pending* p) {
    const auto n = p - pending_.data();
    std::copy(pending_.begin() + n + 1, pending_.begin() + waiting_, pending_.begin() + n);
    pending_[--waiting_] = {};
  }

  static std::uint8_t bytes_in(const Access& x, Addr doubleword) {
    const Addr from = std::max(x.addr, doubleword << 3);
    const Addr to = std::min(x.addr + x.size - 1, doubleword << 3 | 7);
    return static_cast<std::uint8_t>((2U << (to & 7)) - (1U << (from & 7)));
  }
  // What `x` stores goes there a doubleword a cycle from `t`. Returns when the last does, and in
  // `first` when the first does.
  static Cycle put(StoreBuffer& buffer, const Access& x, Cycle t, Cycle& first) {
    const Addr from = x.addr >> 3;
    for (Addr dw = from; dw <= (x.addr + x.size - 1) >> 3; ++dw) {
      if (dw != from) ++t;
      t = buffer.put(dw, bytes_in(x, dw), t);
      if (dw == from) first = t;
    }
    return t;
  }

  // When the first line that waits is asked for.
  [[nodiscard]] Cycle requested() const {
    return std::max({pending_[0].last + kWaits + slow(slow_cache::kWaits),
                     asked_ == 0 ? 0 : asked_ + 2 * bus_, done_[1], evicted_[1]});
  }
  void request() {
    const Pending p = pending_[0];
    const Cycle at = requested();
    remove(pending_.data());
    asked_ = at;
    port_ = std::max(port_ + kFills + slow(slow_cache::kFills) + block(p.line),
                     at + kMiss + slow(slow_cache::kMiss));
    done_ = {std::max(done_[0] + kFills + slow(slow_cache::kFills) + block(p.line),
                      at + kFilled + slow(slow_cache::kFilled)),
             done_[0]};
    arriving_[1] = arriving_[0];
    arriving_[0] = {
        p.line, 0,
        std::max(port_ + kArrives + slow(slow_cache::kArrives) - kMiss - slow(slow_cache::kMiss),
                 at + kArrives + slow(slow_cache::kArrives))};
    settled_ = std::max(settled_, arriving_[0].at);
    if (tags_.put(p.line, p.back)) pushed_out(at);
  }
  void requests(Cycle now) {
    while (waiting_ != 0 && requested() <= now) request();
  }
  void pushed_out(Cycle t) {
    evicted_ = {std::max(evicted_[0], t + 1) + kPushes + slow(slow_cache::kPushes), evicted_[0]};
  }

  template <class How>
  Cycle loads(Access& x, Addr first, Addr last, Cycle now, bool preload, bool next,
              const How& how) {
    requests(now);
    // All of it is cached, or nothing is.
    if (tags_.find(first) == nullptr && !how(first << 5).reads) return 0;
    Cycle earliest = 0;
    unsigned there = 0;
    for (Addr line = first; line <= last; ++line) {
      const Pending* p = pending(line);
      if (p != nullptr && (bytes_of(x, line) & ~p->mask) == 0) {
        ++there;  // It comes from the store buffer.
        continue;
      }
      if (tags_.find(line) != nullptr) {
        ++there;
        for (const Fill& a : arriving_) {
          if (a.line == line) earliest = std::max(earliest, a.at);
        }
        if (fill_.line == line) {
          // The rest follows, a doubleword a cycle, and starts again at the front of the line.
          const Addr from = std::max(x.addr, line << 5) >> 3;
          const Addr to = std::min(x.addr + x.size - 1, line << 5 | 31) >> 3;
          for (Addr n = from; n <= to; ++n) {
            const Cycle at = fill_.at + bus_ * ((n - fill_.doubleword) & 3);
            earliest = std::max(earliest, at - std::min<Cycle>(at, n - (x.addr >> 3)));
          }
        }
        continue;
      }
      const bool dirty = p != nullptr && p->back;
      if (p != nullptr) remove(p);  // The line is on its way for the load now.
      const bool pushes = tags_.put(line, dirty);
      if (loads_ < asks_.size())
        asks_[loads_++] = {line, line == first ? x.addr >> 3 & 3 : 0, pushes};
    }
    const Addr at = place(x.addr);
    for (const Stored& s : stored_) {
      // They wait for each other if they are in one doubleword, unless they issue together. If the
      // load needs what is stored, it cannot, and has to start again.
      if (s.size == 0 || at >> 3 > (s.addr + s.size - 1) >> 3 ||
          s.addr >> 3 > (at + x.size - 1) >> 3)
        continue;
      const bool together = next && &s == stored_.data();
      const bool needs = at < s.addr + s.size && s.addr < at + x.size;
      if (needs || !together) earliest = std::max(earliest, s.at + kForwards + (together ? 1 : 0));
    }
    if (loads_ != 0) {
      if (port_ != 0) earliest = std::max(earliest, port_ + 1);
      if (asks_[0].pushes) earliest = std::max(earliest, evicted_[1]);
      if (!preload) {
        x.later =
            static_cast<std::uint8_t>(kMiss + slow(slow_cache::kMiss) +
                                      (x.multiple && x.size >= 8 ? x.across(there, bus_) : 0));
        if (!x.multiple && first != last && there == 0)
          x.later = static_cast<std::uint8_t>(x.later + kFills + slow(slow_cache::kCrosses));
        // Lines of flash after the first take as much longer as a whole one does.
        const unsigned more = last - first;
        const bool odd = x.multiple && more != 0 && (x.addr >> 2 & 7) == 7;
        if (odd && there == 0)
          x.later = static_cast<std::uint8_t>(x.later + 3 + slow(slow_cache::kOdd));
        if (x.flash != 0) {
          x.later = static_cast<std::uint8_t>(x.later + bus_ * (x.flash - 2));
          if (there == 0)
            x.later = static_cast<std::uint8_t>(x.later + more * waits_ - (odd ? bus_ : 0));
        }
      }
    } else {
      quiet_ = first;
    }
    hits(x);
    return earliest;
  }

  template <class How>
  Cycle stores(Access& x, Addr first, Addr last, Cycle now, const How& how) {
    requests(now);
    const Cacheable cacheable = how(first << 5);
    if (tags_.find(first) == nullptr && pending(first) == nullptr && !cacheable.writes) return 0;
    // What goes to a line that is not there has places of its own.
    hit_ = tags_.find(first) != nullptr;
    Cycle earliest = 0;
    if (hit_ && !buffer_.idle(now)) {
      StoreBuffer tried = buffer_;
      const Cycle end = put(tried, x, now + 1, earliest);
      x.later = static_cast<std::uint8_t>(end - earliest -
                                          (((x.addr + x.size - 1) >> 3) - (x.addr >> 3)));
      if (earliest == now + 1) earliest = 0;
    }
    for (Addr line = first; line <= last; ++line) {
      const std::uint32_t mask = bytes_of(x, line);
      if (Tags::Line* found = tags_.find(line)) {
        found->dirty |= cacheable.back;
        continue;
      }
      Pending* p = pending(line);
      if (p == nullptr) {
        if (waiting_ == kPlaces) {
          earliest = std::max(earliest, requested());
          request();
        }
        if (whole_ > now + kWhole + slow(slow_cache::kWhole))
          earliest = std::max(earliest, whole_ - kWhole - slow(slow_cache::kWhole));
        p = &pending_[waiting_++];
        *p = {line, 0, kNever, cacheable.back};
      }
      p->mask |= mask;
      p->last = kNever;
      if (p->mask == ~0U) {
        whole_ = std::max(whole_, now) + kWhole + slow(slow_cache::kWhole);
        remove(p);
      }
    }
    hits(x);
    return earliest;
  }

  static constexpr unsigned kPlaces = 4;  // In the store buffer.

  Tags tags_;
  unsigned bus_;
  unsigned waits_;  // How much longer a line of flash takes than of AXI SRAM.
  std::array<Pending, kPlaces> pending_{};
  unsigned waiting_ = 0;
  std::array<Stored, 2> stored_{};  // The last stores to the cache, the newest first.
  std::array<Cycle, 2> done_{};     // When the last lines stored to are all there,
  std::array<Fill, 2> arriving_{};  // and when they can be read.
  std::array<Cycle, 2> evicted_{};  // When the last dirty lines have been written.
  StoreBuffer buffer_;
  bool hit_ = false;  // Whether the store about to issue goes there.
  Fill fill_{};
  std::array<Asked, 4> asks_{};  // The lines that the load about to issue misses.
  unsigned loads_ = 0;
  Addr frame_ = kNowhere;  // The last exception frame, while it can be read back.
  Cycle asked_ = 0;        // When a line stored to was last asked for.
  Cycle port_ = 0;         // Until when the memory is read.
  Cycle whole_ = 0;        // Until when lines stored to as a whole are written.
  Cycle settled_ = 0;      // From when on a load of a line that is there waits for nothing.
  Addr quiet_ = kNowhere;  // The line that was found last.
};

// What a line of code is to the pipeline.
class InstructionCache {
 public:
  explicit InstructionCache(std::uint32_t bytes) : tags_(bytes, 2) {}

  template <class How>
  [[nodiscard]] unsigned look(Addr pc, bool wide, const How& how) {
    const Addr line = pc >> 5;
    unsigned state = line == last_ ? state_ : look(line, how);
    if (wide && (pc & 31) == 30) state |= look(line + 1, how) << 2;
    return state;
  }
  // Whether it has the line at `addr`.
  [[nodiscard]] bool has(Addr addr) { return tags_.find(addr >> 5) != nullptr; }
  void forget() { last_ = kNowhere; }
  [[nodiscard]] Tags& tags() { return tags_; }

 private:
  template <class How>
  [[gnu::noinline]] unsigned look(Addr line, const How& how) {
    last_ = line;
    state_ = Lines::kHits;
    if (tags_.find(line) != nullptr) return state_;
    if ((!in_lines(line << 5) && !in_flash(line << 5)) || !how(line << 5).reads)
      return state_ = Lines::kNotCached;
    tags_.put(line, false);
    return Lines::kMisses;
  }

  Tags tags_;
  Addr last_ = kNowhere;
  unsigned state_ = 0;
};

}  // namespace fluffy::m7
