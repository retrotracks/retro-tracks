#include "dc_msb.h"

#include <map>
#include <set>
#include <tuple>

#include "dc_aica.h"

namespace gamemusic {
namespace {

using namespace aica;

std::string lower(std::string s) {
  for (char& c : s) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
  return s;
}
std::string ending(const std::string& path) {
  const size_t dot = path.rfind('.'), slash = path.rfind('/');
  return dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string() : lower(path.substr(dot + 1));
}

// (The web browser that stands on many discs, "Dream Passport", has music of its own. It isn't the game's.)
bool msbBrowser(const std::string& path) {
  const std::string low = lower(path);
  return low.rfind("dpetc/", 0) == 0 || low.find("/dpetc/") != std::string::npos || low.find("dp2sound") != std::string::npos;
}

// ---- What the driver holds in its sound memory: sequence banks and instrument banks, each with a number.

struct Unit {
  int number = 0;
  bool drums = false;  // a bank of drum kits, for MIDI's drum channel
  int from = 0, to = 0x7fffffff;  // a bank: the songs it is there for (MsbSong::number)
  Bytes bytes;
};
struct Sound {
  std::vector<Unit> sequences, banks;
  Bytes effect, mix;  // the effect processor's program ("SFPB") and where its outputs go ("SFOB")
  uint32_t ring = 0;  // the memory it has for its echoes ("SFPW")
  // The bank a song asks for; with only one there, that one.
  const Bytes* bank(int number, int song, int channel) const {
    const Bytes* only = nullptr;
    if (channel == 9) for (const Unit& u : banks) if (u.drums && u.number == number && song >= u.from && song <= u.to) return &u.bytes;
    int mine = 0;
    for (const Unit& u : banks) {
      if (u.drums || song < u.from || song > u.to) continue;
      if (u.number == number) return &u.bytes;
      only = &u.bytes, ++mine;
    }
    return mine == 1 ? only : nullptr;
  }
};

constexpr int64_t kMost = 0x800000;  // (the sound memory has 2 MB; NAOMI's has 8)

Bytes take(Source& source, int64_t at, int64_t size) {
  size = std::min(size, source.size() - at);
  if (at < 0 || size < 0x20 || size > kMost) return {};
  Bytes b(static_cast<size_t>(size));
  return source.read(at, b.data(), b.size()) ? b : Bytes();
}
// Enough of a bank to see what its instruments are: its beginning, or all of it when the sounds stand between the instruments.
Bytes instrumentsOf(Source& source, int64_t at, int64_t size) {
  constexpr int64_t kBegins = 0x8000;
  size = std::min(size, source.size() - at);
  Bytes b = take(source, at, std::min(size, kBegins));
  if (size <= kBegins || b.size() < size_t(kBegins) || std::memcmp(b.data(), "SMPB", 4)) return b;
  const uint32_t list = le32(&b[0x10]), programs = le32(&b[0x14]);
  for (uint32_t i = 0; i < programs && i < 128 && list + (i + 1) * 4 <= b.size(); ++i) {
    const uint32_t program = le32(&b[list + i * 4]);
    if (program + 0x400 > uint32_t(kBegins) && program < size) return take(source, at, std::min(size, kMost));
  }
  return b;
}
bool is(const Bytes& b, const char* mark, size_t at = 0) { return b.size() >= at + 4 && !std::memcmp(&b[at], mark, 4); }
void banksAsked(const Bytes& bank, std::set<int>& numbers);
size_t fittest(const Bytes& notes, const std::vector<Unit>& banks);
int songsIn(const Bytes& bank);

// A game keeps in memory what one image brought when the next one comes: Skies of Arcadia's songs lean on a bank of
// instruments that is loaded once, from another file. Where each kind and number can be had, for the whole disc:
struct Place {
  std::string file;
  uint32_t room = 0, at = 0, size = 0;  // where it goes in the sound memory; where it is in the file
};
struct Shared {
  uint32_t ring = 0;
  std::map<std::pair<std::string, int>, std::vector<Place>> places;
};
std::shared_ptr<Shared> sharedOf(Container& container) {
  {
    std::lock_guard lock(container.noteLock);
    if (const auto it = container.notes.find("msb shared"); it != container.notes.end()) return std::static_pointer_cast<Shared>(it->second);
  }
  auto all = std::make_shared<Shared>();
  for (const Entry& entry : container.files()) {
    // (Pieces found by the carver stand in no disc's list, only in that of a kept file: Tricolore Crise.)
    if (ending(entry.path) != "mlt" || msbBrowser(entry.path) || entry.path.find("/@0") != std::string::npos) continue;
    const auto file = container.open(entry);
    uint8_t h[0x20];
    if (!file || !file->read(0, h, sizeof h) || std::memcmp(h, "SMLT", 4)) continue;
    const uint32_t count = le32(h + 8);
    if (count < 1 || count > 512) continue;
    const Bytes list = take(*file, 0x20, int64_t(count) * 0x20);
    for (uint32_t i = 0; (i + 1) * 0x20 <= list.size(); ++i) {
      const uint8_t* e = &list[i * 0x20];
      if (!std::memcmp(e, "SFPW", 4)) all->ring = std::max(all->ring, le32(e + 12));
      if (le32(e + 0x10) == 0xffffffff || le32(e + 0x14) < 0x20 || (std::memcmp(e, "SMPB", 4) && std::memcmp(e, "SFPB", 4) && std::memcmp(e, "SFOB", 4))) continue;
      auto& known = all->places[{std::string(reinterpret_cast<const char*>(e), 4), int(le32(e + 4))}];
      if (known.size() < 200) known.push_back({entry.path, le32(e + 8), le32(e + 0x10), le32(e + 0x14)});
    }
  }
  std::lock_guard lock(container.noteLock);
  return std::static_pointer_cast<Shared>(container.notes.emplace("msb shared", std::move(all)).first->second);
}
// The unit of this kind and number for a file without its own: the one that goes to the very place kept free for it.
Bytes borrowed(Container& container, const char* kind, int number, uint32_t room, bool head) {
  const auto all = sharedOf(container);
  const auto it = all->places.find({kind, number});
  if (it == all->places.end()) return {};
  const Place* best = nullptr;
  for (const Place& p : it->second) if (p.room == room) { best = &p; break; }
  // (Of another place only if there is no choice to make.)
  if (!best && it->second.size() == 1) best = &it->second[0];
  const Entry* entry = best ? container.find(best->file) : nullptr;
  const auto file = entry ? container.open(*entry) : nullptr;
  if (!file) return {};
  Bytes b = head ? instrumentsOf(*file, best->at, best->size) : take(*file, best->at, best->size);
  return is(b, kind) ? b : Bytes();
}

// Capcom's fighting games have one bank of songs and an instrument bank for each beside it, numbered from 01 on, in
// hexadecimal: JOJO.MSB with PA01.MPB to PA33.MPB.
std::map<int, const Entry*> numbered(Container& container, const std::string& path) {
  std::map<int, const Entry*> found;
  const std::string folder = lower(path.substr(0, path.rfind('/') + 1));
  std::string stem;
  for (const Entry& e : container.files()) {
    const std::string low = lower(e.path);
    if (ending(low) != "mpb" || low.size() < folder.size() + 6 || low.compare(0, folder.size(), folder) || low.find('/', folder.size()) != std::string::npos) continue;
    const std::string digits = low.substr(low.size() - 6, 2), name = low.substr(0, low.size() - 6);
    if (digits.find_first_not_of("0123456789abcdef") != std::string::npos || (!stem.empty() && stem != name)) return {};
    stem = name;
    found[int(std::stoul(digits, nullptr, 16)) - 1] = &e;
  }
  return found;
}

// Elemental Gimmick Gear keeps its songs in one file, SEQ.MDT: a table of numbers, places and sizes, of the notes and
// of their instruments. Sonic Shuffle has archives of the same ending: places only, and at each a size and then the notes,
// or, next in the list, their instruments.
struct Pair {
  int number;
  uint32_t notes, notesSize, bank, bankSize;
};
std::vector<Pair> pairsOf(Source& file) {
  std::vector<Pair> pairs;
  if (file.size() < 0x4000) return pairs;
  const Bytes head = take(file, 0, 0x2000);
  for (size_t at = 0; at + 20 <= head.size(); at += 20) {
    Pair p{int(le32(&head[at])), le32(&head[at + 4]), le32(&head[at + 8]), le32(&head[at + 12]), le32(&head[at + 16])};
    if (p.number < 0 || p.number > 9999 || p.notes < 0x20 || int64_t(p.notes) + p.notesSize > file.size() || int64_t(p.bank) + p.bankSize > file.size()) break;
    p.number = int(pairs.size()) + 1;  // (the places' sets have no number)
    pairs.push_back(p);
  }
  uint8_t mark[4];
  if (!pairs.empty() && file.read(pairs[0].notes, mark, 4) && !std::memcmp(mark, "SMSB", 4)) return pairs;
  pairs.clear();
  const uint32_t count = le32(&head[0]) / 4;
  if (le32(&head[0]) % 4 || count < 2 || count > 0x400) return pairs;
  uint32_t notes = 0, notesSize = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t h[8];
    const int64_t at = le32(&head[i * 4]);
    if (at < count * 4 || !file.read(at, h, 8)) break;
    const uint32_t size = le32(h);
    if (size < 0x20 || at + 4 + size > file.size()) { notes = 0; continue; }
    if (!std::memcmp(h + 4, "SMSB", 4)) {
      notes = uint32_t(at) + 4, notesSize = size;
    } else {
      if (notes && !std::memcmp(h + 4, "SMPB", 4)) pairs.push_back({int(pairs.size()) + 1, notes, notesSize, uint32_t(at) + 4, size});
      notes = 0;
    }
  }
  return pairs;
}

// Ordinary MIDI files stand beside the instrument banks as well (Silver, World Neverland Plus, everything written with
// Windows CE). Here one becomes a sequence bank of one song, in steps of a quarter of a millisecond, so that no tempo is
// left in it. Which bank of instruments (controllers 0 and 32) is left out: those are PC sound cards' numbers.
// (`marks`: controller 31 says where the endless part begins and, the second time, where it ends.)
bool midiEvents(const Bytes& m, Bytes& out, bool marks = false) {
  auto be = [&](size_t at, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | (at + size_t(i) < m.size() ? m[at + size_t(i)] : 0);
    return v;
  };
  if (m.size() < 22 || std::memcmp(m.data(), "MThd", 4) || be(8, 2) > 1) return false;
  const uint32_t parts = be(10, 2), beat = be(12, 2);
  if (!beat || beat & 0x8000 || !parts || parts > 256) return false;
  struct One {
    int64_t tick;
    int order, status, a, b;
    int64_t until;
  };
  std::vector<One> all;
  std::vector<std::pair<int64_t, uint32_t>> tempos;
  int64_t end = 0, loop = -1, cut = -1;
  size_t at = 8 + be(4, 4);
  for (uint32_t t = 0; t < parts && at + 8 <= m.size(); ++t) {
    const size_t size = be(at + 4, 4), stop = std::min(m.size(), at + 8 + size);
    if (std::memcmp(&m[at], "MTrk", 4)) return false;
    at += 8;
    int64_t tick = 0;
    int status = 0;
    std::map<int, std::vector<size_t>> held;
    auto number = [&] {
      uint32_t v = 0;
      for (int i = 0; i < 4 && at < stop; ++i) {
        const uint8_t c = m[at++];
        v = v << 7 | (c & 0x7F);
        if (!(c & 0x80)) break;
      }
      return v;
    };
    while (at < stop) {
      tick += number();
      if (at >= stop) break;
      if (m[at] & 0x80) status = m[at++];
      if (status == 0xFF) {
        const int kind = at < stop ? m[at++] : 0x2F;
        const size_t n = number();
        if (kind == 0x51 && n == 3) tempos.push_back({tick, be(at, 3)});
        if (kind == 6 && n >= 9 && n < 32 && at + n <= stop && lower(std::string(m.begin() + int64_t(at), m.begin() + int64_t(at + n))).rfind("loopstart", 0) == 0) loop = tick;
        at += n;
        if (kind == 0x2F) break;
        continue;
      }
      if (status >= 0xF0) {
        at += number();
        continue;
      }
      if (status < 0x80) return false;
      const int kind = status >> 4, a = at < stop ? m[at++] & 0x7F : 0, second = kind == 0xC || kind == 0xD ? 0 : at < stop ? m[at++] & 0x7F : 0;
      const int key = (status & 15) << 8 | a;
      if (marks && kind == 0xB && a == 31) (loop < 0 ? loop : cut) = tick;
      if (kind == 8 || (kind == 9 && !second)) {
        auto& waiting = held[key];
        if (!waiting.empty()) all[waiting.front()].until = tick, waiting.erase(waiting.begin());
      } else if (kind == 9) {
        held[key].push_back(all.size());
        all.push_back({tick, int(all.size()), status, a, second, -1});
      } else if (kind == 0xC || kind == 0xE || (kind == 0xB && a && a != 0x20)) {
        all.push_back({tick, int(all.size()), status, a, second, 0});
      }
      if (all.size() > 400000) return false;
    }
    for (One& e : all) if (e.until < 0) e.until = tick;
    end = std::max(end, tick);
    at = stop;
  }
  if (cut > loop) {
    end = cut;
    std::erase_if(all, [&](const One& e) { return e.tick >= cut; });
  } else if (marks) {
    loop = -1;
  }
  if (all.empty()) return false;
  std::stable_sort(all.begin(), all.end(), [](const One& x, const One& y) { return x.tick != y.tick ? x.tick < y.tick : ((x.status >> 4) == 9) < ((y.status >> 4) == 9); });
  std::stable_sort(tempos.begin(), tempos.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
  // Ticks to quarters of a millisecond.
  std::vector<std::pair<int64_t, double>> turns = {{0, 0}};
  std::vector<double> each = {500000.0 / beat / 250};
  for (const auto& [tick, micros] : tempos) {
    const double here = turns.back().second + double(tick - turns.back().first) * each.back();
    if (tick == turns.back().first) turns.pop_back(), each.pop_back();
    turns.push_back({tick, here}), each.push_back(double(micros ? micros : 500000) / beat / 250);
  }
  auto when = [&](int64_t tick) {
    size_t i = size_t(std::upper_bound(turns.begin(), turns.end(), tick, [](int64_t t, const auto& x) { return t < x.first; }) - turns.begin());
    i = i ? i - 1 : 0;
    return int64_t(turns[i].second + double(tick - turns[i].first) * each[i] + 0.5);
  };
  auto put = [&](uint32_t v, int n, bool low) { for (int i = 0; i < n; ++i) out.push_back(uint8_t(v >> 8 * (low ? i : n - 1 - i))); };
  int64_t now = 0;
  // What is left of a long pause goes behind an event that does nothing.
  auto pause = [&](int64_t& left) {
    while (left > 0xFFFF) out.push_back(0xD0), out.push_back(0x80), put(0xFFFF, 2, false), left -= 0xFFFF;
    if (left) out.push_back(0xD0), out.push_back(0x80), put(uint32_t(left), 2, false), left = 0;
  };
  const int64_t from = loop > 0 ? when(loop) : -1;
  bool turned = false;
  auto reach = [&](int64_t to) {
    int64_t left = to - now;
    if (left > 0) pause(left), now = to;
  };
  for (size_t i = 0; i < all.size(); ++i) {
    const One& e = all[i];
    const int64_t t = when(e.tick);
    if (from >= 0 && !turned && t >= from) reach(from), out.push_back(0x82), out.push_back(0), out.push_back(0), turned = true;
    reach(t);
    const int kind = e.status >> 4, ch = e.status & 15;
    // (Short pauses fit into the event before them.)
    const int64_t next = i + 1 < all.size() ? when(all[i + 1].tick) : t;
    const int rest = from >= 0 && !turned ? 0 : int(std::min<int64_t>(next - t, 255));
    now = t + rest;
    if (kind == 9) {
      const uint32_t gate = uint32_t(std::max<int64_t>(1, when(e.until) - t));
      const int n = gate < 0x100 ? 1 : gate < 0x10000 ? 2 : 3;
      out.push_back(uint8_t((n - 1) << 5 | ch)), out.push_back(uint8_t(e.a)), out.push_back(uint8_t(e.b)), put(gate, n, false);
    } else {
      out.push_back(uint8_t(e.status));
      if (kind != 0xE) out.push_back(uint8_t(e.a));
      if (kind != 0xC) out.push_back(uint8_t(e.b));
    }
    out.push_back(uint8_t(rest));
  }
  reach(when(end));
  if (turned) out.push_back(0x82);
  return true;
}

// The sequence bank: one song, `again` (if there is any) following it over and over.
Bytes fromMidi(const Bytes& m, const Bytes& again = {}, bool marks = false) {
  Bytes out = {'S', 'M', 'S', 'B', 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'S', 'M', 'S', 'D', 16, 0, 0, 0, 0, 4, 0, 0};
  if (!midiEvents(m, out, marks)) return {};
  if (!again.empty()) {
    for (const int c : {0x82, 0, 0}) out.push_back(uint8_t(c));
    if (!midiEvents(again, out)) return {};
    out.push_back(0x82);
  }
  out.push_back(0x83);
  const uint32_t size = uint32_t(out.size());
  for (int i = 0; i < 4; ++i) out[8 + size_t(i)] = uint8_t(size >> 8 * i);
  return out;
}

// The instruments for a MIDI file: the bank of its own name, or the only one the game has, or Windows CE's General MIDI.
std::vector<Unit> banksFor(Container& container, const std::string& path, bool head) {
  std::vector<const Entry*> own, common;
  const std::string stem = lower(path.substr(0, path.rfind('.') + 1)) + "mpb", folder = lower(path.substr(0, path.rfind('/') + 1));
  const Entry* same = nullptr;
  for (const Entry& e : container.files()) {
    const std::string low = lower(e.path);
    if (ending(low) != "mpb" || msbBrowser(low)) continue;
    const std::string name = low.substr(low.rfind('/') + 1);
    if (low == stem) same = &e;
    if (name.rfind("gmi_", 0) == 0 || name.rfind("gmd_", 0) == 0) common.push_back(&e);
    else if (low.find("wince/") == std::string::npos) own.push_back(&e);
  }
  std::vector<Unit> units;
  auto add = [&](const Entry& e) {
    const auto file = container.open(e);
    if (!file) return;
    Unit u;
    u.bytes = head ? instrumentsOf(*file, 0, file->size()) : take(*file, 0, std::min<int64_t>(file->size(), kMost));
    const std::string name = lower(e.path.substr(e.path.rfind('/') + 1));
    u.drums = is(u.bytes, "SMDB") || name.rfind("gmd", 0) == 0 || name.rfind("drum", 0) == 0;
    if ((is(u.bytes, "SMPB") || u.drums) && std::none_of(units.begin(), units.end(), [&](const Unit& x) { return x.drums == u.drums; })) units.push_back(std::move(u));
  };
  if (same) return add(*same), units;
  if (own.size() > 2) {
    // (Several: those in the song's own folder.)
    std::erase_if(own, [&](const Entry* e) { return lower(e->path.substr(0, e->path.rfind('/') + 1)) != folder; });
    if (own.size() > 2) return units;
  }
  for (const Entry* e : own.empty() ? common : own) add(*e);
  return units;
}

// Silver's MUSIC.NOB: every 2,048 bytes a group may begin, with a list of its instruments (1) and its songs (2).
struct NobGroup {
  uint32_t bank = 0, bankSize = 0;
  std::vector<std::pair<uint32_t, uint32_t>> songs;
};
std::vector<NobGroup> nobGroups(Source& file) {
  std::vector<NobGroup> groups;
  for (int64_t at = 0; at + 0x800 <= file.size() && groups.size() < 200; at += 0x800) {
    uint8_t h[8 + 12 * 44];
    if (!file.read(at, h, sizeof h) || le32(h) != 3 || le32(h + 4) < 1 || le32(h + 4) > 12) continue;
    NobGroup g;
    for (uint32_t i = 0; i < le32(h + 4); ++i) {
      const uint8_t* e = h + 8 + i * 44;
      const uint32_t from = le32(e), size = le32(e + 4), kind = le32(e + 40);
      uint8_t mark[4];
      if (int64_t(from) + size > file.size() - at || !file.read(at + from, mark, 4)) continue;
      if (!std::memcmp(mark, "SMPB", 4)) g.bank = uint32_t(at) + from, g.bankSize = size;
      if (!std::memcmp(mark, "MThd", 4)) g.songs.push_back({uint32_t(at) + from, size});
      (void)kind;
    }
    if (g.bank && !g.songs.empty()) groups.push_back(std::move(g));
  }
  return groups;
}

// The same driver on the GameCube (Harvest Moon: Magical Melody): "gcaxMLT", high byte first, and in it "gcaxMPBW" (the samples), "gcaxMPBP" (the instruments) and for
// each song a "gcaxMSBM": two bytes and an ordinary MIDI file. Each part's size stands at 12, its data begins at 16. The instruments have the Dreamcast chip's own
// numbers in bytes of their own: here they become a Dreamcast bank. At 0, 4 and 8 how many (a byte) samples, curves for the velocity and programs there are and where:
// - samples, 0x50 bytes: a Nintendo head (how many, rate at 8, at 13 whether it goes round, from and to at 16 and 20, filters at 28), 0x4A the kind (10: 16-bit), 0x4C the place;
// - programs: how many layers (a byte) and where; a layer, 16 bytes: how many splits and where, the bender's reach up and down;
// - splits, 0x40 bytes: sample, curve at 5, velocities 6-7, keys 8-9, volume, side, key, fine, at 15 the decay's end, attack, decay, the second decay, the keys' share,
//   release, at 23 the vibrato's speed, its shape and depth, the same for the volume.
bool cubeImage(Source& file, bool notes, Sound& s) {
  const Bytes all = file.size() <= kMost ? take(file, 0, file.size()) : Bytes();
  auto u32 = [&](size_t at) { return at + 4 <= all.size() ? uint32_t(all[at]) << 24 | uint32_t(all[at + 1]) << 16 | uint32_t(all[at + 2]) << 8 | all[at + 3] : 0u; };
  size_t waves = 0, sounds = 0;
  for (size_t at = 0x10; at + 16 <= all.size();) {
    if (std::memcmp(&all[at], "gcax", 4)) { ++at; continue; }
    const size_t size = u32(at + 12), from = at + 16;
    const std::string kind(reinterpret_cast<const char*>(&all[at + 4]), 4);
    if (from + size > all.size()) return false;
    if (kind == "MPBW") waves = from;
    if (kind == "MPBP") sounds = from;
    if (kind == "MSBM" && size > 24) {
      Unit u;
      u.number = int(s.sequences.size()) + 1;
      u.bytes = fromMidi(Bytes(all.begin() + int64_t(from) + 2, all.begin() + int64_t(from + size)), {}, true);
      s.sequences.push_back(std::move(u));
    }
    at = from + (kind == "MPBW" || kind == "MPBP" || kind == "MSBM" ? size : 0);
  }
  if (!waves || !sounds || s.sequences.empty()) return false;
  Bytes b(0x20);
  auto low = [&](size_t at, uint32_t v, int n = 4) { for (int i = 0; i < n; ++i) b[at + size_t(i)] = uint8_t(v >> 8 * i); };
  auto room = [&](size_t n) { const size_t at = b.size(); b.resize(at + n); return at; };
  const size_t samples = u32(sounds) >> 24, heads = sounds + (u32(sounds) & 0xFFFFFF), curves = u32(sounds + 4) >> 24, curveAt = sounds + (u32(sounds + 4) & 0xFFFFFF);
  const size_t programs = u32(sounds + 8) >> 24, list = sounds + (u32(sounds + 8) & 0xFFFFFF);
  if (!samples || !curves || !programs || heads + samples * 0x50 > all.size() || curveAt + curves * 128 > all.size() || list + programs * 4 > all.size()) return false;
  std::memcpy(b.data(), "SMPB", 4), b[4] = 1;
  const size_t places = room(programs * 4);
  low(0x10, uint32_t(places)), low(0x14, uint32_t(programs)), low(0x18, uint32_t(room(curves * 128)));
  std::memcpy(&b[b.size() - curves * 128], &all[curveAt], curves * 128);
  std::vector<std::pair<size_t, size_t>> asks;  // split, sample
  for (size_t p = 0; p < programs; ++p) {
    const uint32_t layers = u32(list + p * 4);
    if (!(layers >> 24)) continue;
    const size_t program = room(16);
    low(places + p * 4, uint32_t(program));
    for (size_t l = 0; l < std::min<size_t>(layers >> 24, 4); ++l) {
      const size_t from = sounds + (layers & 0xFFFFFF) + l * 16, splits = u32(from) >> 24, first = sounds + (u32(from) & 0xFFFFFF);
      if (from + 16 > all.size() || first + splits * 0x40 > all.size()) return false;
      const size_t layer = room(16), to = room(splits * 0x30);
      low(program + l * 4, uint32_t(layer)), low(layer, uint32_t(splits)), low(layer + 4, uint32_t(to)), b[layer + 13] = all[from + 4], b[layer + 14] = all[from + 5];
      for (size_t i = 0; i < splits; ++i) {
        const uint8_t* x = &all[first + i * 0x40];
        const size_t y = to + i * 0x30;
        low(y + 8, uint32_t(x[18] & 31) << 11 | uint32_t(x[17] & 31) << 6 | (x[16] & 31), 2);
        low(y + 10, uint32_t(x[19] & 15) << 10 | uint32_t(x[15] & 31) << 5 | (x[20] & 31), 2);
        low(y + 14, uint32_t(x[23] & 31) << 10 | uint32_t(x[24] & 3) << 8 | uint32_t(x[25] & 7) << 5 | uint32_t(x[26] & 3) << 3 | (x[27] & 7), 2);
        b[y + 0x12] = x[11] & 31, b[y + 0x13] = x[10] & 15, b[y + 0x14] = 0x20;
        for (size_t c = 0; c < 5; ++c) low(y + 0x16 + c * 2, 0x1FF8, 2);
        b[y + 0x24] = x[8], b[y + 0x25] = x[9], b[y + 0x26] = x[12], b[y + 0x27] = x[13];
        b[y + 0x2B] = x[6], b[y + 0x2C] = x[7], b[y + 0x2A] = uint8_t(std::min<size_t>(x[5], curves - 1));
        asks.push_back({y, (size_t(x[0]) << 24 | size_t(x[1]) << 16 | size_t(x[2]) << 8 | x[3])});
      }
    }
  }
  std::map<size_t, size_t> there;
  for (const auto& [split, number] : asks) {
    if (number >= samples) return false;
    const uint8_t* h = &all[heads + number * 0x50];
    const size_t head = heads + number * 0x50, from = waves + u32(head + 0x4C);
    const bool plain = h[0x4A] == 10;
    // (A Nintendo place counts half bytes, each frame's first byte with them.)
    auto place = [&](size_t at) { const size_t v = u32(head + at); return plain ? v : v / 16 * 14 + (v % 16 > 2 ? v % 16 - 2 : 0); };
    const size_t end = std::min<size_t>(place(0x14) + 1, 65535), loop = std::min(place(0x10), end - 1);
    size_t at = 0;
    if (!notes) {
      if (from + (plain ? end * 2 : (end + 13) / 14 * 8) > all.size()) return false;
      auto [it, fresh] = there.emplace(number, b.size());
      at = it->second;
      if (fresh) {
        room(end * 2 + 4);
        int one = 0, two = 0;
        for (size_t i = 0; i < end; ++i) {
          int v;
          if (plain) {
            v = all[from + i * 2] << 8 | all[from + i * 2 + 1];
          } else {
            const uint8_t* f = &all[from + i / 14 * 8];
            const int c = (f[0] >> 4 & 7) * 4, n = f[1 + i % 14 / 2] >> (i % 2 ? 0 : 4) & 15;
            const int a = int16_t(h[28 + c] << 8 | h[29 + c]), d = int16_t(h[30 + c] << 8 | h[31 + c]);
            v = std::clamp((((n > 7 ? n - 16 : n) * (1 << (f[0] & 15)) * 2048) + 1024 + a * one + d * two) >> 11, -32768, 32767);
            two = one, one = v;
          }
          low(at + i * 2, uint32_t(v), 2);
        }
      }
    }
    low(split, uint32_t(at >> 16 & 0x7F) | (h[13] ? 0x200 : 0), 2), low(split + 2, uint32_t(at & 0xFFFF), 2), low(split + 4, uint32_t(loop), 2), low(split + 6, uint32_t(end), 2);
  }
  low(8, uint32_t(b.size()));
  Unit bank;
  bank.bytes = std::move(b);
  s.banks.push_back(std::move(bank));
  return true;
}

// (Only the sequences are read whole when `notes` is asked for; `song`: the one that will be played.)
Sound soundOf(Container& container, const Entry& entry, bool notes = false, int song = -1) {
  Sound s;
  const auto file = container.open(entry);
  if (!file) return s;
  uint8_t h[0x20];
  if (!file->read(0, h, sizeof h)) return s;
  if (!std::memcmp(h, "SMSB", 4) && ending(entry.path) != "msp") {
    s.sequences.push_back({0, false, 0, 0, take(*file, 0, std::min<int64_t>(file->size(), kMost))});
    const std::string stem = entry.path.substr(0, entry.path.rfind('.') + 1);
    const Entry* bank = container.find(stem + "MPB");
    if (!bank) bank = container.find(stem + "mpb");
    const auto add = [&](const Entry& e, int whose) {
      const auto from = container.open(e);
      if (!from) return;
      Unit u;
      if (whose >= 0) u.from = u.to = whose;
      u.bytes = notes ? instrumentsOf(*from, 0, from->size()) : take(*from, 0, std::min<int64_t>(from->size(), kMost));
      if (is(u.bytes, "SMPB")) s.banks.push_back(std::move(u));
    };
    if (bank) add(*bank, -1);
    else for (const auto& [whose, e] : numbered(container, entry.path)) if (song < 0 || song == whose) add(*e, whose);
    if (s.banks.empty()) return {};
  } else if (!std::memcmp(h, "gcaxMLT ", 8)) {
    if (!cubeImage(*file, notes, s)) s = {};
    return s;
  } else if (!std::memcmp(h, "MThd", 4) && ending(entry.path) == "mid") {
    s.banks = banksFor(container, entry.path, notes);
    if (s.banks.empty()) return {};
    s.sequences.push_back({0, false, 0, 0, fromMidi(take(*file, 0, std::min<int64_t>(file->size(), 0x100000)))});
  } else if (ending(entry.path) == "msp") {
    // (Found by the carver: the sequences and their instruments, whichever comes first.)
    const Bytes all = take(*file, 0, std::min<int64_t>(file->size(), kMost));
    for (size_t at = is(all, "SMLT") ? 0x20 + size_t(le32(&all[8])) * 0x20 : 0; at + 0x20 <= all.size(); at += 4) {
      const bool notesHere = is(all, "SMSB", at);
      if (!notesHere && !is(all, "SMPB", at)) continue;
      const size_t size = std::min<size_t>(size_t(le32(&all[at + 8])) + 32, all.size() - at);
      if (size < 0x20) continue;
      Unit u;
      u.bytes.assign(all.begin() + int64_t(at), all.begin() + int64_t(at + size));
      (notesHere ? s.sequences : s.banks).push_back(std::move(u));
      at += (size - 32) & ~size_t(3);
    }
    if (s.banks.empty() || s.sequences.empty()) return {};
    std::set<int> asked;
    for (const Unit& u : s.sequences) banksAsked(u.bytes, asked);
    if (s.banks.size() > 1 && !asked.empty() && *asked.rbegin() > 0 && size_t(*asked.rbegin()) < s.banks.size()) {
      // (The songs say by number which one: they are all there at once. Shiren.)
      for (size_t i = 0; i < s.banks.size(); ++i) s.banks[i].number = int(i);
      for (size_t i = 0; i < s.sequences.size(); ++i) s.sequences[i].number = int(i) + 1;
    } else if (s.banks.size() > 1) {
      std::vector<Unit> own;
      for (size_t i = 0; i < s.sequences.size(); ++i) {
        s.sequences[i].number = int(i) + 1;
        if (song >= 0 && size_t(song / 1000) != i) continue;
        Unit u = s.banks[fittest(s.sequences[i].bytes, s.banks)];
        u.from = int(i) * 1000, u.to = u.from + 999;
        own.push_back(std::move(u));
      }
      s.banks = std::move(own);
    }
  } else if (ending(entry.path) == "nob") {
    int place = -1;
    for (const NobGroup& g : nobGroups(*file)) {
      // (Two songs: the beginning, and what is played again and again behind it.)
      const bool pair = g.songs.size() == 2;
      for (size_t i = 0; i < (pair ? 1 : g.songs.size()); ++i) {
        const auto [at, size] = g.songs[i];
        ++place;
        Unit notesOf, bank;
        notesOf.number = place + 1, bank.from = place * 1000, bank.to = place * 1000 + 999;
        if (song < 0 || song / 1000 == place) {
          notesOf.bytes = fromMidi(take(*file, at, size), pair ? take(*file, g.songs[1].first, g.songs[1].second) : Bytes());
          bank.bytes = notes ? instrumentsOf(*file, g.bank, g.bankSize) : take(*file, g.bank, g.bankSize);
        }
        s.sequences.push_back(std::move(notesOf));
        if (is(bank.bytes, "SMPB")) s.banks.push_back(std::move(bank));
      }
    }
  } else if (ending(entry.path) == "mdt") {
    int place = -1;
    for (const Pair& p : pairsOf(*file)) {
      ++place;
      Unit notesOf, bank;
      notesOf.number = bank.number = p.number;
      bank.from = place * 1000, bank.to = place * 1000 + 999;
      if (song < 0 || song / 1000 == place) {
        notesOf.bytes = take(*file, p.notes, p.notesSize);
        bank.bytes = notes ? instrumentsOf(*file, p.bank, p.bankSize) : take(*file, p.bank, p.bankSize);
      }
      s.sequences.push_back(std::move(notesOf));
      if (is(bank.bytes, "SMPB")) bank.number = 0, s.banks.push_back(std::move(bank));
    }
  } else if (ending(entry.path) == "seq") {
    // Sakura Taisen's bundles ("SEQ_PACK"): how many parts at 12, then for each its place, size, kind and number.
    const uint32_t count = le32(h + 12);
    if (std::memcmp(h, "SEQ_PACK", 8) || count < 1 || count > 15) return s;
    const Bytes list = take(*file, 0, 0x100);
    for (size_t e = 0x10; e + 0x10 <= list.size() && e <= size_t(count) * 0x10; e += 0x10) {
      const uint32_t at = le32(&list[e]), size = le32(&list[e + 4]);
      Unit u;
      u.number = int(le32(&list[e + 12]));
      if (size < 0x20 || int64_t(at) + 0x20 > file->size()) continue;
      const Bytes mark = take(*file, at, 0x20);
      const bool song = is(mark, "SMSB"), bank = is(mark, "SMPB"), drums = is(mark, "SMDB");
      if (is(mark, "SFPB") && !notes && s.effect.empty()) s.effect = take(*file, at, size);
      if (!song && !bank && !drums) continue;
      u.drums = drums;
      u.bytes = notes && !song ? instrumentsOf(*file, at, size) : take(*file, at, size);
      (song ? s.sequences : s.banks).push_back(std::move(u));
    }
    if (s.banks.empty()) return {};
  } else if (!std::memcmp(h, "SMLT", 4)) {
    const uint32_t count = le32(h + 8);
    if (count < 1 || count > 512) return s;
    const Bytes list = take(*file, 0x20, int64_t(count) * 0x20);
    std::vector<std::pair<int, uint32_t>> missing;  // the banks another file has to bring: number, place in memory
    for (uint32_t i = 0; (i + 1) * 0x20 <= list.size(); ++i) {
      const uint8_t* e = &list[i * 0x20];
      const uint32_t at = le32(e + 0x10), size = le32(e + 0x14);
      const int number = int(le32(e + 4));
      const bool here = at != 0xffffffff && size != 0xffffffff && size >= 0x20;
      if (!std::memcmp(e, "SFPW", 4)) s.ring = std::max(s.ring, le32(e + 12));
      const bool song = !std::memcmp(e, "SMSB", 4), drums = !std::memcmp(e, "SMDB", 4), bank = drums || !std::memcmp(e, "SMPB", 4);
      if (!std::memcmp(e, "SFPB", 4) || !std::memcmp(e, "SFOB", 4)) {
        Bytes& to = e[2] == 'P' ? s.effect : s.mix;
        if (!notes && !number && to.empty()) to = here ? take(*file, at, size) : borrowed(container, e[2] == 'P' ? "SFPB" : "SFOB", 0, le32(e + 8), false);
      }
      if (bank && !here && !drums) missing.emplace_back(number, le32(e + 8));
      if (!here || (!song && !bank)) continue;
      Unit u;
      u.number = number, u.drums = drums;
      u.bytes = notes && !song ? instrumentsOf(*file, at, size) : take(*file, at, size);
      if (is(u.bytes, song ? "SMSB" : drums ? "SMDB" : "SMPB")) (song ? s.sequences : s.banks).push_back(std::move(u));
    }
    std::set<int> asked;
    if (!missing.empty()) for (const Unit& u : s.sequences) banksAsked(u.bytes, asked);
    for (const auto& [number, room] : missing) {
      if (!asked.count(number)) continue;
      Unit u;
      u.number = number;
      u.bytes = borrowed(container, "SMPB", number, room, notes);
      if (!u.bytes.empty()) s.banks.push_back(std::move(u));
    }
    if (s.banks.empty() && !missing.empty() && s.sequences.size() == 1) {
      // (Prismaticallization: as many numbered instrument files beside it, M02.MPB to M15.MPB, as it has songs, one for each.)
      const std::string folder = lower(entry.path.substr(0, entry.path.rfind('/') + 1));
      std::map<std::string, const Entry*> row;
      std::set<std::string> stems;
      for (const Entry& e : container.files()) {
        const std::string low = lower(e.path);
        if (ending(low) != "mpb" || low.size() < folder.size() + 7 || low.compare(0, folder.size(), folder) || low.find('/', folder.size()) != std::string::npos) continue;
        row[low] = &e, stems.insert(low.substr(0, low.size() - 6));
      }
      if (stems.size() == 1 && int(row.size()) == songsIn(s.sequences[0].bytes)) {
        int place = 0;
        for (const auto& [name, e] : row) {
          const auto from = song < 0 || song == place ? container.open(*e) : nullptr;
          Unit u;
          u.from = u.to = place++;
          if (from) u.bytes = notes ? instrumentsOf(*from, 0, from->size()) : take(*from, 0, std::min<int64_t>(from->size(), kMost));
          if (is(u.bytes, "SMPB")) s.banks.push_back(std::move(u));
        }
      }
    }
  }
  if (!notes && s.effect.empty()) {
    // (Songs in files of their own play through the effect the game's own image brought.)
    const auto all = sharedOf(container);
    s.ring = std::max(s.ring, all->ring);
    if (const auto it = all->places.find({"SFPB", 0}); it != all->places.end()) s.effect = borrowed(container, "SFPB", 0, it->second[0].room, false);
    if (const auto it = all->places.find({"SFOB", 0}); s.mix.empty() && it != all->places.end()) s.mix = borrowed(container, "SFOB", 0, it->second[0].room, false);
  }
  return s;
}

int songsIn(const Bytes& bank) {
  const uint32_t n = get32(bank, 0xC);
  return n >= 1 && n <= 1000 && 0x10 + size_t(n) * 4 <= bank.size() ? int(n) : 0;
}

// ---- Reading the notes

// Time is counted as the driver counts it: 4,096 to the millisecond, and it looks at the notes every 4 ms.
constexpr int64_t kStep = 4 * 4096;
int64_t samplesAt(int64_t units) { return units * 441 / 40960; }

struct Event {
  enum Kind { None, Note, Control, Program, Bend, End } kind = None;
  int channel = 0, a = 0, b = 0;
  int64_t gate = 0;
};

struct Reader {
  const Bytes* b = nullptr;
  size_t base = 0, at = 0;
  int64_t resolution = 0, tempo = 0, tick = 0;
  int64_t longer = 0, wait = 0;  // (kept for the next note's length and the next pause)
  size_t back = 0;
  int borrowed = 0;              // events still to be read elsewhere
  size_t loop = 0;
  int again = 0;
  bool looped = false;           // it has just gone back to the start of its endless loop
  bool endless = false, bad = false;

  bool open(const Bytes& bank, int song) {
    if (song < 0 || song >= songsIn(bank)) return false;
    const uint32_t from = get32(bank, 0x10 + size_t(song) * 4);
    if (from < 0x10 || size_t(from) + 16 > bank.size() || !is(bank, "SMSD", from)) return false;
    b = &bank, base = from, at = from + 12;
    resolution = get32(bank, from + 4), tempo = get32(bank, from + 8);
    if (resolution < 1 || resolution > 0x4000 || tempo < 1 || tempo > 100000) return false;
    tick = resolution * tempo >> 4;
    return true;
  }
  int byte() {
    if (at >= b->size()) {
      bad = true;
      return 0;
    }
    return (*b)[at++];
  }
  int both(bool two) {
    const int one = byte();
    return two ? one << 8 | byte() : one;
  }
  // The next event; `pause` is how long after it the one behind it comes.
  Event next(int64_t& pause) {
    Event e;
    pause = 0;
    looped = false;
    auto rest = [&](bool two) {
      pause = both(two) * tick + wait;
      wait = 0;
    };
    for (int guard = 0; guard < 100000; ++guard) {
      if (borrowed) {
        if (borrowed == 1) at = back;
        --borrowed;
      }
      for (;;) {  // (what only stretches the next note or pause isn't counted as an event)
        const int s = byte();
        if (bad) return e.kind = Event::End, e;
        if (s < 0x80) {
          e.kind = Event::Note, e.channel = s & 15, e.a = byte(), e.b = byte();
          int64_t gate = 0;
          for (int i = 0; i <= s >> 5; ++i) gate = gate << 8 | byte();
          e.gate = gate * tick + longer, longer = 0;
          rest(s & 0x10);
          return e;
        }
        e.channel = s & 15;
        if (s >= 0x90) {
          const int kind = s >> 4;
          if (kind == 0xA || kind == 0xB) {
            const int one = byte();
            e.a = one & 0x7F, e.b = byte();
            if (kind == 0xB) e.kind = Event::Control;
            rest(one & 0x80);
            return e;
          }
          if (kind == 0xC || kind == 0xD) {
            const int one = byte();
            e.a = one & 0x7F;
            if (kind == 0xC) e.kind = Event::Program;
            rest(one & 0x80);
            return e;
          }
          if (kind == 0xE) {
            e.kind = Event::Bend, e.a = byte() & 0x7F;
            rest(false);
            return e;
          }
          if (s == 0xF0) {
            // (A message to the instrument, "General MIDI on" in Resident Evil 3: its length and its bytes.)
            for (int left = both(true); left > 0 && !bad; --left) byte();
            rest(false);
            return e;
          }
          continue;
        }
        if (s >= 0x88 && s <= 0x8B) {
          static const int kGate[4] = {0x200, 0x800, 0x1000, 0x2000};
          longer += kGate[s & 3] * tick;
          continue;
        }
        if (s >= 0x8C) {
          static const int kWait[4] = {0x100, 0x200, 0x800, 0x1000};
          wait += kWait[s & 3] * tick;
          continue;
        }
        if (s == 0x81) {
          const int offset = both(true), count = byte();
          back = at, borrowed = count, at = base + size_t(offset);
          if (!count) at = back;
          break;
        }
        if (s == 0x82) {
          if (!loop) {
            loop = at;
            const int one = byte();
            again = one & 0x7F ? one & 0x7F : 0x80;
            endless = again == 0x80;
            rest(one & 0x80);
          } else if (!again) {
            loop = 0;
            rest(byte() & 0x80);
          } else {
            at = loop;
            looped = again == 0x80;
            const int one = byte();
            if (again != 0x80) --again;
            rest(one & 0x80);
          }
          return e;
        }
        if (s == 0x83) return e.kind = Event::End, e;
        if (s == 0x84) {
          tempo = both(true), tick = resolution * tempo >> 4;
          rest(false);
          return e;
        }
      }
    }
    bad = true;
    return e.kind = Event::End, e;
  }
};

// One time through the notes: how long, where it loops, which banks and programs it asks for.
struct Outline {
  bool ok = false;
  int notes = 0;
  int64_t end = 0, loopStart = -1;
  std::map<std::pair<int, int>, int> programs;                 // bank and program: how many notes
  std::map<std::tuple<int, int, int>, std::set<int>> keys;     // channel, bank and program: which keys
};
constexpr int64_t kTail = int64_t(4096) * 10000;  // (a note held far beyond the end is let go after 10 seconds)
Outline outline(const Bytes& bank, int song) {
  Outline o;
  Reader r;
  if (!r.open(bank, song)) return o;
  int64_t time = 0, last = 0;
  int bankOf[16] = {}, program[16] = {};
  for (int64_t events = 0; events < 4000000; ++events) {
    int64_t pause = 0;
    const bool inside = r.loop != 0;
    const Event e = r.next(pause);
    if (r.bad) return o;
    if (e.kind == Event::End) {
      o.ok = true, o.end = std::max(time, std::min(last, time + kTail));
      return o;
    }
    if (r.looped) {
      o.ok = true, o.end = time;
      return o;
    }
    if (!inside && r.loop && r.endless) o.loopStart = time;
    if (e.kind == Event::Control && e.a == 0x20) bankOf[e.channel] = e.b;
    if (e.kind == Event::Program) program[e.channel] = e.a;
    if (e.kind == Event::Note) {
      ++o.notes;
      ++o.programs[{bankOf[e.channel], program[e.channel]}];
      o.keys[{e.channel, bankOf[e.channel], program[e.channel]}].insert(e.a);
      last = std::max(last, time + e.gate);
    }
    time += pause;
    if (time > int64_t(4096) * 1000 * 3600) return o;  // (an hour: these aren't notes)
  }
  return o;
}

// Which of several banks a sequence was written for: the smallest that has every instrument it asks for.
size_t fittest(const Bytes& notes, const std::vector<Unit>& banks) {
  std::set<int> wanted;
  for (int i = 0; i < songsIn(notes); ++i) for (const auto& [p, n] : outline(notes, i).programs) wanted.insert(p.second);
  size_t best = 0, most = 0, smallest = 0;
  for (size_t i = 0; i < banks.size(); ++i) {
    const Bytes& b = banks[i].bytes;
    const uint32_t count = get32(b, 0x14);
    const size_t has = size_t(std::count_if(wanted.begin(), wanted.end(), [&](int p) { return uint32_t(p) < count && get32(b, get32(b, 0x10) + size_t(p) * 4); }));
    if (i && (has < most || (has == most && count >= smallest))) continue;
    best = i, most = has, smallest = count;
  }
  return best;
}

void banksAsked(const Bytes& bank, std::set<int>& numbers) {
  const int songs = songsIn(bank);
  for (int i = 0; i < songs; ++i) for (const auto& p : outline(bank, i).programs) numbers.insert(p.first.first);
}

// ---- The sound chip

// The driver's table for volume (controller 7) and expression (11).
const uint8_t kVolume[128] = {
    0, 4, 8, 12, 16, 20, 26, 31, 36, 39, 43, 46, 49, 52, 54, 56, 58, 60, 62, 64, 66, 67, 69, 70, 72, 73, 74, 76, 77, 78, 79, 80,
    81, 82, 83, 84, 85, 86, 87, 88, 89, 89, 90, 91, 92, 92, 93, 94, 95, 95, 96, 97, 97, 98, 98, 99, 100, 100, 101, 101, 102, 102, 103, 103,
    104, 104, 105, 105, 106, 106, 107, 107, 108, 108, 109, 109, 110, 110, 110, 111, 111, 112, 112, 113, 113, 113, 114, 114, 114, 115, 115, 116, 116, 116, 117, 117,
    117, 118, 118, 118, 119, 119, 119, 120, 120, 120, 121, 121, 121, 121, 122, 122, 122, 123, 123, 123, 124, 124, 124, 124, 125, 125, 125, 125, 126, 126, 126, 127};

struct Channel {
  int bank = 0, program = 0, mod = 0;
  int volume = 100, expression = 127, both = 100, pan = 0xC0;
  int bend = 0;
  int range = -1;  // (the instrument's own)
  bool pedal = false;
  int rpn = 0x7F7F;
  int wet = 0;                            // what goes to the effects (0: the instrument's own)
  int bright = 0x40, q = 0, filterOn = 0;  // added to the filter's five levels, to its resonance; 1 on, -1 off
  int cut[5] = {}, attack = 0, release = 0, decay = 0;
};

constexpr int kVoices = 48;

} // namespace

struct MsbPlayer::State {
  bool ok = false;
  Sound sound;
  Effect effect;
  bool effects = false;
  Reader reader;
  int song = 0, unit = 0, loops = 2;
  int64_t fade = 0;

