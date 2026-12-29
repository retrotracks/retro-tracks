#include "dc_dtpk.h"

#include <map>
#include <set>
#include <unordered_map>

#include "dc_aica.h"

namespace gamemusic {
namespace {

using namespace aica;

constexpr int64_t kMost = 0x800000;  // (the sound memory has 2 MB; NAOMI's has 8)

bool is(const uint8_t* b, const char* mark) { return !std::memcmp(b, mark, 4); }

// Where the packs of a file are.
struct Pack {
  int place = 0;  // in the archive
  int64_t at = 0, size = 0;
};
std::vector<Pack> packsOf(Source& file, int only = -1) {
  std::vector<Pack> packs;
  uint8_t h[0x40];
  if (file.size() < 0x100 || !file.read(0, h, sizeof h)) return packs;
  if (is(h, "DTPK")) {
    const int64_t size = le32(h + 8);
    if (size >= 0x100 && size <= kMost) packs.push_back({0, 0, std::min(size, file.size())});
    return packs;
  }
  if (std::memcmp(h, "AFS\0", 4)) return packs;
  const uint32_t count = le32(h + 4);
  if (count < 1 || count > 0x4000) return packs;
  Bytes list(size_t(count) * 8);
  if (!file.read(8, list.data(), list.size())) return packs;
  for (uint32_t i = 0; i < count; ++i) {
    if (only >= 0 && int(i) != only) continue;
    const int64_t at = le32(&list[i * 8]), size = le32(&list[i * 8 + 4]);
    if (at < 8 || size < 0x100 || at + size > file.size() || !file.read(at, h, 12) || !is(h, "DTPK")) continue;
    if (int64_t(le32(h + 8)) <= kMost) packs.push_back({int(i), at, size});
  }
  return packs;
}

Bytes take(Source& file, const Pack& pack) {
  Bytes b(static_cast<size_t>(std::min(pack.size, kMost)));
  return file.read(pack.at, b.data(), b.size()) ? b : Bytes();
}

// ---- Reading the notes

// The songs of a pack: a table of groups, each a table of places. A song is a list of patterns, with a jump back for its loop.
struct Listed {
  size_t at;
  bool effect;  // (its notes are written another way, with their loudness and place in the room: sound effects)
};
std::vector<Listed> listOf(const Bytes& b) {
  std::vector<Listed> songs;
  const size_t table = get32(b, 0x2C);
  if (table < 0x40 || table + 8 > b.size()) return songs;
  for (int i = 0; i <= get8(b, table); ++i) {
    const size_t group = table + (get32(b, table + 4 + size_t(i) * 4) & 0xFFFF);
    if (group + 8 > b.size()) return songs;
    for (int k = 0; k <= get8(b, group); ++k) {
      const size_t at = get32(b, group + 4 + size_t(k) * 4);
      if (at && table + at + 8 <= b.size()) songs.push_back({table + at, bool(get8(b, table + at) & 0x80)});
      else songs.push_back({0, true});
    }
  }
  return songs;
}

struct Event {
  int status = 0, a = 0, b = 0;
};
struct Reader {
  const Bytes* b = nullptr;
  size_t head = 0, order = 0, at = 0;  // the song, its list of patterns, the notes
  int status = 0;
  bool inside = false, last = false, over = false, bad = false, looped = false;
  int64_t time = 0;                    // steps so far (only for `seen`)
  std::unordered_map<size_t, int64_t> seen;
  int64_t loopStart = -1;

