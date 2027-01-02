// Watching a game play its music, and asking it for every song (see watch.h).
#include "watch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numeric>
#include <set>

namespace gamemusic {

// --- What the machine tells ------------------------------------------------------------------------------------------

int Watch::node(uint32_t function, int parent, bool jump, bool interrupt) {
  const uint64_t key = uint64_t(uint32_t(parent)) << 32 | (uint64_t(function) ^ (jump ? 0x80000000u : 0u));
  const auto [it, fresh] = index_.try_emplace(key, int(nodes.size()));
  if (fresh) nodes.push_back({twin ? twin(function) : function, parent, jump, interrupt});
  return it->second;
}

void Watch::trim() {
  if (stack.size() > 400) stack.erase(stack.begin(), stack.begin() + 200), inside = 0;
}

void Watch::enter(uint32_t function, uint32_t sp, bool interrupt, const uint8_t* registers, uint64_t mapper) {
  // What lies lower than the new return address was left without a return.
  while (!stack.empty() && stack.back().stack <= sp) stack.pop_back();
  if (inside && int(stack.size()) < inside) inside = 0;
  trim();
  CallFrame f;
  f.function = function, f.stack = sp, f.interrupt = interrupt, f.time = now, f.mapper = mapper;
  std::memcpy(f.registers, registers, sizeof f.registers);
  std::memcpy(f.given, given, sizeof f.given);
  f.node = node(function, interrupt || stack.empty() ? 0 : stack.back().node, false, interrupt);
  stack.push_back(f);
  begun(f);
}

void Watch::begun(const CallFrame& f) {
  if (look == Look::Sound) {
    if (nodes[size_t(f.node)].loud) nodes[size_t(f.node)].times.push_back(now);
    return;
  }
  if (look == Look::Told || counts) {
    auto& [times, interrupts] = often[f.function];
    ++times, interrupts += std::any_of(stack.begin(), stack.end(), [](const CallFrame& g) { return g.interrupt; });
    if (look == Look::Told) return;
  }
  if (nodes[size_t(f.node)].function == player && !inside) {
    inside = int(stack.size()), ++turn;
    if (calls.size() < 4000) calls.push_back(f);
    if (look == Look::Callers) {
      for (size_t i = stack.size() - 1; i-- > 0;) {
        if (stack[i + 1].interrupt) break;
        callers[stack[i].function].holds = true;
      }
    }
  }
}

void Watch::jump(uint32_t function, uint32_t sp, const uint8_t* registers, uint64_t mapper) {
  if (look == Look::Memory && (twin ? twin(function) : function) != player) return;  // (the player may be jumped to)
  while (!stack.empty() && stack.back().stack < sp) stack.pop_back();
  if (inside && int(stack.size()) < inside) inside = 0;
  if (stack.empty()) return;
  int same = 0;
  for (size_t i = stack.size(); i-- > 0 && stack[i].stack == sp;) {
    if (stack[i].function == function || ++same > 6) return;
  }
  CallFrame f;
  f.function = function, f.stack = sp, f.jump = true, f.time = now, f.mapper = mapper;
  std::memcpy(f.registers, registers, sizeof f.registers);
  std::memcpy(f.given, given, sizeof f.given);
  f.node = node(function, stack.back().node, true, false);
  stack.push_back(f);
  begun(f);
}

void Watch::left(uint32_t sp) {
  if (!away_.empty() && stack.size() < 2 && sp > away_.back().top) stack.clear(), away_.clear();  // (it returned somewhere else altogether)
  while (!stack.empty() && stack.back().stack < sp) {
    if (look == Look::Told || look == Look::Callers) {
      uint64_t& most = lasted[stack.back().function];
      most = std::max(most, now - std::min(now, stack.back().time));
    }
    stack.pop_back();
  }
  if (inside && int(stack.size()) < inside) inside = 0;
}

void Watch::switched(uint32_t old, uint32_t sp) {
  if (!away_.empty()) {
    // Back to where it was?
    for (size_t i = away_.size(); i-- > 0;) {
      if (sp < away_[i].sp || sp > away_[i].sp + 16) continue;
      stack = std::move(away_[i].stack), inside = away_[i].inside;
      away_.resize(i);
      left(sp);
      return;
    }
  }
  const bool near = sp < old ? old - sp < 0x20 : sp - old < 0x20;
  bool interrupt = false;
  for (const CallFrame& f : stack) interrupt = interrupt || f.interrupt;
  if (!away_.empty()) {
    away_.back().top = sp;
    return;
  }
  if (near || !interrupt) return;
  // An interrupt goes on with a stack of its own: what it calls there is still called by it.
  CallFrame f = stack.back();
  f.stack = UINT32_MAX;
  away_.push_back({stack, inside, old, sp});
  stack.assign(1, f);
  inside = inside ? 1 : 0;
}

void Watch::sound() {
  if (look != Look::Sound) return;
  const int at = stack.empty() ? 0 : stack.back().node;
  ++nodes[size_t(at)].own;
  for (int i = at; i > 0 && !nodes[size_t(i)].loud; i = nodes[size_t(i)].parent) nodes[size_t(i)].loud = true;
}

void Watch::told() {
  if (look != Look::Told) return;
  for (size_t i = stack.size(); i-- > 0;) {
    const CallFrame& f = stack[i];
    if (f.interrupt) break;
    Caller& c = callers[f.function];
    ++c.handed;
    if (c.last == f.time + 1) continue;
    c.last = f.time + 1;
    if (!c.times++) c.first = f.time;
    bool seen = false;
    for (const CallFrame& g : c.frames) seen = seen || (g.mapper == f.mapper && std::memcmp(g.registers, f.registers, kRegisters) == 0);
    if (!seen && c.frames.size() < 12) c.frames.push_back(f);
  }
}

void Watch::outside(uint16_t address, uint8_t value) {
  Place& p = places[address];
  if (p.value != value && !p.times++) p.first = now;
  p.value = value;
  if (few && last_.any && last_.place != address && now >= last_.at && now - last_.at <= few) {
    auto add = [&](uint16_t to, uint16_t at, uint8_t v) {
      auto& list = places[to].beside;
      if (v && list.size() < 3 && std::none_of(list.begin(), list.end(), [&](const Place::Beside& b) { return b.at == at && b.value == v; })) list.push_back({at, v});
    };
    add(last_.place, address, value), add(address, last_.place, last_.value);
  }
  last_.at = now, last_.place = address, last_.value = value, last_.any = true;
  if (goAt_ != now || goBase_ != (address & ~3)) goAt_ = now, goBase_ = address & ~3, go_ = 0;
  go_ |= uint8_t(1 << (address & 3)), goes_[address & 3] = value;
  if (go_ & (go_ - 1)) {
    for (int i = 0; i < 4; ++i) {
      if (!((go_ >> i) & 1)) continue;
      Place& mate = places[uint16_t(goBase_ + i)];
      bool says = !mate.mates;  // (nothing written over a mark says nothing)
      for (int j = 0; j < 4; ++j) says = says || (j != i && ((go_ >> j) & 1) && goes_[j]);
      if (says) mate.mates = go_, std::memcpy(mate.with, goes_, 4);
    }
  }
  for (size_t i = stack.size(); i-- > 0;) {
    const CallFrame& f = stack[i];
    if (f.interrupt) break;
    Caller& c = callers[f.function];
    if (c.last == f.time + 1) continue;
    c.last = f.time + 1;
    if (!c.times++) c.first = f.time;
    bool seen = false;
    for (const CallFrame& g : c.frames) seen = seen || (g.mapper == f.mapper && std::memcmp(g.registers, f.registers, kRegisters) == 0);
    if (!seen && c.frames.size() < 12) c.frames.push_back(f);
  }
}

// --- A file anybody's player can read -------------------------------------------------------------------------------

std::vector<ChipWrite> asLoudAsItStood(const std::vector<ChipWrite>& before, const std::vector<ChipWrite>& played, uint64_t from, double second,
                                       std::vector<ChipWrite>& standing, int (*use)(int), int (*loud)(int)) {
  const size_t none = played.size();
  const ChipWrite* stood[4] = {};
  size_t touched[4] = {none, none, none, none}, said[4] = {none, none, none, none};
  for (const ChipWrite& w : before) {
    if ((w.where & 0xF000) != kStood) standing.push_back(w);
    else if (const int v = loud(w.where & 0xFFF); v >= 0) stood[v] = &w;
  }
  for (size_t i = 0; i < none; ++i) {
    if (played[i].time < from) continue;
    if (const int v = use(played[i].where); v >= 0 && touched[v] == none) touched[v] = i;
    if (const int v = loud(played[i].where); v >= 0 && said[v] == none) said[v] = i;
  }
  std::vector<ChipWrite> out;
  out.reserve(none + 4);
  for (size_t i = 0; i < none; ++i) {
    for (int v = 0; v < 4; ++v) {
      if (!stood[v] || touched[v] != i || said[v] < i) continue;
      if (said[v] == none || double(played[said[v]].time - played[i].time) > second / 20) out.push_back({played[i].time, uint16_t(stood[v]->where & 0xFFF), stood[v]->value});
    }
    out.push_back(played[i]);
  }
  return out;
}

std::vector<uint8_t> vgmOf(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop, double clocks, int clockAt,
                           uint32_t chipClock, uint8_t command, const std::function<bool(const ChipWrite&, std::vector<uint8_t>&)>& memory) {
  const uint32_t head = clockAt < 0x100 ? 0x100 : 0x120;  // (chips the format has no place for stand behind its own: homechips.h)
  std::vector<uint8_t> out(head);
  auto put = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> (i * 8));
  };
  auto sample = [&](uint64_t t) { return int64_t(double(t - from) * 44100.0 / clocks + 0.5); };
  int64_t now = 0;
  auto wait = [&](int64_t to) {
    while (now < to) {
      const int64_t n = std::min<int64_t>(to - now, 65535);
      if (n <= 16) out.push_back(uint8_t(0x70 + n - 1));
      else out.push_back(0x61), out.push_back(uint8_t(n)), out.push_back(uint8_t(n >> 8));
      now += n;
    }
  };
  for (const ChipWrite& w : standing) {
    if (memory && memory(w, out)) continue;
    out.push_back(command), out.push_back(uint8_t(w.where)), out.push_back(w.value);
  }
  size_t again = 0;
  int64_t loopAt = 0;
  for (const ChipWrite& w : writes) {
    if (w.time < from) continue;
    if (w.time >= until) break;
    if (loop != ~uint64_t(0) && !again && w.time >= loop) wait(sample(loop)), again = out.size(), loopAt = now;
    wait(sample(w.time));
    if (memory && memory(w, out)) continue;
    out.push_back(command), out.push_back(uint8_t(w.where)), out.push_back(w.value);
  }
  wait(sample(until));
  out.push_back(0x66);
  std::memcpy(out.data(), "Vgm ", 4);
  put(0x04, uint32_t(out.size() - 4)), put(0x08, 0x171), put(0x18, uint32_t(now));
  if (again && now > loopAt) put(0x1C, uint32_t(again - 0x1C)), put(0x20, uint32_t(now - loopAt));
  put(0x34, head - 0x34), put(size_t(clockAt), chipClock);
  return out;
}

// --- The search ------------------------------------------------------------------------------------------------------

namespace {

uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x9E3779B97F4A7C15ull ^ (h >> 29); }

// What was heard after a song was asked for.
struct Heard {
  int notes = 0, channels = 0, pitches = 0;
  uint64_t print = 0;      // of its first notes
  double last = 0;         // when the last one began, in seconds
  double busiest = 0;      // most notes in one second
  bool back = true, lost = false;
  bool wild = false;       // it reads where no song can lie
  uint32_t wilds = 0;      // so many times
  std::array<std::vector<uint16_t>, 8> rows;
  std::array<std::vector<double>, 8> at;  // and when each of them began  // the first notes of every channel
};

// Always the same one or two notes: a drum, or a bass that stays where it is. Any song may have that, so it says little.
bool dull(const std::vector<uint16_t>& row) {
  uint16_t other = 0;
  bool two = false;
  for (const uint16_t n : row) {
    if (n == row[0] || (two && n == other)) continue;
    if (two) return false;
    other = n, two = true;
  }
  return true;
}

// The same song, heard twice: every channel plays the same notes, but for what was still sounding at the start and
// what had no time at the end.
bool alike(const Heard& a, const Heard& b) {
  size_t same = 0, all = 0, drums = 0, allDrums = 0;
  for (size_t c = 0; c < a.rows.size(); ++c) {
    const auto &x = a.rows[c], &y = b.rows[c];
    if (x.empty() && y.empty()) continue;
    size_t best = 0;
    for (size_t i = 0; i < 4 && i <= x.size(); ++i) {
      for (size_t j = 0; j < 4 && j <= y.size(); ++j) {
        size_t n = 0;
        while (i + n < x.size() && j + n < y.size() && x[i + n] == y[j + n]) ++n;
        best = std::max(best, n);
      }
    }
    const size_t least = std::max<size_t>(1, std::min(x.size(), y.size()));
    if (dull(x) && dull(y)) drums += best, allDrums += least;
    else same += best, all += least;
  }
  if (!all) return allDrums > 0 && drums * 10 >= allDrums * 8;
  // (Equal drums help, but never count for more than the tune does.)
  const double part = allDrums ? std::min(1.0, double(all) / double(allDrums)) : 0;
  return double(same) + part * double(drums) >= 0.8 * (double(all) + part * double(allDrums));
}

// What sounds in `part` is all in `whole`, where something else may go on beside it (an effect over music).
size_t covered(const std::vector<uint16_t>& x, const std::vector<uint16_t>& y) {
  size_t best = 0;
  for (size_t i = 0; i < 4 && i <= x.size(); ++i) {
    for (size_t j = 0; j < 2 && j <= y.size(); ++j) {
      size_t n = 0;
      while (i + n < x.size() && j + n < y.size() && x[i + n] == y[j + n]) ++n;
      best = std::max(best, n);
    }
  }
  return best;
}
bool covers(const Heard& whole, const Heard& part) {
  size_t found = 0, all = 0;
  for (size_t c = 0; c < part.rows.size(); ++c) {
    const auto &x = whole.rows[c], &y = part.rows[c];
    if (y.empty()) continue;
    // (The end may be cut off a little earlier in one of them.)
    const size_t most = std::min<size_t>(y.size(), 12), n = covered(x, y);
    found += n + 1 >= x.size() && x.size() * 2 >= y.size() && n ? most : std::min(n, most), all += most;
  }
  return all > 0 && found * 10 >= all * 7;
}
// The music that was playing goes on underneath: an effect, not a song.
bool over(const Heard& h, const Heard& hum) {
  for (size_t c = 0; c < h.rows.size(); ++c) {
    const auto &x = hum.rows[c], &y = h.rows[c];
    if (x.size() >= 4 && y.size() >= 4 && !(dull(x) && dull(y)) && covered(x, y) * 10 >= std::min(x.size(), y.size()) * 7) return true;
  }
  return false;
}
// How much slower b is than a, where both play the same; 0 = cannot be told.
double pace(const Heard& a, const Heard& b) {
  std::vector<double> ratios;
  for (size_t c = 0; c < a.rows.size(); ++c) {
    const auto &x = a.rows[c], &y = b.rows[c];
    const size_t n = covered(x, y);
    if (n < 4) continue;
    for (size_t i = 0; i < 4; ++i) {
      for (size_t j = 0; j < 2; ++j) {
        if (i + n > x.size() || j + n > y.size() || !std::equal(x.begin() + long(i), x.begin() + long(i + n), y.begin() + long(j))) continue;
        for (size_t k = 0; k < n; ++k) {
          for (size_t l = k + 1; l < n; ++l) {
            const double p = a.at[c][i + l] - a.at[c][i + k], q = b.at[c][j + l] - b.at[c][j + k];
            if (p < 2) continue;
            ratios.push_back(q / p);
            break;
          }
        }
        i = 4;
        break;
      }
    }
  }
  if (ratios.size() < 3) return 0;
  std::nth_element(ratios.begin(), ratios.begin() + long(ratios.size() / 2), ratios.end());
  return ratios[ratios.size() / 2];
}
// The song was heard in the game as it runs by itself (`game`: its notes, voice by voice).
bool playedBy(const std::array<std::vector<uint16_t>, 8>& game, const Heard& h) {
  for (size_t c = 0; c < h.rows.size(); ++c) {
    // (The first notes may be what the chip was left at.)
    for (size_t skip = 0; skip < 3; ++skip) {
      if (h.rows[c].size() < skip + 10) break;
      const auto from = h.rows[c].begin() + long(skip);
      if (std::set<uint16_t>(from, from + 10).size() < 4) continue;
      if (std::search(game[c].begin(), game[c].end(), from, from + 10) != game[c].end()) return true;
    }
  }
  return false;
}

// One song has a stretch of the other's tune: another way through it, or the same one from elsewhere.
bool kin(const Heard& a, const Heard& b) {
  for (int turn = 0; turn < 2; ++turn) {
    const Heard &x = turn ? b : a, &y = turn ? a : b;
    for (size_t c = 0; c < x.rows.size(); ++c) {
      for (const size_t skip : {2, 9}) {
        if (x.rows[c].size() < skip + 10) break;
        const auto from = x.rows[c].begin() + long(skip);
        if (std::set<uint16_t>(from, from + 10).size() < 4) continue;
        if (std::search(y.rows[c].begin(), y.rows[c].end(), from, from + 10) != y.rows[c].end()) return true;
      }
    }
  }
  return false;
}

// One and the same note, or silence: what a number that stops the music gives. Held against a song it is alike to every one of them,
// as it has nothing that could differ (Battle Out Run's first number made its other thirteen "one tune").
bool hollow(const Heard& h) {
  std::set<uint16_t> notes;
  for (const auto& row : h.rows) notes.insert(row.begin(), row.end());
  return notes.size() < 2;
}

// What played anyway just goes on. (Where that is one note, or a voice switched off, any song beginning with it would seem to be it.)
bool goesOn(const Heard& h, const Heard& hum) { return alike(h, hum) && (hollow(h) || !hollow(hum)); }

// The same, but most of the voices that play have to say so: songs of one game often share their drums.
bool kinIn(const Heard& a, const Heard& b) {
  size_t of = 0, same = 0;
  for (size_t c = 0; c < a.rows.size() && c < b.rows.size(); ++c) {
    if (a.rows[c].size() < 12 && b.rows[c].size() < 12) continue;
    ++of;
    Heard x, y;
    x.rows[0] = a.rows[c], y.rows[0] = b.rows[c];
    same += kin(x, y);
  }
  return same * 2 >= of && same;
}

// Where the table of songs ends, when the player is seen to look them up in one: the numbers past it are no songs.
// `looks`: for a few numbers, what was read of the cartridge right after asking; the table lies where that goes up by
// the same step with every number, and what stands in it are the places of the songs. `endless`: every number gives
// something, so it must end somewhere.
int tableEnd(const ChipMachine& m, const std::map<int, std::vector<uint32_t>>& looks, const std::vector<uint32_t>& code, bool endless, bool& sure) {
  if (looks.size() < 5) return 256;
  std::map<int, std::set<uint32_t>> read;
  for (const auto& [v, all] : looks) read[v] = std::set<uint32_t>(all.begin(), all.end());
  auto bases = [&](int step) {
    std::vector<uint32_t> found;
    const auto& [v0, first] = *read.begin();
    for (const uint32_t a : first) {
      const uint32_t base = a - uint32_t(v0 * step);
      size_t n = 0;
      for (const auto& [v, all] : read) n += all.count(base + uint32_t(v * step));
      if (n == read.size()) found.push_back(base);
    }
    std::sort(found.begin(), found.end());
    return found;
  };
  const bool free = m.anywhere();
  static const bool each = std::getenv("CHIPLOOK") != nullptr;
  if (each) {
    for (int step = 1; step <= 16; ++step) {
      std::string line = "step " + std::to_string(step) + ":";
      for (const uint32_t b : bases(step)) { char t[40]; std::snprintf(t, sizeof t, " %x:%04x=%02x", b >> 16, b & 0xFFFF, m.cartridge(b)); if (line.size() < 900) line += t; }
      std::fprintf(stderr, "%s\n", line.c_str());
    }
  }
  int end = 256;
  bool loose = false;  // some of the numbers looked at may lie behind the end of the list
  auto table = [&](uint32_t low, uint32_t high, int step, int most) {
    // It is one when the player reads on where its entries point to.
    size_t good = 0;
    int limit = most;
    std::set<uint32_t> different;  // (a row of noughts leads nowhere)
    for (const auto& [v, all] : read) {
      const uint32_t p = m.cartridge(low + uint32_t(v * step)) | m.cartridge(high + uint32_t(v * step)) << 8;
      bool there = false;
      different.insert(p);
      for (const uint32_t a : all) there = there || ((a & 0xFFFF) >= p && (a & 0xFFFF) < p + 3);
      good += there;
    }
    if (different.size() * 2 < read.size() || (loose ? good < 3 : good < read.size())) return;
    if (each) std::fprintf(stderr, "table %x:%04x %x:%04x every %d\n", low >> 16, low & 0xFFFF, high >> 16, high & 0xFFFF, step);
    const uint32_t from = std::max(low, high) & 0xFFFF;
    // (Where a piece of program begins, it has ended.)
    const auto next = std::upper_bound(code.begin(), code.end(), std::max(low, high));
    const bool program = next != code.end() && *next >> 16 == low >> 16 && int((*next - std::max(low, high)) / uint32_t(step)) < most - 1;
    if (program) most = limit = int((*next - std::min(low, high) + uint32_t(step) - 1) / uint32_t(step));
    // Its entries point to about the same part of the cartridge; what comes after them does not.
    auto entry = [&](int v) { return int(m.cartridge(low + uint32_t(v * step)) | m.cartridge(high + uint32_t(v * step)) << 8); };
    int least = 65536, last = 0, misses = 0;
    for (const auto& [v, all] : read) least = std::min(least, entry(v)), last = std::max(last, entry(v));
    const int window = from >= 0x8000 && !free ? 0x8000 : from >= 0x4000 ? 0x4000 : 0, above = from < 0x8000 && !free ? 0x8000 : 0x10000;
    // (Four bytes, the lower ones first: behind the place stands the bank it is in, or its segment. The places then go up
    // and down; the banks are what stays together.)
    auto bankOf = [&](int v) { return int(m.cartridge(high + 1 + uint32_t(v * step)) | m.cartridge(high + 2 + uint32_t(v * step)) << 8); };
    int bankLow = 65536, bankHigh = 0;
    if (step == 4 && m.farPlaces() && high == low + 1) for (const auto& [v, all] : read) bankLow = std::min(bankLow, bankOf(v)), bankHigh = std::max(bankHigh, bankOf(v));
    const bool banked = bankHigh > 0 && bankHigh < 0x100 && bankHigh - bankLow < 0x80;
    // (Three bytes: the third one is the bank it is in.)
    auto here = [&](int v) {
      const uint32_t at = uint32_t(v * step), bank = low >> 16 & 0xFF;
      return !banked && (step != 3 || m.cartridge(std::min(low, high) - 1 + at) == bank || m.cartridge(std::max(low, high) + 1 + at) == bank);
    };
    // (Where the first song's notes begin, right behind it, it surely ends.)
    bool behind = false;
    const int begin = read.begin()->first;
    bool exact = program && (*next - std::min(low, high)) % uint32_t(step) == 0;
    for (int v = entry(0) > int(from) ? 0 : begin; v < limit; ++v) {
      const int p = entry(v), rows = (p - int(from) + step - 1) / step;
      if (p > int(from) && p < int(from) + 0x1000 && rows < limit && here(v)) limit = rows, exact = (p - int(std::min(low, high) & 0xFFFF)) % step == 0;
    }
    if ((limit < most || program) && limit > begin + 1) {
      int fine = 0;
      for (int v = begin; v < limit; ++v) fine += entry(v) > (step == 3 || free ? 0x3FFF : int(from)) && entry(v) < above;
      size_t inside = 0;
      for (const auto& [v, all] : read) inside += v < limit;
      if (fine * 5 >= (limit - begin) * 4 && (!loose || (exact && step > 1 && inside >= 3 && good * 2 >= inside))) {
        while (limit > begin + 1 && (entry(limit - 1) <= (free ? 0x3FFF : int(from)) || entry(limit - 1) >= above)) --limit;
        if (limit <= end) sure = true, end = limit;
        return;
      }
    }
    if (loose) return;
    limit = most;
    for (int v = read.begin()->first; v < limit; ++v) {
      const int p = entry(v), near = step == 3 ? 0x8000 : std::max(1024, last - least);  // (three bytes: each with the bank it is in)
      if (p > int(from) && p < int(from) + 0x1000 && here(v)) {
        const int there = (p - int(from) + step - 1) / step;
        if (there <= limit) limit = there, behind = true;
      }
      if (banked && bankOf(v) >= bankLow - 8 && bankOf(v) <= bankHigh + 8 && (p || bankOf(v))) {
        bankLow = std::min(bankLow, bankOf(v)), bankHigh = std::max(bankHigh, bankOf(v)), misses = 0;
        continue;
      }
      if (p >= least - near && p <= last + near && p >= window && !(window == 0x4000 && p >= above) && !(step == 3 && least >= 0x4000 && last < 0x8000 && (p < 0x4000 || p >= 0x8000))) {
        least = std::min(least, p), last = std::max(last, p), misses = 0;
        continue;
      }
      if (++misses == 2 || p < window || (window == 0x4000 && p >= above)) limit = std::min(limit, v - misses + 1);
    }
    // (Or where what follows can be no place of the kind at all.)
    if (limit + 1 < most && !behind) {
      const int floor = least >= 0x8000 && !free ? 0x8000 : least >= 0x4000 ? 0x4000 : 1, top = least < 0x8000 && !free ? 0x8000 : 0x10000;
      behind = true;
      for (int v = limit; v < limit + 2; ++v) behind = behind && (entry(v) < floor || entry(v) >= top);
    }
    if (limit > 2 && limit <= end) sure = behind && (limit < end || sure), end = limit;
  };
  loose = endless;
  if (endless) {
    // A row of heads, or of anything that goes by the number: it is over where a song finds something else.
    std::vector<std::pair<uint32_t, int>> rows;
    for (int step = 1; step <= 32; ++step) {
      const std::vector<uint32_t> all = bases(step);
      for (size_t i = 0; i < all.size(); ++i) {
        if (i && all[i] == all[i - 1] + 1) continue;
        size_t n = 1;
        while (i + n < all.size() && all[i + n] == all[i] + n) ++n;
        if (int(n) == step) rows.push_back({all[i], step});  // (read whole, one behind the other)
      }
    }
    {
      for (const auto& [base, step] : rows) {
        uint32_t stop = base + uint32_t(256 * step);
        for (const auto& [v, where] : read) {
          if (base + uint32_t(v * step) >= stop) break;  // (that one lies behind it already)
          auto next = where.lower_bound(base + uint32_t(v * step + step));
          // (One that brings another number along reads that one's head as well.)
          for (int also = 0; step > 1 && also < 3 && next != where.end() && (*next - base) % uint32_t(step) == 0; ++also) {
            int n = 0;
            while (n <= step && where.count(*next + uint32_t(n))) ++n;
            if (n != step) break;
            next = where.lower_bound(*next + uint32_t(step));
          }
          if (next != where.end()) stop = std::min(stop, *next);
        }
        const int limit = int(stop - base) / step;
        const bool meets = std::any_of(rows.begin(), rows.end(), [&](const auto& r) { return r.first == stop; });
        int inside = 0;  // (a row only one or two of them are in is chance)
        for (const auto& [v, where] : read) inside += v < limit;
        if (limit > 2 && inside >= 3 && limit < end) end = limit, sure = step > 1 || meets;
        if (each) std::fprintf(stderr, "row %x:%04x every %d: %d\n", base >> 16, base & 0xFFFF, step, limit);
      }
    }
    if (end < 256) return end;
  }
  for (const int step : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}) {
    if (step == 1 && loose) continue;
    if (!loose && (step == 9 || step == 11 || (step > 12 && step < 16))) continue;  // (heads like that lie in a row only here and there)
    const std::vector<uint32_t> all = bases(step);
    if (all.size() > 24) continue;
    // A table of distances: what stands in it is added to where the songs' heads begin.
    for (const uint32_t b : all) {
      if (step > 2 || loose) break;
      const auto& [v0, first] = *read.begin();
      for (const uint32_t a : first) {
        const uint32_t from = a - m.cartridge(b + uint32_t(v0 * step));
        if ((from >> 16) != (b >> 16) || (from & 0xFFFF) + 255 < (b & 0xFFFF) || from > b + 512) continue;
        std::set<int> values;
        bool fits = true;
        for (const auto& [v, where] : read) {
          const uint8_t x = m.cartridge(b + uint32_t(v * step));
          values.insert(x), fits = fits && where.count(from + x) && (from + x < b || from + x > b + uint32_t(v * step));
        }
        if (!fits || values.size() < read.size() - 1 || from == b + uint32_t(v0 * step)) continue;
        int limit = 256;
        for (int v = read.begin()->first; v < limit; ++v) {
          const uint32_t head = from + m.cartridge(b + uint32_t(v * step));
          if (head > b) limit = std::min(limit, int(head - b) / step);
        }
        if (limit > read.rbegin()->first && limit < end) end = limit, sure = false;
        if (each) std::fprintf(stderr, "distances %x:%04x: %d\n", b >> 16, b & 0xFFFF, limit);
      }
    }
    for (const uint32_t b : all) {
      for (const uint32_t c : all) {
        if (b == c || (b >> 16) != (c >> 16)) continue;
        if (c == b + 1) table(b, c, step, 256);
        else if (step == 1 && c > b + 2 && c < b + 256) table(b, c, 1, int(c - b));
        else if (step == 1 && b > c + 2 && b < c + 256) table(b, c, 1, int(b - c));
      }
    }
  }
  return end;
}