  std::array<Channel, 16> channels;
  std::array<Voice, kVoices> voices;
  int64_t due = 0;        // until the next event (in the driver's units)
  int64_t steps = 0;      // of 4 ms, so far
  int64_t produced = 0, nextStep = 0, stopAt = -1, fadeFrom = -1, born = 0;
  int gone = 0;           // times the loop has been played
  bool ended = false, finished = false;
  float louder = 1;            // for songs written very quietly
  std::vector<float>* levels = nullptr;
  std::vector<float> send;

  void restart() {
    channels = {};
    voices = {};
    reader = {};
    reader.open(sound.sequences[size_t(unit)].bytes, song);
    due = steps = produced = nextStep = born = 0;
    stopAt = fadeFrom = -1, gone = 0;
    ended = finished = false;
    now.frames = 0, next.frames = -1, given = 0, from = to = 1;
    if (effects) effect.clear();
  }

  // What comes next, one piece ahead: a peak that would be cut off is played softer, from just before it until two seconds
  // after. (Eve Zero, Black-Matrix Advanced: up to four times too loud, for moments. Songs that fit are not touched.)
  struct Piece {
    float sound[512];
    int frames = -1;  // -1: not read yet; 0: the song is over
    float most = 1;
  } now, next;
  int given = 0;
  float from = 1, to = 1;