  void open(const Bytes& bytes, size_t song) {
    *this = {};
    b = &bytes, head = song, order = song + 4;
  }
  // The next event, and how many steps later the one behind it comes. False at the end.
  bool next(Event& e, int& pause) {
    pause = 0, looped = false;
    while (!over && !bad) {
      if (!inside) {
        if (last) break;
        if (order + 4 > b->size()) { bad = true; break; }
        if (const auto known = seen.find(order); known != seen.end()) {
          if (known->second == time && loopStart != time) { bad = true; break; }  // (a loop without a note)
          if (loopStart == time) { bad = true; break; }
          looped = true, loopStart = known->second;
          seen.clear();
        }
        seen[order] = time;
        const uint32_t word = get32(*b, order), kind = word >> 24, to = word & 0xFFFFFF;
        order += 4;
        if (kind == 0x80) {
          e = {int(to >> 16), int(to >> 8 & 127), int(to & 127)};
          return true;
        }
        if (kind == 0x90) {
          order = head + to;
          continue;
        }
        if (kind) {
          if (!to) break;
          last = true;
        }
        at = head + to, inside = true;
      }
      if (at + 3 > b->size()) { bad = at >= b->size() || (*b)[at] != 0xFF; inside = false; continue; }
      const int s = (*b)[at];
      if (s == 0xFF) {
        inside = false;
        continue;
      }
      if (s & 0x80) status = s, ++at;
      const int kind = status >> 4 & 7;
      int end = get8(*b, at++);
      e = {status, end & 127, 0};
      if (kind == 6) e.a = 0, e.b = end & 127;
      else if (kind == 1 || kind == 2 || kind == 3 || kind == 7) end = get8(*b, at++), e.b = end & 127;
      if (!(end & 0x80)) {
        pause = get8(*b, at++);
        if (pause & 0x80) pause = (pause & 0x7F) << 7 | get8(*b, at++);
        time += pause;
      }
      return true;
    }
    over = true;
    return false;
  }
};

// ---- Instruments: a bank's program, up to four layers of it, their splits by key

struct Part {
  int flags = 0, bank = 0, program = 0;
  int keyLow = 0, keyHigh = 127, softest = 0, loudest = 127;
  int wet = 0, direct = 0, volume = 127, pan = 0, transpose = 0, fine = 0;
  int level = 127, bend = 0x40, pedal = 0, mod = 0, breath = 0, before = 0;
  int slide = 0;
  size_t at = 0;  // the program
};

size_t programAt(const Bytes& b, int bank, int program, int flags) {
  if (flags & 2) return get32(b, 0x30);
  const size_t banks = get32(b, 0x24);
  if (!banks || bank > get8(b, banks)) return 0;
  const size_t one = get16(b, banks + 2 + size_t(bank) * 2);
  if (!one || program > get8(b, banks + one)) return 0;
  const size_t found = get16(b, banks + one + 2 + size_t(program) * 2);
  return found && banks + one + found + 0x10 <= b.size() ? banks + one + found : 0;
}
// A set of parts: which channel plays what. (Songs choose theirs at the start.)
std::array<std::vector<Part>, 16> partsOf(const Bytes& b, int set) {
  std::array<std::vector<Part>, 16> parts;
  const size_t sets = get32(b, 0x20);
  if (!sets || set >= get8(b, sets)) return parts;
  const size_t offset = get16(b, sets + 4 + size_t(set) * 2), at = sets + offset;
  if (!offset || get8(b, at) == 0xFF) return parts;
  for (int i = 0; i <= get8(b, at); ++i) {
    const size_t from = at + 8 + size_t(i) * 0x20;
    if (from + 0x20 > b.size()) break;
    const uint8_t* p = &b[from];
    auto& list = parts[p[1] & 15];
    if (list.size() >= 4) continue;
    Part part;
    part.flags = p[0], part.bank = p[2], part.program = p[3];
    part.keyLow = p[4], part.keyHigh = p[5], part.softest = p[6], part.loudest = p[7];
    part.wet = p[8], part.direct = p[9], part.volume = p[10], part.pan = p[11];
    part.transpose = int8_t(uint8_t(p[12] << 1)) >> 1, part.fine = int8_t(uint8_t(p[13] << 1)) >> 1;
    part.at = programAt(b, part.bank, part.program, part.flags);
    list.push_back(part);
  }
  return parts;
}

// ---- One time through a song: how long it is, where it loops, whether it is a tune

struct Outline {
  bool ok = false;
  int notes = 0, heard = 0;
  int64_t end = 0, loopStart = -1, lastNote = 0;
  size_t keys = 0;  // the most different keys on a channel
  size_t tune = 0;  // and on one whose instruments aren't drums
  uint64_t sum = 0xCBF29CE484222325;  // of all it says
};
Outline outline(const Bytes& b, size_t song) {
  Outline o;
  Reader r;
  r.open(b, song);
  auto parts = partsOf(b, 0);
  std::map<int, std::set<int>> keys, tune;
  int64_t time = 0;
  for (int64_t events = 0; events < 2000000; ++events) {
    Event e;
    int pause = 0;
    const int64_t before = r.time;
    if (!r.next(e, pause)) {
      if (r.bad) return o;
      o.ok = true, o.end = time;
      break;
    }
    if (r.looped) {
      o.ok = true, o.end = before, o.loopStart = r.loopStart;
      break;
    }
    const int channel = e.status & 15;
    o.sum = (o.sum ^ (uint64_t(e.status) << 40 | uint64_t(e.a) << 32 | uint64_t(e.b) << 24 | uint64_t(pause))) * 0x100000001B3;
    if (e.status >> 4 == 9 && e.b) {
      ++o.notes, o.lastNote = time;
      for (const Part& p : parts[size_t(channel)]) if (p.at) { ++o.heard; break; }
      for (const Part& p : parts[size_t(channel)]) if (p.at && !get8(b, p.at)) { tune[channel].insert(e.a); break; }
      keys[channel].insert(e.a);
    } else if (e.status == 0xA0 && e.a == 0x19) {
      parts = partsOf(b, e.b);
    } else if (e.status >> 4 == 0xB && !e.a) {
      for (Part& p : parts[size_t(channel)]) p.bank = e.b;
    } else if (e.status >> 4 == 0xC) {
      for (Part& p : parts[size_t(channel)]) {
        p.program = e.a;
        if (const size_t at = programAt(b, p.bank, p.program, p.flags)) p.at = at;
      }
    }
    time += pause;
    if (time > 250 * 3600) return o;  // (an hour: these aren't notes)
  }
  for (const auto& k : keys) o.keys = std::max(o.keys, k.second.size());
  for (const auto& k : tune) o.tune = std::max(o.tune, k.second.size());
  return o;
}
int64_t samplesAt(int64_t steps) { return steps * 1764 / 10; }

// The stereo place for a controller's 0 (left) to 127.
int panOf(int value) {
  const int p = value >> 2 & 31;
  return p == 0 ? 0x1F : p <= 16 ? 0x20 - p : p - 16;
}
// Places a layer goes through note by note.
const std::vector<uint8_t> kWalks[8] = {
    {0x11, 0x01}, {0x14, 0x04}, {0x1F, 0x0F}, {0x18, 0x08, 0x14, 0x04}, {2, 4, 8, 15, 8, 4, 2, 0, 0x12, 0x14, 0x18, 0x1F, 0x18, 0x14, 0x12, 0},
    {2, 4, 8, 15, 0x1F, 0x18, 0x14, 0x12}, {0x12, 0x14, 0x18, 0x1F, 15, 8, 4, 2}, {8, 0x1F, 2, 0x18, 8, 0x14, 2, 0, 0x14, 8, 2, 0x1F, 4, 0x12, 8, 0x18}};

// The driver has waves of its own beside the pack's samples: a sine in the main, and the chip's noise.
constexpr int kNoise = 0x4000;
const Bytes& ownWaves() {
  static const Bytes waves = [] {
    Bytes b;
    auto put = [&](int v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); };
    for (int i = 0; i < 100; ++i) put(int(std::lround(32600 * std::sin(i * 2 * 3.14159265358979 / 100))));
    uint32_t x = 1;
    for (int i = 0; i < kNoise; ++i) x = x * 1103515245 + 12345, put(int16_t(x >> 16));
    return b;
  }();
  return waves;
}

int times(int a, int b) {
  const int r = a * 2 * b >> 8;
  return r ? r + 1 : 0;
}
// What a wheel (0..127) adds to a setting of 0..most: up to it for an amount above 0, down from it for one below.
int moved(int base, int amount, int wheel, int most) {
  if (amount < 0x80) return std::max(base, std::min(most, (most * amount >> 7) * wheel >> 7));
  return std::min(base, std::max(0, most + ((most * (amount - 0x100) >> 7) * wheel >> 7)));
}

struct Sounding : Voice {
  int part = 0;          // which of the channel's
  size_t layer = 0;
  int level = 0;         // before the stereo place
  int offset = 0;        // it slides from this far away (1/256 of a semitone)
  int apart = 0;         // detuned at random
  int side = 0;          // of a stereo sample: 1 left, 2 right
  int group = 0, member = 0;
  int place = 0;
  bool once = false;     // it doesn't mind the key let go
};
constexpr int kVoices = 64;

} // namespace