// One bit for every song: how often a game does it like that. More than one at a time is nothing it ever asks for.
bool bit(int v) { return v > 0 && !(v & (v - 1)); }
template <class T> bool byBits(const std::map<int, T>& songs, int least) {
  int bits = 0, between = 0, others = 0;
  for (const auto& [v, x] : songs) bits += bit(v), between += v && v < 16 && !bit(v), others += v && !bit(v);
  return bits >= least && between <= 2 && between * 2 <= bits && others <= bits;
}

// The very same song under another number.
bool same(const Heard& a, const Heard& b) { return a.notes == b.notes && a.print == b.print && std::fabs(a.last - b.last) < 0.1; }

std::string hex(uint32_t v) {
  char text[16];
  std::snprintf(text, sizeof text, "%x:%04x", v >> 16, v & 0xFFFF);
  return text;
}

struct Search {
  ChipMachine& m;
  const std::function<bool()>& more;
  const std::function<void(const std::string&)>& say;
  std::vector<std::vector<uint8_t>> warm;  // the game at a few moments of the same music
  double second, frame;
  double patience = 4;  // seconds a function may take to come back
  double steps = 0, timed = 0;  // of the player, those that went with the timer: clocks, and how many
  std::unordered_map<uint32_t, uint64_t> lasted;  // but those that took longer in the game itself may take that long

  Search(ChipMachine& machine, const std::function<bool()>& go, const std::function<void(const std::string&)>& tell) : m(machine), more(go), say(tell), second(machine.clocksASecond()), frame(machine.clocksAFrame()) {}

  // The numbers the program itself hands over this way. (Bit 57: a 68000's C function, which takes them from the stack.)
  std::vector<int> handed(const ChipRecipe& r) const {
    if (ChipMachine::Stored s; !r.poke && r.in >= 8 && m.wideTables()) return m.stored(s) ? s.songs : std::vector<int>();
    return m.handed(r.where, r.poke ? -1 : m.wideTables() && (r.mapper >> 57 & 1) ? 16 + r.in : r.in);
  }
  std::vector<int> named(const ChipRecipe& r) const {
    return r.poke || r.in >= 8 || m.wideTables() ? handed(r) : m.named(r.where, r.in);
  }

  // (on: it goes on from where the last stretch ended; the player's next turn comes when it is due, not at once.)
  void play(const ChipRecipe& r, uint64_t until, bool on = false) {
    if (r.every <= 0) return m.run(until, nullptr);
    double next = on ? due : double(m.clock());
    if (double(m.clock()) < next) m.run(std::min(until, uint64_t(next)), nullptr);
    while (m.clock() < until && !m.lost()) {
      const double now = r.paced ? m.pace() : 0;
      next += now > 0 ? now * r.paced : r.every;
      if (now > 0) steps += now, ++timed;
      if (!turn(r) || !m.call(r.player, r.playerRegisters, r.playerMapper, uint64_t(frame * 3))) return;
      if (double(m.clock()) < next) m.run(std::min(until, uint64_t(next)), nullptr);
      else next = double(m.clock());
    }
    due = next;
  }
  double due = 0;
  // What the song that plays needs before each turn of its player: places the game's interrupt writes ("one picture has passed"), and other
  // functions of the same program (one for the notes, one for the sounds; or one for each voice).
  std::vector<ChipAsk> turns;
  bool turn(const ChipRecipe& r) {
    for (const ChipAsk& a : turns) {
      if (a.way == '!') {
        m.poke(uint16_t(a.at), uint8_t(a.number));
        continue;
      }
      uint8_t registers[kRegisters] = {};
      for (int i = 0; i < 8 && i < kRegisters; ++i) registers[i] = uint8_t(a.number >> (8 * i));
      if (!m.call(a.at, registers, r.playerMapper, uint64_t(frame * 3))) return false;
    }
    return true;
  }

  // To the moment a recipe starts from, and at rest there.
  bool ready(const ChipRecipe& r) {
    m.still(false);
    if (r.poke && r.where > 0xFFFF) m.opening(r.where);
    m.sit(r.hands, r.with);
    m.power();
    m.run(r.warm, nullptr);
    if (m.lost()) return false;
    if (r.free()) return true;
    if (r.here() && !m.arrive(r.where, kArrives)) return false;
    m.rest();
    return true;
  }
  static constexpr uint64_t kArrives = 20000;  // clocks

  // Asks for a song. False when the game did not come back from it.
  bool ask(const ChipRecipe& r, int number) {
    const auto list = r.lists ? r.lists->find(number) : ChipLists::const_iterator();
    if (!r.lists || list == r.lists->end()) return one(r, number);
    for (const ChipAsk& a : list->second) {
      if (a.way == '@') {
        m.poke(uint16_t(a.at), uint8_t(a.number));
      } else if (a.way == '!' || a.way == '_') {
        turns.push_back(a);
      } else if (a.way == '^') {
        uint8_t registers[kRegisters] = {};
        for (int i = 0; i < 8 && i < kRegisters; ++i) registers[i] = uint8_t(a.number >> (8 * i));
        if (!m.call(a.at, registers, r.poke ? r.playerMapper : r.mapper, uint64_t(patience * second))) return false;
      } else if (!one(r, int(a.number))) {
        return false;
      }
    }
    return true;
  }
  bool one(const ChipRecipe& r, int number) {
    if (!r.where && !r.poke) return true;
    if (r.poke && r.where > 0xFFFF) return m.order(r.where, number), true;
    if (r.poke) {
      const uint8_t was = m.peek(uint16_t(r.where));
      for (int i = 0; i < 4; ++i) if ((r.mapper >> i) & 1) m.poke(uint16_t((r.where & ~3u) + uint32_t(i)), r.registers[i]);
      if (r.mapper & ChipRecipe::kBeside) m.poke(uint16_t(r.mapper >> 8), uint8_t(r.mapper >> 24));
      m.poke(uint16_t(r.where), uint8_t(number));
      // (Koei's first games for the NES keep no numbers: where the song stands is written there, two bytes.)
      if (number > 0xFF) m.poke(uint16_t(r.where + 1), uint8_t(number >> 8));
      if (r.once) {
        const double wait = r.every > 0 ? r.every * 0.9 : frame * 1.05;
        play(r, m.clock() + uint64_t(wait));
        m.poke(uint16_t(r.where), was);
      }
      return true;
    }
    uint8_t registers[kRegisters];
    std::memcpy(registers, r.registers, sizeof registers);
    // (The NES has three registers: "7" is a place the number has to stand in, named by the next two. Rare's later games.)
    uint64_t mapper = r.mapper;
    // (The Game Boy: "11" is a place as well, the last pair of registers, and something else may have to stand beside it: Donkey Kong
    // Land's levels have a number for their song and one for its instruments, which are copied into the cartridge's memory first. The
    // Game Gear the same.)
    if (r.in == 11 && m.handsPlaces()) {
      m.poke(uint16_t(registers[6] << 8 | registers[7]), uint8_t(number));
      if (mapper & ChipRecipe::kBeside) m.poke(uint16_t(mapper >> 8), uint8_t(mapper >> 24)), mapper &= ~(ChipRecipe::kBeside | 0xFFFFFF00ull);
    } else if (r.in == 7 && m.registers() == 3) m.poke(uint16_t(registers[3] | registers[4] << 8), uint8_t(number));
    else if (r.in < 8) registers[r.in] = uint8_t(number);
    else m.place(registers, r.in, number);
    uint64_t most = uint64_t(patience * second);
    if (const auto l = lasted.find(r.where); l != lasted.end()) most = std::max(most, std::min(uint64_t(6 * second), l->second + l->second / 3 + uint64_t(0.3 * second)));
    if (r.loaded) m.flags(number & 0xFF);
    // (Part of the game's own course, not a function: it is stopped a moment later, and the game's interrupts play. Fairytale and
    // Neunzehn on the Disk System.)
    if (r.goes) return m.call(r.where, registers, mapper, uint64_t(4 * frame)) || (m.rest(), true);
    return m.call(r.where, registers, mapper, most);
  }

  // Back to the moment, silence asked for first when the game knows it, then the song. `from` = when it was asked for.
  std::vector<ChipWrite> before;  // the chip's registers then
  bool begin(const ChipRecipe& r, int number, uint64_t& from, int moment = -1) {
    m.still(false);
    turns.clear();
    if (moment >= 0) {
      m.back(warm[size_t(moment)]);
    } else if (!ready(r)) {
      return false;
    }
    m.still(r.still), m.hold(r.holds);
    if (r.quiet >= 0) {
      if (!one(r, r.quiet)) return false;
      play(r, m.clock() + uint64_t(0.4 * second));
    }
    before = m.standing();
    m.writes().clear();
    from = m.clock();
    if (number < 0) return true;
    const bool may = !r.poke && !r.goes && r.where && m.wideTables();
    if (may) m.keep(asked);
    if (!ask(r, number)) return false;
    if (may && double(m.clock() - from) > frame * 6) hushed(r, from);
    return true;
  }

  // The function came back late (Koei's): it waited for the old song to go. What sounded meanwhile just as if nothing had been
  // asked is that one, and the new song begins behind it.
  std::vector<uint8_t> asked;  // the machine right before the last question
  void hushed(const ChipRecipe& r, uint64_t& from) {
    const uint64_t until = m.clock();
    std::vector<uint8_t> now;
    m.keep(now);
    std::vector<ChipWrite> mine = m.writes();
    m.back(asked);
    m.writes().clear();
    play(r, until);
    auto notes = [&](const std::vector<ChipWrite>& writes) {
      uint8_t registers[64] = {};
      for (const ChipWrite& w : before) if (w.where < 64) registers[w.where] = w.value;
      std::vector<std::pair<uint64_t, uint32_t>> out;
      for (const ChipWrite& w : writes) if (const uint32_t n = m.note(w, registers); n && !m.silent(registers)) out.push_back({w.time, n});
      return out;
    };
    const auto a = notes(mine), b = notes(m.writes());
    // (Some of its voices may have stopped already: every note is looked up by itself.)
    auto old_ = [&](const std::pair<uint64_t, uint32_t>& n) {
      return std::any_of(b.begin(), b.end(), [&](const auto& k) { return k.second == n.second && std::fabs(double(k.first) - double(n.first)) < frame * 1.5; });
    };
    size_t same = 0;
    while (same < a.size() && old_(a[same])) ++same;
    static const bool each = std::getenv("CHIPLATE") != nullptr;
    if (each) {
      std::string line = "late " + std::to_string(double(until - from) / frame).substr(0, 5) + " pictures; the old song's: " + std::to_string(same) + " of " + std::to_string(a.size()) + ":";
      for (size_t i = 0; i < a.size() && i < 24; ++i) line += (i == same ? " |" : "") + (" " + std::to_string(double(a[i].first - from) / frame).substr(0, 4)) + "=" + std::to_string(a[i].second >> 16) + "." + std::to_string(a[i].second & 0xFFFF);
      line += " || as it was:";
      for (size_t i = 0; i < b.size() && i < 24; ++i) line += (" " + std::to_string(double(b[i].first - from) / frame).substr(0, 4)) + "=" + std::to_string(b[i].second >> 16) + "." + std::to_string(b[i].second & 0xFFFF);
      if (say) say(line);
    }
    const uint64_t old = same ? a[same - 1].first + uint64_t(frame / 2) : from, first = same < a.size() ? a[same].first : until;
    from = std::max(old, first - std::min(first - from, uint64_t(frame * 2)));
    m.back(asked);
    size_t passed = 0;
    while (passed < mine.size() && mine[passed].time < from) m.heard(mine[passed++]);
    before = m.standing();
    m.back(now);
    mine.erase(mine.begin(), mine.begin() + long(passed));
    m.writes() = std::move(mine);
  }

  Heard listen(const ChipRecipe& r, int number, double seconds, int moment = 0) {
    Heard h;
    uint64_t from = 0;
    const uint32_t wild = m.wild;
    h.back = begin(r, number, from, moment);
    if (h.back) play(r, m.clock() + uint64_t(seconds * second));
    h.lost = m.lost(), h.wild = m.wild != wild, h.wilds = m.wild - wild;
    uint8_t registers[64] = {};
    for (const ChipWrite& w : before) if (w.where < 64) registers[w.where] = w.value;
    std::set<uint32_t> pitches;
    uint64_t print = 1;
    std::vector<double> times;
    for (const ChipWrite& w : m.writes()) {
      const uint32_t note = m.note(w, registers);
      if (!note) continue;
      if (m.silent(registers)) continue;
      ++h.notes, h.channels |= 1 << (note >> 16), h.last = double(w.time - from) / second;
      pitches.insert(note);
      times.push_back(h.last);
      if (h.notes <= 24) print = mix(print, note);
      if (h.rows[(note >> 16) & 7].size() < 64) h.rows[(note >> 16) & 7].push_back(uint16_t(note)), h.at[(note >> 16) & 7].push_back(h.last);
    }
    for (size_t a = 0, b = 0; b < times.size(); ++b) {
      while (times[b] - times[a] > 1) ++a;
      h.busiest = std::max(h.busiest, double(b - a + 1));
    }
    h.pitches = int(pitches.size()), h.print = h.notes ? print : 0;
    return h;
  }
};


} // namespace

bool chipRepeats(const std::vector<uint64_t>& v, size_t least, size_t& from, size_t& period) {
  // The shortest stretch the end is made of twice: the prefix function of the row read backwards.
  const size_t n = v.size();
  if (n < least * 2) return false;
  std::vector<uint32_t> z(n);
  for (size_t i = 1, l = 0, r = 0; i < n; ++i) {
    if (i < r) z[i] = uint32_t(std::min(r - i, size_t(z[i - l])));
    while (i + z[i] < n && v[n - 1 - z[i]] == v[n - 1 - i - z[i]]) ++z[i];
    if (i + z[i] > r) l = i, r = i + z[i];
  }
  for (size_t p = least; p < n; ++p) {
    if (z[p] < p && z[p] + p < n) continue;
    if (z[p] < std::min(p, n - p)) continue;
    if (z[p] < p) return false;
    period = p, from = n - p - z[p];
    return true;
  }
  return false;
}

namespace {

// The functions that are called again and again and write to the sound chip: the innermost first, then those around it.
struct Player { uint32_t function; bool byInterrupt; double deep; bool game = false; };  // game: most of the game is under it too
std::vector<Player> whoPlays(ChipMachine& m, Watch& watch, uint64_t& end, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  const double second = m.clocksASecond(), frame = m.clocksAFrame();
  auto run = [&](Watch* w, uint64_t until) {
    while (m.clock() < until && !m.lost()) {
      if (!more()) return false;
      m.run(std::min(until, m.clock() + uint64_t(second)), w);
      m.writes().clear();
    }
    return true;
  };
  std::vector<Player> players;
  for (const double seconds : {45.0, 120.0}) {
    watch = Watch();
    watch.twin = [&m](uint32_t function) { return m.twin(function); };
    m.power();
    if (!run(&watch, uint64_t(seconds * second))) return players;
    end = m.clock();
    auto& nodes = watch.nodes;
    std::vector<uint64_t> under(nodes.size());
    std::vector<int> depth(nodes.size());
    // (An interrupt that comes more than forty times a picture sends a recorded voice, sample by sample through the volume.)
    std::vector<char> voice(nodes.size());
    // (So does a loop that is gone through more than a hundred times in nearly every picture it runs in: Space Harrier's welcome.)
    auto tight = [&](const Watch::Node& n) {
      if (n.times.size() < 1000) return false;
      std::vector<int> each;
      int64_t now = -1;
      for (const uint64_t t : n.times) {
        const int64_t picture = int64_t(double(t) / frame);
        if (picture != now) each.push_back(0), now = picture;
        ++each.back();
      }
      std::nth_element(each.begin(), each.begin() + long(each.size() / 2), each.end());
      return each[each.size() / 2] > 100;
    };
    // (What such an interrupt calls only now and then is no voice: a Master System's comes for every line and for every picture.)
    for (size_t i = 1; i < nodes.size(); ++i) {
      const bool often = double(nodes[i].times.size()) > m.often() * double(end) / frame;
      voice[i] = nodes[i].interrupt ? often : tight(nodes[i]) || (voice[size_t(nodes[i].parent)] && (often || nodes[i].jump));
    }
    for (size_t i = nodes.size(); i-- > 0;) {
      // (Thousands of writes in one call are a recorded voice, not the player.)
      int call = int(i);
      while (call > 0 && nodes[size_t(call)].jump) call = nodes[size_t(call)].parent;
      if (!voice[i]) under[i] += call > 0 ? std::min<uint64_t>(nodes[i].own, 60 * (nodes[size_t(call)].times.size() + 1)) : nodes[i].own;
      if (i) under[size_t(nodes[i].parent)] += under[i];
    }
    for (size_t i = 1; i < nodes.size(); ++i) depth[i] = depth[size_t(nodes[i].parent)] + 1;
    // One small function through which the program calls all others that lie in another bank ("switch, then jump there"):
    // it plays nothing itself, what it jumps to does. It is known by its many callers and many aims.
    std::map<uint32_t, std::pair<std::set<uint32_t>, std::set<uint32_t>>> through;
    for (size_t i = 1; i < nodes.size(); ++i) {
      const Watch::Node& up = nodes[size_t(nodes[i].parent)];
      if (!nodes[i].jump) through[nodes[i].function].first.insert(up.function);
      else if (nodes[i].parent > 0 && !up.jump) through[up.function].second.insert(nodes[i].function);
    }
    auto relay = [&](uint32_t function) {
      auto t = through.find(function);
      if (t == through.end() || t->second.second.size() < 4) return false;
      if (t->second.second.size() >= 40) return true;  // (a loop that jumps to the game's tasks, the sound one of them)
      // (Its callers may all come through one more, which puts the bank back afterwards.)
      for (int up = 0; up < 2 && t->second.first.size() == 1; ++up) {
        const auto next = through.find(*t->second.first.begin());
        if (next == through.end()) break;
        t = next;
      }
      return t->second.first.size() >= 6;  // (a player's own list of commands has a caller for every voice at most)
    };
    if (say && std::getenv("CHIPEACH")) {
      for (const auto& [function, t] : through) if (t.second.size() >= 3) say("  " + hex(function) + ": " + std::to_string(t.first.size()) + " callers, jumps to " + std::to_string(t.second.size()) + (relay(function) ? ", a way to other banks" : ""));
      std::vector<std::pair<uint64_t, uint32_t>> loud;
      for (size_t i = 1; i < nodes.size(); ++i) if (nodes[i].own) loud.push_back({nodes[i].own, uint32_t(i)});
      std::sort(loud.rbegin(), loud.rend());
      for (size_t k = 0; k < loud.size() && k < 6; ++k) {
        std::string line = "  " + std::to_string(loud[k].first) + " writes by";
        for (int i = int(loud[k].second); i > 0; i = nodes[size_t(i)].parent) line += (nodes[size_t(i)].jump ? " >" : " ") + hex(nodes[size_t(i)].function) + (nodes[size_t(i)].interrupt ? "!" : "") + "*" + std::to_string(nodes[size_t(i)].times.size());
        say(line);
      }
    }
    struct Who { uint64_t covers = 0, deep = 0, interrupts = 0; std::vector<uint64_t> times; };
    std::map<uint32_t, Who> who;
    for (size_t i = 1; i < nodes.size(); ++i) {
      if (!under[i] || (nodes[i].jump ? nodes[size_t(nodes[i].parent)].jump || !relay(nodes[size_t(nodes[i].parent)].function) : relay(nodes[i].function))) continue;
      bool inner = false, interrupt = nodes[i].interrupt;
      for (int p = nodes[i].parent; p > 0; p = nodes[size_t(p)].parent) inner = inner || (nodes[size_t(p)].function == nodes[i].function && !nodes[size_t(p)].jump), interrupt = interrupt || nodes[size_t(p)].interrupt;
      if (inner) continue;
      Who& x = who[nodes[i].function];
      x.covers += under[i], x.deep += under[i] * uint64_t(depth[i]), x.interrupts += interrupt ? under[i] : 0;
      x.times.insert(x.times.end(), nodes[i].times.begin(), nodes[i].times.end());
    }
    if (say) say("looked " + std::to_string(int(double(end) / second)) + " s, " + std::to_string(under[0]) + " writes to the sound chip, " + std::to_string(nodes.size()) + " places" + (m.lost() ? ", lost" : ""));
    if (under[0] < 200 && seconds < 100) continue;
    // How much is under each function: a player has a few dozen of its own, the loop around the whole game hundreds.
    std::map<uint32_t, std::set<uint32_t>> beneath;
    for (size_t i = 1; i < nodes.size(); ++i) {
      for (int p = nodes[i].parent; p > 0; p = nodes[size_t(p)].parent) if (who.count(nodes[size_t(p)].function)) beneath[nodes[size_t(p)].function].insert(nodes[i].function);
    }
    for (const double share : {0.85, 0.6, 0.35, 0.2}) {
      for (auto& [function, x] : who) {
        if (double(x.covers) < share * double(under[0]) || x.times.size() < 60) continue;
        std::sort(x.times.begin(), x.times.end());
        const double mean = double(x.times.back() - x.times.front()) / double(x.times.size() - 1);
        // (It may rest while there is no music, and run a few times in a row once a picture.)
        std::vector<uint64_t> gaps;
        for (size_t i = 1; i < x.times.size(); ++i) gaps.push_back(x.times[i] - x.times[i - 1]);
        std::sort(gaps.begin(), gaps.end());
        const double middle = double(gaps[gaps.size() / 2]), tenth = double(gaps[gaps.size() * 9 / 10]);
        if (say && std::getenv("CHIPEACH")) say("  share " + std::to_string(share).substr(0, 4) + ": " + hex(function) + " covers " + std::to_string(100 * x.covers / under[0]) + "%, " + std::to_string(x.times.size()) + " times, gaps " + std::to_string(middle / frame).substr(0, 5) + " and " + std::to_string(tenth / frame).substr(0, 5) + " pictures, deep " + std::to_string(double(x.deep) / double(x.covers)).substr(0, 4));
        const double deep = double(x.deep) / double(x.covers);
        // (An interrupt's own function may count the time itself, in smaller steps than any other.)
        if (middle > frame * 8 || tenth > frame * 16 || mean < frame / (x.interrupts * 2 > x.covers && deep < 2.5 ? 24 : 12)) continue;
        const bool game = beneath[function].size() > 150, known = std::any_of(players.begin(), players.end(), [&](const Player& p) { return p.function == function; });
        if (known || (game && !players.empty())) continue;
        // (Those called a few times in a row are likely one voice's part: last. After them, those that are the whole game.)
        players.push_back({function, x.interrupts * 2 > x.covers, (middle < frame * 0.5 ? deep * 0.001 : deep) * (game ? 1e-6 : 1), game});
      }
      if (std::any_of(players.begin(), players.end(), [](const Player& p) { return !p.game; })) break;
      if (share < 0.3) break;
    }
    if (!players.empty()) break;
  }
  std::sort(players.begin(), players.end(), [](const Player& a, const Player& b) { return a.deep > b.deep; });
  if (players.size() > 3) players.erase(players.begin() + 2, players.end() - 1);
  return players;
}

} // namespace