  void read(Piece& p) {
    p.frames = mix(p.sound, 256), p.most = 1;
    float peak = 0;
    for (int i = 0; i < p.frames * 2; ++i) p.sound[i] *= louder, peak = std::max(peak, std::abs(p.sound[i]));
    if (peak > 32767) p.most = 32600 / peak;
  }

  void level(Voice& v) {
    const Bytes& b = *v.bank;
    const Channel& c = channels[size_t(v.channel)];
    const size_t curve = get32(b, 0x18) + size_t(get8(b, v.split + 0x2A)) * 128 + size_t(v.velocity);
    const int own = 256 - get8(b, v.split + 0x15);
    const int loud = ((get8(b, curve) + 1) * (c.both + 1) * own - 1) >> 14;
    v.total = tables().total[size_t(255 - std::clamp(loud, 0, 255))];
    int pan = c.pan & 0x80 ? [&] {
      const int p = get8(b, v.split + 0x12) & 31;
      return p == 16 ? 64 : p & 16 ? (15 - (p & 15)) * 4 : (16 + p) * 4;
    }() : c.pan;
    pan = (std::clamp(pan, 0, 127) >> 2) - 16;
    const float send = get8(b, v.split + 0x13) & 15 ? tables().three[size_t(15 - (get8(b, v.split + 0x13) & 15))] : 0;
    // (Turned to the right, it is the left side that grows quieter, and the other way round.)
    v.left = send * (pan > 0 ? tables().three[size_t(pan)] : 1);
    v.right = send * (pan < -1 ? tables().three[size_t(std::min(15, -pan - 1))] : 1);
    const int wet = c.wet ? c.wet >> 4 & 15 : get8(b, v.split + 0x10) >> 4;
    v.wet = wet ? tables().three[size_t(15 - wet)] : 0, v.input = get8(b, v.split + 0x10) & 15;
  }
  void pitch(Voice& v) {
    const Bytes& b = *v.bank;
    const Channel& c = channels[size_t(v.channel)];
    const int range = c.range >= 0 ? c.range : c.bend >= 0 ? v.up : v.down;
    const int fine = int8_t(get8(b, v.split + 0x27)) + (c.bend * range >> 5);
    const double semitones = v.key - (get8(b, v.split + 0x26) & 127) + fine / 256.0;
    v.step = std::min(16.0, std::pow(2.0, semitones / 12));
  }
  void brightness(Voice& v) {
    const Channel& c = channels[size_t(v.channel)];
    bool open = true;
    for (size_t i = 0; i < 5; ++i) {
      v.cut[i] = std::clamp(int(get16(*v.bank, v.split + 0x16 + i * 2)) + c.bright + c.cut[i], 8, 0x1FF8);
      if (v.cut[i] < 0x1F80) open = false;
    }
    const uint32_t q = get8(*v.bank, v.split + 0x14);
    v.resonance = std::clamp(int(q & 31) + c.q, 0, 31);
    v.filtered = (c.filterOn ? c.filterOn > 0 : !(q & 0x20)) && (!open || v.resonance > 8);
  }
  void lfoDepth(Voice& v) {
    const int word = int(get16(*v.bank, v.split + 0x0E)), mod = channels[size_t(v.channel)].mod + 1;
    v.pitchDepth = kLfoPitch[(((word >> 5 & 7) + 1) * mod - 1) >> 7 & 7] / 1200;
    v.levelDepth = kLfoLevel[(((word & 7) + 1) * mod - 1) >> 7 & 7];
  }