struct DtpkPlayer::State {
  bool ok = false;
  Bytes b;
  size_t song = 0;
  Reader reader;
  Effect effect;
  bool effects = false, mixing = false;
  int loops = 2;
  int64_t fade = 0;

  std::array<std::vector<Part>, 16> parts;
  std::array<Sounding, kVoices> voices;
  std::map<size_t, size_t> walks;  // how far each layer is on its walk
  int set = 0, high = 0x40, low = 0x7F, master = 0x7F, fader = 0x7F;
  uint32_t chance = 1;
  int64_t due = 0, steps = 0, produced = 0, nextStep = 0, stopAt = -1, fadeFrom = -1, born = 0;
  int gone = 0, quietSteps = 0;
  bool ended = false, finished = false;
  float louder = 1;
  std::vector<float>* levels = nullptr;
  std::vector<float> send;

  int random() {
    chance = chance * 1103515245 + 12345;
    return int8_t(chance >> 16);
  }

  void restart() {
    reader.open(b, song);
    voices = {};
    walks.clear();
    high = 0x40, master = fader = 0x7F, chance = 1;
    choose(0);
    due = steps = produced = nextStep = born = 0;
    stopAt = fadeFrom = -1, gone = quietSteps = 0;
    ended = finished = false;
    if (mixing) effect.clear();
  }
  void rebalance() {
    const int level = std::clamp(low + 2 * high - 0x80, 0, 0x7F);
    for (auto& list : parts) for (Part& p : list) if (!(p.flags & 1)) p.level = level;
    for (Sounding& v : voices) if (v.on) loudness(v);
  }
  void choose(int number) {
    const size_t sets = get32(b, 0x20), at = sets + get16(b, sets + 4 + size_t(number) * 2);
    if (number >= get8(b, sets) || at == sets) return;
    set = number, parts = partsOf(b, number), low = get8(b, at + 1);
    rebalance();
    load(get8(b, at + 4));
  }
  void load(int program) {
    const size_t table = get32(b, 0x38);
    if (!effects || program == 0xFF || !table) return;
    const size_t at = table + 4 + size_t(program) * 0xC24;
    if (uint32_t(program) > get32(b, table) || at + 0xC24 > b.size()) return;
    // (Its registers stand behind 18 levels and places of its outputs.)
    mixing = effect.load(&b[at + 0x24], 0x20000);
    for (int i = 0; i < 16; ++i) effect.output(i, b[at + size_t(i) * 2 + 1] & 15, b[at + size_t(i) * 2] & 31);
  }