// Is it a tune by its notes? A tune goes by small steps, in tune with itself; what a player makes of data that is no song
// leaps about, and often past the end of its list of pitches. 1 = yes, -1 = no, 0 = cannot be told.
static int sings(const ChipMachine& m, const Heard& h, std::string* why = nullptr) {
  int steps = 0, leaps = 0;
  auto fits = [](const std::set<double>& heights) {
    double tuned = -1;
    for (int shift = 0; shift < 20; ++shift) {
      size_t fit = 0;
      for (const double p : heights) fit += std::fabs(p - shift / 20.0 - std::round(p - shift / 20.0)) < 0.13;
      tuned = std::max(tuned, double(fit) / double(heights.size()));
    }
    return tuned;
  };
  std::set<double> heights;
  double alone = 0, voices = 0;
  for (size_t c = 1; c < h.rows.size(); ++c) {
    std::set<double> own;
    double before = -1;
    // (Some players rest a voice between two notes by the lowest pitch there is: that one is no note.)
    double lowest = 1000;
    int rests = 0, lone = 0;
    std::vector<double> high;
    for (const uint16_t low : h.rows[c]) {
      bool fine = false;
      high.push_back(m.height(uint32_t(c) << 16 | low, fine));
      if (high.back() >= 0) lowest = std::min(lowest, high.back());
    }
    for (size_t i = 0; i < high.size(); ++i) if (high[i] >= 0 && high[i] < lowest + 2.1) {
      ++rests;
      lone += (i == 0 || high[i - 1] > lowest + 3) && (i + 1 == high.size() || high[i + 1] > lowest + 3);
    }
    const bool resting = rests >= 4 && rests * 4 > int(high.size()) && lone * 4 > rests * 3;
    for (const uint16_t low : h.rows[c]) {
      bool fine = false;
      const double here = m.height(uint32_t(c) << 16 | low, fine);
      if (here < 0) continue;  // (no pitch: many a voice begins with one, in Phantasy Star every one)
      if (resting && here < lowest + 2.1) continue;
      if (fine && here < 100) heights.insert(here), own.insert(here);
      if (before >= 0 && std::fabs(here - before) >= 0.4) ++steps, leaps += std::fabs(here - before) > 12.6;
      before = here;
    }
    if (own.size() >= 4) alone += fits(own), ++voices;
  }
  double tuned = heights.size() >= 4 ? fits(heights) : -1;
  if (m.detunes() && voices) tuned = std::max(tuned, alone / voices);
  const double leapt = steps >= 6 ? double(leaps) / steps : -1;
  if (why) {
    // (for studies: how much of it lies in one scale)
    std::array<double, 12> of{};
    double all = 0, best = 0;
    for (const auto& row : h.rows) for (const uint16_t low : row) {
      bool fine = false;
      const double here = m.height(uint32_t(&row - &h.rows[0]) << 16 | low, fine);
      if (here >= 0 && fine) of[size_t(std::lround(here)) % 12] += 1, all += 1;
    }
    for (int key = 0; key < 12; ++key) {
      double in = 0;
      for (const int s : {0, 2, 4, 5, 7, 9, 11}) in += of[size_t((key + s) % 12)];
      best = std::max(best, in);
    }
    char t[90];
    std::snprintf(t, sizeof t, " [leaps %.2f of %d, tuned %.2f, scale %.2f]", leapt, steps, tuned, all > 0 ? best / all : 0.0);
    *why = t;
  }
  if (leapt > 0.45 || (tuned >= 0 && tuned < 0.6)) return -1;
  return leapt >= 0 && leapt <= 0.3 && (tuned < 0 || tuned >= 0.7) ? 1 : 0;
}
// Long lists: numbers past the end of the game's own make the player play whatever lies there. Those go.
void chipWeigh(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, ChipFinds& finds, std::string* kinds, const std::function<std::set<int>(const ChipRecipe&)>& asked) {
  if (kinds) kinds->assign(finds.recipes.size(), 's');
  Search search(m, more, say);
  struct Judged { int good = 0, bad = 0, unsure = 0; std::vector<int> sings; std::vector<Heard> heard; };
  std::vector<Judged> judged(finds.recipes.size());
  std::vector<uint8_t> proven(finds.recipes.size()), led(finds.recipes.size());  // its songs lie in a table of the game's, whose end is known or not
  for (size_t i = 0; i < finds.recipes.size() && more(); ++i) {
    std::vector<int> numbers;
    if (m.addressed() && finds.recipes[i].lists) {  // (what the program itself does: chipCalled)
      proven[i] = 1;
      continue;
    }
    for (const ChipSong& s : finds.songs[i]) numbers.push_back(s.number);
    if (numbers.size() < 4) continue;
    ChipTables seen;
    const std::vector<int> beyond = chipBeyond(m, finds.recipes[i], numbers, more, nullptr, &seen);
    auto& songs = finds.songs[i];
    songs.erase(std::remove_if(songs.begin(), songs.end(), [&](const ChipSong& s) { return std::binary_search(beyond.begin(), beyond.end(), s.number); }), songs.end());
    proven[i] = seen.inside >= 4 && size_t(seen.inside) * 4 >= songs.size() * 3;
    led[i] = !proven[i] && seen.inside + seen.led >= 4 && size_t(seen.inside + seen.led) * 4 >= songs.size() * 3;
    if (say && (!beyond.empty() || proven[i])) say("  list " + std::to_string(i) + ": " + std::to_string(beyond.size()) + " of " + std::to_string(numbers.size()) + " lie behind the end of the game's own" + (proven[i] ? "; the others are in it" : ""));
    if (kinds) (*kinds)[i] = proven[i] ? 'p' : led[i] ? 'l' : songs.empty() && !beyond.empty() ? 'e' : 's';
    if (say && led[i]) say("  list " + std::to_string(i) + ": the game looks them up, no end seen");
  }
  for (size_t i = 0; i < finds.recipes.size(); ++i) {
    const ChipRecipe& r = finds.recipes[i];
    if (finds.songs[i].size() < 16 || !more()) continue;
    if (!search.ready(r)) continue;
    search.warm.resize(1);
    m.keep(search.warm[0]);
    for (const ChipSong& s : finds.songs[i]) {
      int v = 2;
      Heard h;
      if (s.music) {
        h = search.listen(r, s.number, 10), v = sings(m, h);
        ++(v > 0 ? judged[i].good : v < 0 ? judged[i].bad : judged[i].unsure);
      }
      judged[i].sings.push_back(v), judged[i].heard.push_back(std::move(h));
    }
  }
  std::vector<const Heard*> all;  // what stays, of every list
  for (size_t i = 0; i < finds.recipes.size(); ++i) {
    const Judged& j = judged[i];
    if (j.sings.empty()) continue;
    if (say && std::getenv("CHIPEACH")) {
      for (size_t k = 0; k < j.heard.size(); ++k) {
        std::string why;
        if (j.sings[k] != 2) sings(m, j.heard[k], &why);
        std::string line = "    song " + std::to_string(finds.songs[i][k].number) + (j.sings[k] == 2 ? " short" : j.sings[k] > 0 ? " sings" : j.sings[k] < 0 ? " does not" : " ?") + ", " + std::to_string(j.heard[k].notes) + " notes, last " + std::to_string(int(j.heard[k].last)) + " s" + why + ":";
        for (size_t c = 0; c < 8; ++c) {
          for (size_t n = 0; n < j.heard[k].rows[c].size() && n < 8; ++n) {
            bool fine = false;
            line += (n ? "," : " | ") + std::to_string(int(std::lround(m.height(uint32_t(c) << 16 | j.heard[k].rows[c][n], fine))));
          }
        }
        say(line);
      }
    }
    auto& songs = finds.songs[i];
    const size_t had = songs.size();
    char kind = proven[i] ? 'p' : led[i] ? 'l' : 'k';
    std::vector<ChipSong> kept;
    std::vector<const Heard*> its;
    auto keep = [&](size_t k) { kept.push_back(songs[k]), its.push_back(&j.heard[k]); };
    // Some of them the program itself asks for by their numbers. Up to the highest of those it is the game's own list, whatever
    // the ear says of it: quick chords and vibrato sound like no tune (Prince of Persia, Road Rash on the Master System).
    int sure = -1;
    if (!proven[i] && !led[i]) {
      std::set<int> names = asked ? asked(finds.recipes[i]) : std::set<int>(), tunes;
      for (const int v : search.named(finds.recipes[i])) names.insert(v);
      for (const ChipSong& s : finds.songs[i]) if (names.count(s.number)) sure = std::max(sure, s.number), s.music ? void(tunes.insert(s.number)) : void();
      if (tunes.size() < 2) sure = -1;
      if (say && std::getenv("CHIPEACH")) {
        std::string line = "  the program names";
        for (const int v : names) line += " " + std::to_string(v);
        say(line + ", sure up to " + std::to_string(sure));
      }
    }
    // The list is at its best up to here.
    double score = 0, best = 2;
    size_t end = 0;
    for (size_t k = 0; k < songs.size(); ++k) {
      score += j.sings[k] == 2 ? 0 : j.sings[k] > 0 ? 1 : j.sings[k] < 0 ? -1.2 : -0.4;
      if (score > best) best = score, end = k + 1;
    }
    // (Effects between the songs: then what does not sing is one.)
    const bool mixed = !end && j.good >= 8 && j.bad <= j.good + j.good / 4;
    // (Commodore 64: a game with a song or two, then whatever lies behind them: Last Ninja III.)
    if (!end && !mixed && m.loose() == 2) {
      size_t k = 0;
      while (k < songs.size() && j.sings[k] == 2) ++k;
      if (k < songs.size() && songs[k].number < 2 && j.sings[k] >= 0) {
        for (end = k + 1; end < songs.size() && j.sings[end] == 1 && songs[end].number == songs[end - 1].number + 1;) ++end;
      }
    }
    if (proven[i]) {
      for (size_t k = 0; k < songs.size(); ++k) keep(k);
    } else if (led[i] && j.good >= 4) {
      for (size_t k = 0; k < songs.size(); ++k) keep(k), kept.back().music = kept.back().music && j.sings[k] >= 0;
    } else if (!j.good && j.unsure >= 16) {
      kind = 'd';
      // (Not one among them that sings.)
      for (size_t k = 0; k < songs.size(); ++k) if (songs[k].number <= sure) keep(k);
    } else if (j.bad >= 4 && j.bad * (m.detunes() ? 2 : 6) > j.good && !mixed) {      const bool places = finds.recipes[i].in >= 8;
      // (A few in between that leap are tunes with quick figures; and what follows goes only when it is worse than chance.)
      auto count = [&](size_t from, size_t to) {
        std::pair<int, int> n{0, 0};
        for (size_t k = from; k < to; ++k) n.first += j.sings[k] == 1, n.second += j.sings[k] < 0;
        return n;
      };
      const auto [good, bad] = count(0, end);
      const auto [more, worse] = count(end, songs.size());
      const bool all = !places && bad * 5 <= good * 2 && good >= 8, rest = all && worse * 5 <= std::max(more * 3, 10);
      for (size_t k = 0; k < songs.size(); ++k) if (songs[k].number <= sure || ((places || rest || k < end) && (all || j.sings[k] >= 0))) keep(k);
    } else {
      for (size_t k = 0; k < songs.size(); ++k) {
        keep(k);
        // (Drums played as quick slides on the tune's own voices leap about: with many notes it is a song all the same.)
        const bool drummed = m.detunes() && j.heard[k].notes >= 60 && j.heard[k].pitches >= 6;
        // (In a list that sings, one that leaps is a tune with quick figures: only where effects are mixed in it is one of them.)
        if (mixed && j.sings[k] <= 0 && !drummed) kept.back().music = false;
      }
    }
    // The same few tunes again and again, only begun elsewhere or asked for in another way: one of each is enough.
    std::vector<uint8_t> again(kept.size());
    int known = 0, tunes = 0;
    for (size_t k = 0; k < kept.size(); ++k) {
      if (!kept[k].music) continue;
      ++tunes;
      for (const Heard* o : all) again[k] = again[k] || kin(*o, *its[k]);
      for (size_t l = 0; l < k && !again[k]; ++l) again[k] = kept[l].music && !again[l] && kin(*its[l], *its[k]);
      known += again[k];
    }
    // (In a list the program itself speaks for, the songs' whole rounds tell it better, once they are measured.)
    const bool thin = known >= 8 && known * 2 > tunes && !proven[i] && sure < 0;
    if (kinds) (*kinds)[i] = thin ? 't' : kind == 'k' && kept.size() < songs.size() ? 'd' : kind;
    songs.clear();
    for (size_t k = 0; k < kept.size(); ++k) {
      if (thin && again[k]) continue;
      songs.push_back(kept[k]);
      if (kept[k].music) all.push_back(its[k]);
    }
    if (thin && say) say("  " + std::to_string(known) + " of " + std::to_string(tunes) + " tunes are known ones");
    if (say) say("  list " + std::to_string(i) + ": " + std::to_string(j.good) + " sing, " + std::to_string(j.bad) + " do not, " + std::to_string(j.unsure) + " cannot be told; " + std::to_string(songs.size()) + " of " + std::to_string(had) + " stay");
  }
  for (size_t i = finds.recipes.size(); i-- > 0;) {
    if (!finds.songs[i].empty()) continue;
    finds.songs.erase(finds.songs.begin() + long(i)), finds.recipes.erase(finds.recipes.begin() + long(i));
  }
}

// Where the program lies in memory next to everything else, every number past the end of a list plays something, and often
// pieces of the real songs. So: up to the last number the program names; without names, the first numbers in a row, and
// others only when they go like a song. (Measured on 110 games whose songs are known from outside.)
static void prune(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, ChipFinds& finds, const std::function<std::set<int>(const ChipRecipe&)>& asked) {
  Search search(m, more, say);
  std::vector<uint8_t> spoken(finds.recipes.size()), silent(finds.recipes.size());  // the program names songs of it; it names none
  for (size_t i = 0; i < finds.recipes.size() && more(); ++i) {
    const ChipRecipe& r = finds.recipes[i];
    std::vector<ChipSong>& songs = finds.songs[i];
    if (songs.size() < 3 || !search.ready(r)) continue;
    std::sort(songs.begin(), songs.end(), [](const ChipSong& a, const ChipSong& b) { return a.number < b.number; });
    search.warm.resize(1);
    m.keep(search.warm[0]);
    enum { kPoor = -2, kUnsure = 0, kDense = 2 };
    std::vector<int> grade;
    std::vector<Heard> each;
    std::map<int, uint64_t> prints;
    std::vector<uint8_t> copy;
    for (const ChipSong& s : songs) {
      const Heard h = search.listen(r, s.number, 20);
      int groups = 0, again = 0, steps = 0, leaps = 0;
      for (size_t c = 0; c < h.rows.size(); ++c) {
        std::map<std::array<int, 3>, int> of;
        std::vector<int> high;
        for (const uint16_t low : h.rows[c]) {
          bool fine = false;
          high.push_back(int(std::lround(m.height(uint32_t(c) << 16 | low, fine))));
        }
        for (size_t k = 0; k + 2 < high.size(); ++k) ++groups, ++of[{high[k], high[k + 1], high[k + 2]}];
        for (size_t k = 1; k < high.size(); ++k) if (high[k] != high[k - 1]) ++steps, leaps += std::abs(high[k] - high[k - 1]) > 12;
        for (const auto& [g, n] : of) again += n > 1 ? n : 0;
      }
      const double rate = h.notes / std::max(1.0, h.last);
      const bool dense = h.notes >= 60 && h.pitches >= 4 && rate >= 5 && rate < 45 && again * 2 >= groups && leaps * 100 <= steps * 72;
      static const bool each_ = std::getenv("CHIPEACH") != nullptr;
      if (say && each_) {
        char text[160];
        std::snprintf(text, sizeof text, "    %d: %zu notes, %zu high, %.1f a second, %d of %d groups again, %d of %d leaps, %.1f s, voices %zu %zu %zu", s.number, size_t(h.notes), size_t(h.pitches), rate, again, groups, leaps, steps, h.last, h.rows[0].size(), h.rows[1].size(), h.rows[2].size());
        say(text);
      }
      grade.push_back(dense ? kDense : (rate < 3 || h.notes < 12) && s.music ? kPoor : kUnsure);
      copy.push_back(s.number >= 128 && prints.count(s.number - 128) && prints[s.number - 128] == h.print);
      prints[s.number] = h.print, each.push_back(h);
    }
    std::set<int> names = asked ? asked(r) : std::set<int>();
    for (const int v : search.named(r)) names.insert(v);
    int top = -1, known = 0;
    for (size_t k = 0; k < songs.size(); ++k) if (names.count(songs[k].number) && !copy[k]) top = songs[k].number, ++known;
    if (known < 2) top = -1;
    std::vector<uint8_t> stay(songs.size());
    // Every so many numbers a song, the others are its voices.
    int every = 0, rest = 0;
    std::vector<int> good;
    for (size_t k = 0; k < songs.size(); ++k) if (grade[k] == kDense && !copy[k]) good.push_back(songs[k].number);
    for (int n = 16; n > 4 && !every && good.size() >= 4 && m.loose() > 1; --n) {
      std::vector<int> of(static_cast<size_t>(n));
      for (const int v : good) ++of[size_t(v % n)];
      const auto most = std::max_element(of.begin(), of.end());
      if (*most >= 4 && size_t(*most) * 10 >= good.size() * 8) every = n, rest = int(most - of.begin());
    }
    // (The same said by the numbers it names.)
    std::vector<int> said;
    for (size_t k = 0; k < songs.size(); ++k) if (names.count(songs[k].number) && grade[k] != kPoor) said.push_back(songs[k].number);
    for (int n = 16; n > 4 && !every && said.size() >= 4 && m.loose() > 1; --n) {
      if (std::all_of(said.begin(), said.end(), [&](int v) { return v % n == said[0] % n; })) every = n, rest = said[0] % n;
    }
    silent[i] = known < 2;
    if (r.lists && m.addressed()) {  // (what the program itself does: only copies go)
      std::fill(stay.begin(), stay.end(), uint8_t(1));
    } else if (every) {
      for (size_t k = 0; k < songs.size(); ++k) stay[k] = songs[k].number % every == rest && grade[k] != kPoor;
    } else if (top >= 0) {
      int last = top;
      for (size_t k = 0; k < songs.size(); ++k) {
        const int v = songs[k].number;
        if (v > top && v == last + 1 && grade[k] != kPoor) last = v;
        stay[k] = v <= last && (grade[k] != kPoor || names.count(v));
      }
    } else if (m.loose() == 1 && std::count_if(songs.begin(), songs.end(), [](const ChipSong& s) { return s.music; }) < 12) {
      std::fill(stay.begin(), stay.end(), uint8_t(1));
    } else {
      bool first = true;
      for (size_t from = 0, to; from < songs.size(); from = to, first = false) {
        for (to = from + 1; to < songs.size() && songs[to].number - songs[to - 1].number <= 2;) ++to;
        const int dense = int(std::count(grade.begin() + long(from), grade.begin() + long(to), int(kDense)));
        const int poor = int(std::count(grade.begin() + long(from), grade.begin() + long(to), int(kPoor)));
        if ((first && songs[from].number <= 4) || (dense >= 2 && dense > poor)) {
          size_t end = from;
          if (to - from <= 12) {
            for (size_t k = from; k < to; ++k) if (grade[k] == kDense) end = k + 1;
          } else {
            // (Nearly every number gives something: as far as the good ones outweigh the others.)
            double score = 0, best = 0;
            for (size_t k = from; k < to; ++k) {
              score += grade[k] == kDense ? 1 : grade[k] == kPoor ? -1 : songs[k].music ? -0.5 : -0.15;
              if (score > best) best = score, end = k + 1;
            }
            if (end == from) continue;
          }
          if (end == from && poor && to - from > 2) continue;
          while (end < to && grade[end] != kPoor) ++end;
          std::fill(stay.begin() + long(from), stay.begin() + long(end), uint8_t(1));
        } else {
          for (size_t k = from; k < to; ++k) stay[k] = grade[k] == kDense;
        }
      }
    }
    const size_t had = songs.size();
    std::vector<ChipSong> kept;
    // (The same tune under another number, or begun elsewhere: once is enough.)
    for (size_t k = 0; k < songs.size(); ++k) {
      if (!stay[k] || copy[k] || each[k].notes < 20 || hollow(each[k])) continue;
      for (size_t l = 0; l < k && !copy[k]; ++l) {
        copy[k] = stay[l] && !copy[l] && each[l].notes >= 20 && !hollow(each[l]) && (alike(each[k], each[l]) || kinIn(each[k], each[l]));
      }
    }
    for (size_t k = 0; k < songs.size(); ++k) if (stay[k] && !copy[k]) kept.push_back(songs[k]), spoken[i] |= top >= 0 && grade[k] == kDense;
    if (say) {
      std::string line = "  list " + std::to_string(i) + ": " + std::to_string(kept.size()) + " of " + std::to_string(had) + " stay" + (every ? ", every " + std::to_string(every) : top >= 0 ? ", named up to " + std::to_string(top) : "") + ":";
      for (size_t k = 0; k < songs.size(); ++k) line += " " + std::to_string(songs[k].number) + (grade[k] == kDense ? "+" : grade[k] == kPoor ? "-" : "") + (stay[k] && !copy[k] ? "" : "x");
      line += "; names";
      for (const int v : names) line += " " + std::to_string(v);
      say(line);
    }
    songs.swap(kept);
  }
  // (One list is spoken for: another one, of which the program names nothing, is a way into the same player from behind.)
  if (std::count(spoken.begin(), spoken.end(), 1)) for (size_t i = 0; i < finds.songs.size(); ++i) if (silent[i]) finds.songs[i].clear();
  for (size_t i = finds.recipes.size(); i-- > 0;) {
    if (!finds.songs[i].empty()) continue;
    finds.songs.erase(finds.songs.begin() + long(i)), finds.recipes.erase(finds.recipes.begin() + long(i));
  }
}