  void note(int channel, int key, int velocity, int64_t gate) {
    const Channel& c = channels[size_t(channel)];
    const Bytes* bank = sound.bank(c.bank, unit * 1000 + song, channel);
    if (!bank || !velocity) return;
    const uint32_t programs = get32(*bank, 0x10), count = get32(*bank, 0x14);
    if (uint32_t(c.program) >= count) return;
    const uint32_t program = get32(*bank, programs + size_t(c.program) * 4);
    if (!program) return;
    for (int layer = 0; layer < 4; ++layer) {
      const uint32_t at = get32(*bank, program + size_t(layer) * 4);
      if (!at) continue;
      const uint32_t splits = get32(*bank, at) & 0x7F, from = get32(*bank, at + 4);
      for (uint32_t i = 0; i < splits; ++i) {
        const size_t split = from + size_t(i) * 0x30;
        if (split + 0x30 > bank->size()) break;
        const uint8_t* s = &(*bank)[split];
        if (key < s[0x24] || key > s[0x25] || velocity < s[0x2B] || velocity > s[0x2C]) continue;
        begin(channel, key, velocity, gate, *bank, split, at);
        break;
      }
    }
  }

  void begin(int channel, int key, int velocity, int64_t gate, const Bytes& bank, size_t split, size_t layer) {
    Voice* free = nullptr;
    for (Voice& v : voices) if (!v.on) { free = &v; break; }
    if (!free) for (Voice& v : voices) if (v.released && (!free || v.born < free->born)) free = &v;
    if (!free) for (Voice& v : voices) if (!free || v.born < free->born) free = &v;
    Voice& v = *free;
    v = {};
    const uint8_t* s = &bank[split];
    v.on = true, v.channel = channel, v.key = key, v.velocity = velocity, v.gate = gate, v.born = ++born;
    v.bank = &bank, v.split = split;
    v.up = get8(bank, layer + 13), v.down = get8(bank, layer + 14);
    v.delay = int(std::min<uint32_t>(get32(bank, layer + 8), 2000));
    const uint32_t first = le16(s);
    v.start = size_t(first & 0x7F) << 16 | le16(s + 2);
    v.format = int(first >> 7 & 3), v.loop = first & 0x200;
    v.loopFrom = int(le16(s + 4)), v.end = int(le16(s + 6));
    v.noise = uint32_t(born * 2654435761u) | 1;

    pitch(v), level(v), lfoDepth(v);
    if (levels) levels->push_back(v.total * std::max(v.left, v.right));
    const Channel& c = channels[size_t(channel)];
    brightness(v);
    v.shape(le16(s + 8), le16(s + 10), le16(s + 0x20), le16(s + 0x22), le16(s + 0x0E), c.attack, c.decay, c.release);
    v.advance();
    v.before = 0;
  }