  Part& partOf(const Voice& v) { return parts[size_t(v.channel)][size_t(static_cast<const Sounding&>(v).part)]; }

  void loudness(Sounding& v) {
    const Part& p = partOf(v);
    const size_t curves = get32(b, 0x28);
    const uint32_t which = get8(b, v.layer + 6);
    int x = get8(b, curves + 4 + size_t(which <= get32(b, curves) ? which : 0) * 128 + size_t(v.velocity));
    x = times(times(times(times(x, get8(b, v.split + 8) >> 1), p.volume), p.level), master);
    if (!(p.flags & 1)) x = times(x, fader);
    int total = x ? (x ^ 0xFF) >> 1 : 0xFF;
    int place = v.place;
    if (v.side) {
      // (Each side of a stereo sample at its own end; turned, one grows quieter.)
      const int k = place & 15, less = k == 15 ? 0 : 0xFF - 8 * k, side = (place & 16) ? (v.side == 2 ? less : 0xFF) : (v.side == 1 ? less : 0xFF);
      total = 0xFF - (side * (total ^ 0xFF) >> 8);
      place = v.side == 1 ? 0x1F : 0x0F;
    }
    v.total = tables().total[size_t(std::clamp(total, 0, 255))];
    const int out = get8(b, v.split + 7) & 0x80 ? p.direct & 15 : get8(b, v.split + 7) & 15;
    const float direct = out ? tables().three[size_t(15 - out)] : 0, less = tables().three[size_t(place & 15)];
    v.left = place & 16 ? direct : direct * less, v.right = place & 16 ? direct * less : direct;
    const int wet = get8(b, v.split + 0x1E) & 0x80 ? p.wet : get8(b, v.split + 0x1F);
    v.wet = wet >> 4 ? tables().three[size_t(15 - (wet >> 4))] : 0, v.input = wet & 15;
  }
  void pitch(Sounding& v) {
    const Part& p = partOf(v);
    int x = p.at && get8(b, p.at) == 0 ? (v.key - 60) * 256 : 0;
    x += p.transpose * 256 + int8_t(get8(b, v.split + 10)) * 256 + p.fine * 4 + int8_t(get8(b, v.split + 11)) * 4 + v.apart + v.offset;
    const int bend = p.bend - 0x40;
    x += bend * (get8(b, v.layer + (bend >= 0 ? 0x21 : 0x22)) << 8) >> 6;
    v.step = std::clamp(std::exp2(x / 3072.0), 1.0 / 256, 16.0);
  }
  // The filter and the vibrato, with what the wheel does to them.
  void wheels(Sounding& v) {
    const Part& p = partOf(v);
    const int word = int(get16(b, v.split + 0x30));
    int vibrato = word >> 5 & 7, tremble = word & 7;
    bool filter = false;
    for (size_t i = 0; i < 5; ++i) {
      const int own = int(get16(b, v.split + 0x10 + i * 2) & 0x7FF) << 2;
      if (own) filter = filter || i == 0;
      v.cut[i] = own;
    }
    for (size_t i = 0; i < 4; ++i) {
      const int to = get8(b, v.layer + 0x10 + i * 2) & 31, amount = get8(b, v.layer + 0x11 + i * 2), wheel = i < 2 ? p.mod : p.breath;
      if (!amount) continue;
      if (to == 15) vibrato = moved(vibrato, amount, wheel, 7);
      else if (to == 16) tremble = moved(tremble, amount, wheel, 7);
      else if (to == 10 && filter && wheel) for (int& c : v.cut) c = std::max(c, 0x1700 + moved(0, amount, wheel, 0x8F7));
    }
    v.pitchDepth = kLfoPitch[vibrato] / 1200, v.levelDepth = kLfoLevel[tremble];
    bool open = true;
    for (int& c : v.cut) {
      c = std::clamp(c, 8, 0x1FF8);
      if (c < 0x1F80) open = false;
    }
    v.resonance = get8(b, v.split + 0x19) >> 3;
    v.filtered = filter && (!open || v.resonance > 8);
  }