static ChipFinds chipSearchIn(ChipMachine& m, Watch watch, const uint32_t player, const bool byInterrupt, const uint64_t end, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, bool& rich, const std::function<double()>& left, const bool voices = false, const std::vector<uint32_t>& without = {}) {
  ChipFinds finds;
  const double second = m.clocksASecond(), frame = m.clocksAFrame();
  const bool pairs = m.registers() == 8 && !m.wideTables();  // (a Game Boy's registers come in pairs, a Famicom's do not, nor do a 68000's)
  Search search(m, more, say);
  search.patience = 1;  // (hundreds of functions are tried)
  auto tell = [&](const std::string& text) { if (say) say(text); };
  auto run = [&](Watch* w, uint64_t until) {
    while (m.clock() < until && !m.lost()) {
      if (!more()) return false;
      m.run(std::min(until, m.clock() + uint64_t(second)), w);
      m.writes().clear();
    }
    return true;
  };
  // (No player: the other processor plays all by itself, and this one only tells it what.)
  const bool told = !player;
  std::vector<CallFrame> calls;
  m.still(false);
  if (!told) {
    // What does it remember?
    watch.look = Watch::Look::Memory, watch.player = player, watch.fresh();
    m.power();
    if (!run(&watch, end)) return finds;
    calls = watch.calls;
    if (calls.size() < 30) return finds;
  }
  // Who else writes there? And every note of the game as it is.
  watch.look = told ? Watch::Look::Told : Watch::Look::Callers, watch.fresh(), watch.calls.clear();
  // (A Famicom's two or three steps. Elsewhere the ways there are do without.)
  if (m.registers() == 3) watch.few = uint64_t(16 * second / 1789773.0) + 1;
  m.power();
  std::vector<uint64_t> heard;
  std::array<std::vector<uint16_t>, 8> game;
  {
    uint8_t registers[64] = {};
    while (m.clock() < end && !m.lost()) {
      if (!more()) return finds;
      m.run(m.clock() + uint64_t(second), &watch);
      for (const ChipWrite& w : m.writes()) if (const uint32_t n = m.note(w, registers); n && !m.silent(registers)) heard.push_back(w.time), game[(n >> 16) & 7].push_back(uint16_t(n));
      m.writes().clear();
    }
  }
  if (told && (heard.size() < 24 || watch.callers.empty())) return finds;
  search.lasted = watch.lasted;
  if (told) {
    std::string which;
    for (const auto& [f, n] : watch.callers) if (which.size() < 200) which += " " + hex(f);
    tell("told what to play: " + std::to_string(watch.callers.size()) + " functions may do it; " + std::to_string(heard.size()) + " notes;" + which);
  }
  else tell("played by " + hex(player) + (byInterrupt ? " from an interrupt" : " from the program") + ", " + std::to_string(calls.size()) + " times; " + std::to_string(watch.callers.size()) + " functions and " + std::to_string(watch.places.size()) + " places may tell it; " + std::to_string(heard.size()) + " notes");

  // What the game itself was seen to ask this function for.
  const std::function<std::set<int>(const ChipRecipe&)> asked = [&](const ChipRecipe& r) {
    std::set<int> out;
    if (r.poke || r.in >= 8 || told) return out;
    const auto c = watch.callers.find(r.where);
    if (c == watch.callers.end()) return out;
    for (const CallFrame& f : c->second.frames) out.insert(int(f.registers[r.in]));
    // (And what is asked of a function around it that only puts the bank in place and hands the number on: Alien 3.)
    for (const auto& [function, w] : watch.callers) {
      if (function == r.where || w.frames.empty()) continue;
      for (int q = 0; q < std::min(m.registers(), 8); ++q) {
        std::set<int> handedOn;
        bool fits = true;
        for (const CallFrame& f : c->second.frames) {
          for (const CallFrame& x : w.frames) {
            if (x.time > f.time || double(f.time - x.time) > frame * 0.01) continue;
            if (x.registers[q] == f.registers[r.in]) handedOn.insert(int(f.registers[r.in]));
            else fits = false;
          }
        }
        if (fits && handedOn.size() >= 2) for (const int v : m.named(function, q)) out.insert(v);
      }
    }
    return out;
  };
  if (std::getenv("CHIPEACH")) {
    for (const auto& [function, c] : watch.callers) {
      std::string line = "  caller " + hex(function) + ": " + std::to_string(c.times) + " times" + (c.holds ? ", holds the player" : "") + ", first " + std::to_string(double(c.first) / second).substr(0, 5) + " s, registers";
      for (size_t i = 0; i < c.frames.size() && i < 6; ++i) line += " " + std::to_string(double(c.frames[i].time) / second).substr(0, 4) + "s:" + std::to_string(c.frames[i].registers[0]) + "." + std::to_string(c.frames[i].registers[1]) + "." + std::to_string(c.frames[i].registers[2]);
      tell(line);
    }
    for (const auto& [address, p] : watch.places) {
      std::string line = "  place " + hex(address) + ": " + std::to_string(p.times) + " times; named";
      for (const int v : m.handed(address, -1)) if (line.size() < 150) line += " " + std::to_string(v);
      tell(line);
    }
  }
  ChipRecipe base;
  base.player = player, base.hands = m.hands(), base.loaded = m.flags(-1);
  double gap = frame, sum = 0, usualOnes = 0, large = 0;
  if (!told) {
  const CallFrame& usual = calls[calls.size() / 2];
  base.player = usual.function;
  base.playerMapper = usual.mapper;
  std::memcpy(base.playerRegisters, usual.registers, kRegisters);
  std::vector<uint64_t> gaps;
  for (size_t i = 1; i < calls.size(); ++i) gaps.push_back(calls[i].time - calls[i - 1].time);
  std::nth_element(gaps.begin(), gaps.begin() + long(gaps.size() / 2), gaps.end());
  gap = double(gaps[gaps.size() / 2]);
  for (const uint64_t g : gaps) large += double(g) > gap * 2;
  if (large > 0.15 * double(gaps.size())) {
    // (A few times in a row, then a pause.)
    gap = 0;
    for (const uint64_t g : gaps) gap += std::min(double(g), frame * 2) / double(gaps.size());
  }
  for (const uint64_t g : gaps) if (double(g) > gap * 0.8 && double(g) < gap * 1.2) sum += double(g), ++usualOnes;
  if (usualOnes > 0.5 * double(gaps.size())) gap = sum / usualOnes;
  if (std::fabs(gap - frame) < frame * 0.01) gap = frame;
  gap = std::round(gap * 64) / 64;
  }
  if (!byInterrupt) base.every = gap;
  base.paced = withTimer(gap, m.pace());
  if (m.pace() > 0 && say && std::getenv("CHIPEACH")) say("  timer " + std::to_string(m.clocksASecond() / m.pace()) + " a second, " + std::to_string(gap / m.pace()) + " of its steps a call");
  const double step = told ? 0 : gap;  // between two calls of the player

  // Everything that may take a song's number, those first to which the program is seen to hand the most numbers.
  struct Try { ChipRecipe recipe; int named; int times; std::vector<int> seen = {}; };  // seen: the numbers the game itself was watched to use
  std::vector<Try> tries;
  for (const auto& [function, c] : watch.callers) {
    if (c.holds || c.frames.empty() || c.times > 4000 || (told && (c.times > 400 || c.handed > uint32_t(c.times) * 64))) continue;
    for (int in = 0; in < m.registers(); ++in) {
      if (pairs && in == 1) continue;  // (the flags)
      ChipRecipe r = base;
      r.where = function, r.in = in;
      const int named = int(m.handed(function, in).size());
      std::set<uint64_t> mappers;
      for (const CallFrame& f : c.frames) {
        // (A 68000's registers have a second byte each: only this one's makes a difference.)
        if (!mappers.insert(m.wideTables() ? f.mapper >> (8 * in) & 0xFF : f.mapper).second || mappers.size() > 2) continue;
        r.mapper = f.mapper;
        std::memcpy(r.registers, f.registers, kRegisters);
        tries.push_back({r, named, c.times});
        for (const CallFrame& g : c.frames) tries.back().seen.push_back(g.registers[in]);
      }
    }
  }
  if (m.registers() == 3) for (const auto& [function, c] : watch.callers) {
    // (A Famicom: the number may wait in a place the function reads first. Rare's later games ask so.)
    if (c.holds || c.frames.empty() || c.times > 60) continue;
    for (const int place : m.asksAt(function)) {
      ChipRecipe r = base;
      r.where = function, r.in = 7, r.mapper = c.frames[0].mapper;
      std::memcpy(r.registers, c.frames[0].registers, kRegisters);
      r.registers[3] = uint8_t(place), r.registers[4] = uint8_t(place >> 8);
      tries.push_back({r, std::max(int(m.handed(uint32_t(place), -1).size()), 3), c.times});
    }
  }
  if (m.wideTables()) for (const auto& [function, c] : watch.callers) {
    // Written in C: the number lies on the stack, as a long word or as a short one.
    if (c.holds || c.frames.empty() || c.times > 4000 || (told && (c.times > 400 || c.handed > uint32_t(c.times) * 64))) continue;
    for (const int in : {3, 1}) {
      const int named = int(m.handed(function, 16 + in).size());
      // (No constant of the program's: then small numbers were seen there, a few times only.)
      if (!named && (c.times > 40 || std::any_of(c.frames.begin(), c.frames.end(), [&](const CallFrame& f) { return in == 3 ? f.given[0] || f.given[1] || f.given[2] : f.given[0] != 0; }))) continue;
      std::set<uint64_t> others;
      for (const CallFrame& f : c.frames) {
        if ((in == 3 && (f.given[0] || f.given[1])) || others.size() > 1) continue;
        ChipRecipe r = base;
        r.where = function, r.in = in, r.mapper = uint64_t(1) << 57;
        std::memcpy(r.registers, f.given, kRegisters);
        uint64_t rest = 0;
        for (int i = 0; i < kRegisters; ++i) rest = rest << 8 | (i == in ? 0 : f.given[i]);
        if (!others.insert(rest).second) continue;
        tries.push_back({r, named, c.times});
        for (const CallFrame& g : c.frames) tries.back().seen.push_back(g.given[in]);
      }
    }
  }
  for (const auto& [address, p] : watch.places) {
    if (p.times > 4000) continue;
    ChipRecipe r = base;
    r.poke = true, r.where = address, r.in = 0;
    if (p.mates) r.mapper = p.mates, std::memcpy(r.registers, p.with, 4);
    const int named = int(m.handed(address, -1).size());
    tries.push_back({r, named, p.times, {p.value}});
    r.once = true;
    tries.push_back({r, named, p.times, {p.value}});
    for (const Watch::Place::Beside& b : p.beside) {
      r.once = false, r.mapper = ChipRecipe::kBeside | uint64_t(b.at) << 8 | uint64_t(b.value) << 24;
      std::memset(r.registers, 0, sizeof r.registers);
      tries.push_back({r, named, p.times, {p.value}});
    }
  }
  std::stable_sort(tries.begin(), tries.end(), [](const Try& a, const Try& b) { return std::min(a.named, 40) != std::min(b.named, 40) ? a.named > b.named : a.times < b.times; });
  const std::vector<Try>& all_ = tries;

  // The moments to start from: music is playing, the game is well awake.
  struct Moment { uint64_t at; uint32_t only = 0; };  // only: where the game calls this function
  std::vector<Moment> moments;
  for (size_t i = 0; i + 12 < heard.size(); ++i) {
    if (heard[i + 12] - heard[i] < 6 * second) {
      moments.push_back({heard[i] + uint64_t(1.5 * second)});
      break;
    }
  }
  moments.push_back({(told ? heard.front() : calls.front().time) + uint64_t(3 * second)});
  moments.push_back({end - uint64_t(second)});
  if (m.wideTables()) {
    // Last of all where the game itself calls them, one function after the other: what else they need is in its place there
    // (addresses, the upper halves of the registers).
    std::vector<std::pair<int, uint32_t>> rare;
    for (const auto& [function, c] : watch.callers) if (!c.holds && !c.frames.empty() && c.times <= 60) rare.push_back({c.times, function});
    std::sort(rare.begin(), rare.end());
    for (size_t i = 0; i < rare.size() && i < 20; ++i) moments.push_back({0, rare[i].second});
    // (A game from a disk may have other programs and songs in memory at any other moment: these first.)
    if (m.loose() == 2) std::rotate(moments.begin(), moments.end() - long(std::min<size_t>(rare.size(), 20)), moments.end());
  }

  // Songs that lie in the cartridge in a shape of their own, told by their address: all of them are asked for, while the game
  // plays nothing itself: right before its first note, in its pauses, in the end.
  if (ChipMachine::Stored stored; !told && m.wideTables() && m.stored(stored) && stored.songs.size() >= 2) {
    std::vector<uint64_t> pauses;
    if (!heard.empty()) for (const double before : {0.6, 2.5, 6.0, 12.0}) if (double(heard.front()) > (before + 1.5) * second) pauses.push_back(heard.front() - uint64_t(before * second));
    for (size_t i = 1; i < heard.size(); ++i) if (heard[i] - heard[i - 1] > uint64_t(3 * second)) pauses.push_back(heard[i - 1] + uint64_t(2 * second));
    pauses.push_back(end - uint64_t(second));
    if (pauses.size() > 10) pauses.erase(pauses.begin() + 9, pauses.end() - 1);
    ChipRecipe best;
    std::map<int, Heard> songs;
    for (const uint64_t moment : pauses) {
      if (!more() || songs.size() * 10 >= stored.songs.size() * 9) break;
      m.still(false);
      m.power();
      Watch light;
      light.twin = watch.twin;
      m.run(moment, &light);
      // (Right after the player was done, as below.)
      const uint64_t until = m.clock() + uint64_t(0.5 * second);
      for (bool met = false; m.clock() < until && !m.lost(); m.run(m.clock() + 1, &light)) {
        bool busy = false, plays = false;
        for (const CallFrame& f : light.stack) busy = busy || f.interrupt, plays = plays || light.nodes[size_t(f.node)].function == player;
        met = met || plays;
        if (met && !busy && !plays) break;
      }
      if (m.lost()) continue;
      ChipRecipe r = base;
      r.warm = m.clock(), r.still = true, r.every = step, r.where = stored.function, r.poke = false, r.in = 8;
      r.mapper = uint64_t(1) << 57 | (stored.base ? uint64_t(1) << 59 : 0);
      std::memset(r.registers, 0, sizeof r.registers);
      for (int i = 0; i < 4; ++i) r.registers[4 + i] = uint8_t(stored.base >> (8 * (3 - i)));
      m.writes().clear();
      m.rest();
      search.warm.assign(1, {});
      m.keep(search.warm[0]);
      const Heard hum = search.listen(r, -1, 3);
      std::map<int, Heard> now;
      std::set<uint64_t> prints;
      size_t asked = 0;
      if (!hum.notes) for (const int v : stored.songs) {
        if (!more() || (++asked > 8 && now.empty())) break;
        const Heard h = search.listen(r, v, 10);
        if (say && std::getenv("CHIPEACH")) say("  " + hex(uint32_t(v)) + ": back " + std::to_string(h.back) + " lost " + std::to_string(h.lost) + " notes " + std::to_string(h.notes));
        if (h.back && !h.lost && h.notes && prints.insert(h.print).second) now[v] = h;
      }
      tell("told by address, " + hex(stored.function) + " (A5 " + hex(stored.base) + "), from " + std::to_string(double(r.warm) / second).substr(0, 5) + " s: " + (hum.notes ? "music is on" : std::to_string(now.size()) + " of " + std::to_string(stored.songs.size()) + " sound"));
      if (now.size() > songs.size()) songs = std::move(now), best = r;
    }
    search.warm.clear();
    if (songs.size() >= 2 && songs.size() * 2 >= stored.songs.size()) {
      finds.recipes.push_back(best), finds.songs.emplace_back();
      for (const auto& [v, h] : songs) {
        ChipSong s;
        s.number = v, s.print = h.print, s.notes = h.pitches >= 4, s.seconds = h.last, s.music = h.last > 6 && s.notes;
        finds.songs.back().push_back(s);
      }
      rich = true;
      return finds;
    }
  }

  struct Good {
    ChipRecipe recipe;
    std::map<int, Heard> songs;
    std::set<uint64_t> prints;
    std::vector<std::pair<int, int>> full;  // (notes, number) of the longer ones, the fullest first
    bool half = false;
    int music = 0, named = 0, native = 0;
    double score = 0;
  };
  std::vector<Good> good;
  // What was found has to be gone through as well: the tries end while a third of the time is left.
  bool late = false;
  auto enough = [&] { return late = late || !more() || (left && !good.empty() && left() < 0.35); };
  struct Solo { ChipRecipe recipe; Heard heard; };
  std::vector<Solo> solos;  // songs that have a function each
  std::map<uint64_t, std::vector<std::vector<uint8_t>>> warm;
  auto settle = [&](Watch& w) {
    // (Right after the player was done: the stack is in order then, which it is not while a game fills its memory with
    // it, and the game is out of every interrupt: what it was doing there would never be done.)
    bool met = told;
    const uint64_t until = m.clock() + uint64_t(0.5 * second);
    while (m.clock() < until && !m.lost()) {
      bool busy = false, plays = false;
      for (const CallFrame& f : w.stack) busy = busy || f.interrupt, plays = plays || w.nodes[size_t(f.node)].function == player;
      met = met || plays;
      if (met && !busy && !plays) break;
      m.run(m.clock() + 1, &w);
    }
  };
  if (without.size() == 1 && without[0] == kItself) moments.clear();
  for (const Moment& where : moments) {
    if (enough()) break;
    const uint64_t moment = where.at;
    const uint32_t only = where.only;
    std::vector<uint8_t> here;
    std::vector<Heard> hums;
    if (only) {
      if (std::any_of(good.begin(), good.end(), [](const Good& g) { return g.music >= 3; })) break;
      search.warm.clear();
      m.still(false);
      m.power();
      for (const CallFrame& f : watch.callers.at(only).frames) {
        const uint64_t before = f.time - std::min<uint64_t>(f.time, 600);
        if (search.warm.size() >= 4 || m.lost()) break;
        if (before < m.clock()) continue;
        m.run(before, nullptr);
        m.writes().clear();
        m.keep(here);
        if (m.arrive(only, Search::kArrives)) {
          if (search.warm.empty()) base.warm = before;
          m.rest();
          m.keep(search.warm.emplace_back());
        }
        m.back(here);
      }
      if (search.warm.empty()) continue;
    } else {
    if (moment >= end || (!warm.empty() && moment < base.warm + uint64_t(second) && base.warm < moment + uint64_t(second))) continue;
    Watch light;
    light.twin = watch.twin;
    m.power();
    m.run(moment, &light);
    settle(light);
    if (m.lost()) continue;
    base.warm = m.clock();
    search.warm.clear();
    for (const double later : {0.0, 0.9, 2.3, 3.8, 5.4, 8.0, 11.0}) {
      if (search.warm.size() >= 4) break;
      if (later > 0) {
        m.back(here);
        m.run(base.warm + uint64_t(later * second), &light);
        settle(light);
      }
      m.keep(here);
      if (m.lost()) break;
      m.rest();
      m.keep(search.warm.emplace_back());
      // (Moments that go on the same way would prove nothing.)
      Heard hum = search.listen(base, -1, 1.5, int(search.warm.size()) - 1);
      bool same = false;
      for (const Heard& h : hums) same = same || alike(h, hum);
      if (same) search.warm.pop_back();
      else hums.push_back(std::move(hum));
    }
    if (hums.empty()) continue;
    }
    // The player alone, without the game around it, when it goes on at the same pace then: nothing else asks for songs
    // meanwhile, and it takes less time. Otherwise with the game first.
    ChipRecipe lone = base;
    lone.still = true, lone.every = step;
    bool alone = false, plays = false;
    for (size_t i = 0; i < search.warm.size() && !alone; ++i) {
      const Heard with = search.listen(base, -1, 6, int(i)), without = search.listen(lone, -1, 6, int(i));
      const double p = pace(with, without);
      plays = plays || (without.back && !without.lost && without.notes);
      alone = without.back && !without.lost && without.notes && p != 0 && std::fabs(p - 1) < 0.02;
    }
    const size_t before = good.size();
    double best = 0;
    bool plenty = false;  // enough was found to stop looking
    // (On a 6502 a place where the player itself counts is no reason to stop looking: Doki Doki Panic.)
    auto weigh = [&](const Good& g) {
      const bool sure = !g.half || m.registers() != 3;
      rich = rich || g.score >= 10, best = std::max(best, g.score), plenty = plenty || (sure && ((g.score >= 80 && g.music >= 4) || (g.native && g.music >= 8)));
    };
    for (const bool single : {alone, !alone}) {
    // (Many numbers answer and none goes on: the game itself cut them off, before its own music began. The player alone
    // may play them on, though nothing sounded at that moment.)
    bool cut = false;
    for (size_t k = before; single && !plays && k < good.size(); ++k) {
      const Good& g = good[k];
      if (g.songs.size() < 12 || size_t(g.music) * 8 > g.songs.size()) continue;
      ChipRecipe r = g.recipe;
      r.still = true, r.every = step;
      std::vector<std::pair<int, int>> most;
      for (const auto& [v, h] : g.songs) most.push_back({h.notes, v});
      std::sort(most.rbegin(), most.rend());
      for (size_t i = 0; i < 4 && i < most.size() && !plays; ++i) {
        const Heard h = search.listen(r, most[i].second, 7);
        plays = cut = h.back && !h.lost && h.last > 5 && h.pitches >= 4;
      }
    }
    if ((plenty && !cut) || (single && !plays)) break;
    if (cut) plenty = false;
    const ChipRecipe& now = single ? lone : base;
    const Heard hum = search.listen(now, -1, 1.5), longHum = search.listen(now, -1, 7);
    // Asks at every moment: the song has to begin at its beginning, whatever was played before it.
    std::map<int, Heard> nearly;  // (one moment alone speaks against it: the game may have asked for something itself just then)
    auto song = [&](const ChipRecipe& r, int v, Heard& first) {
      first = search.listen(r, v, 1.5);
      static const int debugV = std::getenv("CHIPV") ? std::atoi(std::getenv("CHIPV")) : -2;
      if (v == debugV) tell("  try " + hex(r.where) + " r" + std::to_string(r.in) + " v" + std::to_string(v) + ": back " + std::to_string(first.back) + " lost " + std::to_string(first.lost) + " notes " + std::to_string(first.notes) + " like hum " + std::to_string(alike(first, hum)) + " hum notes " + std::to_string(hum.notes));
      if (!first.back || first.lost || !first.notes || goesOn(first, hum)) return false;
      int agree = 0, against = 0;
      for (size_t i = 1; i < search.warm.size(); ++i) {
        const Heard again = search.listen(r, v, 1.5, int(i));
        if (v == debugV) tell("    at " + std::to_string(i) + ": back " + std::to_string(again.back) + " lost " + std::to_string(again.lost) + " notes " + std::to_string(again.notes) + " alike " + std::to_string(alike(again, first)));
        if (!again.back || again.lost || !again.notes) continue;
        if (alike(again, first)) ++agree;
        else if (++against > 1 || r.poke) return false;
      }
      if (against && agree > 1) nearly[v] = first;
      if (against) return false;
      return agree > 0 || (only && search.warm.size() == 1);  // (called once only: nothing to compare with)
    };
    auto count = [&](Good& g) {
      g.music = g.named = g.native = 0, g.full.clear();
      std::vector<int> named = g.recipe.in == 7 && m.registers() == 3 ? m.handed(uint32_t(g.recipe.registers[3] | g.recipe.registers[4] << 8), -1) : search.handed(g.recipe);
      const std::set<int> names(named.begin(), named.end());
      // (A place where the player itself counts gives the same few tunes, each from many points: those count once.)
      std::vector<Heard> tunes;
      std::string which;  // (for the log)
      int all = 0;
      for (const auto& [v, h] : g.songs) {
        Heard longer = search.listen(g.recipe, v, 7);
        if (hum.notes && over(longer, longHum)) continue;  // (silent at first, the game begins its own music later: that says nothing)
        g.named += int(names.count(v));
        if (longer.last > 5 && longer.pitches >= 4) {
          ++all, g.full.emplace_back(longer.notes * __builtin_popcount(longer.channels), v);
          bool known = false;
          for (const Heard& t : tunes) known = known || kin(t, longer);
          if (known) continue;
          g.native += playedBy(game, longer);
          which += " " + std::to_string(v);
          tunes.push_back(std::move(longer));
        }
      }
      g.music = int(tunes.size());
      g.half = g.half || (all > 8 && g.music * 3 < all);
      std::sort(g.full.rbegin(), g.full.rend());
      const double room = g.recipe.in >= 8 || byBits(g.songs, 3) ? double(g.songs.size()) : g.songs.rbegin()->first - g.songs.begin()->first + 1;
      g.score = (g.music + 0.1 * double(g.songs.size() - size_t(g.music))) * std::sqrt(double(g.songs.size()) / room) * (1 + std::min(g.named, 20)) * (g.half ? 0.25 : 1) * (g.native ? 10 : 1);
      tell(std::string(g.recipe.poke ? "place " : "function ") + hex(g.recipe.where) + (g.recipe.poke ? g.recipe.once ? " for a moment" : "" : " register " + std::to_string(g.recipe.in)) + ": " + std::to_string(g.songs.size()) + " songs, " + std::to_string(g.music) + " of them music, " +
           std::to_string(g.named) + " named by the program, " + std::to_string(g.native) + " played by it; counts " + std::to_string(g.score).substr(0, 6) + (g.half ? " (half an address)" : "") + "; music:" + which);
    };
    std::set<uint64_t> waited;
    std::map<uint32_t, int> answering;  // which registers of a function matter
    std::set<uint32_t> places, done, paired;
    // First those that give a tune when they are called once more just as the program called them.
    std::set<uint32_t> hot;
    for (const auto& [function, c] : watch.callers) {
      if (c.holds || c.times > 200 || only) continue;
      int asked = 0;
      for (const CallFrame& f : c.frames) {
        if (enough() || hot.count(function) || ++asked > 6) break;
        ChipRecipe r = now;
        r.where = function, r.in = 0, r.mapper = f.mapper;
        std::memcpy(r.registers, f.registers, kRegisters);
        const Heard h = search.listen(r, r.registers[0], 1.2);
        if (h.back && !h.lost && h.notes && !goesOn(h, hum)) hot.insert(function);
      }
    }
    std::vector<std::pair<Good, std::map<int, Heard>>> doubted;
    std::vector<Try> order = all_;
    std::stable_partition(order.begin(), order.end(), [&](const Try& t) { return !t.recipe.poke && hot.count(t.recipe.where); });
    if (order.size() > 900) order.resize(900);
    for (const Try& t : order) {
      if (enough()) break;
      const ChipRecipe& r0 = t.recipe;
      // (With plenty of songs already, only what the program hands many numbers to may be better.)
      if ((best >= 600 || plenty) && t.named < 4 && (r0.poke || !hot.count(r0.where))) break;
      const bool stacked = !r0.poke && m.wideTables() && (r0.mapper >> 57 & 1);
      const uint32_t key = r0.where << 4 | uint32_t(r0.poke ? r0.once ? 14 : 15 : stacked ? 10 + r0.in : r0.in);
      if (done.count(key) || std::count(without.begin(), without.end(), key)) continue;
      if (only && (r0.poke || r0.where != only)) continue;
      ChipRecipe r = r0;
      r.warm = now.warm, r.still = now.still, r.every = now.every;
      if (only) r.mapper |= ChipRecipe::kHere;
      // Songs told by their place in one register: those the program was seen to name, and what stands beside them.
      if (!r.poke && !pairs && !m.wideTables() && r.in < 2 && paired.insert(r.where << 4 | uint32_t(r.in)).second) {
        Good p;
        p.recipe = r, p.recipe.in = 8 + r.in;
        std::vector<int> all = m.handed(r.where, p.recipe.in);
        if (all.size() > 300) all.resize(300);
        for (const int v : all) {
          if (!more()) break;
          Heard h;
          if (song(p.recipe, v, h) && p.prints.insert(h.print).second) p.songs[v] = h;
        }
        if (p.songs.size() >= 2) count(p), weigh(p), good.push_back(p);
      }
      std::set<uint64_t> some;
      int bad = 0;
      // (Sega's own player has its songs from 81 on: small numbers alone would say nothing.)
      std::vector<int> probes;
      auto probe = [&](int v, size_t most) {
        if (v >= 0 && v < 256 && probes.size() < most && std::find(probes.begin(), probes.end(), v) == probes.end()) probes.push_back(v);
      };
      int top = 70;
      for (const int v : t.seen) probe(v, 4), top = std::max(top, v >= 128 ? 146 : v + 2);
      for (const int v : t.seen) probe(v + 1, 8), probe(v - 1, 8);
      if (top > 128) for (const int v : {129, 130, 132, 137, 145}) probe(v, 32);
      for (const int v : {1, 2, 3, 5, 8, 17, 32, 64}) probe(v, 32);
      const std::vector<int> named = r.in == 7 && m.registers() == 3 ? m.handed(uint32_t(r.registers[3] | r.registers[4] << 8), -1) : search.handed(r);
      for (size_t i = 0; i < named.size() && i < 8; ++i) probe(named[i * named.size() / std::min<size_t>(8, named.size())], 32);
      for (const int v : probes) {
        if (enough()) break;
        Heard h = search.listen(r, v, 1.2);
        // (It may be waiting for the song that plays now to fade away: once it gets all the time it may need.)
        if (!h.back && !h.lost && !r.still && !r.poke && m.wideTables() && waited.insert(uint64_t(r.where) << 1 | (r.mapper >> 57 & 1)).second) {
          const uint64_t was = search.lasted[r.where];
          search.lasted[r.where] = uint64_t(4.2 * second);
          h = search.listen(r, v, 1.2);
          if (!h.back) search.lasted[r.where] = was;
        }
        static const uint32_t debugW = std::getenv("CHIPW") ? uint32_t(std::strtoul(std::getenv("CHIPW"), nullptr, 16)) : 0;  // (one function or place)
        if (debugW && r.where == debugW) {
          std::string line = "  probe " + hex(r.where) + " r" + std::to_string(r.in) + " " + std::to_string(v) + ": back " + std::to_string(h.back) + " lost " + std::to_string(h.lost) + " notes " + std::to_string(h.notes) + " like hum " + std::to_string(alike(h, hum)) + ";";
          for (size_t c = 0; c < 8; ++c) for (size_t k = 0; k < h.rows[c].size() && k < 6; ++k) line += (k ? "," : " " + std::to_string(c) + "=") + std::to_string(h.rows[c][k]);
          tell(line);
        }
        if (!h.back || h.lost) ++bad;
        else if (h.notes && !goesOn(h, hum)) some.insert(h.print);
        if (bad > 5 || some.size() > 3) break;
      }
      if (some.size() < 2 || late) continue;
      if (r.poke) places.insert(r.where);
      else answering[r.where] |= 1 << r.in;
      Good g;
      g.recipe = r;
      nearly.clear();
      for (int v = 0; v < 256; ++v) {
        if (!more()) break;
        Heard h;
        if (song(r, v, h) && g.prints.insert(h.print).second) g.songs[v] = h;
        if (v > top && g.songs.empty() && named.empty()) break;
      }
      if (g.songs.size() >= 2) {
        // One half of an address, not a number: the other half matters too.
        if (r.poke) g.half = places.count(r.where + 1) || places.count(r.where - 1);
        else if (pairs && r.in >= 2) g.half = (answering[r.where] >> (r.in ^ 1)) & 1;
        if (g.songs.size() >= 4) done.insert(key);
        count(g);
        weigh(g);
        good.push_back(g);
      }
      if (g.music < 3 && nearly.size() > 3 && nearly.size() * 2 > g.songs.size()) doubted.push_back({g, nearly});
      // Songs told by their place, in a pair of registers: those the program itself names.
      if (!r.poke && pairs && r.in >= 2 && paired.insert(r.where << 4 | uint32_t(r.in >> 1)).second) {
        Good p;
        p.recipe = r, p.recipe.in = 7 + (r.in >> 1);
        std::vector<int> all = m.handed(r.where, p.recipe.in);
        if (all.size() > 300) all.resize(300);
        for (const int v : all) {
          if (!more()) break;
          Heard h;
          if (song(p.recipe, v, h) && p.prints.insert(h.print).second) p.songs[v] = h;
        }
        if (p.songs.size() >= 2) count(p), weigh(p), good.push_back(p);
      }
    }
    // Next to no music? Then with those the game itself cut short at one moment (Parodius: its logo's silence came just then).
    if (std::none_of(good.begin(), good.end(), [](const Good& g) { return g.music > 2; })) {
      for (auto& [g, songs] : doubted) {
        if (!more()) break;
        const int had = g.music;
        for (const auto& [v, h] : songs) if (g.prints.insert(h.print).second) g.songs[v] = h;
        if (g.songs.size() > 3) count(g);
        if (g.music > 2 && g.music > had * 2) weigh(g), good.push_back(g);
        else if (g.songs.size() >= 12) good.push_back(g);  // (the player alone may play them on: Detana!! TwinBee)
      }
    }
    // Nothing takes a number? Then what the game was seen to call, just as it did: some have a function for every song.
    for (const auto& [function, c] : watch.callers) {
      if (best >= 10 || c.holds || c.times > 60) continue;
      for (const CallFrame& f : c.frames) {
        if (enough()) break;
        ChipRecipe r = now;
        r.where = function, r.in = 0, r.mapper = f.mapper;
        std::memcpy(r.registers, f.registers, kRegisters);
        Heard h;
        if (!song(r, r.registers[0], h)) continue;
        h = search.listen(r, r.registers[0], 8);
        // (A single long tune may begin with one slow note after another: International Karate.)
        const bool slow = m.loose() == 2 && good.empty() && h.back && !h.lost && h.notes > 1 && h.pitches < 4;
        if (slow) h = search.listen(r, r.registers[0], 40);
        if (over(h, longHum) || h.last < (slow ? 25 : 5) || h.pitches < 4) continue;
        bool known = false;
        for (const Solo& s : solos) known = known || kin(s.heard, h) || (covers(s.heard, h) && covers(h, s.heard));
        if (!known) solos.push_back({r, std::move(h)});
      }
    }
    }
    if (!only || good.size() > before) tell("from " + std::to_string(double(base.warm) / second).substr(0, 5) + " s" + (only ? ", where " + hex(only) + " is called" : "") + ": " + std::to_string(good.size() - before) + " ways answer");
    warm[base.warm] = search.warm;
    if (plenty) break;
  }
  std::stable_sort(good.begin(), good.end(), [](const Good& a, const Good& b) { return a.score > b.score; });

  // The best way, gone through once more from silence; then the ways that know other songs.
  struct Had { int number; Heard heard; bool plain = true; };  // plain: told by its number, not by its place
  std::vector<Had> had;
  std::map<uint32_t, int> ends;  // where the lists were seen to end
  // Lists of places in one long list of patterns (see below): used when the others don't give as much.
  struct Listed { ChipRecipe recipe; std::vector<ChipSong> songs; int music = 0; };
  std::vector<Listed> listed;
  auto withListed = [&]() -> ChipFinds& {
    int had_ = 0;
    for (const auto& songs : finds.songs) for (const ChipSong& s : songs) had_ += s.music;
    for (Listed& l : listed) {
      if (l.music <= had_) continue;
      tell("  taken after all: " + hex(l.recipe.where) + ", " + std::to_string(l.songs.size()) + " songs");
      finds.recipes.push_back(l.recipe), finds.songs.push_back(std::move(l.songs)), had_ = l.music, finds.spare = true;
    }
    listed.clear();
    return finds;
  };
  auto keepAll = [&](ChipRecipe recipe, const Good& g, bool extra) {
    if (!search.ready(recipe)) return true;
    search.warm.resize(1);
    m.keep(search.warm[0]);
    // Two songs to ask for before the one wanted.
    std::vector<int> two;
    for (const auto& [notes, v] : g.full) if (two.size() < 3) two.push_back(v);
    for (const auto& [v, h] : g.songs) if (two.size() < 3 && std::find(two.begin(), two.end(), v) == two.end()) two.push_back(v);
    if (two.size() < 2) return true;
    recipe.quiet = -1;
    // Does the player do on its own, without the rest of the game? (That may stop it now and then, waiting for something.)
    ChipRecipe alone = recipe;
    alone.still = true, alone.every = step;
    bool does = true;
    for (const int v : two) {
      const Heard a = search.listen(recipe, v, 7), b = search.listen(alone, v, 7);
      const double p = pace(a, b);
      does = does && b.back && !b.lost && b.notes && covers(a, b) && covers(b, a) && (p == 0 || std::fabs(p - 1) < 0.02);
    }
    if (does && !recipe.still) recipe = alone;
    if (search.listen(recipe, -1, 1.5).notes) {
      for (int i = 0, tried = 0; i < 256 && tried < 8 && recipe.quiet < 0; ++i) {
        const int v = i < 128 ? (i & 1 ? 255 - i / 2 : i / 2) : i < 192 ? i - 64 : 383 - i;
        if (!more()) return false;
        if (g.recipe.in >= 8 || g.songs.count(v)) continue;
        Heard h = search.listen(recipe, v, 1.5);
        if (!h.back || h.lost || h.notes > 1 || h.last > 0.2) continue;
        ++tried;
        h = search.listen(recipe, v, 7);
        if (h.notes > 1) continue;  // (it was only a pause)
        // (It must not have put the player out for good, not for some songs either: the effects may go on.)
        ChipRecipe r = recipe;
        r.quiet = v;
        if (!alike(search.listen(r, two[0], 1.5), g.songs.at(two[0]))) continue;
        int still = 0, asked = 0;
        for (size_t k = 0; k < 6 && k < g.full.size(); ++k) {
          const int song = g.full[k * g.full.size() / std::min<size_t>(6, g.full.size())].second;
          const Heard plain = search.listen(recipe, song, 1.5);
          if (!plain.back || plain.lost || !plain.notes) continue;  // (not from here in any case)
          const Heard hushed = search.listen(r, song, 1.5);
          ++asked, still += hushed.notes && (alike(hushed, plain) || alike(hushed, g.songs.at(song)));
        }
        if (still * 4 < asked * 3) continue;
        // (A fade goes on and takes the next song with it: that song has to be as loud after it as without it. Told by the
        // YM2612's levels; the other chips' players have shown nothing of the kind.)
        auto loud = [&](const ChipRecipe& how) {
          uint64_t from = 0;
          int sum = 0;
          if (!search.begin(how, two[0], from, 0)) return 0;
          search.play(how, m.clock() + uint64_t(3 * second));
          for (const ChipWrite& w : m.standing()) if (w.where >= 0x2000 && (w.where & 0xF0) == 0x40) sum += 127 - (w.value & 127);
          return sum;
        };
        const int plainly = loud(recipe);
        if (plainly && loud(r) * 10 < plainly * 8) continue;
        recipe.quiet = v;
      }
    }
    const std::vector<int> handed = search.handed(recipe);
    const std::set<int> named(handed.begin(), handed.end());
    if (std::getenv("CHIPEACH")) tell("  (at " + std::to_string(recipe.warm) + ", player " + hex(recipe.player) + ", banks " + std::to_string(recipe.playerMapper) + " and " + std::to_string(recipe.mapper) + ", every " + std::to_string(recipe.every) + ", in " + std::to_string(recipe.in) + ", handed " + [&] { std::string s; for (const uint8_t x : recipe.registers) s += std::to_string(x) + " "; s += "/"; for (const uint8_t x : recipe.playerRegisters) s += " " + std::to_string(x); return s; }() + ")");
    if (std::getenv("CHIPEACH")) tell("  best way: silence " + std::to_string(recipe.quiet) + (recipe.still ? ", the player alone" : "") + ", the program names " + std::to_string(named.size()));
    int low = 1 << 20, high = -1, both = 0;
    for (const int v : named) if (g.songs.count(v)) low = std::min(low, v), high = std::max(high, v), ++both;
    // (One bit a song: all eight, whichever of them the program was seen to name.)
    const bool eight = m.registers() == 3 && both >= 3 && (!m.loose() || high >= 8) && std::all_of(named.begin(), named.end(), [](int v) { return !v || bit(v); });
    // Songs past the last one the program names belong to it as long as they follow each other (some games count voices,
    // so that every third or fourth number is a song).
    if (both >= 3) {
      int step = 2, last = -1;
      for (const auto& [v, h] : g.songs) {
        if (v < low || v > high) continue;
        if (last >= 0) step = std::min(8, std::max(step, v - last));
        last = v;
      }
      for (bool grew = true; grew;) {
        grew = false;
        for (int i = 1; i <= step; ++i) {
          if (g.songs.count(high + i)) high += i, grew = true;
          if (g.songs.count(low - i)) low -= i, grew = true;
        }
      }
    }
    // Where does the list end?
    int end = 256;
    bool endless = false;  // (nearly every number gives something, to the last one: most of it is no music)
    if (recipe.in < 8) {
      std::map<int, std::vector<uint32_t>> looks;
      Watch eyes;
      eyes.look = Watch::Look::Data;
      for (const auto& [v, h] : g.songs) {
        if (looks.size() >= 8) break;
        uint64_t from = 0;
        ChipRecipe quiet = recipe;
        quiet.still = true, quiet.every = step;
        if (!search.begin(quiet, -1, from, 0)) continue;
        eyes.data.clear(), eyes.fresh();
        m.tracing = &eyes;
        const bool back = search.ask(quiet, v);
        if (back) search.play(quiet, m.clock() + uint64_t(gap * 2));
        m.tracing = nullptr;
        if (back) looks[v] = eyes.data;
      }
      bool sure = false;
      int high = 0;
      for (int v = 162; v < 256; v += 4) {
        if (!more()) return false;
        ChipRecipe after = recipe;
        if (recipe.quiet < 0 && v & 4) after.quiet = two[0];  // (some begin only over a song that matters less)
        const Heard h = search.listen(after, v, 3);
        high += h.back && !h.lost && h.notes;
      }
      endless = high >= 6;
      std::vector<uint32_t> code;
      for (const Watch::Node& n : watch.nodes) code.push_back(n.function);
      std::sort(code.begin(), code.end());
      for (const bool second : {false, true}) {
      if (second && (end < 256 || !endless)) break;
      sure = false, end = tableEnd(m, looks, code, second, sure);
      int past = 0;  // (the program asks for numbers behind it: it was something else)
      for (const int v : named) past += v >= end && g.songs.count(v);
      int behind = 0;  // (or it goes on just as densely: there is more than one list)
      for (int v = end; v < end + 8; ++v) behind += int(g.songs.count(v));
      int before = 0, after = 0;  // (or most of the tunes lie behind it)
      for (const auto& [notes, v] : g.full) ++(v < end ? before : after);
      if (sure && before) past = behind = after = 0;
      if ((past > 2 && past * 5 > both) || behind >= 6 || (after >= 10 && after > before * 4)) end = 256;
      }
      if (end < 256) ends[recipe.where] = end;
      else if (extra && ends.count(recipe.where)) end = ends[recipe.where];
      if (end < 256) tell("the list ends at " + std::to_string(end));
    }
    std::vector<ChipSong> songs;
    std::vector<Heard> mine;
    std::vector<int> numbers = recipe.in >= 8 ? handed : std::vector<int>();
    for (int v = 0; recipe.in < 8 && v < 256; ++v) numbers.push_back(v);
    for (const int v : numbers) {
      if (!more()) return false;
      if (end < 256 ? v >= end : both >= 3 && (v < low || v > high) && !named.count(v) && !(eight && bit(v))) continue;
      // Heard twice, after silence and after a song, or after two different songs: what it is made of has to be the same.
      ChipRecipe from = recipe;
      Heard h = search.listen(from, v, 3);
      static const bool each = std::getenv("CHIPEACH") != nullptr;  // (for the log: why a number is none)
      auto drop = [&](const char* why) { if (each) tell("    " + std::to_string(v) + ": " + why + ", " + std::to_string(h.notes) + " notes, back " + std::to_string(h.back) + " lost " + std::to_string(h.lost)); };
      if (!h.back || h.lost) { drop("does not come back"); continue; }
      // (Already heard the same from several moments: some games let a song begin only over one that matters less.)
      const auto before = g.songs.find(v);
      const bool sure = before != g.songs.end() && h.notes && alike(search.listen(recipe, v, 1.5), before->second);
      ChipSong s;
      s.number = v, s.after = recipe.quiet;
      if (!sure) {
        // After each of the songs to ask for before it, until two times are the same. (From the music that was playing, it
        // may be this very song; and some songs let no other begin over them.)
        std::vector<std::pair<int, Heard>> times;
        times.push_back({recipe.quiet, h});
        bool same = false;
        for (const int first : two) {
          if (first == v || same) continue;
          from.quiet = first;
          Heard after = search.listen(from, v, 3);
          if (!after.back || after.lost || !after.notes) continue;
          if (recipe.quiet >= 0) {
            same = h.notes && covers(after, h);
            continue;
          }
          for (const auto& [quiet, before] : times) {
            if (same || !before.notes || !covers(after, before) || !covers(before, after)) continue;
            same = true, s.after = quiet;
          }
          times.push_back({first, std::move(after)});
        }
        if (!same) { drop(recipe.quiet >= 0 ? "another after another" : times.size() < 2 ? "silent after another" : "never the same"); continue; }
      }
      from.quiet = sure ? recipe.quiet : s.after;
      h = search.listen(from, v, 12);
      bool known = false;
      for (const Had& k : had) known = known || same(k.heard, h);
      for (const Heard& k : mine) known = known || same(k, h);
      if (known) { drop("known already"); continue; }
      s.seconds = h.last, s.print = h.print;
      s.notes = h.pitches >= 4, s.music = h.last > 6 && s.notes;
      songs.push_back(s), mine.push_back(h);
    }
    // (Where its end is not known: from the first one on that looks for its notes where none can lie, if more do.)
    int wrong = 256;  // the first number that finds nothing of its own
    if (endless && end == 256) {
      size_t first = songs.size(), n = 0;
      // (On the Genesis a voice without a tune may lie at address 0: a few such reads in a song full of notes are nothing.)
      // Only where hardly a song would be left otherwise.
      bool lenient = false;
      auto strange = [&](const Heard& h) { return h.wild && (!lenient || h.notes < 50 || h.wilds > uint32_t(h.notes) * 4); };
      auto look = [&] {
        first = songs.size(), n = 0;
        for (size_t i = 0; i < songs.size(); ++i) if (strange(mine[i])) first = std::min(first, i), ++n;
      };
      look();
      if (m.wideTables() && first < 8 && n >= 3) lenient = true, look();
      if (say && std::getenv("CHIPEACH")) {
        std::string line = "  strange reads:";
        for (size_t i = 0; i < songs.size() && i < 80; ++i) line += " " + std::to_string(songs[i].number) + "=" + std::to_string(mine[i].wilds) + "/" + std::to_string(mine[i].notes);
        tell(line);
      }
      // (Some programs read there whatever they play - Electronic Arts': that says nothing then.)
      const bool always = n >= 3 && (strange(search.listen(recipe, -1, 2)) || (g.native && first == 0 && n * 10 >= songs.size() * 9));
      if (always) tell(hex(recipe.where) + ": reads where no song lies, whatever it plays");
      if (n >= 3 && !always && n * 5 >= songs.size() - first) {
        tell(hex(recipe.where) + ": " + std::to_string(n) + " of " + std::to_string(songs.size()) + " find nothing of their own, from " + std::to_string(songs[first].number) + " on");
        wrong = songs[first].number;
        songs.resize(first), mine.resize(first);
        if (songs.size() < 2) return true;
      }
    }
    // A number that plays only some voices of the song beside it (a list of voices, entered in the middle).
    auto part = [](const Heard& a, const Heard& b) {
      int more = 0, less = 0, alien = 0;
      for (size_t c = 0; c < 8; ++c) {
        const auto &x = a.rows[c], &y = b.rows[c];
        if (x.size() < 3) more += y.size() > x.size() + 3;
        else if (covered(y, x) * 10 >= std::min(x.size(), y.size()) * 7 && y.size() > 2) ++less;
        else ++alien;
      }
      return more && less && !alien;
    };
    // A list of voices, four to a song, entered anywhere: a number in between plays the end of one song with the beginning
    // of the next (Bandai's WonderSwan library). From one number to the next one voice alone changes, each in its turn.
    if (songs.size() > 12) {
      std::map<int, size_t> of;
      for (size_t i = 0; i < songs.size(); ++i) of[songs[i].number] = i;
      // Which voice alone is another one in the number after this. (Where a song leaves a voice empty two numbers are alike,
      // and only one of them is here.)
      auto moved = [&](std::map<int, size_t>::const_iterator a) {
        const auto b = std::next(a);
        if (b == of.end() || b->first > a->first + 2) return -1;
        int which = -1;
        for (size_t c = 0; c < 8; ++c) {
          const auto &x = mine[a->second].rows[c], &y = mine[b->second].rows[c];
          if (x == y || (x.size() > 3 && y.size() > 3 && covered(x, y) * 10 >= std::min(x.size(), y.size()) * 7)) continue;
          if (which >= 0) return -2;
          which = int(c);
        }
        return which;
      };
      int votes[4][8] = {}, one = 0, many = 0, agree = 0, last = 0, turn[4], first = 0;
      auto place = [&](std::map<int, size_t>::const_iterator a) { return (std::next(a)->first - 1) & 3; };
      for (auto it = of.cbegin(); it != of.cend(); ++it) {
        const int w = moved(it);
        if (w >= 0) ++one, ++votes[place(it)][w];
        many += w == -2;
      }
      std::set<int> voices;
      int used = 0;
      for (int r = 0; r < 4; ++r) turn[r] = int(std::max_element(votes[r], votes[r] + 8) - votes[r]);
      for (int r = 0; r < 4; ++r) {
        // (A place that is always empty: a few changes that belong to another one.)
        bool empty = votes[r][turn[r]] < 2 || votes[r][turn[r]] * 10 < one;
        for (int q = 0; q < 4 && !empty; ++q) empty = q != r && turn[q] == turn[r] && votes[q][turn[q]] > votes[r][turn[r]];
        if (empty) turn[r] = 99;
        else ++used, voices.insert(turn[r]), agree += votes[r][turn[r]];
        if (turn[r] < turn[first]) first = r;
      }
      if (used >= 3 && int(voices.size()) == used && agree >= 8 && agree * 10 >= one * 6 && one > many) {
        for (auto it = of.cbegin(); it != of.cend(); ++it) if (const int w = moved(it); w >= 0 && w == turn[place(it)]) last = it->first;
        const size_t before = songs.size();
        for (size_t i = songs.size(); i-- > 0;) if (songs[i].number <= last + 1 && (songs[i].number & 3) != first) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
        tell("  a list of voices, four to a song, up to " + std::to_string(last + 1) + ": " + std::to_string(songs.size()) + " of " + std::to_string(before) + " stay");
      }
    }
    for (size_t i = songs.size(); i-- > 0;) {
      bool gone = false;
      for (size_t j = 0; j < songs.size() && !gone; ++j) gone = i != j && std::abs(songs[i].number - songs[j].number) <= 6 && part(mine[i], mine[j]);
      for (const Had& k : had) gone = gone || (std::abs(songs[i].number - k.number) <= 6 && part(mine[i], k.heard));
      if (gone) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
    }
    std::map<int, int> numbered;
    for (const ChipSong& s : songs) numbered[s.number] = 1;
    if (recipe.in < 8 && (byBits(numbered, 3) || byBits(g.songs, 3))) {
      for (size_t i = songs.size(); i-- > 0;) if (!bit(songs[i].number)) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
    }
    // (What the last ways know already; and many numbers for a few tunes are no songs but places inside them.)
    for (size_t i = songs.size(); extra && i-- > 0;) {
      bool known = false;
      for (const Had& k : had) known = known || (covers(k.heard, mine[i]) && covers(mine[i], k.heard));
      if (known) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
    }
    std::vector<const Heard*> tunes;
    bool proven = false;
    for (size_t i = 0; i < mine.size(); ++i) {
      if (hollow(mine[i])) continue;
      bool known = false;
      for (const Heard* t : tunes) known = known || kin(*t, mine[i]) || alike(*t, mine[i]);
      for (size_t k = i > 4 ? i - 4 : 0; k < i && !known; ++k) known = kin(mine[k], mine[i]);  // (a little further on in it every time)
      if (!known) tunes.push_back(&mine[i]);
    }
    if (voices && songs.size() > 12 && tunes.size() * 4 < songs.size()) {
      std::vector<const Heard*> each;
      for (size_t i = 0; i < mine.size(); ++i) {
        if (hollow(mine[i])) continue;
        bool known = false;
        for (const Heard* t : each) known = known || kinIn(*t, mine[i]) || alike(*t, mine[i]);
        for (size_t k = i > 4 ? i - 4 : 0; k < i && !known; ++k) known = kinIn(mine[k], mine[i]);
        if (!known) each.push_back(&mine[i]);
      }
      if (std::getenv("CHIPROWS")) {
        for (size_t i = 0; i < mine.size(); ++i) {
          std::string line = "   " + std::to_string(songs[i].number) + ":";
          for (size_t c = 0; c < mine[i].rows.size(); ++c) for (size_t k = 0; k < mine[i].rows[c].size() && k < 12; ++k) line += (k ? "," : " " + std::to_string(c) + "=") + std::to_string(mine[i].rows[c][k]);
          tell(line);
        }
      }
      tell("  voice by voice: " + std::to_string(each.size()) + " tunes in " + std::to_string(songs.size()));
      if (each.size() * 2 >= songs.size()) tunes = std::move(each);
    }
    if (songs.size() > 12 && tunes.size() * 4 < songs.size()) {
      // (Unless the game looks them up in a table: then those before its end are the songs.)
      std::vector<int> numbers;
      for (const ChipSong& s : songs) numbers.push_back(s.number);
      ChipTables seen;
      const std::vector<int> beyond = chipBeyond(m, recipe, numbers, more, say, &seen);
      if (seen.inside >= 4 && !beyond.empty()) {
        for (size_t i = songs.size(); i-- > 0;) if (std::binary_search(beyond.begin(), beyond.end(), songs[i].number)) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
        tunes.clear();
        for (const Heard& h : mine) if (std::none_of(tunes.begin(), tunes.end(), [&](const Heard* t) { return alike(*t, h); })) tunes.push_back(&h);
        tell("  its table ends: " + std::to_string(songs.size()) + " of them are in it");
      }
      const int ends = std::min(end, wrong);
      proven = ends < 256 && std::count(seen.ends.begin(), seen.ends.end(), ends);  // (seen in two ways)
      if (proven) tell("  it is the game's own list, up to " + std::to_string(ends));
    }
    if (!proven && songs.size() > 12 && tunes.size() * 4 < songs.size()) {
      // (Does the program itself ask for some of them? Then a number is a place in one long list of patterns: up to the highest
      // of those the list is the game's own, and the first place of each tune is where the song begins.)
      std::set<int> named = asked(recipe);
      for (const int v : search.named(recipe)) named.insert(v);
      int top = -1, asked = 0;
      for (const ChipSong& s : songs) if (named.count(s.number)) top = std::max(top, s.number), asked += s.music;
      if (asked >= 2) {
        std::vector<uint8_t> first(songs.size());
        for (const Heard* t : tunes) first[size_t(t - mine.data())] = 1;
        Listed l;
        l.recipe = recipe;
        for (size_t i = 0; i < songs.size(); ++i) if (songs[i].number <= top) l.songs.push_back(songs[i]), l.music += first[i] && songs[i].music;
        tell("  places in one long list of patterns, up to " + std::to_string(top) + ": " + std::to_string(l.songs.size()) + ", " + std::to_string(l.music) + " tunes, for the case that nothing else is found");
        if (l.music >= 3) listed.push_back(std::move(l));
      }
    }
    if (!proven && songs.size() > 12 && tunes.size() * 4 < songs.size()) {
      if (recipe.in < 8) finds.refused.push_back(recipe.where << 4 | uint32_t(recipe.poke ? recipe.once ? 14 : 15 : recipe.in));
      tell(std::string(recipe.poke ? "place " : "function ") + hex(recipe.where) + ": " + std::to_string(songs.size()) + " numbers, but only " + std::to_string(tunes.size()) + " tunes");
      return true;
    }
    // (Of another way only its music: its effects are the same ones in other words.)
    for (size_t i = songs.size(); extra && i-- > 0;) if (!songs[i].music) songs.erase(songs.begin() + long(i)), mine.erase(mine.begin() + long(i));
    size_t fresh = 0;
    for (const ChipSong& s : songs) fresh += s.music;
    if (songs.empty() || (extra && (fresh < 2 || fresh * 3 < size_t(g.music)))) return true;
    for (size_t i = 0; i < songs.size(); ++i) had.push_back({songs[i].number, mine[i], recipe.in < 8});
    tell(std::string(recipe.poke ? "place " : "function ") + hex(recipe.where) + ": " + std::to_string(songs.size()) + " songs and sounds, silence is " + std::to_string(recipe.quiet) + (recipe.still ? ", the player alone" : ""));
    finds.recipes.push_back(recipe), finds.songs.push_back(std::move(songs));
    return true;
  };
  for (size_t i = 0; i < good.size() && finds.recipes.size() < 6; ++i) {
    if (good[i].score < 1) break;
    // (On a disk the songs may all lie in files that are not in memory now: the program names their numbers all the same.)
    const bool bare = !good[i].music && !m.portions().empty() && !good[i].recipe.poke && good[i].recipe.in < 8 && good[i].named >= 3 && good[i].songs.size() >= 5;
    if (!good[i].music && good[i].songs.size() > 12 && !bare) continue;  // (always the music that was playing, from elsewhere)
    // (Places that take one bit for every song are worth a look in any case: some games have one for each kind.)
    const bool bits = good[i].recipe.poke && good[i].named >= 3 && byBits(good[i].songs, 3);
    if (!bits && !finds.recipes.empty() && (good[i].score < good[0].score * 0.1 || (good[0].native && !good[i].native))) continue;
    bool again = false;  // (the same place, for a moment or not)
    for (const ChipRecipe& r : finds.recipes) again = again || (r.poke && good[i].recipe.poke && r.where == good[i].recipe.where);
    if (again) continue;
    // (A function inside the last one, or around it, that takes the same numbers: all of them were gone through.)
    if (!good[i].recipe.poke && good[i].recipe.in < 8) {
      search.warm = warm[good[i].recipe.warm];
      int asked = 0, alike_ = 0;
      for (const Had& k : had) {
        if (!k.plain || !good[i].songs.count(k.number) || asked >= 6) continue;
        if (!more()) return withListed();
        ++asked, alike_ += same(search.listen(good[i].recipe, k.number, 12), k.heard);
      }
      if (alike_ >= 3 && alike_ * 3 >= asked * 2) continue;
    }
    const size_t before = finds.recipes.size();
    if (!keepAll(good[i].recipe, good[i], i > 0)) return withListed();
    if (bare) {
      if (finds.recipes.size() == before) {
        finds.recipes.push_back(good[i].recipe), finds.songs.emplace_back();
        for (const auto& [v, h] : good[i].songs) { ChipSong s; s.number = v, s.seconds = h.last, s.print = h.print, s.notes = h.pitches >= 4, s.music = false; finds.songs.back().push_back(s); }
      }
      finds.bare.push_back(good[i].recipe.where);
      tell("  " + hex(good[i].recipe.where) + " is asked for songs that are not in memory");
      continue;
    }
    // The same player lies in other banks, too, with other songs.
    for (const uint64_t other : m.twins(good[i].recipe.player, good[i].recipe.playerMapper)) {
      if (finds.recipes.size() >= 12) break;
      Good g;
      g.recipe = good[i].recipe, g.recipe.playerMapper = other, g.recipe.still = true, g.recipe.every = step, g.recipe.once = g.recipe.poke;
      if (!g.recipe.poke) {
        const std::vector<uint64_t> places = m.twins(g.recipe.where, g.recipe.mapper);
        if (std::find(places.begin(), places.end(), other) != places.end()) g.recipe.mapper = other;
      }
      search.warm = warm[g.recipe.warm];
      const Heard hum = search.listen(g.recipe, -1, 1.5);
      for (int v = 0; v < 256; ++v) {
        if (!more()) return withListed();
        const Heard h = search.listen(g.recipe, v, 1.5);
        if (h.back && !h.lost && h.notes && !goesOn(h, hum) && search.warm.size() > 1 && alike(search.listen(g.recipe, v, 1.5, 1), h)) g.songs[v] = h;
        if (v == 130 && g.songs.empty()) break;
      }
      if (g.songs.size() >= 2 && !keepAll(g.recipe, g, true)) return withListed();
    }
    if (good[i].recipe.poke || good[i].recipe.in >= 8 || (!pairs && !m.wideTables())) continue;
    // Another register may say in which bank the songs lie: what the program itself is seen to put there.
    for (int q = 0; q < 6; ++q) {
      if ((pairs && (q == 1 || q == 4)) || q == good[i].recipe.in) continue;
      const std::vector<int> named = m.handed(good[i].recipe.where, q);
      if (named.size() < 2 || named.size() > 12) continue;
      for (const int c : named) {
        if (c == good[i].recipe.registers[q] || finds.recipes.size() >= 6) continue;
        Good g;
        g.recipe = good[i].recipe, g.recipe.registers[q] = uint8_t(c);
        search.warm = warm[g.recipe.warm];
        int else_ = 0, tested = 0;
        for (const auto& [v, h] : good[i].songs) {
          if (++tested > 12) break;
          const Heard x = search.listen(g.recipe, v, 1.5);
          else_ += x.back && !x.lost && x.notes && !alike(x, h);
        }
        if (else_ < 3) continue;
        for (int v = 0; v < 256; ++v) {
          if (!more()) return withListed();
          const Heard h = search.listen(g.recipe, v, 1.5);
          if (h.back && !h.lost && h.notes && search.warm.size() > 1 && alike(search.listen(g.recipe, v, 1.5, 1), h)) g.songs[v] = h;
        }
        g.music = 2;
        if (g.songs.size() >= 2 && !keepAll(g.recipe, g, true)) return withListed();
      }
    }
  }
  withListed();
  size_t music = 0;
  for (const auto& songs : finds.songs) for (const ChipSong& s : songs) music += s.music;
  for (size_t i = 0; music < 3 && i < solos.size() && i < 12; ++i) {
    bool known = false;
    for (const Had& k : had) known = known || kin(k.heard, solos[i].heard) || (covers(k.heard, solos[i].heard) && covers(solos[i].heard, k.heard));
    if (known) continue;
    ChipSong s;
    s.number = solos[i].recipe.registers[0], s.music = s.notes = true, s.seconds = solos[i].heard.last, s.print = solos[i].heard.print;
    tell("function " + hex(solos[i].recipe.where) + ": one song");
    finds.recipes.push_back(solos[i].recipe), finds.songs.push_back({s});
  }
  chipWeigh(m, more, say, finds, nullptr, asked);
  if (m.loose()) prune(m, more, say, finds, asked);
  // Nothing can be asked for: then the tunes the game begins by itself, each from the picture it begins in, with the
  // player left alone, so that the rest of the game does not break in.
  size_t tunes = 0;
  for (const auto& songs : finds.songs) for (const ChipSong& s : songs) tunes += s.music;
  if (tunes >= 2) return finds;
  std::vector<Heard> own;
  for (const Had& h : had) if (h.heard.last > 6) own.push_back(h.heard);
  // (And the one song that was found on an Amiga: the game begins it too.)
  for (size_t k = 0; k < finds.recipes.size() && m.breath() > 1; ++k) for (const ChipSong& song : finds.songs[k]) {
    if (!song.music || !search.ready(finds.recipes[k])) continue;
    search.warm.resize(1), m.keep(search.warm[0]);
    own.push_back(search.listen(finds.recipes[k], song.number, 12));
  }
  uint64_t before = 0, done = 0;
  size_t tried = 0;
  for (size_t i = 0; i + 4 < heard.size() && own.size() < 8 && tried < 24; ++i) {
    const bool begins = !before || heard[i] - before > uint64_t(m.breath() * second);
    before = heard[i];
    if (!begins || heard[i] < done || !more()) continue;
    ++tried;
    const uint64_t note = heard[i];
    m.still(false);
    m.power();
    Watch light;
    light.twin = watch.twin;
    // (To right after the player's turn before the one the first note comes in.)
    uint64_t at = 0;
    for (const CallFrame& c : calls) if (c.time < note) at = std::max(at, c.time);
    // (A Commodore 64 may have been told to play before the last of the cassette was in: Dynamite Dux.)
    const bool already = m.loose() == 2 && at < uint64_t(gap * 1.5) && !i;
    if (already) at = uint64_t(gap * 1.5);
    // (Or be quiet for many seconds before its tune: Kosmic Kanga, Odyssey. The song is not to begin with those.)
    if (m.loose() == 2 && at >= uint64_t(gap * 1.5) && double(note) - double(at) > 1.2 * second) at = note - uint64_t(0.25 * second);
    const auto why = [&](const std::string& t) { if (std::getenv("CHIPEACH")) tell("  not begun at " + std::to_string(double(note) / second).substr(0, 5) + " s: " + t); };
    if (at < uint64_t(gap * 1.5)) { why("before the player"); continue; }
    m.run(at - uint64_t(gap * 0.9), &light);
    settle(light);
    // (On an Amiga the song may begin in the player's very first turn, or the first after a pause: then right before that.)
    if (m.breath() > 1 && !m.lost() && m.clock() >= note) {
      m.power();
      light.fresh();
      m.run(at - uint64_t(gap * 0.9), &light);
      const auto busy = [&] { return std::any_of(light.stack.begin(), light.stack.end(), [](const CallFrame& f) { return f.interrupt; }); };
      // (Some programs never go back from an interrupt the ordinary way: then it is as good as over.)
      while (m.clock() < at - uint64_t(gap * 0.3) && !m.lost() && busy()) m.run(m.clock() + 1, &light);
    }
    if (m.lost() || (m.clock() >= note && !already)) { why("too late"); continue; }
    ChipRecipe r = base;
    r.warm = m.clock(), r.where = 0, r.quiet = -1;
    r.still = true, r.every = step;
    search.warm.resize(2);
    m.keep(search.warm[1]);
    m.rest();
    m.keep(search.warm[0]);
    // How it goes when nothing is touched, to the first silence.
    ChipRecipe whole = r;
    whole.still = false, whole.every = 0, whole.once = true;
    const Heard real = search.listen(whole, 0, 12, 1);
    // (What a loaded Commodore 64 game plays may be slow: The Last Ninja waits for four seconds between two notes.)
    const double pause = already ? 5 : m.breath() > 1 ? 4 : 1.2;
    size_t last = i;
    while (last + 1 < heard.size() && heard[last + 1] - heard[last] < uint64_t(pause * second)) ++last;
    const double length = double(heard[last] - r.warm) / second;
    if (real.pitches < 4 || real.last < 5 || length < 7) { why(std::to_string(real.pitches) + " pitches, " + std::to_string(real.last) + " s of " + std::to_string(length)); continue; }
    Heard h = search.listen(r, 0, 12);
    if (h.lost || !covers(h, real) || !covers(real, h)) {
      r.still = false, r.every = byInterrupt ? 0 : step;
      h = search.listen(r, 0, 12);
    }
    if (h.lost || !covers(h, real) || !covers(real, h)) r = whole, h = real;
    bool known = false;
    for (const Heard& o : own) known = known || kin(o, h) || alike(o, h);
    if (known) continue;
    ChipSong s;
    s.number = int(own.size()) + 1, s.seconds = r.free() ? std::min(180.0, length + 1) : h.last, s.print = h.print, s.notes = s.music = true;
    // (Still going when the search stopped looking: to its first silence.)
    if (r.free() && m.loose() == 2 && last + 1 == heard.size() && length > 25) {
      uint64_t from = 0, last_ = 0;
      uint8_t registers[64] = {};
      if (search.begin(r, 0, from, 1)) {
        last_ = from;
        size_t next = 0;
        for (bool going = false; double(m.clock() - from) < 180 * second && double(m.clock() - last_) < (already ? pause : 1.5) * second && !m.lost() && more(); going = true) {
          search.play(r, m.clock() + uint64_t(second), going);
          for (const auto& w = m.writes(); next < w.size(); ++next) {
            const uint32_t n = m.note(w[next], registers);
            if (n && !m.silent(registers)) last_ = w[next].time;
          }
        }
        s.seconds = std::clamp(double(last_ - from) / second + 1, s.seconds, 180.0);
      }
    }
    own.push_back(h), done = m.breath() > 1 ? std::max(heard[last], note + uint64_t(4 * second)) : note + uint64_t(4 * second);
    finds.recipes.push_back(r), finds.songs.push_back({s});
    tell("begun by the game at " + std::to_string(double(note) / second).substr(0, 5) + " s" + (r.free() ? ", only with the rest of it" : r.still ? "" : ", with its interrupts"));
  }
  return finds;
}