  void release(Voice& v) { v.released = true, v.held = false, v.stage = 3, v.cutStage = 3; }

  void control(int channel, int what, int value) {
    Channel& c = channels[size_t(channel)];
    auto each = [&](auto&& change) {
      for (Voice& v : voices) if (v.on && v.channel == channel) change(v);
    };
    switch (what) {
      case 1:
        c.mod = value;
        each([&](Voice& v) { lfoDepth(v); });
        break;
      case 6:
        if (!c.rpn) c.range = value;
        break;
      case 0x62:
      case 0x63: c.rpn = 0x7F7F; break;
      case 0x64: c.rpn = (c.rpn & 0x7F00) | value; break;
      case 0x65: c.rpn = (c.rpn & 0x7F) | value << 8; break;
      case 0x14:
      case 0x15:
      case 0x16:
      case 0x17:
      case 0x18:
        c.cut[what - 0x14] = (value << 7) - 0x2000, c.filterOn = 1;
        each([&](Voice& v) { brightness(v); });
        break;
      case 0x46: c.filterOn = value ? value & 0x40 ? 1 : -1 : 0; break;
      case 0x47:
        c.q = value - 0x40;
        each([&](Voice& v) { brightness(v); });
        break;
      case 0x48: c.release = (value >> 1) - 0x20; break;
      case 0x49: c.attack = (value >> 1) - 0x20; break;
      case 0x4A:
        c.bright = (value << 7) - 0x2000;
        each([&](Voice& v) { brightness(v); });
        break;
      case 0x59: c.decay = (value >> 1) - 0x20; break;
      case 0x5B:
        c.wet = value * 2;
        each([&](Voice& v) { level(v); });
        break;
      case 7:
      case 11:
        (what == 7 ? c.volume : c.expression) = value;
        c.both = ((kVolume[c.volume] + 1) * (kVolume[c.expression] + 1) >> 7) - 1;
        each([&](Voice& v) { level(v); });
        break;
      case 10:
        c.pan = value;
        each([&](Voice& v) { level(v); });
        break;
      case 0x20: c.bank = value; break;
      case 0x40:
        c.pedal = value & 0x40;
        if (!c.pedal) each([&](Voice& v) { if (v.held) release(v); });
        break;
      case 0x78:
      case 0x7B: each([&](Voice& v) { release(v); }); break;
      case 0x79:  // (The driver does it to every channel.)
        for (Channel& one : channels) {
          const int bank = one.bank, program = one.program;
          one = {}, one.bank = bank, one.program = program, one.bright = 0;
        }
        break;
      default: break;
    }
  }