  void release(Sounding& v) { v.released = true, v.held = false, v.stage = 3, v.cutStage = 3; }

  void note(int channel, int key, int velocity) {
    auto& list = parts[size_t(channel)];
    bool alone = false;
    for (size_t n = 0; n < list.size(); ++n) {
      Part& p = list[n];
      if (!p.at || key < p.keyLow || key > p.keyHigh || velocity < p.softest || velocity > p.loudest) continue;
      int from = 0;
      const int glide = get8(b, p.at + 3);
      if (glide & 0x80) {
        from = (p.before - key) * 256, p.before = key;
        const int over = int(get16(b, p.at + 4)) >> 3;
        p.slide = over <= 1 || !from ? from : from / over ? from / over : from > 0 ? 1 : -1;
      }
      const int kind = get8(b, p.at);
      for (size_t k = 0; k < 4; ++k) {
        const size_t offset = get16(b, p.at + 8 + k * 2), layer = p.at + offset;
        if (!offset || layer + 0x80 > b.size()) continue;
        size_t split = 0;
        if (kind == 1) {  // (drums: a table with a place for each key)
          const int low = get8(b, layer + 0x40);
          if (key < low || key > get8(b, layer + 0x41)) continue;
          if (const size_t to = get16(b, layer + 0x42 + size_t(key - low) * 2)) split = layer + to;
        } else if (kind == 2) {
          if (key <= int(get16(b, layer))) split = layer + 0x40 + size_t(key) * 0x40;
        } else {
          if (velocity < get8(b, layer + 2) || velocity > get8(b, layer + 3)) continue;
          for (int i = 0; i <= get8(b, layer) && !split; ++i) if (key <= get8(b, layer + 0x40 + size_t(i) * 0x40)) split = layer + 0x40 + size_t(i) * 0x40;
        }
        if (!split || split + 0x40 > b.size()) continue;
        const int group = get8(b, split + 0x22) & 0x83, member = get8(b, split + 0x23);
        if (kind) {
          if (velocity < get8(b, split + 0x20) || velocity > get8(b, split + 0x21)) continue;
          bool busy = false;
          if (group) for (Sounding& v : voices) {
            if (!v.on || v.channel != channel || v.group != group || v.born > born - 0) continue;
            if (group == 0x80 ? v.key == key : v.member == member) {
              if (group >= 0x82) busy = true;
              else v.on = false;
            }
          }
          if (busy) continue;
        } else if (!alone && ((get8(b, p.at + 2) | glide) & 0x80)) {
          // (One note at a time.)
          for (Sounding& v : voices) if (v.on && v.channel == channel && !v.once) release(v), v.rates[3] = 1023.f / (15 * 44.1f);
          alone = true;
        }
        begin(channel, int(n), key, velocity, layer, split, from, group, member);
      }
    }
  }