// An arcade board's sound processor: every number there is, after each of the ways to begin.
ChipFinds chipNumbers(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  ChipFinds finds;
  Search search(m, more, say);
  search.warm.resize(1);
  // A tune, or a recording (it is told again every second).
  auto tune = [](const Heard& h) { return (h.pitches >= 4 && h.last > 1.2) || (h.notes >= 2 && h.channels == 1 << 8 && h.last > 1.9); };
  struct List { ChipRecipe recipe; std::vector<int> loud; std::set<int> tunes; };
  auto all = [&](ChipRecipe r, List& list) {
    list = List{r, {}, {}};
    if (!search.ready(r)) return false;
    ChipMachine::Mailbox box;
    if (!m.mailbox(box)) return false;
    m.keep(search.warm[0]);
    std::set<uint64_t> prints;  // (some take only a part of the number: the same tune over and over)
    for (size_t n = 0; n < box.voices.size() && more(); ++n) {
      if (!box.voices[n]) continue;
      const Heard h = search.listen(r, int(n), 2.5);
      if (!h.notes || h.lost) continue;
      list.loud.push_back(int(n));
      if (say && std::getenv("CHIPEACH"))
        say("  " + hex(uint32_t(n)) + ": " + std::to_string(h.notes) + " notes, " + std::to_string(h.pitches) + " pitches, until " + std::to_string(h.last).substr(0, 4) + ", voices " + hex(uint32_t(h.channels)));
      if (tune(h) && prints.insert(h.print).second) list.tunes.insert(int(n));
    }
    if (say) say("orders " + hex(r.where) + ": " + std::to_string(list.loud.size()) + " numbers sound, " + std::to_string(list.tunes.size()) + " like tunes");
    return !list.loud.empty();
  };
  std::vector<List> lists(1);
  // (A few seconds more where nothing answers: some programs, Konami's, look through all their samples first.)
  for (const double warm : {1.5, 7.0, 22.0}) for (int way = 0; lists[0].loud.empty() || lists[0].recipe.warm == uint64_t(warm * search.second); ++way) {
    if (way >= m.openings() || !more()) break;
    ChipRecipe r;
    r.poke = r.still = true, r.where = 0x10000 + uint32_t(way), r.warm = uint64_t(warm * search.second);
    List list;
    if (!all(r, list)) continue;
    // The way that plays the most tunes; where none plays any, the one most numbers sound in. (Of a wrong way every number may click.)
    const size_t tunes = list.tunes.size(), best = lists[0].tunes.size();
    if (std::max(tunes, best) >= 3 && tunes != best ? tunes > best : list.loud.size() > lists[0].loud.size() + lists[0].loud.size() / 10) lists[0] = std::move(list);
  }
  // Few tunes: the songs may be on a page of their own, named by a number before theirs.
  const bool silent = lists[0].loud.size() < 5 && lists[0].tunes.size() < 3;
  if (!silent && lists[0].tunes.size() < 6 && more()) {
    ChipRecipe r = lists[0].recipe;
    if (!search.ready(r)) return finds;
    m.keep(search.warm[0]);
    std::vector<std::pair<int, int>> pages;
    std::set<uint64_t> plain;
    static const int some[] = {1, 2, 3, 4, 5, 6, 8, 12, 16, 17, 20, 32, 33, 34, 36, 40, 48, 64};
    for (const int n : some) plain.insert(search.listen(r, n, 1.6).print);
    for (int page = 1; page < 256 && more(); ++page) {
      if (lists[0].tunes.count(page)) continue;
      std::set<uint64_t> tunes;
      r.where = (lists[0].recipe.where & 0xFF) | 0x10000 | uint32_t(page) << 8;
      for (const int n : some) {
        const Heard h = search.listen(r, n, 1.6);
        if (h.notes && !plain.count(h.print) && h.pitches >= 4 && h.last > 0.8) tunes.insert(h.print);
      }
      if (tunes.size() >= 3) pages.emplace_back(-int(tunes.size()), page);
    }
    std::sort(pages.begin(), pages.end());
    for (size_t i = 0; i < pages.size() && i < 4 && more(); ++i) {
      r.where = (lists[0].recipe.where & 0xFF) | 0x10000 | uint32_t(pages[i].second) << 8;
      List list;
      if (all(r, list) && list.tunes.size() >= 3) lists.push_back(std::move(list));
    }
  }
  // Some games stay silent until a first number has woken them (0 may be that number).
  if (silent) {
    struct Woken { int sound; uint32_t where; };
    std::vector<Woken> woken;
    std::set<uint64_t> kinds;  // (several numbers may wake it all the same)
    for (int way = 0; way < m.openings() && more(); ++way) {
      ChipRecipe r;
      r.poke = r.still = true, r.where = 0x10000 + uint32_t(way), r.warm = uint64_t(1.5 * search.second);
      if (!search.ready(r)) continue;
      m.keep(search.warm[0]);
      std::vector<bool> plain;
      for (int n = 1; n < 256; n += 5) plain.push_back(search.listen(r, n, 0.3).notes > 0);
      for (int page = 0; page < 256 && more(); ++page) {
        r.where = (0x10000 + uint32_t(way)) | (page ? uint32_t(page) << 8 : 0x20000);
        int sound = 0;
        uint64_t kind = uint64_t(way);
        for (int n = 1; n < 256; n += 5) {
          const Heard h = search.listen(r, n, 0.3);
          if (!h.notes || h.lost) continue;
          kind = (kind ^ (h.print + uint64_t(n))) * 0x100000001B3ull;
          sound += !plain[size_t(n / 5)];
        }
        if (sound >= 1 && kinds.insert(kind).second) woken.push_back({sound, r.where});
      }
    }
    std::stable_sort(woken.begin(), woken.end(), [](const Woken& a, const Woken& b) { return a.sound > b.sound; });
    std::vector<List> heard;
    for (size_t i = 0; i < woken.size() && i < 8 && more(); ++i) {
      ChipRecipe r;
      r.poke = r.still = true, r.where = woken[i].where, r.warm = uint64_t(1.5 * search.second);
      List list;
      if (all(r, list) && list.loud.size() >= 2) heard.push_back(std::move(list));
    }
    // (Where every number sounds it is the first one that is heard.)
    if (std::any_of(heard.begin(), heard.end(), [](const List& l) { return l.loud.size() < 250 && l.tunes.size() >= 3; }))
      heard.erase(std::remove_if(heard.begin(), heard.end(), [](const List& l) { return l.loud.size() >= 250; }), heard.end());
    std::stable_sort(heard.begin(), heard.end(), [](const List& a, const List& b) { return a.tunes.size() != b.tunes.size() ? a.tunes.size() > b.tunes.size() : a.loud.size() > b.loud.size(); });
    if (heard.size() > 3) heard.resize(3);
    if (!heard.empty() && heard[0].loud.size() > lists[0].loud.size() * 2) lists = std::move(heard);
  }
  static const bool quick = std::getenv("BOARDQUICK") != nullptr;  // (for the study: only which numbers sound)
  if (quick) return finds;
  // (Numbers without a song of their own often all start the same one.)
  std::vector<Heard> known;
  for (const List& list : lists) {
    if (!more() || !search.ready(list.recipe)) continue;
    m.keep(search.warm[0]);
    std::vector<ChipSong> songs;
    for (const int n : list.loud) {
      if (!more()) break;
      Heard h = search.listen(list.recipe, n, 10);
      if (h.lost || !h.notes || std::any_of(known.begin(), known.end(), [&](const Heard& k) { return same(k, h); })) continue;
      ChipSong s;
      s.number = n, s.print = h.print, s.notes = h.pitches >= 4, s.seconds = h.last, s.music = h.last > 6 && s.notes;
      songs.push_back(s);
      known.push_back(std::move(h));
    }
    // Numbers behind the end of the game's own list start anything that lies there.
    std::vector<int> numbers;
    for (const ChipSong& s : songs) numbers.push_back(s.number);
    ChipTables seen;
    const std::vector<int> beyond = numbers.size() >= 4 && more() ? chipBeyond(m, list.recipe, numbers, more, say, &seen) : std::vector<int>();
    songs.erase(std::remove_if(songs.begin(), songs.end(), [&](const ChipSong& s) { return std::binary_search(beyond.begin(), beyond.end(), s.number); }), songs.end());
    if (say) say("  " + std::to_string(beyond.size()) + " of " + std::to_string(numbers.size()) + " lie behind the end of a list; " + std::to_string(seen.inside) + " surely in one, " + std::to_string(seen.led) + " in one without an end");
    if (songs.empty()) continue;
    finds.recipes.push_back(list.recipe), finds.songs.push_back(std::move(songs));
  }
  return finds;
}