  // What the driver does every 4 ms.
  void step() {
    ++steps;
    for (Voice& v : voices) {
      if (!v.on) continue;
      if (v.delay) --v.delay;
      if (v.released || v.held) continue;
      v.gate -= kStep;
      if (v.gate > 0) continue;
      if (channels[size_t(v.channel)].pedal) v.held = true;
      else release(v);
    }
    if (ended) return;
    due -= kStep;
    for (int guard = 0; due <= 0 && guard < 10000; ++guard) {
      int64_t pause = 0;
      const Event e = reader.next(pause);
      if (e.kind == Event::End) {
        ended = true;
        for (Voice& v : voices) if (v.on) v.gate = std::min(v.gate, kTail), v.held = false;
        for (Channel& c : channels) c.pedal = false;
        return;
      }
      if (reader.looped && ++gone >= loops && fadeFrom < 0) {
        fadeFrom = produced;
        stopAt = produced + fade;
      }
      if (e.kind == Event::Note) note(e.channel, e.a, e.b, e.gate + due);
      else if (e.kind == Event::Control) control(e.channel, e.a, e.b);
      else if (e.kind == Event::Program) channels[size_t(e.channel)].program = e.a;
      else if (e.kind == Event::Bend) {
        channels[size_t(e.channel)].bend = (e.a << 7) - 0x2000;
        for (Voice& v : voices) if (v.on && v.channel == e.channel) pitch(v);
      }
      due += pause;
    }
  }