  void begin(int channel, int part, int key, int velocity, size_t layer, size_t split, int from, int group, int member) {
    const uint32_t number = get16(b, split + 2), offset = get16(b, split + 4);
    const size_t samples = get32(b, 0x3C);
    size_t entry = 0;
    if (number >= 0x100) {
      if (!samples || number - 0x100 > get32(b, samples)) return;
      entry = samples + 4 + size_t(number - 0x100) * 16;
      if (entry + 16 > b.size()) return;
    }
    const bool stereo = entry && get8(b, entry + 8) & 0x80;
    int place = get8(b, split + 6);
    const Part& p = parts[size_t(channel)][size_t(part)];
    if (place & 0x80) place = p.pan;
    else if (const int walk = get8(b, layer + 0x28) & 31; walk && walk <= 8) {
      const auto& way = kWalks[walk - 1];
      size_t& at = walks[layer];
      place = way[at % way.size()], at = (at + 1) % way.size();
    }
    const int apart = (get8(b, split + 0x1C) * 6 * random()) >> 7;
    ++born;
    for (int side = stereo ? 1 : 0; side <= (stereo ? 2 : 0); ++side) {
      Sounding* free = nullptr;
      for (Sounding& v : voices) if (!v.on) { free = &v; break; }
      if (!free) for (Sounding& v : voices) if (v.released && (!free || v.born < free->born)) free = &v;
      if (!free) for (Sounding& v : voices) if (!free || v.born < free->born) free = &v;
      Sounding& v = *free;
      v = {};
      v.on = true, v.channel = channel, v.part = part, v.key = key, v.velocity = velocity, v.born = born;
      v.layer = layer, v.split = split, v.offset = from, v.group = group, v.member = member, v.side = side, v.place = place & 31;
      v.apart = apart;
      v.once = get8(b, split + 1) & 0x80;
      if (entry) {
        const uint32_t word = get32(b, entry);
        v.bank = &b, v.start = word & 0x7FFFFF;
        if (side == 2) v.start += get32(b, entry + 12);
        v.format = int(word >> 23 & 3), v.loop = word & 0x2000000;
        v.loopFrom = int(get16(b, entry + 4)), v.end = int(get16(b, entry + 6));
        if (offset) {
          v.start += v.format == 0 ? offset * 2 : v.format == 1 ? offset : offset / 2;
          v.loopFrom = std::max(0, v.loopFrom - int(offset)), v.end = std::max(1, v.end - int(offset));
        }
      } else {
        v.bank = &ownWaves(), v.start = number ? 0 : 200, v.loop = true, v.end = number ? 100 : kNoise;
      }
      v.noise = uint32_t(born * 2654435761u) | 1;
      pitch(v), loudness(v), wheels(v);
      if (levels) levels->push_back(v.total * std::max(v.left, v.right));
      auto five = [&](size_t at) { return uint32_t(get8(b, split + at) >> 3); };
      v.shape(get16(b, split + 0x0C), get16(b, split + 0x0E), five(0x11) << 8 | five(0x13), five(0x15) << 8 | five(0x17), get16(b, split + 0x30));
      v.advance();
      v.before = 0;
    }
  }