ChipFinds chipOrders(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  ChipFinds finds;
  Search search(m, more, say);
  m.still(false);
  m.power();
  // (Where only a few of the numbers sound the game may not have been ready: the same list is asked again later on.)
  struct List { size_t place = SIZE_MAX, sound = 0, all = 0; int tries = 0; double next = 0; std::vector<int> quiet = {}; };
  std::map<uint32_t, List> lists;
  // (The program is loaded first and told where the songs are a moment later; some games change to another list for the levels.)
  for (int i = 0; i < 90 && !m.lost() && more(); ++i) {
    m.run(uint64_t((i + 1) * 0.5 * search.second), nullptr);
    m.writes().clear();
    ChipMachine::Mailbox box, again;
    if (!m.mailbox(box) || (!lists.count(box.list) && lists.size() >= 4)) continue;
    if (const auto known = lists.find(box.list); known != lists.end()) {
      const List& l = known->second;
      if (l.tries >= 4 || l.sound * 10 >= l.all * 6 || double(m.clock()) / search.second < l.next) continue;
    }
    m.run(m.clock() + uint64_t(0.5 * search.second), nullptr);
    m.writes().clear(), ++i;
    if (!m.mailbox(again) || again.list != box.list) continue;
    List& list = lists[box.list];
    ++list.tries, list.next = std::max(4.0, double(m.clock()) / search.second * 2);
    ChipRecipe r;
    r.poke = r.still = true, r.where = box.place, r.warm = m.clock();
    if (box.player) r.player = box.player, r.every = search.frame;
    std::vector<uint8_t> here;
    m.keep(here);
    m.rest();
    search.warm.resize(1);
    m.keep(search.warm[0]);
    // (Again: a few of those that were silent tell whether anything has changed.)
    if (list.tries > 1) {
      bool now = false;
      for (size_t k = 0; k < 8 && k < list.quiet.size() && !now; ++k) now = search.listen(r, list.quiet[k * list.quiet.size() / std::min<size_t>(8, list.quiet.size())], 3).notes > 0;
      if (!now) {
        m.still(false);
        m.back(here);
        continue;
      }
    }
    std::vector<ChipSong> songs;
    std::vector<int> quiet;
    for (size_t n = 0; n < box.voices.size() && more(); ++n) {
      if (!box.voices[n]) continue;
      const Heard h = search.listen(r, int(n), 10);
      if (h.lost || !h.notes) quiet.push_back(int(n));
      if (h.lost || !h.notes) continue;
      ChipSong s;
      s.number = int(n), s.print = h.print, s.notes = h.pitches >= 4, s.seconds = h.last, s.music = h.last > 6 && s.notes;
      songs.push_back(s);
    }
    if (say) say("takes orders: " + std::to_string(box.voices.size()) + " numbers at " + hex(box.list) + ", " + std::to_string(songs.size()) + " sound, from " + std::to_string(double(r.warm) / search.second).substr(0, 5) + " s");
    list.quiet = std::move(quiet);
    list.all = size_t(std::count_if(box.voices.begin(), box.voices.end(), [](uint8_t v) { return v; }));
    if (songs.size() >= 2 && songs.size() > list.sound) {
      list.sound = songs.size();
      if (list.place == SIZE_MAX) list.place = finds.recipes.size(), finds.recipes.emplace_back(), finds.songs.emplace_back();
      finds.recipes[list.place] = r, finds.songs[list.place] = std::move(songs);
    }
    m.still(false);
    m.back(here);
  }
  return finds;
}

ChipFinds chipTold(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left) {
  m.still(false);
  m.power();
  for (int i = 0; i < 45 && !m.lost() && more(); ++i) m.run(m.clock() + uint64_t(m.clocksASecond()), nullptr), m.writes().clear();
  if (m.lost() || !m.tells() || !more()) return ChipFinds();
  // (A third of the time, more of it when songs turn up.)
  bool rich = false;
  const std::function<bool()> mine = [&] { return more() && (rich || !left || left() > 0.65); };
  const uint64_t end = m.clock();
  ChipFinds finds = chipSearchIn(m, Watch(), 0, true, end, mine, say, rich, left);
  auto music = [](const ChipFinds& f) {
    size_t n = 0;
    for (const auto& songs : f.songs) for (const ChipSong& s : songs) n += s.music;
    return n;
  };
  if (music(finds) >= 8 || !more()) return finds;
  // Many games only write the number down. A courier, called with every picture, carries it over when there is one: then it
  // is the function that "plays", and those that write down what it carries are asked for the songs.
  Watch watch;
  watch.look = Watch::Look::Told;
  m.power();
  while (m.clock() < end && !m.lost() && more()) m.run(m.clock() + uint64_t(m.clocksASecond()), &watch), m.writes().clear();
  struct Courier { uint32_t function, stack; bool interrupt; };
  std::vector<Courier> couriers;
  for (const auto& [function, c] : watch.callers) {
    const auto [times, interrupts] = watch.often[function];
    if (c.frames.empty() || times < 45 * 12 || times < uint32_t(c.times) * 3) continue;
    couriers.push_back({function, c.frames[0].stack, interrupts * 2 > times});
  }
  std::sort(couriers.begin(), couriers.end(), [](const Courier& a, const Courier& b) { return a.stack < b.stack; });  // (the innermost first)
  if (couriers.size() > 3) couriers.resize(3);
  for (const Courier& c : couriers) {
    if (say) say("a courier: " + hex(c.function) + ", " + std::to_string(watch.often[c.function].first) + " times, carries something " + std::to_string(watch.callers[c.function].times) + " times");
    rich = false;
    const std::function<bool()> its = [&] { return more() && (rich || !left || left() > 0.45); };
    if (!its()) break;
    Watch fresh;
    fresh.twin = [&m](uint32_t function) { return m.twin(function); };
    ChipFinds more_ = chipSearchIn(m, fresh, c.function, c.interrupt, end, its, say, rich, left);
    if (music(more_) > music(finds)) finds = std::move(more_);
    if (music(finds) >= 4) break;
  }
  return finds;
}

// Many games for the Lynx have no numbers for their songs: the program says where a tune stands, for each voice by itself, or has a
// function for every song. So what the program does wherever it calls such a function is done once more, just as it does it.
// `truth`: what each of them sounds like, for holding other lists against it.
static ChipFinds chipCalled(ChipMachine& m, const Player& p, uint64_t end, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, std::vector<Heard>& truth, std::set<uint32_t>& starters) {
  ChipFinds finds;
  const double second = m.clocksASecond(), frame = m.clocksAFrame();
  Search search(m, more, say);
  search.patience = 0.5;
  Watch watch;
  watch.look = Watch::Look::Memory, watch.player = p.function, watch.fresh();
  auto run = [&](uint64_t until) {
    while (m.clock() < until && !m.lost() && more()) m.run(std::min(until, m.clock() + uint64_t(second)), &watch), m.writes().clear();
    return more();
  };
  m.still(false);
  m.power();
  if (!run(end)) return finds;
  const std::vector<CallFrame> calls = watch.calls;
  if (calls.size() < 30) return finds;
  watch.look = Watch::Look::Callers, watch.fresh(), watch.calls.clear();
  m.power();
  std::vector<uint64_t> heard;
  uint8_t now[64] = {};
  watch.counts = true;
  while (m.clock() < end && !m.lost() && more()) {
    m.run(m.clock() + uint64_t(second), &watch);
    for (const ChipWrite& w : m.writes()) if (m.note(w, now) && !m.silent(now)) heard.push_back(w.time);
    m.writes().clear();
  }
  if (heard.empty()) return finds;
  ChipRecipe base;
  const CallFrame& usual = calls[calls.size() / 2];
  base.player = usual.function, base.playerMapper = usual.mapper, base.hands = m.hands();
  std::memcpy(base.playerRegisters, usual.registers, kRegisters);
  std::vector<uint64_t> gaps;
  for (size_t i = 1; i < calls.size(); ++i) gaps.push_back(calls[i].time - calls[i - 1].time);
  std::nth_element(gaps.begin(), gaps.begin() + long(gaps.size() / 2), gaps.end());
  double gap = double(gaps[gaps.size() / 2]);
  if (std::fabs(gap - frame) < frame * 0.01) gap = frame;
  gap = std::round(gap * 64) / 64;
  if (!p.byInterrupt) base.every = gap;
  // Before the first note, in the pauses, and where music plays.
  std::vector<uint64_t> moments;
  if (heard.front() > uint64_t(1.5 * second)) moments.push_back(heard.front() - uint64_t(0.5 * second));
  for (size_t i = 1; i < heard.size(); ++i) if (heard[i] - heard[i - 1] > uint64_t(2.5 * second)) moments.push_back(heard[i] - uint64_t(0.6 * second));
  if (moments.size() > 5) moments.erase(moments.begin() + 3, moments.end() - 2);
  for (const double at : {2.0, 20.0, 40.0}) moments.push_back(std::min(heard.front() + uint64_t(at * second), end - uint64_t(second)));
  std::set<uint64_t> asked;  // (what stood there already at an earlier moment)
  std::set<uint64_t> prints;
  int number = 0;
  for (const uint64_t moment : moments) {
    if (!more()) break;
    m.still(false);
    m.power();
    Watch light;
    light.twin = watch.twin;
    m.run(moment, &light);
    const uint64_t until = m.clock() + uint64_t(0.5 * second);
    for (bool met = false; m.clock() < until && !m.lost(); m.run(m.clock() + 1, &light)) {
      bool busy = false, plays = false;
      for (const CallFrame& f : light.stack) busy = busy || f.interrupt, plays = plays || light.nodes[size_t(f.node)].function == p.function;
      met = met || plays;
      if (met && !busy && !plays) break;
    }
    if (m.lost()) continue;
    // (What an interrupt does by itself, for every note, is no question.)
    const auto within = [&](uint32_t function) { const auto o = watch.often.find(function); return o != watch.often.end() && o->second.second * 4 > o->second.first * 3; };
    // One call after the other, as long as nothing but loading stands between them: one song.
    struct Call { uint32_t function; uint8_t registers[4]; };
    std::vector<std::vector<Call>> groups;
    const std::vector<ChipMachine::Site> sites = m.sites();
    uint32_t last = 0;
    // (A function not seen yet, that calls one of those: another song's, of a stage the game did not come to.)
    std::map<uint32_t, bool> around;
    const auto asks = [&](uint32_t function) {
      const auto c = watch.callers.find(function);
      return c != watch.callers.end() && !within(function) && !c->second.holds && !c->second.frames.empty() && c->second.times <= 1500;
    };
    const auto leads = [&](uint32_t function) {
      const auto [it, first] = around.try_emplace(function, false);
      if (first) for (const uint32_t inner : m.callsOf(function)) it->second = it->second || asks(inner);
      return it->second;
    };
    for (const ChipMachine::Site& s : sites) {
      const bool seen = asks(s.function);
      if (!seen && (watch.callers.count(s.function) || !leads(s.function))) continue;
      Call call{s.function, {}};
      for (int i = 0; i < m.registers() && i < 4; ++i) call.registers[i] = s.known >> i & 1 ? s.registers[i] : seen ? watch.callers.at(s.function).frames[0].registers[i] : 0;
      if (!groups.empty() && s.known && groups.back().size() < 12 && s.from >= last && s.from - last <= 6 && !m.breaks(last, s.from)) groups.back().push_back(call);
      else groups.push_back({call});
      last = s.to;
    }
    // (And what the game was seen to do, where it gets its numbers from a table.)
    for (const auto& [function, c] : watch.callers) if (!c.holds && c.times <= 200 && !within(function)) for (const CallFrame& f : c.frames) {
      Call call{function, {}};
      std::memcpy(call.registers, f.registers, 4);
      groups.push_back({call});
    }
    std::vector<std::vector<Call>> fresh;
    for (auto& g : groups) {
      uint64_t key = 7;
      for (const Call& c : g) {
        key = mix(key, c.function);
        for (const uint8_t v : c.registers) key = mix(key, v);
        // (A place names what stands there now.)
        const uint32_t at = uint32_t(c.registers[0] | c.registers[1] << 8);
        for (uint32_t i = 0; i < 12; ++i) key = mix(key, m.peek(uint16_t(at + i)));
        for (uint32_t i = 0; i < 12; ++i) key = mix(key, m.cartridge(c.function + i));
      }
      if (asked.insert(key).second) fresh.push_back(g);
    }
    if (fresh.empty()) continue;
    if (fresh.size() > 500) fresh.resize(500);
    ChipRecipe r = base;
    r.warm = m.clock(), r.in = 0, r.where = fresh[0][0].function;
    m.writes().clear();
    m.rest();
    search.warm.assign(1, {});
    m.keep(search.warm[0]);
    // The player alone, when it goes on without the game.
    ChipRecipe lone = r;
    lone.still = true, lone.every = gap;
    const auto as = [&](ChipRecipe how, const std::vector<Call>& g) {
      auto lists = std::make_shared<ChipLists>();
      for (const Call& c : g) {
        ChipAsk a;
        a.way = '^', a.at = c.function;
        for (int i = m.registers(); i-- > 0;) a.number = a.number << 8 | c.registers[i];
        (*lists)[1].push_back(a);
      }
      how.lists = std::move(lists);
      return how;
    };
    const Heard hum = search.listen(r, -1, 6), humAlone = search.listen(lone, -1, 6);
    struct Song { std::vector<Call> calls; Heard heard; bool alone; };
    std::vector<Song> songs;
    size_t tried = 0;
    for (const auto& g : fresh) {
      if (!more()) break;
      ++tried;
      for (const bool alone : {true, false}) {
        const ChipRecipe how = as(alone ? lone : r, g);
        const Heard& quiet = alone ? humAlone : hum;
        Heard h = search.listen(how, 1, 1);
        if (!h.back || h.lost) break;
        if (!h.notes || (quiet.notes && (goesOn(h, quiet) || over(h, quiet)))) continue;
        h = search.listen(how, 1, 10);
        if (h.lost || (quiet.notes && over(h, quiet)) || !prints.insert(h.print).second) break;
        songs.push_back({g, std::move(h), alone});
        break;
      }
    }
    // (A voice alone of what sounds together, or the same begun by a function further out.)
    std::stable_sort(songs.begin(), songs.end(), [](const Song& a, const Song& b) { return __builtin_popcount(a.heard.channels) > __builtin_popcount(b.heard.channels); });
    std::vector<ChipSong> with, without;
    size_t tunes = 0;
    for (const Song& s : songs) {
      const bool music = s.heard.last > 6 && s.heard.pitches >= 4;
      bool known = false;
      for (const Heard& t : truth) known = known || (music ? kin(t, s.heard) || covers(t, s.heard) : covers(t, s.heard));
      for (const Call& c : s.calls) starters.insert(c.function);
      if (known) continue;
      truth.push_back(s.heard);
      tunes += music;
      ChipSong o;
      o.number = ++number, o.print = s.heard.print, o.notes = s.heard.pitches >= 4, o.seconds = s.heard.last, o.music = music;
      for (const Call& c : s.calls) {
        uint32_t v = 0;
        for (int i = m.registers(); i-- > 0;) v = v << 8 | c.registers[i];
        char text[40];
        std::snprintf(text, sizeof text, "%s%u^%x", o.asks.empty() ? "" : "+", v, c.function);
        o.asks += text;
      }
      (s.alone ? without : with).push_back(std::move(o));
    }
    if (say) say("as the program does it, from " + std::to_string(double(r.warm) / second).substr(0, 5) + " s: " + std::to_string(sites.size()) + " calls, " + std::to_string(tried) + " tried, " + std::to_string(songs.size()) + " sound, " + std::to_string(with.size() + without.size()) + " new, " + std::to_string(tunes) + " of them music");
    for (const bool alone : {true, false}) {
      std::vector<ChipSong>& those = alone ? without : with;
      if (those.empty()) continue;
      std::sort(those.begin(), those.end(), [](const ChipSong& a, const ChipSong& b) { return a.number < b.number; });
      ChipRecipe how = alone ? lone : r;
      auto lists = std::make_shared<ChipLists>();
      for (const ChipSong& s : those) {
        std::vector<ChipAsk>& asks = (*lists)[s.number];
        for (size_t at = 0; at < s.asks.size();) {
          const size_t mark = s.asks.find('^', at), next = std::min(s.asks.size(), s.asks.find('+', at));
          ChipAsk a;
          a.way = '^', a.number = std::strtoull(s.asks.c_str() + at, nullptr, 10), a.at = uint32_t(std::strtoul(s.asks.c_str() + mark + 1, nullptr, 16));
          asks.push_back(a), at = next + 1;
        }
      }
      how.lists = std::move(lists);
      finds.recipes.push_back(how), finds.songs.push_back(std::move(those));
    }
  }
  return finds;
}

// Holds the lists of numbers against what the program itself does: one that has its songs is its list, one that has next to none of them
// is a row of accidents (a function that takes a place, asked with a number).
static void chipCompare(ChipMachine& m, ChipFinds& best, ChipFinds& called, const std::vector<Heard>& truth, const std::set<uint32_t>& starters, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  std::vector<const Heard*> tunes;
  for (const Heard& h : truth) if (h.last > 6 && h.pitches >= 4) tunes.push_back(&h);
  if (tunes.empty()) return;
  Search search(m, more, say);
  std::set<const Heard*> had;
  for (size_t i = best.recipes.size(); i-- > 0;) {
    if (!search.ready(best.recipes[i])) continue;
    search.warm.resize(1);
    m.keep(search.warm[0]);
    size_t music = 0, right = 0;
    std::set<const Heard*> its;
    for (const ChipSong& s : best.songs[i]) {
      if (!s.music || !more()) continue;
      const Heard h = search.listen(best.recipes[i], s.number, 10);
      ++music;
      bool known = false;
      for (const Heard* t : tunes) if (kin(*t, h) || (covers(h, *t) && covers(*t, h))) known = true, its.insert(t);
      right += known;
    }
    const bool place = !best.recipes[i].poke && starters.count(best.recipes[i].where);
    const bool keep = its.size() >= 2 || (its.size() && right * 2 >= music) || (!place && its.size() && music <= 6) || (tunes.size() < 3 && !place);
    if (say) say(std::string(best.recipes[i].poke ? "place " : "function ") + hex(best.recipes[i].where) + ": " + std::to_string(music) + " songs, " + std::to_string(right) + " of them known, " + std::to_string(its.size()) + " of " + std::to_string(tunes.size()) + " known ones: " + (keep ? "stays" : "goes"));
    if (keep) had.insert(its.begin(), its.end());
    else best.recipes.erase(best.recipes.begin() + long(i)), best.songs.erase(best.songs.begin() + long(i));
  }
  // (What a list has, needs no call of its own.)
  size_t next = 0;
  std::vector<const Heard*> order;
  for (const Heard& h : truth) order.push_back(&h);
  std::map<int, const Heard*> of;
  for (const auto& songs : called.songs) for (const ChipSong& s : songs) next = std::max(next, size_t(s.number));
  for (size_t i = 0; i < order.size(); ++i) of[int(i) + 1] = order[i];
  for (size_t i = called.recipes.size(); i-- > 0;) {
    auto& songs = called.songs[i];
    songs.erase(std::remove_if(songs.begin(), songs.end(), [&](const ChipSong& s) { return had.count(of[s.number]) != 0; }), songs.end());
    if (songs.empty()) called.recipes.erase(called.recipes.begin() + long(i)), called.songs.erase(called.songs.begin() + long(i));
  }
  best.recipes.insert(best.recipes.begin(), called.recipes.begin(), called.recipes.end());
  best.songs.insert(best.songs.begin(), called.songs.begin(), called.songs.end());
}

ChipFinds chipSearch(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left, const std::vector<uint32_t>& barred) {
  Watch watch;
  uint64_t end = 0;
  ChipFinds best, bare;
  size_t most = 0;
  const std::vector<Player> players = whoPlays(m, watch, end, more, say);
  ChipFinds called;
  std::vector<Heard> truth;
  std::set<uint32_t> starters;
  const bool itself = barred.size() == 1 && barred[0] == kItself;
  for (size_t i = 0; i < players.size() && i < 2 && m.addressed() && !itself && called.recipes.empty(); ++i) {
    const double floor = left ? left() * 0.6 : 0;
    called = chipCalled(m, players[i], end, [&] { return more() && (!left || left() > floor); }, say, truth, starters);
  }
  for (size_t i = 0; i < players.size(); ++i) {
    const Player& p = players[i];
    if (itself && (i > 1 || most)) break;
    // (The first may take all the time and bring nothing, while the next one has the songs: each gets its share, and more
    // only when songs turn up.)
    bool rich = false;
    const double floor = left && i + 1 < players.size() ? left() * (i + 2 < players.size() ? 0.6 : 0.5) : 0;
    const std::function<bool()> mine = [&] { return more() && (rich || !left || left() > floor); };
    // (What is left of its own share: it has to stop looking while there is time to go through what it found.)
    const double start = left ? left() : 0;
    const std::function<double()> share = [&] { return rich ? left() : std::max(0.0, (left() - floor) / std::max(1e-6, start - floor)); };
    ChipFinds finds = chipSearchIn(m, watch, p.function, p.byInterrupt, end, mine, say, rich, left ? share : left, false, barred);
    // (All it gave seemed to be one tune, whatever it was asked for? Songs may only share their drums, as in Battle Out Run: once
    // more, the tunes told apart voice by voice. And if that says the same, without that way: it kept the search from others.)
    if (const std::vector<uint32_t> refused = finds.refused; finds.recipes.empty() && !refused.empty()) {
      for (const bool other : {false, true}) {
        if (!mine() || !finds.recipes.empty()) break;
        if (say) say(other ? "once more, without what gave one tune only" : "once more, the tunes told apart voice by voice");
        finds = chipSearchIn(m, watch, p.function, p.byInterrupt, end, mine, say, rich, left ? share : left, true, other ? refused : std::vector<uint32_t>());
      }
    }
    size_t music = 0;
    for (const auto& songs : finds.songs) for (const ChipSong& s : songs) music += s.music;
    for (size_t k = 0; k < finds.recipes.size(); ++k) {
      const ChipRecipe& r = finds.recipes[k];
      if (r.still && std::count(finds.bare.begin(), finds.bare.end(), r.where) && !std::count(bare.bare.begin(), bare.bare.end(), r.where)) bare.recipes.push_back(r), bare.songs.push_back(finds.songs[k]), bare.bare.push_back(r.where);
    }
    if (best.songs.empty() || music > most) best = std::move(finds), most = music;
    // (The innermost one may not be all of it: what reads the song's number may stand beside it.)
    // (Only tunes the game began by itself? Then the next one may know how to ask for all of them.)
    if ((!best.spare && ((most >= 3 && rich) || most >= 12)) || !more()) break;
  }
  // (On a disk: the player alone, asked for songs that are not in memory, goes before what others heard by the same way.)
  for (size_t k = 0; k < best.recipes.size() && !bare.recipes.empty();) {
    if (!std::count(bare.bare.begin(), bare.bare.end(), best.recipes[k].where)) { ++k; continue; }
    best.recipes.erase(best.recipes.begin() + long(k)), best.songs.erase(best.songs.begin() + long(k));
  }
  best.recipes.insert(best.recipes.begin(), bare.recipes.begin(), bare.recipes.end());
  best.songs.insert(best.songs.begin(), bare.songs.begin(), bare.songs.end());
  for (const uint32_t f : bare.bare) if (!std::count(best.bare.begin(), best.bare.end(), f)) best.bare.push_back(f);
  if (!called.recipes.empty()) chipCompare(m, best, called, truth, starters, more, say);
  if (m.addressed()) prune(m, more, say, best, nullptr);
  for (const Player& p : players) best.players.push_back(p.function);
  return best;
}