  // The next samples up to the driver's next step; none when the song is over.
  int mix(float* out, int most) {
    while (produced >= nextStep) {
      step();
      nextStep = steps * 1764 / 10;
    }
    if (ended && stopAt < 0 && std::none_of(voices.begin(), voices.end(), [](const Voice& v) { return v.on; })) stopAt = produced + (effects ? kRate : 0);  // (the echo)
    if (stopAt >= 0 && produced >= stopAt) finished = true;
    if (finished) return 0;
    int frames = int(std::min<int64_t>(most, nextStep - produced));
    if (stopAt >= 0) frames = int(std::min<int64_t>(frames, stopAt - produced));
    std::fill(out, out + frames * 2, 0.f);
    if (effects) send.assign(size_t(frames) * 16, 0.f);
    for (Voice& v : voices) if (v.on && !v.delay) v.run(out, effects ? send.data() : nullptr, frames);
    if (effects) {
      for (int i = 0; i < frames; ++i) {
        for (int k = 0; k < 16; ++k) if (send[size_t(i * 16 + k)] != 0) effect.add(k, send[size_t(i * 16 + k)]);
        effect.run(out[i * 2], out[i * 2 + 1]);
      }
    }
    if (fadeFrom >= 0 && fade > 0) {
      for (int i = 0; i < frames; ++i) {
        const float g = float(stopAt - produced - i) / float(fade);
        out[i * 2] *= g, out[i * 2 + 1] *= g;
      }
    }
    produced += frames;
    return frames;
  }
};

bool msbFile(const std::string& path) {
  const std::string kind = ending(path);
  // (Resident Evil 3's MAIN.DAT is such a sound image, 59 times over.)
  return kind == "msb" || kind == "msp" || kind == "seq" || kind == "mdt" || kind == "nob" || (kind == "mid" && lower(path).find("dpwww") == std::string::npos) || (kind == "dat" && lower(path) == "main.dat") || (kind == "mlt" && !msbBrowser(path));
}

// How many of these keys one sample of the program plays: drums have one for each key.
size_t together(const Bytes& bank, int number, const std::set<int>& keys) {
  if (uint32_t(number) >= get32(bank, 0x14)) return 0;
  const uint32_t program = get32(bank, get32(bank, 0x10) + size_t(number) * 4), layer = program ? get32(bank, program) : 0;
  if (!layer) return 0;
  std::map<size_t, size_t> played;
  const uint32_t splits = get32(bank, layer) & 0x7F, from = get32(bank, layer + 4);
  for (const int key : keys) {
    for (uint32_t i = 0; i < splits; ++i) {
      const size_t split = from + size_t(i) * 0x30;
      if (split + 0x30 > bank.size()) break;
      if (key < bank[split + 0x24] || key > bank[split + 0x25]) continue;
      ++played[split];
      break;
    }
  }
  size_t most = 0;
  for (const auto& [split, n] : played) most = std::max(most, n);
  return most;
}

std::vector<MsbSong> msbSongs(Container& container, const Entry& entry) {
  std::vector<MsbSong> songs;
  const Sound sound = soundOf(container, entry, true);
  if (sound.banks.empty()) return songs;
  const bool cube = container.find("&&systemdata/main.dol");
  for (size_t u = 0; u < sound.sequences.size(); ++u) {
    const Bytes& bank = sound.sequences[u].bytes;
    const int count = songsIn(bank);
    std::set<uint32_t> seen;
    for (int i = 0; i < count; ++i) {
      if (!seen.insert(get32(bank, 0x10 + size_t(i) * 4)).second) continue;
      const Outline o = outline(bank, i);
      if (!o.ok || o.notes < 1) continue;
      // (The instruments it asks for have to be there, for half of its notes at least.)
      int heard = 0;
      for (const auto& [p, n] : o.programs) {
        const Bytes* b = sound.bank(p.first, int(u) * 1000 + i, -1);
        if (!b) b = sound.bank(p.first, int(u) * 1000 + i, 9);
        if (b && uint32_t(p.second) < get32(*b, 0x14) && get32(*b, get32(*b, 0x10) + size_t(p.second) * 4)) heard += n;
      }
      if (heard * 2 < o.notes) continue;
      // A tune runs over eight keys and more on one instrument. Effects are sequences too, but of one key a sound.
      size_t most = 0;
      for (const auto& k : o.keys) most = std::max(most, k.second.size());
      // (Samba de Amigo's maracas go on for minutes on a dozen keys: only drums, no tune.)
      bool tune = false;
      for (const auto& [which, keys] : o.keys) {
        if (tune || keys.size() < 3) continue;
        const Bytes* b = sound.bank(std::get<1>(which), int(u) * 1000 + i, std::get<0>(which));
        tune = b && together(*b, std::get<2>(which), keys) >= 3;
      }
      MsbSong s;
      s.number = int(u) * 1000 + i;
      s.music = tune && most >= 8 && o.notes >= 24 && o.end >= int64_t(4096) * 2500;
      // (A MIDI file is never an effect.)
      if (const std::string kind = ending(entry.path); kind == "mid" || kind == "nob") {
        std::set<int> all;
        for (const auto& k : o.keys) all.insert(k.second.begin(), k.second.end());
        s.music = o.notes >= 16 && all.size() >= 5 && o.end >= int64_t(4096) * 8000;
      }
      s.maybe = tune && most >= 4 && o.notes >= 5;
      if (cube) {
        // (Each of these sequences is a MIDI file as well; the effects have a note or three, the river and the sea six.)
        std::set<int> all;
        for (const auto& k : o.keys) all.insert(k.second.begin(), k.second.end());
        const bool notes = all.size() >= 4 && o.notes >= (o.end >= int64_t(4096) * 12000 ? 20 : 12);
        s.music = notes && o.end >= int64_t(4096) * 12000, s.maybe = notes && !s.music;
      }
      s.length = samplesAt(o.end) + (o.loopStart >= 0 ? 0 : MsbPlayer::kRate);  // (and the last notes dying away)
      if (o.loopStart >= 0) s.loopStart = samplesAt(o.loopStart), s.loopEnd = s.length;
      songs.push_back(s);
    }
  }
  // (The only tune among a file's effects goes by the file's name alone.)
  const auto tunes = std::count_if(songs.begin(), songs.end(), [](const MsbSong& s) { return s.music; });
  std::map<int, int> inUnit;
  for (const MsbSong& s : songs) inUnit[s.number / 1000] += s.music;
  const bool table = ending(entry.path) == "mdt";
  int place = 0;
  for (MsbSong& s : songs) {
    ++place;
    // (Those of a table have numbers of their own.)
    if (table) s.place = std::to_string(sound.sequences[size_t(s.number / 1000)].number) + (s.music && inUnit[s.number / 1000] == 1 ? "" : "-" + std::to_string(s.number % 1000 + 1));
    else if (s.music ? tunes > 1 : songs.size() > 1) s.place = std::to_string(place);
  }
  return songs;
}

MsbPlayer::MsbPlayer(Container& container, const Entry& entry, int number, int loops, double fadeSeconds, bool effects) : state_(std::make_unique<State>()) {
  State& s = *state_;
  s.sound = soundOf(container, entry, false, number);
  s.unit = number / 1000, s.song = number % 1000;
  s.loops = std::max(1, loops), s.fade = int64_t(fadeSeconds * kRate);
  if (number < 0 || size_t(s.unit) >= s.sound.sequences.size() || s.sound.banks.empty()) return;
  Reader r;
  if (!r.open(s.sound.sequences[size_t(s.unit)].bytes, s.song)) return;
  s.ok = true;
  s.effects = effects && s.effect.load(s.sound.effect, s.sound.mix, s.sound.ring);
  s.restart();
  // JoJo's songs were written for half the usual loudness of everything: a peak of 900 of 32,768. They are played louder
  // here, before the numbers are rounded. (How loud a song is: its louder notes of the first two minutes.)
  std::vector<float> levels;
  s.levels = &levels;
  for (int i = 0; i < 30000 && !s.ended && !s.gone; ++i) s.step();
  s.levels = nullptr;
  if (!levels.empty()) {
    const size_t at = levels.size() * 9 / 10;
    std::nth_element(levels.begin(), levels.begin() + int64_t(at), levels.end());
    if (levels[at] < 0.07f) s.louder = std::min(16.f, 0.07f / std::max(levels[at], 1e-5f));
  }
  s.restart();
}
MsbPlayer::~MsbPlayer() = default;

bool MsbPlayer::ok() const { return state_->ok; }
int64_t MsbPlayer::position() const { return state_->produced - std::max(state_->now.frames - state_->given, 0) - std::max(state_->next.frames, 0); }

int MsbPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.ok) return 0;
  int done = 0;
  while (done < frames) {
    if (s.given >= s.now.frames) {
      if (s.next.frames < 0) s.read(s.next);
      s.now = s.next, s.given = 0;
      if (s.now.frames <= 0) break;
      s.read(s.next);
      s.from = s.to, s.to = std::min({s.from * 1.002f, 1.f, s.now.most, s.next.most});
    }
    const int n = std::min(frames - done, s.now.frames - s.given);
    for (int i = 0; i < n; ++i) {
      const float loud = s.from == 1 && s.to == 1 ? 1 : s.from + (s.to - s.from) * float(s.given + i + 1) / float(s.now.frames);
      for (int side = 0; side < 2; ++side) stereo[(done + i) * 2 + side] = int16_t(std::clamp(s.now.sound[(s.given + i) * 2 + side] * loud, -32768.f, 32767.f));
    }
    done += n, s.given += n;
  }
  return done;
}

void MsbPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.ok) return;
  if (sample < s.produced) s.restart();
  float some[512];
  while (s.produced < sample) if (!s.mix(some, int(std::min<int64_t>(256, sample - s.produced)))) break;
}

} // namespace gamemusic