  void message(const Event& e) {
    const int channel = e.status & 15;
    auto& list = parts[size_t(channel)];
    auto each = [&](auto&& change) {
      for (Sounding& v : voices) if (v.on && v.channel == channel) change(v);
    };
    switch (e.status >> 4) {
      case 8:
      case 9:
        if (e.status >> 4 == 9 && e.b) {
          note(channel, e.a, e.b);
          break;
        }
        each([&](Sounding& v) {
          if (v.key != e.a || v.once || v.released || v.held) return;
          if (partOf(v).pedal) v.held = true;
          else release(v);
        });
        break;
      case 0xB:
        for (Part& p : list) {
          if (e.a == 0) p.bank = e.b;
          else if (e.a == 1) p.mod = e.b;
          else if (e.a == 2) p.breath = e.b;
          else if (e.a == 7 || e.a == 0x27) p.volume = e.b;
          else if (e.a == 10 || e.a == 0x2A) p.pan = panOf(e.b);
          else if (e.a == 0x40) p.pedal = e.b;
        }
        if (e.a == 1 || e.a == 2) each([&](Sounding& v) { wheels(v); });
        else if (e.a == 7) each([&](Sounding& v) { loudness(v); });
        else if (e.a == 10) each([&](Sounding& v) { v.place = panOf(e.b), loudness(v); });
        else if (e.a == 0x40 && !e.b) each([&](Sounding& v) { if (v.held) release(v); });
        break;
      case 0xC:
        if (!list.empty()) {
          for (Part& p : list) p.program = e.a;
          if (const size_t at = programAt(b, list[0].bank, e.a, list[0].flags)) for (Part& p : list) p.at = at;
        }
        break;
      case 0xE:
        for (Part& p : list) p.bend = e.b;
        each([&](Sounding& v) { pitch(v); });
        break;
      case 0xA:
        if (channel == 0) system(e.a, e.b);
        else if (channel == 4 && e.a >> 4 == 1) effect.output(e.a & 15, e.b & 15, outs[size_t(e.a & 15)].second), outs[size_t(e.a & 15)].first = e.b & 15;
        else if (channel == 4 && e.a >> 4 == 2) effect.output(e.a & 15, outs[size_t(e.a & 15)].first, panOf(e.b)), outs[size_t(e.a & 15)].second = panOf(e.b);
        break;
      default: break;
    }
  }
  std::array<std::pair<int, int>, 16> outs{};

  void system(int what, int value) {
    switch (what) {
      case 0:
        if (value == 2 || value == 3 || value == 0x12 || value == 0x13) for (Sounding& v : voices) v.on = false;
        break;
      case 1: master = value, rebalance(); break;
      case 2: for (Sounding& v : voices) if (v.on) release(v); break;
      case 4: low = value, rebalance(); break;
      case 5: high = value, rebalance(); break;
      case 7:
        for (auto& list : parts) for (Part& p : list) if (!(p.flags & 1)) p.transpose = value - 0x40;
        for (Sounding& v : voices) if (v.on) pitch(v);
        break;
      case 0x19:
        for (Sounding& v : voices) v.on = false;  // (the parts they belong to go)
        choose(value);
        break;
      case 0x1C: fader = value, rebalance(); break;
      default: break;
    }
  }

  // What the driver does every 4 ms.
  void step() {
    ++steps;
    for (Sounding& v : voices) {
      if (!v.on || !v.offset) continue;
      const int by = partOf(v).slide, next = v.offset - by;
      v.offset = !by || (next < 0) != (v.offset < 0) ? 0 : next;
      pitch(v);
    }
    if (ended) {
      // (Notes held beyond the end are let go after ten seconds.)
      if (++quietSteps == 2500) for (Sounding& v : voices) if (v.on) release(v);
      return;
    }
    if (due > 0 && --due > 0) return;
    for (int guard = 0; guard < 20000; ++guard) {
      Event e;
      int pause = 0;
      if (!reader.next(e, pause)) {
        ended = true;
        return;
      }
      if (reader.looped && ++gone >= loops && fadeFrom < 0) fadeFrom = produced, stopAt = produced + fade;
      message(e);
      due += pause;
      if (due > 0) return;
    }
  }