// The function around a recipe's player that plays all by itself, nothing else of the game running: then nothing disturbs a
// song, and other files may stand where the game's own were.
static bool wholePlayer(ChipMachine& m, ChipRecipe& r, const std::vector<int>& songs, const std::vector<uint32_t>& others, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  const double second = m.clocksASecond(), frame = m.clocksAFrame();
  auto there = [&] {
    m.still(false), m.sit(r.hands, 0), m.power(), m.run(r.warm, nullptr);
    m.writes().clear();
    return !m.lost();
  };
  if (!there()) return false;
  Watch w;
  w.twin = [&m](uint32_t function) { return m.twin(function); };
  m.run(m.clock() + uint64_t(6 * second), &w);
  std::vector<uint32_t> around;  // from the inside out
  for (size_t i = 1; i < w.nodes.size(); ++i) {
    if (w.nodes[i].function != r.player) continue;
    for (int p = int(i); p > 0; p = w.nodes[size_t(p)].parent) {
      const Watch::Node& n = w.nodes[size_t(p)];
      if (!n.jump && !n.interrupt && std::find(around.begin(), around.end(), n.function) == around.end()) around.push_back(n.function);
    }
  }
  // (Or inside: the player it was found by may be the whole interrupt.)
  for (const uint32_t f : others) if (f != r.player && std::find(around.begin(), around.end(), f) == around.end()) around.push_back(f);
  Search search(m, more, say);
  search.patience = 1;
  if (!search.ready(r)) return false;
  search.warm.resize(1);
  m.keep(search.warm[0]);
  std::vector<std::pair<int, Heard>> with;
  for (const int v : songs) if (with.size() < 5) if (Heard h = search.listen(r, v, 7); h.back && !h.lost && h.notes > 3) with.push_back({v, std::move(h)});
  if (with.empty()) return false;
  for (const uint32_t f : around) {
    if (!more()) return false;
    Watch c;
    c.twin = w.twin, c.look = Watch::Look::Memory, c.player = f;
    if (!there()) return false;
    m.run(m.clock() + uint64_t(4 * second), &c);
    if (c.calls.size() < 60) continue;
    const CallFrame& usual = c.calls[c.calls.size() / 2];
    std::vector<double> gaps;
    for (size_t i = 1; i < c.calls.size(); ++i) gaps.push_back(double(c.calls[i].time - c.calls[i - 1].time));
    std::nth_element(gaps.begin(), gaps.begin() + long(gaps.size() / 2), gaps.end());
    ChipRecipe a = r;
    a.player = usual.function, a.playerMapper = usual.mapper, a.still = true;
    a.every = std::fabs(gaps[gaps.size() / 2] - frame) < frame * 0.05 ? frame : std::round(gaps[gaps.size() / 2] * 64) / 64;
    std::memcpy(a.playerRegisters, usual.registers, kRegisters);
    if (a.every < frame / 6 || !search.ready(a)) continue;
    m.keep(search.warm[0]);
    size_t good = 0;
    for (const auto& [v, h] : with) {
      const Heard x = search.listen(a, v, 7);
      const double p = pace(h, x);
      good += x.back && !x.lost && x.notes && covers(x, h) && covers(h, x) && (p == 0 || std::fabs(p - 1) < 0.02);
    }
    if (say) say("  " + hex(f) + " alone: " + std::to_string(good) + " of " + std::to_string(with.size()) + " songs as they were");
    if (good * 3 < with.size() * 2) continue;
    r = a;
    return true;
  }
  return false;
}

// How a number sounds with one of a disk's files in memory.
struct FilePair {
  int file, number, quiet;
  Heard heard;         // its first minute
  ChipSong song;       // how long it is, where it goes back to
  int voices = 0;      // that play more than a few notes
  double dense = 0;    // notes a second, while it plays
  std::array<std::map<uint32_t, int>, 8> round;  // each voice's notes in one round, how many of each
  std::vector<uint16_t> reads;  // what the player reads of the file, in order (without one: of all memory, but for what most songs read)
  double cover() const { return reads.empty() ? 0 : double(reads.size()) / (reads.back() - reads.front() + 1); }  // 1: one piece
  double length() const { return song.seconds - song.loop; }
  bool late() const { return song.loop >= 0 && ((song.loop > 45 && song.loop > length() * 2) || (song.loop > 20 && song.loop > length() * 8) || (file && song.loop > 4 && song.loop > length() * 4 && cover() < 0.95)); }
  bool whole = false;          // it was told by its block
  const char* gone = nullptr;  // why it is none
  // It goes round, it ends, or neither (what chipMeasure says of those: 180 seconds, or 140 where it was to listen no longer).
  int way() const { return song.loop >= 0 ? 0 : song.seconds == 180 || (song.seconds > 139.9 && song.seconds < 142.1) ? 2 : 1; }
};

// Which of them are songs. A number whose song is not in that file makes the player stumble through whatever lies there, until
// it falls into one of the songs that are: it goes round like that one, but begins later, or has fewer voices. What never goes
// round nor ends is no song at all.
static void chooseFiles(std::vector<FilePair>& pairs, const std::vector<Heard>& known) {
  // Going round with the same notes in one voice at least.
  auto sameRound = [](const FilePair& p, const FilePair& q) {
    const double a = p.song.seconds - p.song.loop, b = q.song.seconds - q.song.loop;
    if (std::fabs(a - b) > 0.01 + b * 0.0015) return false;
    for (size_t c = 0; c < p.round.size(); ++c) {
      int all = 0, off = 0;
      for (const auto& [note, n] : p.round[c]) { const auto k = q.round[c].find(note); all += n, off += std::abs(n - (k == q.round[c].end() ? 0 : k->second)); }
      for (const auto& [note, n] : q.round[c]) if (all += n; !p.round[c].count(note)) off += n;
      if (p.round[c].size() >= 3 && q.round[c].size() >= 3 && off * 10 <= all) return true;
    }
    return false;
  };
  auto less = [](const FilePair& p, const FilePair& q) { return p.number != q.number ? p.number > q.number : p.file > q.file; };
  const bool rounds = std::any_of(pairs.begin(), pairs.end(), [](const FilePair& p) { return p.way() < 2; });
  std::vector<double> dense;
  std::vector<int> voices;
  for (const FilePair& p : pairs) if (p.way() == 0 && p.voices > 1) dense.push_back(p.dense), voices.push_back(p.voices);
  std::sort(dense.begin(), dense.end()), std::sort(voices.begin(), voices.end());
  const double usual = dense.empty() ? 0 : dense[dense.size() / 2];
  const int full = voices.empty() ? 0 : voices[voices.size() / 2];
  for (FilePair& p : pairs) {
    if (full > 3 && p.voices < 2 && p.way() == 0) p.gone = "one voice";
    if (!p.file || p.gone) continue;
    if (rounds && p.way() == 2) p.gone = "never comes round";
    else if (p.late()) p.gone = "comes round too late";
    else if (full && p.voices < 2) p.gone = "one voice";
    else if (p.way() == 1 && p.voices * 2 <= full) p.gone = "too few voices";
    else if (p.way() == 1 && p.dense < usual * 0.25) p.gone = "too few notes";
  }
  // A song's notes lie in its file in one piece. A wrong number enters somewhere in the middle and jumps about in another's.
  std::set<int> files;
  for (const FilePair& p : pairs) if (p.file) files.insert(p.file);
  const auto blocks = std::count_if(pairs.begin(), pairs.end(), [&](const FilePair& p) { return p.file && !p.gone && p.reads.size() >= 16 && p.cover() >= 0.95 && p.voices >= full; });
  for (FilePair& p : pairs) if (blocks >= 3 && p.file && !p.gone && p.reads.size() >= 16 && p.cover() < 0.9 && (p.voices < full || p.late())) p.gone = "thin, and in pieces";
  for (const int file : files) {
    std::vector<FilePair*> whole, torn;
    for (FilePair& p : pairs) if (p.file == file && !p.gone && p.reads.size() >= 16) (p.cover() >= 0.95 ? whole : torn).push_back(&p);
    if (whole.empty()) continue;
    auto shared = [](const FilePair& p, const std::vector<uint16_t>& with) {
      size_t n = 0;
      for (const uint16_t a : p.reads) n += std::binary_search(with.begin(), with.end(), a);
      return double(n) / double(p.reads.size());
    };
    // (One that runs on through several songs has the most of all.)
    for (FilePair* p : whole) {
      std::vector<const FilePair*> in;
      for (const FilePair* q : whole) {
        if (q == p || q->song.loop > p->song.loop + 0.25 || shared(*q, p->reads) < 0.9 || q->reads.size() * 10 > p->reads.size() * 9) continue;
        if (std::none_of(in.begin(), in.end(), [&](const FilePair* o) { return shared(*q, o->reads) > 0.1; })) in.push_back(q);
      }
      if (in.size() > 1) p->gone = "runs through several songs";
    }
    std::stable_sort(whole.begin(), whole.end(), [](const FilePair* a, const FilePair* b) { return a->reads.size() > b->reads.size(); });
    std::vector<uint16_t> taken;
    for (FilePair* p : whole) {
      if (p->gone) continue;
      if (shared(*p, taken) > 0.25) { p->gone = "reads another's notes"; continue; }
      p->whole = true;
      taken.insert(taken.end(), p->reads.begin(), p->reads.end());
      std::sort(taken.begin(), taken.end());
    }
    for (FilePair* p : torn) if (p->cover() < 0.8 || shared(*p, taken) > 0.25) p->gone = "jumps about in the file";
  }
  // The same round, or the same end, in one file: one song. The game's own files need no other; else those with most of the
  // voices, of them the one that is there first.
  for (const int way : {0, 1}) {
    auto alike = [&](const FilePair& p, const FilePair& q) {
      if (p.gone || q.gone || p.way() != way || q.way() != way || (p.file != q.file && p.file && q.file)) return false;
      return way ? std::fabs(p.song.seconds - q.song.seconds) < 0.35 && (p.file || q.file || covers(p.heard, q.heard) || covers(q.heard, p.heard)) : sameRound(p, q);
    };
    for (size_t i = 0; i < pairs.size(); ++i) {
      if (pairs[i].gone || pairs[i].way() != way) continue;
      std::vector<FilePair*> group{&pairs[i]};
      for (FilePair& q : pairs) if (&q != &pairs[i] && alike(pairs[i], q)) group.push_back(&q);
      if (group.size() < 2) continue;
      int most = 0;
      for (const FilePair* p : group) most = std::max(most, p->heard.notes);
      FilePair* best = nullptr;
      for (FilePair* p : group) {
        if (p->heard.notes * 4 < most * 3) continue;
        const bool sooner = best && !way && p->song.loop < best->song.loop - 0.25, later = best && !way && p->song.loop > best->song.loop + 0.25;
        const bool fuller = best && p->heard.notes * 50 > best->heard.notes * 51, thinner = best && p->heard.notes * 51 < best->heard.notes * 50;
        if (!best || (best->file && !p->file) || (!best->file == !p->file && (sooner || (!later && (fuller || (!thinner && less(*best, *p))))))) best = p;
      }
      for (FilePair* p : group) if (p != best) p->gone = way ? "ends like another" : "goes round like another";
    }
  }
  // What the game's own files make of a number whose song is in another.
  const bool elsewhere = std::any_of(pairs.begin(), pairs.end(), [](const FilePair& p) { return p.file && !p.gone; });
  for (FilePair& p : pairs) {
    if (p.file || p.gone || (p.way() < 2 && !p.late() && p.song.loop < 60 && (!p.way() || p.song.seconds < 142))) continue;
    if (std::any_of(pairs.begin(), pairs.end(), [&](const FilePair& q) { return q.file && !q.gone && q.number == p.number && q.way() < 2; })) p.gone = "is in another file";
    else if (elsewhere && (p.way() == 1 ? p.song.seconds >= 142 : p.way() == 2 || p.late())) p.gone = "never comes round";
  }
  if (elsewhere) for (FilePair& p : pairs) if (!p.file && !p.gone && (p.way() == 1 ? p.voices * 2 <= full || p.dense < usual * 0.25 : p.dense < usual * 0.2)) p.gone = "too few notes";
  // Of each number the version with the most notes. (A number every stage has for a song of its own goes round in each.)
  std::map<int, int> most;
  for (const FilePair& p : pairs) if (!p.gone) most[p.number] = std::max(most[p.number], p.heard.notes);
  for (FilePair& p : pairs) {
    if (p.gone || (p.file && p.way() == 0)) continue;
    const bool whole = std::any_of(pairs.begin(), pairs.end(), [&](const FilePair& q) { return !q.file && !q.gone && q.number == p.number && q.way() < 2 && q.voices > 1; });
    if (p.heard.notes * 2 < most[p.number]) p.gone = "another file has more of it";
    else if (p.file && whole) p.gone = "whole without a file";
  }
  // The same song asked for by several numbers (each begins with another voice, or somewhere inside): the one with most of it.
  std::vector<FilePair*> order;
  for (FilePair& p : pairs) order.push_back(&p);
  std::stable_sort(order.begin(), order.end(), [&](const FilePair* a, const FilePair* b) { return a->way() != b->way() ? a->way() < b->way() : a->heard.notes > b->heard.notes; });
  for (size_t a = 0; a < order.size(); ++a) {
    FilePair& p = *order[a];
    for (const Heard& k : known) if (!p.gone && (same(k, p.heard) || kin(k, p.heard))) p.gone = "in another list";
    for (size_t b = 0; b < a && !p.gone; ++b) {
      const FilePair& q = *order[b];
      if (q.gone) continue;
      if (!p.file && !q.file && !same(q.heard, p.heard)) continue;  // (those have been compared before)
      if (p.whole && q.whole && p.file == q.file && !same(q.heard, p.heard)) continue;  // (each has its own block: they may begin alike)
      const bool near = std::abs(q.number - p.number) <= 6 && p.heard.notes * 10 < q.heard.notes * 9;
      if (same(q.heard, p.heard) || ((q.file == p.file || !p.file || !q.file || near) && kin(q.heard, p.heard)) || (near && covers(q.heard, p.heard)) || (covers(q.heard, p.heard) && covers(p.heard, q.heard))) p.gone = "part of another";
    }
  }
}

static std::string spelt(const ChipRecipe& r) {
  auto packed = [](const uint8_t* from) { unsigned long long v = 0; for (int i = 0; i < kRegisters; ++i) v |= (unsigned long long)from[i] << (8 * i); return v; };
  char text[260];
  const unsigned long long flags = uint64_t(r.poke) | uint64_t(r.once) << 1 | uint64_t(r.still) << 2 | uint64_t(r.pal) << 3 | uint64_t(r.paced & 31) << 4 | uint64_t(r.hands & 255) << 9 | uint64_t(r.with & 255) << 17 | uint64_t(r.loaded) << 25 | uint64_t(r.exact && r.every > 0) << 26 | uint64_t(r.late) << 27 | uint64_t(r.goes) << 28 | uint64_t(r.holds) << 29;
  std::snprintf(text, sizeof text, "%llx.%x.%llx.%llx.%llx.%llx.%x.%llx.%llx.%x.%x", (unsigned long long)r.warm, r.player, (unsigned long long)r.playerMapper, packed(r.playerRegisters),
                (unsigned long long)(r.every * 64), flags, r.where, (unsigned long long)r.mapper, packed(r.registers), r.in, r.quiet + 1);
  return text;
}

// A disk's other stages have their music in files of their own, which are not in memory: those that go to the same place are
// put there one after the other, and all numbers asked for again.
static void chipFiles(ChipMachine& m, ChipFinds& finds, std::vector<Heard>& known, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  Search search(m, more, say);
  search.patience = 1;
  static const bool each = std::getenv("CHIPEACH") != nullptr;
  const size_t lists = finds.recipes.size();
  for (size_t i = 0; i < lists && more(); ++i) {
    ChipRecipe r = finds.recipes[i];
    if (r.free() || r.here() || r.in >= 8) continue;
    std::vector<int> songs;
    for (const bool music : {true, false}) for (const ChipSong& s : finds.songs[i]) if (s.music == music && s.notes) songs.push_back(s.number);
    if (songs.empty() && !m.portions().empty()) for (const ChipSong& s : finds.songs[i]) songs.push_back(s.number);
    if (songs.empty()) continue;
    if (each && say) {
      std::string line = "  list " + std::to_string(i) + " is " + spelt(r) + ":";
      for (const ChipSong& s : finds.songs[i]) line += (s.music ? " " : " s") + std::to_string(s.number);
      say(line);
    }
    if (!search.ready(r)) continue;
    if (!r.still && !m.portions().empty() && wholePlayer(m, r, songs, finds.players, more, say)) finds.recipes[i] = r;
    if (!search.ready(r)) continue;
    const bool bare = std::count(finds.bare.begin(), finds.bare.end(), r.where) > 0;
    const std::vector<int> files = m.portions(bare);
    search.warm.resize(1);
    m.keep(search.warm[0]);
    std::vector<FilePair> pairs;
    // All numbers with the game's own files: how they begin, and those that stop the music.
    std::map<int, uint64_t> before;
    std::vector<int> stops, asked;
    int low = 255, high = 0;
    for (const ChipSong& s : finds.songs[i]) low = std::min(low, s.number), high = std::max(high, s.number);
    // (Nintendo's players: a bit for each song.)
    const bool bits = songs.size() > 1 && std::all_of(songs.begin(), songs.end(), [](int v) { return bit(v); });
    if (bits) for (int v = 1; v < 256; v *= 2) asked.push_back(v);
    else for (int v = std::max(0, low - 8); v <= std::min(255, high + 8); ++v) asked.push_back(v);
    if (!bits) {
      // (No song in memory at all: then anything up to the highest number the program names may be one.)
      const std::vector<int> named = search.handed(r);
      const int top = bare && !named.empty() ? std::min(255, named.back() + 8) : 0;
      std::set<int> more_(asked.begin(), asked.end());
      for (int v = 0; v <= top && top; ++v) more_.insert(v);
      for (const int v : named) if (v >= 0 && v < 256) more_.insert(v);
      asked.assign(more_.begin(), more_.end());
    }
    if (files.empty()) asked.clear();
    for (const int v : asked) if (more()) if (const Heard h = search.listen(r, v, 3); h.back && !h.lost) before[v] = h.print;
    if (r.quiet >= 0 && !files.empty()) {
      ChipRecipe plain = r;
      plain.quiet = -1;
      for (int k = -1; k < 256 && stops.size() < 40 && more(); ++k) {
        const int v = k < 0 ? r.quiet : k;
        if (k == r.quiet) continue;
        if (const Heard h = search.listen(plain, v, 1.5); h.back && !h.lost && h.notes <= 1 && h.last <= 0.2) stops.push_back(v);
      }
    }
    const int probe = *std::min_element(songs.begin(), songs.end());
    const Heard sample = search.listen(r, probe, 3);
    std::vector<int> all{0};
    all.insert(all.end(), files.begin(), files.end());
    for (const int file : all) {
      if (!more()) break;
      ChipRecipe n = r;
      n.with = file;
      if (file) {
        if (!search.ready(n)) continue;
        search.warm.resize(1);
        m.keep(search.warm[0]);
        // The number that stopped the music may be a song now: another one that stops it here as well, and lets others begin.
        if (r.quiet >= 0) {
          ChipRecipe plain = n;
          plain.quiet = -1;
          const bool sounds = alike(search.listen(plain, probe, 3), sample);
          for (const int v : stops) {
            const Heard h = search.listen(plain, v, 4);
            if (!h.back || h.lost || h.notes > 1) continue;
            n.quiet = v;
            if (!sounds || alike(search.listen(n, probe, 3), sample)) break;
            n.quiet = r.quiet;
          }
        }
      }
      std::vector<int> mine;
      if (file) mine = asked;
      else for (const ChipSong& s : finds.songs[i]) if (s.music) mine.push_back(s.number);
      for (const int v : mine) {
        if (!more()) break;
        Heard h = search.listen(n, v, 3);
        if (file) {
          if (!h.back || h.lost || h.notes < 3) continue;
          if (const auto b = before.find(v); b != before.end() && b->second == h.print) continue;
          h = search.listen(n, v, 12);
          if (h.notes < 12 || h.pitches < 4 || h.last < 6 || sings(m, h) < 0) continue;
        }
        h = search.listen(n, v, 60);
        if (file && (h.lost || h.notes < 24 || h.notes < h.last * 0.8)) continue;
        if (file && std::any_of(pairs.begin(), pairs.end(), [&](const FilePair& p) { return p.file == file && same(p.heard, h); })) continue;
        FilePair p{file, v, n.quiet, std::move(h), {}};
        for (const auto& row : p.heard.rows) p.voices += row.size() >= 8;
        p.song.number = v, p.song.after = n.quiet, p.song.notes = p.song.music = true, p.song.print = p.heard.print;
        std::vector<std::pair<double, uint32_t>> notes;
        chipMeasure(m, n, p.song, more, 140, &notes);
        for (const auto& [at, note] : notes) if (p.song.loop >= 0 && at > notes.back().first - (p.song.seconds - p.song.loop) + 0.001) ++p.round[(note >> 16) & 7][note];
        p.dense = p.heard.notes / std::max(1.0, std::min(60.0, p.song.loop < 0 ? p.song.seconds - 1.5 : 60.0));
        pairs.push_back(std::move(p));
      }
    }
    // (A long one may need more time to come round. Not those that do in another file.)
    int again = 0;
    for (FilePair& p : pairs) {
      if (p.way() != 2 || p.voices < 2 || again >= 16 || std::any_of(pairs.begin(), pairs.end(), [&](const FilePair& q) { return q.number == p.number && q.way() == 0; })) continue;
      ChipRecipe n = r;
      n.with = p.file, n.quiet = p.quiet, ++again;
      std::vector<std::pair<double, uint32_t>> notes;
      chipMeasure(m, n, p.song, more, 420, &notes);
      for (const auto& [at, note] : notes) if (p.song.loop >= 0 && at > notes.back().first - (p.song.seconds - p.song.loop) + 0.001) ++p.round[(note >> 16) & 7][note];
    }
    // What is read of the files, and of all memory without one.
    std::map<uint16_t, int> often;
    int without = 0;
    for (FilePair& p : pairs) {
      if (!more()) break;
      ChipRecipe n = r;
      n.with = p.file, n.quiet = p.quiet;
      const auto [low_, high_] = m.spot(p.file);
      uint64_t from = 0;
      if (n.every <= 0 || (p.file && p.way() == 2) || !search.begin(n, -1, from)) continue;
      Watch eyes;
      eyes.look = Watch::Look::Data, eyes.most = 6000000;
      m.tracing = &eyes;
      if (search.ask(n, p.number)) search.play(n, m.clock() + uint64_t(std::min(140.0, p.song.seconds + 1) * m.clocksASecond()));
      m.tracing = nullptr;
      std::vector<bool> seen(0x10000);
      for (const uint32_t a : eyes.data) if ((a & 0xFFFF) >= low_ && (a & 0xFFFF) < high_) seen[a & 0xFFFF] = true;
      for (uint32_t a = low_; a < high_; ++a) if (seen[a]) p.reads.push_back(uint16_t(a));
      if (!p.file) { ++without; for (const uint16_t a : p.reads) ++often[a]; }
    }
    for (FilePair& p : pairs) if (!p.file && without > 1) p.reads.erase(std::remove_if(p.reads.begin(), p.reads.end(), [&](uint16_t a) { return often[a] * 2 > without; }), p.reads.end());
    chooseFiles(pairs, known);
    if (each && say) {
      for (const FilePair& p : pairs) {
        char line[200];
        std::snprintf(line, sizeof line, "    file %d, number %d after %d: %d notes, %d voices, %.1f a second, %.3f to %.3f, reads %d of %d%s%s", p.file, p.number, p.quiet, p.heard.notes, p.voices, p.dense, p.song.loop, p.song.seconds, int(p.reads.size()), p.reads.empty() ? 0 : p.reads.back() - p.reads.front() + 1, p.gone ? ": " : "", p.gone ? p.gone : "");
        say(line);
      }
    }
    auto& own = finds.songs[i];
    if (std::any_of(pairs.begin(), pairs.end(), [](const FilePair& p) { return p.file && !p.gone; })) {
      own.erase(std::remove_if(own.begin(), own.end(), [&](const ChipSong& s) {
        if (s.music || !more()) return false;
        ChipSong x = s;
        chipMeasure(m, r, x, more, 60, nullptr);
        return x.loop < 0 && x.seconds > 59;
      }), own.end());
    }
    for (const int file : all) {
      std::vector<ChipSong> mine;
      std::string which, less;
      int quiet = r.quiet;
      for (const FilePair& p : pairs) {
        if (p.file != file) continue;
        if (p.gone) { less += " " + std::to_string(p.number); if (!file) own.erase(std::remove_if(own.begin(), own.end(), [&](const ChipSong& s) { return s.number == p.number; }), own.end()); continue; }
        known.push_back(p.heard);
        which += " " + std::to_string(p.number);
        quiet = p.quiet;
        ChipSong s;
        s.number = p.number, s.after = p.quiet, s.seconds = p.heard.last, s.print = p.heard.print, s.notes = s.music = true;
        mine.push_back(s);
      }
      if (say) say("  list " + std::to_string(i) + (file ? ", file " + std::to_string(file) : ", as it was") + ":" + which + (less.empty() ? "" : "; not:" + less));
      if (!file || mine.empty() || finds.recipes.size() >= 64) continue;
      finds.recipes.push_back(r), finds.recipes.back().with = file, finds.recipes.back().quiet = quiet;
      finds.songs.push_back(std::move(mine));
    }
  }
}

ChipFinds chipDisk(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left) {
  auto music = [](const std::vector<ChipSong>& songs) { return size_t(std::count_if(songs.begin(), songs.end(), [](const ChipSong& s) { return s.music; })); };
  // Many people sit down for a moment each (that takes no time): those that get to hear the most different music go first.
  struct Sitter { int hands; size_t tunes; };
  std::vector<Sitter> sitters;
  for (int hands = 0; hands < 24 && more(); ++hands) {
    m.still(false), m.sit(hands, 0), m.power();
    std::array<std::vector<uint16_t>, 8> rows;
    uint8_t registers[64] = {};
    for (int s = 0; s < 100 && !m.lost(); ++s) {
      m.run(m.clock() + uint64_t(m.clocksASecond()), nullptr);
      for (const ChipWrite& w : m.writes()) if (const uint32_t n = m.note(w, registers); n && !m.silent(registers)) rows[(n >> 16) & 7].push_back(uint16_t(n));
      m.writes().clear();
    }
    std::set<uint64_t> runs;  // six notes in a row, three different ones among them
    for (const auto& row : rows) {
      for (size_t i = 0; i + 6 <= row.size(); ++i) {
        if (std::set<uint16_t>(row.begin() + long(i), row.begin() + long(i) + 6).size() < 3) continue;
        uint64_t print = 1469598103934665603u;
        for (size_t k = i; k < i + 6; ++k) print = (print ^ row[k]) * 1099511628211u;
        runs.insert(print);
      }
    }
    // (The usual one unless somebody else hears a good deal more.)
    sitters.push_back({hands, hands ? runs.size() : runs.size() + runs.size() / 3 + 10});
  }
  std::stable_sort(sitters.begin(), sitters.end(), [](const Sitter& a, const Sitter& b) { return a.tunes > b.tunes; });
  if (say) {
    std::string line = "who hears how much:";
    for (const Sitter& s : sitters) line += " " + std::to_string(s.hands) + "=" + std::to_string(s.tunes);
    say(line);
  }
  // What the first one finds, and what others find besides: another side's songs, or those of the title.
  ChipFinds all;
  std::vector<Heard> known;
  size_t most = 0, idle = 0;
  for (size_t i = 0; i < sitters.size() && i < 5 && idle < 2 && more(); ++i) {
    const double floor = left ? left() * (i ? 0.7 : 0.5) : 0;
    const std::function<bool()> mine = [&] { return more() && (!left || left() > floor); };
    const std::function<double()> its = [&] { return std::max(0.0, (left() - floor) / (1 - floor)); };
    if (say) say("hands " + std::to_string(sitters[i].hands));
    m.still(false), m.sit(sitters[i].hands, 0), m.power();  // (the last one's songs may have been asked of the player alone)
    ChipFinds finds = chipSearch(m, mine, say, left ? its : left);
    chipFiles(m, finds, known, more, say);
    if (i && !more()) break;  // (not all of it was looked at)
    size_t n = 0;
    for (size_t k = 0; k < finds.recipes.size() && k < finds.songs.size(); ++k) {
      const size_t mine = music(finds.songs[k]);
      // (Sounds alone only when there is nothing else.)
      if (!mine && (most || !all.songs.empty() || std::count(finds.bare.begin(), finds.bare.end(), finds.recipes[k].where))) continue;
      n += mine, all.recipes.push_back(finds.recipes[k]), all.songs.push_back(std::move(finds.songs[k]));
    }
    most += n, idle = n ? 0 : idle + (most > 0);
    if (say) say("  so far " + std::to_string(most) + " songs");
  }
  return all;
}