  // The next samples up to the driver's next step; none when the song is over.
  int mix(float* out, int most) {
    while (produced >= nextStep) {
      step();
      nextStep = steps * 1764 / 10;
    }
    if (ended && stopAt < 0 && std::none_of(voices.begin(), voices.end(), [](const Voice& v) { return v.on; })) stopAt = produced + (mixing ? kRate : 0);  // (the echo)
    if (stopAt >= 0 && produced >= stopAt) finished = true;
    if (finished) return 0;
    int frames = int(std::min<int64_t>(most, nextStep - produced));
    if (stopAt >= 0) frames = int(std::min<int64_t>(frames, stopAt - produced));
    std::fill(out, out + frames * 2, 0.f);
    if (mixing) send.assign(size_t(frames) * 16, 0.f);
    for (Sounding& v : voices) if (v.on) v.run(out, mixing ? send.data() : nullptr, frames);
    if (mixing) {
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

bool dtpkFile(Container& container, const Entry& entry) {
  std::string kind = entry.path.size() > 4 && entry.path[entry.path.size() - 4] == '.' ? entry.path.substr(entry.path.size() - 3) : std::string();
  for (char& c : kind) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
  if (kind != "bin" && kind != "snd" && kind != "afs" && kind != "dat") return false;
  const auto file = container.open(entry);
  uint8_t h[4];
  return file && file->read(0, h, 4) && (is(h, "DTPK") || !std::memcmp(h, "AFS\0", 4));
}

std::vector<MsbSong> dtpkSongs(Container& container, const Entry& entry) {
  std::vector<MsbSong> songs;
  const auto file = container.open(entry);
  if (!file) return songs;
  std::vector<std::pair<int, int>> names;
  for (const Pack& pack : packsOf(*file)) {
    const Bytes b = take(*file, pack);
    const auto list = listOf(b);
    int inside = 0;
    for (size_t i = 0; i < list.size() && i < 1000; ++i) {
      if (list[i].effect) continue;
      const Outline o = outline(b, list[i].at);
      if (!o.ok || o.notes < 1 || o.heard * 2 < o.notes) continue;
      MsbSong s;
      s.number = pack.place * 1000 + int(i);
      s.music = o.keys >= 8 && o.tune >= 3 && o.notes >= 24 && o.end >= 250 * 5 / 2;
      s.maybe = o.keys >= 4 && o.tune >= 3 && o.notes >= 5;
      s.length = samplesAt(o.loopStart >= 0 ? o.end : std::min(o.end, o.lastNote + 250 * 8)) + (o.loopStart >= 0 ? 0 : DtpkPlayer::kRate);
      s.notes = o.sum | 1;
      if (o.loopStart >= 0) s.loopStart = samplesAt(o.loopStart), s.loopEnd = s.length;
      songs.push_back(s);
      names.emplace_back(pack.place, ++inside);
    }
  }
  const bool archive = std::any_of(songs.begin(), songs.end(), [&](const MsbSong& s) { return s.number / 1000 != songs[0].number / 1000; }) || (!songs.empty() && songs[0].number >= 1000);
  std::map<int, int> many;
  for (const auto& n : names) many[n.first] = n.second;
  for (size_t i = 0; i < songs.size(); ++i) {
    const auto& [pack, song] = names[i];
    if (archive) songs[i].place = std::to_string(pack);
    if (many[pack] > 1) songs[i].place += (archive ? "-" : "") + std::to_string(song);
  }
  return songs;
}

DtpkPlayer::DtpkPlayer(Container& container, const Entry& entry, int number, int loops, double fadeSeconds, bool effects) : state_(std::make_unique<State>()) {
  State& s = *state_;
  const auto file = container.open(entry);
  if (!file || number < 0) return;
  const auto packs = packsOf(*file, number / 1000);
  if (packs.empty()) return;
  s.b = take(*file, packs[0]);
  const auto list = listOf(s.b);
  if (size_t(number % 1000) >= list.size() || list[size_t(number % 1000)].effect) return;
  s.song = list[size_t(number % 1000)].at;
  s.loops = std::max(1, loops), s.fade = int64_t(fadeSeconds * kRate);
  s.ok = true;
  // How loud its louder notes of the first two minutes are: quiet songs are played louder before the numbers are rounded.
  std::vector<float> levels;
  s.levels = &levels;
  s.restart();
  for (int i = 0; i < 30000 && !s.ended && !s.gone; ++i) s.step();
  s.levels = nullptr;
  if (!levels.empty()) {
    const size_t at = levels.size() * 9 / 10;
    std::nth_element(levels.begin(), levels.begin() + int64_t(at), levels.end());
    if (levels[at] < 0.07f) s.louder = std::min(16.f, 0.07f / std::max(levels[at], 1e-5f));
  }
  s.effects = effects;
  s.restart();
}
DtpkPlayer::~DtpkPlayer() = default;

bool DtpkPlayer::ok() const { return state_->ok; }
int64_t DtpkPlayer::position() const { return state_->produced; }

int DtpkPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.ok) return 0;
  float some[512];
  int done = 0;
  while (done < frames) {
    const int n = s.mix(some, std::min(256, frames - done));
    if (!n) break;
    for (int i = 0; i < n * 2; ++i) stereo[done * 2 + i] = int16_t(std::clamp(some[i] * s.louder, -32768.f, 32767.f));
    done += n;
  }
  return done;
}

void DtpkPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.ok) return;
  if (sample < s.produced) s.restart();
  float some[512];
  while (s.produced < sample) if (!s.mix(some, int(std::min<int64_t>(256, sample - s.produced)))) break;
}

} // namespace gamemusic