// Where a row of notes begins to go round, though a few of them may be a little off or missing (echoes, trills).
// From seconds and what they are; `start` and `length` in seconds.
bool chipRound(const std::vector<std::pair<double, uint32_t>>& notes, double& start, double& length) {
  if (notes.size() < 12) return false;
  const double end = notes.back().first, near = 0.045;
  std::unordered_map<uint32_t, std::vector<double>> when;
  for (const auto& [time, note] : notes) when[note].push_back(time);
  auto there = [&](uint32_t note, double time) {
    const auto& row = when[note];
    const auto at = std::lower_bound(row.begin(), row.end(), time - near);
    return at != row.end() && *at <= time + near;
  };
  auto first = [&](double time) { return size_t(std::lower_bound(notes.begin(), notes.end(), std::make_pair(time, uint32_t(0))) - notes.begin()); };
  // How far back each of the last notes was played before.
  const size_t tail = std::min(first(end - 16), notes.size() - 8);
  std::unordered_map<int, int> votes;
  for (size_t i = tail; i < notes.size(); ++i) {
    for (const double t : when[notes[i].second]) if (notes[i].first - t > 0.8) ++votes[int((notes[i].first - t) / near)];
  }
  const int need = int(notes.size() - tail) * 8 / 10;
  std::vector<int> lags;
  for (const auto& [lag, n] : votes) {
    const auto more = votes.find(lag + 1);
    if (n + (more == votes.end() ? 0 : more->second) >= need) lags.push_back(lag);
  }
  std::sort(lags.begin(), lags.end());
  for (const int lag : lags) {
    // (Exactly how far.)
    double sum = 0;
    int n = 0;
    for (size_t i = tail; i < notes.size(); ++i) for (const double t : when[notes[i].second]) if (std::fabs(notes[i].first - t - (lag + 1) * near) < near) sum += notes[i].first - t, ++n;
    if (!n) continue;
    const double l = sum / n;
    if (end - 2 * l < 0) break;
    // All of it once more, seen from both sides.
    const double span = std::max(16.0, l);
    size_t all = 0, fit = 0;
    for (size_t i = first(end - span); i < notes.size(); ++i) ++all, fit += there(notes[i].second, notes[i].first - l);
    for (size_t i = first(end - span - l); i < notes.size() && notes[i].first < end - l; ++i) ++all, fit += there(notes[i].second, notes[i].first + l);
    if (fit * 100 < all * 97) continue;
    // Back to where it stops being the same.
    size_t at = notes.size();
    int wrong = 0;
    double from = 0;
    for (size_t i = notes.size(); i-- > 0 && notes[i].first - l > -near;) {
      at = i;
      wrong = there(notes[i].second, notes[i].first - l) ? std::max(0, wrong - 1) : wrong + 2;
      if (wrong <= 1) from = notes[i].first - l;
      if (wrong > 5) break;
    }
    if (at == notes.size()) continue;
    start = std::max(0.0, from), length = l;
    return true;
  }
  return false;
}


// Which of a list's numbers lie behind its end.
std::vector<int> chipBeyond(ChipMachine& m, const ChipRecipe& r, const std::vector<int>& songs, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, ChipTables* seen) {
  std::vector<int> beyond;
  if (songs.empty() || r.in >= 8 || r.free()) return beyond;
  Search search(m, more, say);
  if (!search.ready(r)) return beyond;
  search.warm.resize(1);
  m.keep(search.warm[0]);
  uint64_t from = 0;
  if (!search.begin(r, -1, from, 0)) return beyond;
  std::vector<uint8_t> hushed;
  m.keep(hushed);
  // What is read of the cartridge after a number was asked for.
  bool both = false;  // the other processor looks things up, too
  auto look = [&](int number, std::set<uint32_t>& out) {
    Watch eyes, others;
    eyes.look = others.look = Watch::Look::Data, eyes.most = others.most = 200000, eyes.wide = true;
    m.still(false);
    m.back(hushed);
    m.still(r.still), m.hold(r.holds);
    m.writes().clear();
    m.tracing = &eyes, m.tracingOther = &others;
    search.turns.clear();
    bool back = search.ask(r, number);
    const uint64_t until = m.clock() + uint64_t(0.06 * search.second);
    double next = double(m.clock());
    while (back && m.clock() < until && !m.lost()) {
      if (r.every <= 0) {
        m.run(until, &eyes);
        break;
      }
      next += r.every;
      if (!search.turn(r) || !m.call(r.player, r.playerRegisters, r.playerMapper, uint64_t(search.frame * 3))) break;
      if (double(m.clock()) < next) m.run(std::min(until, uint64_t(next)), &eyes);
      else next = double(m.clock());
    }
    m.tracing = m.tracingOther = nullptr;
    both = both || !others.data.empty();
    out.insert(others.data.begin(), others.data.end());
    out.insert(eyes.data.begin(), eyes.data.end());
    return back;
  };
  std::map<int, std::set<uint32_t>> read;
  for (int v = 0; v < 256 && more(); ++v) if (!look(v, read[v])) read.erase(v);
  const bool large = m.wideTables();
  auto byte = [&](uint32_t a) { return int64_t(m.cartridge(a)); };
  // Songs and effects may have tables of their own: the numbers that use none of the tables found so far are looked at again.
  std::vector<int> open;
  for (const int v : songs) if (read.count(v)) open.push_back(v);
  struct List { uint32_t base; int step, width, end; };
  std::vector<List> lists;  // the tables of the rounds before
  std::set<int> fine, led;  // numbers of a list whose end is known; of one without
  for (int round = 0; round < 5 && open.size() >= 4; ++round) {
    const std::vector<int> some(open.begin(), open.begin() + long(std::min<size_t>(12, open.size())));
    int apart = 0;  // (some games count in twos, or fours)
    for (const int v : some) apart = std::gcd(apart, v - some[0]);
    // Places that go up by the same step with every number, and that no other number reads.
    struct Table { uint32_t base; int step, width; bool places = false; std::vector<std::pair<std::function<int64_t(int)>, int64_t>> says = {}; };  // (a place for each voice, perhaps)
    auto place = [](const Table& t, int v) { return t.base + uint32_t(v * t.step); };
    std::vector<Table> tables;
    for (int step = 1; step <= 32; ++step) {
      std::vector<uint32_t> bases;
      for (const uint32_t a : read[some[0]]) {
        const uint32_t base = a - uint32_t(some[0] * step);
        size_t hits = 0, shared = 0;
        for (const int v : some) {
          hits += read[v].count(base + uint32_t(v * step));
          for (const int w : some) shared += w != v && read[w].count(base + uint32_t(v * step));
        }
        if (hits * 10 >= some.size() * 9 && shared * 5 < some.size() * (some.size() - 1)) bases.push_back(base);
      }
      for (size_t i = 0; i < bases.size();) {
        int width = 1;
        while (width < step * apart && i + size_t(width) < bases.size() && bases[i + size_t(width)] == bases[i] + uint32_t(width)) ++width;
        tables.push_back({bases[i], step, width}), i += size_t(width);
      }
    }
    // Do its entries say where the songs lie? What is read then is always as far from what they say.
    std::vector<int> asked = some;  // (the numbers it is judged by)
    auto leads = [&](const std::function<int64_t(int)>& says, int64_t& from) {
      std::set<int64_t> kinds;
      for (const int v : asked) kinds.insert(says(v));
      if (kinds.size() < 3) return false;
      std::map<int64_t, int> away;
      for (const int v : asked) {
        std::set<int64_t> once;
        const int64_t p = says(v);
        for (const uint32_t a : read[v]) once.insert(int64_t(a) - p);
        for (const int64_t d : once) ++away[d];
      }
      size_t best = 0;
      for (const auto& [d, n] : away) if (std::abs(d) < 0x2000000 && size_t(n) > best) best = size_t(n), from = d;
      return best * 5 >= asked.size() * 4;
    };
    auto follow = [&](Table& t) {
      const uint32_t base = t.base;
      const int step = t.step;
      for (int i = 0; i + 1 < t.width; ++i) {
        int64_t away = 0;
        std::function<int64_t(int)> says = [=](int v) { const uint32_t a = base + uint32_t(v * step + i); return large ? byte(a) << 8 | byte(a + 1) : byte(a) | byte(a + 1) << 8; };
        if (leads(says, away)) t.says.push_back({says, away});
        if (large && both) {
          // (The Z80's own tables: the lower byte first, perhaps with a third one.)
          says = [=](int v) { const uint32_t a = base + uint32_t(v * step + i); return byte(a) | byte(a + 1) << 8; };
          if (leads(says, away)) t.says.push_back({says, away});
          if (i + 2 < t.width) {
            says = [=](int v) { const uint32_t a = base + uint32_t(v * step + i); return byte(a) | byte(a + 1) << 8 | byte(a + 2) << 16; };
            if (leads(says, away)) t.says.push_back({says, away});
          }
        }
        if (large && i + 3 < t.width) {
          says = [=](int v) { const uint32_t a = base + uint32_t(v * step + i); return byte(a) << 24 | byte(a + 1) << 16 | byte(a + 2) << 8 | byte(a + 3); };
          if (leads(says, away)) t.says.push_back({says, away});
        }
      }
      t.places = !t.says.empty();
    };
    for (Table& t : tables) follow(t);
    for (Table& low : tables) for (Table& high : tables) {
      if ((large && !both) || &low == &high || low.step != high.step || low.width > 1 || high.width > 1 || (low.places && high.places)) continue;
      const uint32_t one = low.base, two = high.base;
      const int step = low.step;
      const std::function<int64_t(int)> says = [=](int v) { return byte(one + uint32_t(v * step)) | byte(two + uint32_t(v * step)) << 8; };
      int64_t away = 0;
      if (leads(says, away)) low.places = high.places = true, low.says = high.says = {{says, away}};
    }
    std::set<int> known, judged;  // numbers that use one of these tables; those of a list that came round
    for (Table& t : tables) {
      const bool whole = t.width >= t.step * apart && t.step * apart >= 2;
      if (!t.places && !whole) continue;
      auto uses = [&](int v) {
        const auto mine = read.find(v);
        if (mine == read.end()) return false;
        int n = 0;
        for (int i = 0; i < t.width; ++i) n += int(mine->second.count(place(t, v) + uint32_t(i)));
        return n * 2 > t.width;
      };
      // What the numbers use besides: the table ends where that begins.
      std::map<uint32_t, int> used;  // by which number first
      std::string first;
      int near = 0, there = 256;
      // A game that counts in one byte comes round to the beginning of its list again: the same songs, or, when the round does
      // not come out even, places between two of them.
      const List* round = nullptr;
      for (const List& l : lists) if (!round && l.step == t.step && l.width == t.width && l.base > t.base && (l.base - t.base) % 128 == 0 && l.base - t.base <= 0x1000) round = &l;
      if (round) {
        int same = 0, off = 0;
        for (const int v : songs) if (uses(v)) {
          known.insert(v), judged.insert(v);
          const int64_t in = int64_t(place(t, v)) - int64_t(round->base);
          const int u = int(in / t.step);
          const bool even = in >= 0 && in % t.step == 0;
          if (even && u < round->end && !std::count(songs.begin(), songs.end(), u)) continue;  // (only heard under this number)
          // (The high bit may mean something: Total Recall plays the same place as an effect or as a song.)
          if (even && u < round->end && !alike(search.listen(r, u, 4), search.listen(r, v, 4))) continue;
          ++(even && u < round->end ? same : off);
          if (std::find(beyond.begin(), beyond.end(), v) == beyond.end()) beyond.push_back(v);
        }
        if (say) say("  " + hex(t.base) + ": the list at " + hex(round->base) + " again; " + std::to_string(same) + " are songs of it, " + std::to_string(off) + " nothing *");
        continue;
      }
      std::set<int64_t> targets;  // where the entries lead to
      bool strong = false;        // the first song's data begin right there
      for (int pass = 0; pass < 2; ++pass) {
      used.clear(), targets.clear(), first.clear(), near = 0, there = 256, strong = false;
      for (int v = some[0]; v < 256; v += apart) {
        int by = -1;
        for (int i = 0; i < t.width && by < 0; ++i) if (const auto u = used.find(place(t, v) + uint32_t(i)); u != used.end()) by = u->second;
        if (by >= 0 && there == 256) {
          there = v, first = "number " + std::to_string(v) + "'s entry is read by " + std::to_string(by);
          for (const int64_t a : targets) strong = strong || (a > int64_t(place(t, v)) - t.step && a < int64_t(place(t, v)) + t.width);
        }
        if (by >= 0 && v < there + 12 * apart) ++near;
        if (v >= there || !uses(v)) continue;
        // (A song may take the entries behind its own as well, one for each voice.)
        const std::set<uint32_t>& mine = read[v];
        const uint32_t own = place(t, v);
        uint32_t past = own + uint32_t(t.width);
        for (int n = 1; n < 12 && mine.count(own + uint32_t(n * t.step * apart)); ++n) past = own + uint32_t(n * t.step * apart + t.width);
        int64_t first = INT64_MAX;  // of its data behind the entry
        for (const auto& [says, away] : t.says) {
          const int64_t to = says(v) + away;
          targets.insert(to);
          if (to > int64_t(own)) first = std::min(first, to);
        }
        for (const uint32_t a : mine) if (a < own || a >= past || int64_t(a) >= first) used.emplace(a, v);
      }
      // (Numbers behind its end may have spoiled the judgement above: once more with those before it.)
      if (pass || t.places || there == 256) break;
      asked.clear();
      for (const int v : open) if (v < there && uses(v)) asked.push_back(v);
      if (asked.size() >= 4) follow(t);
      asked = some;
      if (!t.places) break;
      }
      const bool good = there < 256 && (strong ? near >= 2 : near >= (t.places ? 8 : 10));
      if (t.places) lists.push_back({t.base, t.step, t.width, good ? there : 256});
      if (seen && there < 256) seen->ends.push_back(there);
      int out = 0, in = 0;
      for (const int v : songs) if (uses(v)) {
        known.insert(v), ++(v >= there ? out : in);
        if (t.places && good && v < there) fine.insert(v);
        if (t.places && !good) led.insert(v);
        if (good && v >= there && !judged.count(v) && std::find(beyond.begin(), beyond.end(), v) == beyond.end()) beyond.push_back(v);
      }
      if (say) say("  " + hex(t.base) + ", " + std::to_string(t.step) + " a number, " + std::to_string(t.width) + " read" + (t.places ? ", leads to the songs" : ", whole") + ": " +
                   (there < 256 ? "ends at " + std::to_string(there) + ", " + first + ", " + std::to_string(near) + " of the next 12" + (strong ? ", songs begin there" : "") : "no end seen") + "; " + std::to_string(in) + " in it, " + std::to_string(out) + " behind it" + (good ? " *" : ""));
    }
    // The next round: those that use none of them.
    std::vector<int> left;
    for (const int v : open) if (!known.count(v)) left.push_back(v);
    if (left.size() == open.size()) left.erase(left.begin(), left.begin() + long(std::min<size_t>(4, left.size())));  // (nothing found: without the first ones)
    open = left;
  }
  std::sort(beyond.begin(), beyond.end());
  for (const int v : fine) led.erase(v);
  for (const int v : beyond) led.erase(v);
  if (seen) seen->inside = int(fine.size()), seen->led = int(led.size());
  return beyond;
}

// How long a song is and where it goes back to.
void chipMeasure(ChipMachine& m, const ChipRecipe& recipe, ChipSong& song, const std::function<bool()>& more, double most, std::vector<std::pair<double, uint32_t>>* told) {
  if (recipe.free()) return;  // (known from the search: the game goes on to something else)
  Search search(m, more, nullptr);
  ChipRecipe r = recipe;
  if (song.after >= 0) r.quiet = song.after;
  uint64_t from = 0;
  if (!search.begin(r, song.number, from)) return;
  const double second = m.clocksASecond();
  struct Row { std::vector<uint64_t> values, times; } all, voices[8];
  std::vector<std::pair<double, uint32_t>> here, &notes = told ? *told : here;
  notes.clear();
  uint8_t registers[64] = {};
  for (const ChipWrite& w : search.before) if (w.where < 64) registers[w.where] = w.value;
  uint64_t last = from;
  size_t next = 0;
  bool going = false;
  // False: it ended.
  auto on = [&](double upto) {
    while (m.clock() < from + uint64_t(upto * second) && !m.lost() && m.writes().size() < 3000000) {
      if (!more()) return false;
      search.play(r, m.clock() + uint64_t(2 * second), going);
      going = true;
      const auto& w = m.writes();
      for (; next < w.size(); ++next) {
        if (w[next].where >= 0x100 && !m.chip(w[next])) continue;  // (not the chip's)
        all.values.push_back(uint64_t(w[next].where) << 8 | w[next].value), all.times.push_back(w[next].time);
        const uint32_t n = m.note(w[next], registers);
        if (!n || m.silent(registers)) continue;
        last = w[next].time;
        notes.emplace_back(double(last - from) / second, n);
        voices[(n >> 16) & 7].values.push_back(n), voices[(n >> 16) & 7].times.push_back(last);
      }
      // (Nothing new for a while, and nothing that still sounds.)
      if (double(m.clock() - last) > 8 * second) return false;
    }
    return !m.lost();
  };
  // A stretch that comes back for good: it has to have come back for a while, or it is only a figure in the song.
  auto again = [&](const Row& row, size_t least, double& start, double& length) {
    size_t at = 0, period = 0;
    if (!chipRepeats(row.values, least, at, period)) return false;
    start = double(row.times[at] - from) / second, length = double(row.times[at + period] - row.times[at]) / second;
    return length > 0.5 && double(row.times.back() - row.times[at + period]) / second > 16;
  };
  auto round = [&](double& start, double& length) {
    if (again(all, 8, start, length) || chipRound(notes, start, length)) return true;
    // Every voice by itself: they may go round in steps of their own.
    double longest = 0;
    std::vector<double> rounds;
    start = 0;
    for (const Row& v : voices) {
      if (v.values.empty() || double(m.clock() - v.times.back()) > 20 * second) {
        if (!v.values.empty()) start = std::max(start, double(v.times.back() - from) / second);
        continue;
      }
      double s = 0, l = 0;
      if (!again(v, 2, s, l)) return false;
      start = std::max(start, s), longest = std::max(longest, l), rounds.push_back(l);
    }
    for (int k = 1; k <= 12 && longest * k < 200 && !rounds.empty(); ++k) {
      bool fits = true;
      for (const double l : rounds) {
        const double times = longest * k / l;
        fits = fits && std::fabs(times - std::round(times)) * l < 0.06;
      }
      if (!fits) continue;
      length = longest * k;
      return true;
    }
    return false;
  };
  for (const double upto : {40.0, 75.0, 140.0, 260.0, 420.0}) {
    if (upto > most) break;
    if (double(m.clock() - from) / second > upto) continue;
    const bool goes = on(upto);
    double start = 0, length = 0;
    if (goes && round(start, length)) {
      // It has to go on like that for another round: verses come twice too.
      const double before = length;
      if (!on(std::min(420.0, start + length * 3 + 4)) || (round(start, length) && length < before * 1.5)) {
        // (A breath before the note it goes back to, at both ends.)
        song.loop = std::max(0.0, std::floor(start * 1000 - 3) / 1000), song.seconds = song.loop + std::round(length * 1000) / 1000;
        return;
      }
    }
    if (m.lost() || !more()) break;
    if (double(m.clock() - last) > 8 * second) {
      song.seconds = double(last - from) / second + 1.5, song.loop = -1;
      return;
    }
  }
  song.seconds = std::min(180.0, double(m.clock() - from) / second), song.loop = -1;
}

void chipRight(const ChipRecipe& r, double clocksASecond, ChipSong& s) {
  if (r.exact || r.every <= 0 || r.free()) return;
  const double turn = r.every / clocksASecond, more = std::ceil(2 / turn - 1e-6) * turn - 2;  // (what a stretch is too short by)
  const auto right = [&](double t) { return t + std::floor((t + 0.0035) / 2) * more; };
  s.seconds = std::round(right(s.seconds) * 1000) / 1000;
  if (s.loop >= 0) s.loop = std::round(right(s.loop) * 1000) / 1000;
}

ChipFinds chipOwnTunes(ChipMachine& m, const std::vector<std::pair<int, double>>& hands, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  struct Tone { double at, held; int voice; int pitch; bool sings; };
  struct Tune { ChipRecipe recipe; ChipSong song; std::set<uint32_t> steps; double span; };
  const double second = m.clocksASecond();
  std::vector<Tune> tunes;
  for (const auto& [who, length] : hands) {
    m.still(false), m.sit(who, 0), m.power();
    std::vector<Tone> tones;
    uint8_t registers[64] = {};
    while (double(m.clock()) < length * second && !m.lost()) {
      if (!more()) break;
      m.run(m.clock() + uint64_t(second), nullptr);
      for (const ChipWrite& w : m.writes()) {
        const uint32_t n = m.note(w, registers);
        if (!n || m.silent(registers)) continue;
        bool fine = false;
        const double height = m.height(n & 0xFFFF, fine);
        tones.push_back({double(w.time) / second, 0, int(n >> 16) & 7, int(std::lround(height * 2)), height >= 0});
      }
      m.writes().clear();
    }
    for (size_t i = 0; i < tones.size(); ++i) {
      tones[i].held = 2;
      for (size_t k = i + 1; k < tones.size(); ++k) if (tones[k].voice == tones[i].voice) { tones[i].held = tones[k].at - tones[i].at; break; }
    }
    for (size_t from = 0, to = 0; from < tones.size(); from = to) {
      for (to = from + 1; to < tones.size() && tones[to].at - tones[to - 1].at < 1.6;) ++to;
      // What sings: tones held for more than a moment, not one after the other up or down as in an effect.
      std::map<int, int> pitches;
      std::vector<int> row[8];
      std::vector<double> begun;
      std::vector<std::pair<double, uint32_t>> notes;
      int held = 0, brief = 0, noises = 0;
      double first = -1, last = 0;
      for (size_t i = from; i < to; ++i) {
        const Tone& t = tones[i];
        if (!t.sings) { ++noises; continue; }
        if (t.held < 0.055) { ++brief; continue; }
        ++held, ++pitches[t.pitch], last = t.at;
        if (first < 0) first = t.at;
        row[t.voice & 7].push_back(t.pitch);
        if (begun.empty() || t.at - begun.back() > 0.03) begun.push_back(t.at);
        notes.emplace_back(t.at - tones[from].at, uint32_t(t.voice + 1) << 16 | uint32_t(t.pitch));
      }
      int often = 0;
      for (const auto& [p, n] : pitches) often += n >= 2;
      const double span = last - first;
      // Its beat: how many of the steps from one tone to the next are as long as others are (a picture more or less).
      std::map<int, int> steps;
      for (size_t i = 1; i < begun.size(); ++i) ++steps[int(std::lround((begun[i] - begun[i - 1]) * 60))];
      int beat = 0;
      for (int k = 0; k < 4 && !steps.empty(); ++k) {
        int best = 0, at = 0;
        for (const auto& [length, n] : steps) {
          int sum = 0;
          for (int d = -1; d <= 1; ++d) if (const auto it = steps.find(length + d); it != steps.end()) sum += it->second;
          if (sum > best) best = sum, at = length;
        }
        for (int d = -1; d <= 1; ++d) steps.erase(at + d);
        beat += best;
      }
      const double even = begun.size() > 1 ? double(beat) / double(begun.size() - 1) : 0;
      const std::string told = "hands " + std::to_string(who) + ", " + std::to_string(tones[from].at).substr(0, 5) + " to " + std::to_string(tones[to - 1].at).substr(0, 5) + " s: " + std::to_string(held) + " tones of " +
                               std::to_string(pitches.size()) + " pitches, " + std::to_string(brief) + " brief, " + std::to_string(noises) + " noises, even " + std::to_string(even).substr(0, 4);
      // (Few pitches among many slides are an engine or a siren.)
      const bool tune = held >= 8 && pitches.size() >= 4 && often >= 2 && held > brief && span >= 1.5 && even >= 0.7 && (pitches.size() >= 8 || (held >= 12 && pitches.size() >= 5 && brief * 4 <= held && noises * 4 <= held));
      if (say && held + brief + noises >= 6) say(told + (tune ? " TUNE" : ""));
      if (!tune) continue;
      // (The same as one before, or a piece of it: most of its turns of three tones are in that one.)
      Tune found;
      found.span = span;
      for (int v = 0; v < 8; ++v) for (size_t i = 2; i < row[v].size(); ++i) found.steps.insert(mix(mix(uint64_t(row[v][i - 2] + 500), uint64_t(row[v][i - 1] + 500)), uint64_t(row[v][i] + 500)) & 0xFFFFFFFF);
      bool known = false;
      for (const Tune& t : tunes) {
        size_t both = 0;
        for (const uint32_t x : found.steps) both += t.steps.count(x);
        known = known || both * 10 >= found.steps.size() * 6;
      }
      if (known) continue;
      ChipRecipe& r = found.recipe;
      r.hands = who, r.once = true, r.warm = uint64_t(std::max(0.0, tones[from].at - 0.12) * second);
      ChipSong& s = found.song;
      s.notes = s.music = true, s.number = int(tunes.size()) + 1;
      const double begins = double(r.warm) / second;
      double start = 0, round = 0;
      if (span > 16 && chipRound(notes, start, round)) {
        s.loop = std::max(0.0, tones[from].at - begins + start - 0.003), s.seconds = s.loop + round;
      } else {
        s.seconds = std::min(180.0, tones[to - 1].at - begins + std::min(1.5, tones[to - 1].held + 0.3));
      }
      if (say) say("  " + std::to_string(s.seconds) + " s" + (s.loop >= 0 ? ", round from " + std::to_string(s.loop) : ""));
      // (And one before that was only a piece of this.)
      for (size_t i = tunes.size(); i-- > 0;) {
        size_t both = 0;
        for (const uint32_t x : tunes[i].steps) both += found.steps.count(x);
        if (both * 10 >= tunes[i].steps.size() * 8 && tunes[i].span * 1.3 < span && tunes[i].song.loop < 0) tunes.erase(tunes.begin() + long(i));
      }
      tunes.push_back(std::move(found));
    }
    if (!more()) break;
  }
  ChipFinds finds;
  for (Tune& t : tunes) t.song.number = int(finds.songs.size()) + 1, finds.recipes.push_back(t.recipe), finds.songs.push_back({t.song});
  return finds;
}

double chipPace(ChipMachine& m, const ChipRecipe& recipe, const ChipSong& song) {
  const std::function<bool()> more = [] { return true; };
  Search search(m, more, nullptr);
  ChipRecipe r = recipe;
  if (!r.paced) r.paced = 1;
  if (song.after >= 0) r.quiet = song.after;
  uint64_t from = 0;
  if (r.every <= 0 || r.free() || !search.begin(r, song.number, from)) return 0;
  search.steps = search.timed = 0;
  search.play(r, from + uint64_t(std::min(song.seconds, 8.0) * m.clocksASecond()));
  return search.timed > 0 ? search.steps / search.timed : 0;
}


std::vector<uint8_t> chipSong(ChipMachine& m, const ChipRecipe& recipe, const ChipSong& song) {
  const std::function<bool()> more = [] { return true; };
  Search search(m, more, nullptr);
  ChipRecipe r = recipe;
  if (song.after >= 0) r.quiet = song.after;
  uint64_t from = 0;
  if (!search.begin(r, song.number, from)) return {};
  const std::vector<ChipWrite> standing = search.before;
  const uint64_t until = from + uint64_t(song.seconds * m.clocksASecond());
  m.whole(true);
  search.play(r, until);
  m.whole(false);
  return m.vgm(standing, m.writes(), from, until, song.loop >= 0 ? from + uint64_t(song.loop * m.clocksASecond()) : ~uint64_t(0));
}

} // namespace gamemusic
