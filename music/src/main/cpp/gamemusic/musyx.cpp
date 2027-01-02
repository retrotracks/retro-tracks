// Retro Tracks: MusyX, see musyx.h.
#include "musyx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace gamemusic {
namespace {

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

constexpr double kStep = 32;  // samples between two looks at the notes and the envelopes (1 ms)
constexpr int kVoices = 64;
constexpr int kTicksPerBeat = 384;

using Command = std::array<uint8_t, 8>;  // the command's number first
int s8(uint8_t v) { return int8_t(v); }
int u16(const Command& c, int at) { return c[size_t(at)] | c[size_t(at + 1)] << 8; }
int s16(const Command& c, int at) { return int16_t(u16(c, at)); }

struct Sample {
  uint32_t at = 0, count = 0, loopFrom = 0, loopLength = 0;
  int kind = 0, key = 60, rate = 32000;
  uint32_t numbers = 0;  // where its decoding numbers lie in the directory
  int home = -1;         // the bank that has it, when it is another
};
struct Envelope { double attack = 0, decay = 0, sustain = 1, release = 0; };  // seconds
struct Spread { int object = 0, low = 0, high = 127, transpose = 0, volume = 127, pan = 64; };
struct Setup { int song = 0; std::array<std::array<uint8_t, 5>, 16> channels{}; };  // program, volume, pan, reverb, chorus
struct Group {
  int id = 0;
  std::map<int, int> programs, drums;  // program -> object
  std::vector<Setup> setups;
};
struct Bank {
  std::string name;
  bool old = false;  // the Nintendo 64's project
  std::vector<Group> groups;
  std::map<int, std::vector<Command>> macros;
  std::map<int, std::vector<uint8_t>> tables;
  std::map<int, std::vector<Spread>> maps, layers;
  std::map<int, Sample> samples;
  std::vector<uint8_t> directory;
  std::shared_ptr<Source> data;
  std::map<int, MusyxBank::Stream> streams;
  std::map<int, std::shared_ptr<std::vector<int16_t>>> decoded;
  std::mutex lock;
};

struct Event {
  uint32_t tick = 0;
  enum Kind : uint8_t { Note, Control, Program, Bend, Wheel, Region } kind = Note;  // (Region: the channel's volume that a region begins with)
  uint8_t a = 0, b = 0;
  int value = 0;  // how long (a note), how far (a bend, the wheel)
  int8_t higher = 0, louder = 0;  // what its region adds to a note
};
struct NoteTrack {
  int channel = 0;
  std::vector<Event> events;
  uint32_t end = 0;
  int64_t loopTo = -1;  // from `end`, a tick
  int section = 0;
};
struct Song {
  std::string name;
  std::vector<NoteTrack> tracks;
  std::vector<std::pair<uint32_t, double>> tempo;
  std::array<uint32_t, 16> loopPoints{};  // where each section's time goes back to
  int bank = -1, group = -1, setup = -1;
  uint64_t print = 0;
};

// The later form of an event: how long to wait (two bytes, more while a wait is followed by nothing), then two bytes or
// four. The earlier: a time from the region's start, then four bytes.
bool readRegion(const std::vector<uint8_t>& s, size_t at, uint32_t start, bool later, NoteTrack& t) {
  const size_t size = s.size();
  if (at + 12 > size) return false;
  const uint32_t bend = be32(&s[at + 4]), wheel = be32(&s[at + 8]);
  size_t p = at + 12;
  if (later) {
    uint32_t tick = start;
    auto wait = [&]() {
      while (p + 4 <= size) {
        const int here = be16(&s[p]), next = be16(&s[p + 2]);
        tick += uint32_t(here);
        if (next) { p += 2; return true; }
        p += 4;
      }
      return false;
    };
    if (!wait()) return false;
    for (;;) {
      if (p + 2 > size) return false;
      const uint8_t a = s[p], b = s[p + 1];
      if (a == 0xFF && b == 0xFF) break;
      if ((a & 0x80) && (b & 0x80)) { t.events.push_back({tick, Event::Control, uint8_t(b & 0x7F), uint8_t(a & 0x7F), 0}); p += 2; }
      else if (a & 0x80) { t.events.push_back({tick, Event::Program, uint8_t(a & 0x7F), 0, 0}); p += 2; }
      else {
        if (p + 4 > size) return false;
        t.events.push_back({tick, Event::Note, a, uint8_t(b & 0x7F), int(be16(&s[p + 2]))});
        p += 4;
      }
      if (!wait()) return false;
      if (t.events.size() > 200000) return false;
    }
  } else {
    for (uint32_t before = 0;;) {
      if (p + 8 > size) return false;
      const uint32_t tick = be32(&s[p]);
      if (be32(&s[p + 4]) == 0x0000FFFF) break;  // (Rogue Squadron's first printing: with a time of nothing)
      if (tick < before || tick > (1u << 26)) return false;
      before = tick, p += 4;
      const uint8_t* e = &s[p];
      if (be32(e) == 0xFFFF0000) break;
      if (!(e[2] & 0x80)) t.events.push_back({start + tick, Event::Note, uint8_t(e[2] & 0x7F), uint8_t(e[3] & 0x7F), int(be16(e))});
      else if (e[3] & 0x80) t.events.push_back({start + tick, Event::Control, uint8_t(e[3] & 0x7F), uint8_t(e[2] & 0x7F), 0});
      else t.events.push_back({start + tick, Event::Program, uint8_t(e[2] & 0x7F), 0, 0});
      p += 4;
      if (t.events.size() > 200000) return false;
    }
  }
  // Bends and the wheel: pairs of how long since the last and how much further, one byte or two each.
  for (const auto& [from, kind] : {std::pair(bend, Event::Bend), std::pair(wheel, Event::Wheel)}) {
    if (!from) continue;
    if (from >= size) return false;
    size_t q = from;
    uint32_t tick = start;
    int value = 0;
    while (q + 2 <= size && !(s[q] == 0x80 && s[q + 1] == 0)) {
      if (s[q] & 0x80) tick += uint32_t((s[q] & 0x7F) << 8 | s[q + 1]), q += 2;
      else tick += s[q], q += 1;
      if (q + 2 > size) break;
      int more;
      if (s[q] & 0x80) more = int16_t(uint16_t(((s[q] & 0x7F) << 8 | s[q + 1]) << 1)) >> 1, q += 2;
      else more = int8_t(uint8_t(s[q] << 1)) >> 1, q += 1;
      if (!more) continue;
      value += more;
      t.events.push_back({tick, kind, 0, 0, value});
      if (t.events.size() > 400000) return false;
    }
  }
  return true;
}

bool readSong(const std::vector<uint8_t>& s, bool later, Song& song) {
  const size_t size = s.size();
  if (size < 0x118) return false;
  const size_t tracks = be32(&s[0]), regions = be32(&s[4]), channels = be32(&s[8]), tempo = be32(&s[12]);
  if (tracks + 256 > size || regions + 4 > size || channels + 64 > size || tempo >= size) return false;
  const double beats = be32(&s[16]) & 0x7FFFFFFF;
  if (beats < 10 || beats > 1000) return false;
  if (std::getenv("MUSYXSAY")) {
    std::fprintf(stderr, "HEAD %s later=%d parts %X %X %X %X info %08X", song.name.c_str(), int(later), unsigned(tracks), unsigned(regions), unsigned(channels), unsigned(tempo), be32(&s[16]));
    for (size_t p = 20; p < 0x60 && p + 4 <= size; p += 4) std::fprintf(stderr, " %X", be32(&s[p]));
    std::fprintf(stderr, "\n");
    for (int i = 0; i < 64; ++i) if (const size_t list = be32(&s[tracks + size_t(i) * 4])) {
      std::fprintf(stderr, "  track %d ch %d:", i, s[channels + size_t(i)]);
      for (size_t p = list; p + 12 <= size; p += 12) {
        std::fprintf(stderr, " %u:%d,%d,%d/%d/%d", be32(&s[p]), s[p + 4], s[p + 5], int16_t(be16(&s[p + 8])), int8_t(s[p + 10]), int8_t(s[p + 11]));
        if (int16_t(be16(&s[p + 8])) < 0) break;
      }
      std::fprintf(stderr, "\n");
    }
  }
  song.tempo.emplace_back(0, beats);
  // The time a song goes back to: one, or (the highest bit of the tempo) one for each of 16 sections, with a list of which track is in which.
  const bool sections = be32(&s[16]) >> 31 && size >= 0x58 && be32(&s[0x54]) + 64 <= size;
  for (size_t i = 0; i < 16; ++i) song.loopPoints[i] = be32(&s[0x14 + (sections ? i * 4 : 0)]);
  for (size_t p = tempo; tempo && p + 8 <= size && be32(&s[p]) != 0xFFFFFFFF; p += 8) song.tempo.emplace_back(be32(&s[p]), std::clamp<double>(be32(&s[p + 4]), 10, 1000));
  for (int i = 0; i < 64; ++i) {
    const size_t list = be32(&s[tracks + size_t(i) * 4]);
    if (!list) continue;
    NoteTrack t;
    t.channel = s[channels + size_t(i)] & 15;
    if (sections) t.section = s[be32(&s[0x54]) + size_t(i)] & 15;
    std::vector<std::pair<uint32_t, int>> starts;
    for (size_t p = list;; p += 12) {
      if (p + 12 > size || starts.size() > 4000) return false;
      const uint32_t start = be32(&s[p]);
      const int which = int16_t(be16(&s[p + 8])), back = int16_t(be16(&s[p + 10]));
      if (which < 0) {
        t.end = start;
        if (which == -2 && back >= 0 && size_t(back) < starts.size()) t.loopTo = starts[size_t(back)].first;
        break;
      }
      starts.emplace_back(start, which);
      if (s[p + 4] != 0xFF) t.events.push_back({start, Event::Program, uint8_t(s[p + 4] & 0x7F), 0, 0});
      if (s[p + 5] != 0xFF) t.events.push_back({start, Event::Region, 7, uint8_t(s[p + 5] & 0x7F), 0});
      if (regions + size_t(which) * 4 + 4 > size) return false;
      const size_t before = t.events.size();
      if (!readRegion(s, be32(&s[regions + size_t(which) * 4]), start, later, t)) return false;
      for (size_t i = before; i < t.events.size(); ++i) if (t.events[i].kind == Event::Note) t.events[i].higher = int8_t(s[p + 10]), t.events[i].louder = int8_t(s[p + 11]);
    }
    std::stable_sort(t.events.begin(), t.events.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
    song.tracks.push_back(std::move(t));
  }
  uint64_t h = 1469598103934665603ull;
  auto add = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
  for (const auto& [tick, beat] : song.tempo) add(tick), add(uint64_t(beat));
  for (const NoteTrack& t : song.tracks) {
    add(uint64_t(t.channel)), add(t.end), add(uint64_t(t.loopTo));
    // (A song is known by this number, also in the lists of versions before 0.8.3: what was read later is left out of it.)
    for (const Event& e : t.events) if (e.kind != Event::Region) add(e.tick), add(uint64_t(e.kind) << 16 | uint64_t(e.a) << 8 | e.b), add(uint64_t(int64_t(e.value)));
  }
  song.print = h | 1;
  return !song.tracks.empty();
}
// Whichever form it has. The earlier one first: its times only ever grow, which nothing of the later form does by chance,
// while the later one can be read into some songs of the earlier (Rogue Squadron's first printing).
bool readSong(const std::vector<uint8_t>& s, Song& song, bool* earlier = nullptr) {
  const std::string name = song.name;
  for (const bool later : {false, true}) {
    song = {}, song.name = name;
    if (!readSong(s, later, song)) continue;
    if (earlier) *earlier = !later;
    return true;
  }
  return false;
}

} // namespace

class MusyxArchive {
public:
  std::vector<std::unique_ptr<Bank>> banks;
  std::vector<Song> songs;

  std::shared_ptr<std::vector<int16_t>> sound(Bank& b, int id) {
    if (const auto it = b.samples.find(id); it != b.samples.end() && it->second.home >= 0) return sound(*banks[size_t(it->second.home)], id);
    std::lock_guard<std::mutex> hold(b.lock);
    if (const auto it = b.decoded.find(id); it != b.decoded.end()) return it->second;
    for (const auto& [owner, stream] : b.streams) {
      if (!stream.both || (owner != id && stream.other != id)) continue;
      const auto pcm = stream.both();
      auto left = std::make_shared<std::vector<int16_t>>(pcm.size() / 2), right = std::make_shared<std::vector<int16_t>>(pcm.size() / 2);
      for (size_t i = 0; i < left->size(); ++i) (*left)[i] = pcm[i * 2], (*right)[i] = pcm[i * 2 + 1];
      b.decoded[owner] = left;
      if (stream.other >= 0) b.decoded[stream.other] = right;
      return id == owner ? left : right;
    }
    auto out = std::make_shared<std::vector<int16_t>>();
    const auto it = b.samples.find(id);
    const auto long_ = b.streams.find(id);
    if (it != b.samples.end() && long_ != b.streams.end()) decode(b, *long_->second.file, it->second, *out);
    else if (it != b.samples.end() && b.data) decode(b, *b.data, it->second, *out);
    b.decoded[id] = out;
    return out;
  }

private:
  static void decode(const Bank& b, Source& data, const Sample& s, std::vector<int16_t>& out) {
    const size_t bytes = s.kind == 2 ? size_t(s.count) * 2 : s.kind == 3 ? 256 + (size_t(s.count) + 63) / 64 * 40 : (size_t(s.count) + 13) / 14 * 8;
    if (s.count > (48u << 20) || int64_t(s.at) >= data.size()) return;
    std::vector<uint8_t> raw(std::min<size_t>(bytes, size_t(data.size() - int64_t(s.at))));
    if (raw.empty() || !data.read(s.at, raw.data(), raw.size())) return;
    out.reserve(s.count);
    if (s.kind == 2) {
      for (size_t i = 0; i + 1 < raw.size() && out.size() < s.count; i += 2) out.push_back(int16_t(be16(&raw[i])));
    } else if (s.kind == 3) {
      // Nintendo 64: eight predictors of two rows, then blocks of 40 bytes with two frames of 32 samples each: twice two
      // samples as they are, then twice a byte that names the predictor and the shift, with 15 bytes of steps.
      if (raw.size() < 256) return;
      std::array<int, 128> book{};
      for (size_t i = 0; i < 128; ++i) book[i] = int16_t(be16(&raw[i * 2]));
      for (size_t p = 256; p + 40 <= raw.size() && out.size() < s.count; p += 40) {
        for (size_t f = 0; f < 2; ++f) {
          const uint8_t* q = &raw[p + 8 + f * 16];
          const int* b = &book[size_t(q[0] & 0x70)];
          int step[32], now[32];
          step[0] = now[0] = int16_t(be16(&raw[p + f * 4])), step[1] = now[1] = int16_t(be16(&raw[p + f * 4 + 2]));
          for (int i = 0; i < 30; ++i) step[i + 2] = int16_t(uint16_t((i & 1 ? q[1 + i / 2] << 12 : (q[1 + i / 2] & 0xF0) << 8))) >> (q[0] & 15);
          for (int from = 2; from < 32; from = (from + 8) & ~7) {
            const int to = (from + 8) & ~7, l1 = now[from - 2], l2 = now[from - 1];
            for (int i = from; i < to; ++i) {
              int64_t v = (int64_t(step[i]) << 11) + int64_t(b[i - from]) * l1 + int64_t(b[8 + i - from]) * l2;
              for (int k = from; k < i; ++k) v += int64_t(step[k]) * b[8 + (i - 1 - k)];
              now[i] = int(std::clamp<int64_t>(v >> 11, -32768, 32767));
            }
          }
          for (int i = 0; i < 32; ++i) out.push_back(int16_t(now[i]));
        }
      }
      if (out.size() > s.count) out.resize(s.count);
    } else {
      if (!s.numbers || s.numbers + 40 > b.directory.size()) return;
      const uint8_t* n = &b.directory[s.numbers];
      int older = int16_t(be16(n + 4)), old = int16_t(be16(n + 6));
      int c[8][2];
      for (int i = 0; i < 16; ++i) c[i / 2][i % 2] = int16_t(be16(n + 8 + i * 2));
      for (size_t p = 0; p + 1 < raw.size() && out.size() < s.count; p += 8) {
        const int scale = raw[p] & 15, which = raw[p] >> 4 & 7;
        for (size_t i = 0; i < 14 && out.size() < s.count && p + 1 + i / 2 < raw.size(); ++i) {
          const int nibble = raw[p + 1 + i / 2] >> (i & 1 ? 0 : 4) & 15;
          const int64_t v = ((int64_t(nibble >= 8 ? nibble - 16 : nibble) << scale) << 11) + 1024 + int64_t(c[which][0]) * old + int64_t(c[which][1]) * older;
          older = old, old = int(std::clamp<int64_t>(v >> 11, -32768, 32767));
          out.push_back(int16_t(old));
        }
      }
    }
  }
};

namespace {

size_t musyxEntry(const std::vector<uint8_t>& directory);
bool readBank(const MusyxBank& from, Bank& b) {
  b.name = from.name;
  b.directory = from.directory;
  b.data = from.samples;
  const std::vector<uint8_t>& p = from.project;
  const bool old = p.size() >= 40 && (be32(&p[8]) == 0x20 || (be16(&p[6]) && be32(&p[8]) == 0x18));
  for (size_t o = 0; o + 40 <= p.size();) {
    size_t end = be32(&p[o]);
    if (old) end += o;
    if (end == 0xFFFFFFFF || end <= o + 40 || end > p.size() || (old && !be16(&p[o + 6]) && be32(&p[o + 8]) != 0x20)) break;
    if (be16(&p[o + 6]) == 0) {
      Group g;
      g.id = be16(&p[o + 4]);
      // (The Nintendo 64's counts from behind the group's first eight bytes, and pads its entries to eight bytes.)
      const size_t from = old ? o + 8 : 0, page = old ? 8 : 6, at_ = old ? 5 : 4, channel = old ? 8 : 5;
      const size_t normal = be32(&p[o + 28]), drums = be32(&p[o + 32]), setups = be32(&p[o + 36]);
      for (const auto& [at, list] : {std::pair(normal, &g.programs), std::pair(drums, &g.drums)})
        for (size_t q = from + at; at && q + page <= end && be16(&p[q]) != 0xFFFF; q += page) (*list)[p[q + at_]] = be16(&p[q]);
      for (size_t q = from + setups; setups && q + 4 + 16 * channel <= end && be16(&p[q]) != 0xFFFF; q += 4 + 16 * channel) {
        Setup s;
        s.song = be16(&p[q]);
        for (size_t i = 0; i < 16; ++i) for (size_t k = 0; k < 5; ++k) s.channels[i][k] = p[q + 4 + i * channel + k];
        g.setups.push_back(s);
      }
      b.groups.push_back(std::move(g));
    }
    o = end;
  }
  b.old = old;
  const std::vector<uint8_t>& q = from.pool;
  if (q.size() < 16) return false;
  auto each = [&](uint32_t at, auto&& take) {
    for (size_t o = at; at && o + 8 <= q.size();) {
      const uint32_t size = be32(&q[o]);
      if (size == 0xFFFFFFFF || size < 8 || o + size > q.size()) break;
      take(be16(&q[o + 4]), &q[o + 8], size - 8);
      o += size;
    }
  };
  each(be32(&q[0]), [&](int id, const uint8_t* d, size_t size) {
    auto& m = b.macros[id];
    for (size_t i = 0; i + 8 <= size; i += 8) m.push_back({d[i + 3], d[i + 2], d[i + 1], d[i], d[i + 7], d[i + 6], d[i + 5], d[i + 4]});
  });
  each(be32(&q[4]), [&](int id, const uint8_t* d, size_t size) { b.tables[id].assign(d, d + size); });
  each(be32(&q[8]), [&](int id, const uint8_t* d, size_t size) {
    for (size_t i = 0; i + 8 <= size && i < 1024; i += 8) b.maps[id].push_back({be16(d + i), int(i / 8), int(i / 8), int8_t(d[i + 2]), 127, d[i + 3]});
  });
  each(be32(&q[12]), [&](int id, const uint8_t* d, size_t size) {
    for (size_t i = 4; i + 12 <= size; i += 12) b.layers[id].push_back({be16(d + i), d[i + 2], d[i + 3], int8_t(d[i + 4]), d[i + 5], d[i + 8]});
  });
  const std::vector<uint8_t>& s = b.directory;
  const size_t entry = musyxEntry(s), k = entry == 24 ? 8 : 12;
  for (size_t o = 0; o + entry <= s.size() && be32(&s[o]) != 0xFFFFFFFF; o += entry) {
    Sample one;
    one.at = be32(&s[o + 4]), one.key = s[o + k], one.rate = be16(&s[o + k + 2]);
    one.count = be32(&s[o + k + 4]) & 0xFFFFFF, one.kind = s[o + k + 4];
    one.loopFrom = be32(&s[o + k + 8]), one.loopLength = be32(&s[o + k + 12]), one.numbers = entry < 32 ? 0 : be32(&s[o + 28]);
    if (one.rate > 0 && one.count) b.samples[be16(&s[o])] = one;
  }
  // (A long recording is only a ring of a second there, filled while it plays; here it is read whole.)
  for (const auto& [id, stream] : from.streams) {
    const auto it = b.samples.find(id);
    if (it != b.samples.end() && stream.both) {
      it->second.count = uint32_t(stream.samples), it->second.loopFrom = it->second.loopLength = 0;
      if (const auto side = b.samples.find(stream.other); side != b.samples.end()) side->second.count = it->second.count, side->second.loopFrom = side->second.loopLength = 0;
      b.streams[id] = stream;
      continue;
    }
    if (it == b.samples.end() || it->second.kind != 5 || !stream.file || stream.size < 16) continue;
    it->second.at = uint32_t(stream.from), it->second.count = uint32_t(stream.size / 8 * 14), it->second.loopFrom = 0, it->second.loopLength = 0;  // (the song starts it again)
    b.streams[id] = stream;
  }
  return !b.macros.empty() && (from.shares || (!b.samples.empty() && (!b.groups.empty() || from.effects)));
}

// A song that is an instrument of the bank (musyxOwn): how long it waits before it begins again, and from where, in thousandths of a second. False: it plays
// no recording, or not long enough.
bool effectTimes(const Bank& b, int object, int64_t& from, int64_t& to, int depth = 0) {
  from = -1, to = 0;
  const auto it = b.macros.find(object);
  if (it == b.macros.end() || depth > 3) return false;
  std::vector<int64_t> at;
  bool sounds = false;
  for (const Command& c : it->second) {
    at.push_back(to);
    if (c[0] == 0x07 && u16(c, 6) != 0xFFFF) to += u16(c, 6);
    if (c[0] == 0x10 && b.samples.count(u16(c, 1))) sounds = true;
    if (c[0] == 0x05 && u16(c, 6) == 0xFFFF && size_t(u16(c, 4)) < at.size()) { from = at[size_t(u16(c, 4))]; break; }
    if (c[0] == 0x00) break;
  }
  if (sounds && to > 0) return true;
  int64_t f = -1, t = 0;
  bool any = false;
  for (const Command& c : it->second) if (c[0] == 0x08 && effectTimes(b, u16(c, 2), f, t, depth + 1) && t > to) from = f, to = t, any = true;
  return any;
}

// How many of a song's notes each program plays; -1: the one its setup names for the channel.
using Uses = std::map<std::pair<int, int>, int>;
Uses usesOf(const Song& song) {
  Uses u;
  for (const NoteTrack& t : song.tracks) {
    int program = -1;
    for (const Event& e : t.events) {
      if (e.kind == Event::Program) program = e.a;
      if (e.kind == Event::Note) ++u[{t.channel, program}];
    }
  }
  return u;
}
// How well they fit a group with one of its setups: the share of the notes whose program is there.
double fits(const Uses& uses, const Group& g, const Setup& s) {
  int notes = 0, found = 0;
  for (const auto& [what, count] : uses) {
    const auto& list = what.first == 9 ? g.drums : g.programs;
    notes += count;
    if (list.count(what.second >= 0 ? what.second : s.channels[size_t(what.first)][0])) found += count;
  }
  return notes ? double(found) / notes : 0;
}
// How well the channels that play agree with those the setup gives a loudness (an unused one stands at 0).
double agrees(const Uses& uses, const Setup& s) {
  std::set<int> plays;
  for (const auto& [what, count] : uses) plays.insert(what.first);
  int both = 0, either = 0;
  for (int i = 0; i < 16; ++i) {
    const bool here = plays.count(i), there = s.channels[size_t(i)][1] > 0;
    both += here && there, either += here || there;
  }
  return either ? double(both) / either : 0;
}
// The share of a bank's name that stands in a song's name in one piece (WARE_OBSV: mus_ware_obsv_main_1).
double shares(const std::string& bank, const std::string& song) {
  auto plain = [](const std::string& s) { std::string o; for (const char c : s) if (std::isalnum(uint8_t(c))) o += char(std::tolower(uint8_t(c))); return o; };
  const std::string a = plain(bank.substr(bank.rfind('/') + 1)), b = plain(song.substr(song.rfind('/') + 1));
  size_t best = 0;
  for (size_t i = 0; i < a.size(); ++i) for (size_t n = best + 1; i + n <= a.size() && b.find(a.substr(i, n)) != std::string::npos; ++n) best = n;
  return a.size() > 2 ? double(best) / double(a.size()) : 0;
}

} // namespace

bool musyxProject(const uint8_t* d, size_t size) {
  if (size < 48) return false;
  const size_t end = be32(d);
  if (end < 40 || end + 4 > size || be16(d + 6) > 1) return false;
  for (int i = 0; i < 8; ++i) if (be32(d + 8 + i * 4) > end) return false;
  return be32(d + 8) >= 40 && be32(d + 8) <= be32(d + 12) && be32(d + 12) <= be32(d + 16);
}

bool musyxNotes(const uint8_t* d, size_t size) {
  if (size < 0x118 || be32(d) < 0x18) return false;
  const size_t regions = be32(d + 4), channels = be32(d + 8), beats = be32(d + 16) & 0x7FFFFFFF;
  // (The oldest, Rogue Squadron's: what the tracks play comes first, then the table of the tracks and their channels.)
  if (channels == size_t(be32(d)) + 0x100) return !(be32(d) & 3) && regions > channels + 64 && regions + 4 <= size && beats >= 10 && beats <= 1000 && be32(d + 12) < size;
  if (be32(d) > 0x200) return false;
  return regions > 0x100 && regions < size && channels > regions && channels + 64 <= size && beats >= 10 && beats <= 1000 && be32(d + 12) < size;
}

int64_t musyxExtent(const std::vector<uint8_t>& s) {
  const size_t entry = musyxEntry(s), k = entry == 24 ? 8 : 12;
  int64_t end = 0;
  for (size_t o = 0; o + entry <= s.size() && be32(&s[o]) != 0xFFFFFFFF; o += entry) {
    const int64_t count = be32(&s[o + k + 4]) & 0xFFFFFF, kind = s[o + k + 4];
    end = std::max(end, int64_t(be32(&s[o + 4])) + (kind == 2 ? count * 2 : kind == 3 ? 256 + (count + 63) / 64 * 40 : (count + 13) / 14 * 8));
  }
  return end;
}

namespace {

// Okumura's LZSS: a window of 4 KB that begins 18 before its end, flags lowest first, 1 = as it is.
std::vector<uint8_t> unpackLzss(const uint8_t* s, size_t size, size_t whole) {
  std::vector<uint8_t> out;
  if (whole > (32u << 20)) return out;
  out.reserve(whole);
  std::array<uint8_t, 4096> window{};
  size_t at = 0xFEE, i = 0;
  unsigned flags = 0;
  auto put = [&](uint8_t v) { out.push_back(v), window[at] = v, at = (at + 1) & 4095; };
  while (out.size() < whole && i < size) {
    flags >>= 1;
    if (!(flags & 0x100)) flags = s[i++] | 0xFF00u;
    if (i >= size) break;
    if (flags & 1) { put(s[i++]); continue; }
    if (i + 1 >= size) break;
    const size_t from = s[i] | size_t(s[i + 1] & 0xF0) << 4, count = (s[i + 1] & 15) + 3u;
    i += 2;
    for (size_t k = 0; k < count && out.size() < whole; ++k) put(window[(from + k) & 4095]);
  }
  return out;
}

// Each gives how long the part is, 0 if it isn't one.
size_t poolAt(const std::vector<uint8_t>& b, size_t o) {
  if (o + 32 > b.size() || be32(&b[o]) != 0x10) return 0;
  size_t last = 0x10;
  for (size_t i = 1; i < 4; ++i) if (const size_t v = be32(&b[o + i * 4])) { if (v <= last || o + v + 4 > b.size()) return 0; last = v; }
  int macros = 0;
  for (size_t p = o + 0x10; p + 8 <= b.size(); ++macros) {
    const uint32_t size = be32(&b[p]);
    if (size == 0xFFFFFFFF) {
      if (!macros) return 0;
      // (The last of its other parts ends it.)
      for (size_t q = o + last; last > 0x10 && q + 4 <= b.size();) {
        const uint32_t more = be32(&b[q]);
        if (more == 0xFFFFFFFF) return q + 4 - o;
        if (more < 8 || more > 0x10000) break;
        q += more;
      }
      return p + 4 - o;
    }
    if (size < 16 || (size & 7) || size > 0x10000 || be16(&b[p + 4]) >= 0x4000) return 0;
    p += size;
  }
  return 0;
}
// (An entry has 32 bytes; 28 on the Nintendo 64, where the recordings carry their own numbers; 24 in its first form.)
size_t directoryAt(const std::vector<uint8_t>& b, size_t o, size_t entry = 32) {
  if (entry < 32) {
    const size_t k = entry - 16;
    uint32_t last = 0;
    int count = 0;
    for (size_t p = o; p + 4 <= b.size(); p += entry, ++count) {
      if (be32(&b[p]) == 0xFFFFFFFF) return count >= 4 ? p + 4 - o : 0;
      if (p + entry > b.size() || be16(&b[p + 2]) || (entry == 28 && be32(&b[p + 8]))) return 0;
      const uint32_t at = be32(&b[p + 4]);
      const int rate = be16(&b[p + k + 2]);
      if ((count ? at <= last : at != 0) || b[p + k] > 127 || b[p + k + 1] || rate < 1000 || rate > 48000 || b[p + k + 4] != 3) return 0;
      last = at;
    }
    return 0;
  }
  int entries = 0;
  uint32_t before = 0;
  for (size_t p = o; p + 4 <= b.size(); p += entry, ++entries) {
    if (be32(&b[p]) == 0xFFFFFFFF) return entries > 0 && (b[o + 16] > 1 || (be32(&b[o + 28]) >= uint32_t(entries) * 32 && be32(&b[o + 28]) < uint32_t(entries) * 128)) ? p + 4 - o : 0;
    if (p + 32 > b.size() || be16(&b[p + 2]) || be32(&b[p + 8])) return 0;
    const uint32_t at = be32(&b[p + 4]);
    const int rate = be16(&b[p + 14]);
    if ((entries ? at <= before : at != 0) || b[p + 12] > 127 || b[p + 13] || rate < 1000 || rate > 48000 || b[p + 16] > 5) return 0;
    before = at;
  }
  return 0;
}
size_t musyxEntry(const std::vector<uint8_t>& directory) { return directoryAt(directory, 0, 28) ? 28 : directoryAt(directory, 0, 24) ? 24 : 32; }
// The Nintendo 64's own form: each group says how long it is and counts from behind its first eight bytes.
size_t oldProjectAt(const std::vector<uint8_t>& b, size_t o) {
  int groups = 0;
  for (size_t p = o; p + 4 <= b.size(); ++groups) {
    const size_t length = be32(&b[p]);
    if (length == 0xFFFFFFFF) return groups > 0 ? p + 4 - o : 0;
    if (length < 48 || p + length > b.size() || (length & 3) || be16(&b[p + 6]) > 1 || (be32(&b[p + 8]) != 0x20 && !be16(&b[p + 6]))) return 0;
    // (The first group is one of sound effects in Rogue Squadron's first printing.)
    if (!groups && be16(&b[p + 6]) && be32(&b[p + 8]) != 0x20 && be32(&b[p + 8]) != 0x18) return 0;
    p += length;
  }
  return 0;
}
size_t projectAt(const std::vector<uint8_t>& b, size_t o) {
  int groups = 0;
  for (size_t p = 0; o + p + 4 <= b.size(); ++groups) {
    const uint32_t end = be32(&b[o + p]);
    if (end == 0xFFFFFFFF) return groups > 0 ? p + 4 : 0;
    if (end < p + 40 || end > (4u << 20) || o + end + 4 > b.size() || be16(&b[o + p + 6]) > 1 || be32(&b[o + p + 8]) != p + 40) return 0;
    for (size_t i = 0; i < 5; ++i) if (const uint32_t v = be32(&b[o + p + 8 + i * 4]); v < p + 40 || v > end) return 0;
    p = end;
  }
  return 0;
}

} // namespace

namespace {
// A head kept elsewhere, then the rest of the file.
class HeadedSource : public Source {
public:
  HeadedSource(std::vector<uint8_t> head, std::shared_ptr<Source> rest) : head_(std::move(head)), rest_(std::move(rest)) {}
  int64_t size() const override { return int64_t(head_.size()) + rest_->size(); }
  bool read(int64_t at, void* into, size_t size) override {
    uint8_t* to = static_cast<uint8_t*>(into);
    if (at < 0 || at + int64_t(size) > this->size()) return false;
    const size_t here = at < int64_t(head_.size()) ? std::min(size, head_.size() - size_t(at)) : 0;
    std::copy_n(head_.begin() + (here ? at : 0), here, to);
    return here == size || rest_->read(at + int64_t(here) - int64_t(head_.size()), to + here, size - here);
  }

private:
  std::vector<uint8_t> head_;
  std::shared_ptr<Source> rest_;
};
} // namespace

MusyxParts musyxLevels(const std::shared_ptr<Source>& pack, const std::function<std::shared_ptr<Source>(int)>& stream, const std::function<std::vector<int16_t>(std::shared_ptr<Source>)>& vorbis) {
  // The head: how long it is, where the banks' table stands (how many, then where each one's row is). A row: where the project, the instruments, the directory
  // and the recordings are and how long each is; the same for the list of long recordings; how many songs, where their list is. That list: where the song is, how
  // long, its group and its number. The list of long recordings: number, its right side's (or 0), where in the bank's own file, how long. Vorbis ones (kind 6 in
  // the directory) have the head of their file there, after its length.
  MusyxParts out;
  uint8_t h[16];
  if (!pack || pack->size() < 0x1000 || !pack->read(0, h, sizeof h) || be32(h) < 64 || be32(h) > 1 << 20 || be32(h) >= uint32_t(pack->size()) || be32(h + 4) >= be32(h) || (be32(h + 8) != 12 && be32(h + 8) != 32)) return out;
  std::vector<uint8_t> head(be32(h));
  if (!pack->read(0, head.data(), head.size())) return out;
  const auto at = [&](size_t p) { return p + 4 <= head.size() ? be32(&head[p]) : 0u; };
  const auto part = [&](size_t row, size_t n, size_t most) {
    std::vector<uint8_t> d(std::min<size_t>(at(row + n * 8 + 4), most));
    if (d.empty() || !pack->read(at(row + n * 8), d.data(), d.size())) d.clear();
    return d;
  };
  const size_t table = at(4), count = at(table);
  for (size_t i = 0; i < count && i < 1000; ++i) {
    const size_t row = at(table + 4 + i * 4), songs = at(row + 40), list = at(row + 44);
    MusyxBank b;
    b.name = "Bank " + std::to_string(i), b.project = part(row, 0, 4 << 20), b.pool = part(row, 1, 4 << 20), b.directory = part(row, 2, 1 << 20), b.shares = true;
    if (!musyxProject(b.project.data(), b.project.size()) || b.pool.size() < 16) continue;
    if (at(row + 28)) b.samples = slice(pack, at(row + 24), at(row + 28));
    const auto longs = part(row, 4, 64 << 10);
    if (longs.size() >= 16) {
      const auto file = stream(int(i));
      for (size_t p = 0; file && p + 12 <= longs.size() && be16(&longs[p]) != 0xFFFF; p += 12) {
        MusyxBank::Stream one{file, be32(&longs[p + 4]), be32(&longs[p + 8])};
        const int id = be16(&longs[p]);
        if (one.size < 16 || one.from + one.size > file->size()) continue;
        const std::vector<uint8_t>& d = b.directory;
        for (size_t o = 0; o + 32 <= d.size() && be32(&d[o]) != 0xFFFFFFFF; o += 32) {
          const size_t numbers = be32(&d[o + 28]);
          if (be16(&d[o]) != id || d[o + 16] != 6 || !numbers || numbers + 0x80 > d.size()) continue;
          const size_t size = be32(&d[numbers]);
          if (size < 0x80 || numbers + 4 + size > d.size() || std::memcmp(&d[numbers + 4], "VID1", 4)) continue;
          for (size_t q = numbers + 4; q + 48 <= numbers + 0x80; q += 4) if (std::memcmp(&d[q], "VAUD", 4) == 0) one.samples = be32(&d[q + 32]);
          if (one.samples <= 0 || one.samples > 48 << 20) continue;
          const auto whole = std::make_shared<HeadedSource>(std::vector<uint8_t>(d.begin() + int64_t(numbers) + 4, d.begin() + int64_t(numbers + 4 + size)), slice(file, one.from, one.size));
          one.other = be16(&longs[p + 2]) ? be16(&longs[p + 2]) : -1, one.both = [whole, vorbis] { return vorbis(whole); };
        }
        b.streams[id] = one;
      }
    }
    for (size_t k = 0; k < songs && k < 1000; ++k) {
      const size_t from = at(list + k * 12), size = at(list + k * 12 + 4);
      MusyxNotes n;
      n.data.resize(std::min<size_t>(size, 1 << 20));
      if (n.data.size() < 0x118 || !pack->read(int64_t(from), n.data.data(), n.data.size()) || !musyxNotes(n.data.data(), n.data.size())) continue;
      n.name = "Song " + std::to_string(out.songs.size() + 1), n.nameless = true, n.from = from, n.bank = int(out.banks.size()), n.group = int(at(list + k * 12 + 8) >> 16), n.setup = int(at(list + k * 12 + 8) & 0xFFFF);
      out.songs.push_back(std::move(n));
    }
    out.banks.push_back(std::move(b));
  }
  return out;
}

MusyxParts musyxParts(const std::vector<uint8_t>& pack, const std::string& named) {
  MusyxParts out;
  const size_t size = pack.size();
  if (size < 64) return out;
  auto text = [&](size_t at) { std::string s; while (at < size && pack[at] && s.size() < 80) s += char(pack[at++]); return s; };
  if (std::memcmp(pack.data(), "FSYS", 4) == 0) {
    // Genius Sonority's archive (Pokemon Colosseum): every file has a name, and most are packed.
    std::map<std::string, MusyxBank> banks;
    const size_t count = be32(&pack[12]), list = be32(&pack[0x40]);
    for (size_t i = 0; i < count && list + i * 4 + 4 <= size; ++i) {
      const size_t e = be32(&pack[list + i * 4]);
      if (e + 40 > size) break;
      const std::string name = text(be32(&pack[e + 36]));
      const size_t cut = name.rfind('_');
      const std::string kind = cut == std::string::npos ? "" : name.substr(cut + 1);
      if (kind != "song" && kind != "proj" && kind != "pool" && kind != "sdir") continue;
      const size_t at = be32(&pack[e + 4]), whole = be32(&pack[e + 8]), stored = be32(&pack[e + 20]);
      if (at + 16 > size) continue;
      std::vector<uint8_t> d;
      if (std::memcmp(&pack[at], "LZSS", 4) == 0) d = unpackLzss(&pack[at + 16], std::min(stored > 16 ? stored - 16 : 0, size - at - 16), be32(&pack[at + 4]));
      else if (at + whole <= size) d.assign(pack.begin() + int64_t(at), pack.begin() + int64_t(at + whole));
      if (kind == "song") { if (musyxNotes(d.data(), d.size())) out.songs.push_back({name.substr(0, cut), std::move(d)}); continue; }
      MusyxBank& b = banks[name.substr(0, cut)];
      b.name = name.substr(0, cut);
      (kind == "proj" ? b.project : kind == "pool" ? b.pool : b.directory) = std::move(d);
    }
    for (auto& [name, b] : banks) if (!b.project.empty() && !b.pool.empty() && !b.directory.empty()) out.banks.push_back(std::move(b));
    return out;
  }
  std::vector<size_t> projects, pools, directories;
  auto rest = [&](size_t at, size_t most) { return std::vector<uint8_t>(pack.begin() + int64_t(at), pack.begin() + int64_t(std::min(size, at + most))); };
  for (size_t o = 0; o + 64 <= size;) {
    const uint32_t v = be32(&pack[o]);
    if (v == 0x18 || v == 0x58 || (v && be32(&pack[o + 8]) == v + 0x100)) {
      // (A song's own places say how long it is: the channel list and the tempo list are its last parts.)
      if (musyxNotes(&pack[o], size - o)) {
        Song song;
        std::vector<uint8_t> d = rest(o, 1 << 20);
        if (readSong(d, song)) {
          const size_t end = std::max<size_t>({be32(&d[4]) + size_t(4), be32(&d[8]) + size_t(64), be32(&d[12])});
          d.resize(std::min(d.size(), end + 4096));
          out.songs.push_back({"", std::move(d), o});
          o += std::max<size_t>(4, (end + 3) & ~size_t(3));
          continue;
        }
      }
    }
    size_t part = v == 0x10 ? poolAt(pack, o) : 0;
    if (part) pools.push_back(o);
    if (!part && v >= 40 && v < (4u << 20) && (part = projectAt(pack, o))) projects.push_back(o);
    if (!part && (v & 0xFFFF) == 0 && (part = directoryAt(pack, o))) directories.push_back(o);
    o += std::max<size_t>(4, (part + 3) & ~size_t(3));
  }
  if (std::getenv("MUSYXDEBUG")) std::fprintf(stderr, "PARTS %s: %zu songs, %zu projects, %zu pools (%zx), %zu directories\n", named.c_str(), out.songs.size(), projects.size(), pools.size(), pools.empty() ? size_t(0) : pools[0], directories.size());
  auto nearest = [](const std::vector<size_t>& list, size_t to) {
    size_t best = list.front();
    for (const size_t v : list) if ((v > to ? v - to : to - v) < (best > to ? best - to : to - best)) best = v;
    return best;
  };
  // Nintendo 64: project, pool, directory and recordings one behind the other, the songs somewhere after them.
  for (const size_t pool : pools) {
    size_t at = pool + poolAt(pack, pool), first = pool;
    for (size_t k = 0; k < 8 && at + 64 < size; ++k, at += 4) if (const size_t length = directoryAt(pack, at, 28)) {
      // (Its groups each say how long they are; the last ends where the pool begins, give or take the padding.)
      for (bool more = true; more;) {
        more = false;
        for (size_t o = first >= 48 ? first - 48 : 0; o + 0x10000 > first && o >= 4; o -= 4) {
          const size_t end = o + be32(&pack[o]);
          if (be32(&pack[o + 8]) != 0x20 || be16(&pack[o + 6]) > 1 || end > first || end + (first == pool ? 16 : 0) < first) continue;
          first = o, more = true;
          break;
        }
      }
      if (first == pool) break;
      MusyxBank b;
      b.name = named;
      b.project = rest(first, pool - first), b.pool = rest(pool, at - pool), b.directory = rest(at, length);
      b.from = first;
      b.at = int64_t((at + length + 15) & ~size_t(15));
      out.banks.push_back(std::move(b));
      break;
    }
  }
  for (const size_t p : projects) {
    if (pools.empty() || directories.empty()) break;
    MusyxBank b;
    b.name = named;
    b.project = rest(p, 4 << 20), b.pool = rest(nearest(pools, p), 8 << 20), b.directory = rest(nearest(directories, p), 1 << 20);
    out.banks.push_back(std::move(b));
  }
  for (size_t i = 0; i < out.songs.size(); ++i) out.songs[i].name = out.songs.size() == 1 ? named : "Song " + std::to_string(i + 1), out.songs[i].nameless = true;
  return out;
}

// Hudson's sound file (Mario Party 4, "GSND"): pairs of place and size; the third pair tells of the groups (32 bytes each: number, ., where its parts are and how
// long, where its recordings are and how long), the fourth of the songs (16 each: the project's number, the song's number, where and how long), the sixth holds the
// groups' parts (each: where the instruments, the project, the directory and the songs are), the seventh the recordings.
MusyxParts musyxHudson(const std::shared_ptr<Source>& file) {
  MusyxParts out;
  uint8_t h[0x50];
  const int64_t size = file->size();
  if (!file->read(0, h, sizeof h)) return out;
  auto part = [&](int64_t at, int64_t long_) {
    std::vector<uint8_t> d;
    if (at < 0x60 || long_ < 16 || long_ > (4 << 20) || at + long_ > size) return d;
    d.resize(size_t(long_));
    if (!file->read(at, d.data(), d.size())) d.clear();
    return d;
  };
  const std::vector<uint8_t> groups = part(be32(h + 0x20), be32(h + 0x24)), songs = part(be32(h + 0x28), be32(h + 0x2C));
  const int64_t data = be32(h + 0x38), recordings = be32(h + 0x40);
  std::map<int, std::pair<int, size_t>> banks;  // the project's number -> which bank, where its group's songs begin
  std::vector<int64_t> starts;
  if (songs.empty()) return out;
  for (size_t o = 0; o + 32 <= groups.size(); o += 32) {
    const std::vector<uint8_t> g = part(data + be32(&groups[o + 4]), be32(&groups[o + 8]));
    if (g.size() < 0x40) continue;
    const size_t pool = be32(&g[0]), project = be32(&g[4]), directory = be32(&g[8]), notes = be32(&g[12]);
    if (pool < 16 || project <= pool || directory <= project || notes <= directory || notes > g.size()) continue;
    MusyxBank b;
    b.name = "group " + std::to_string(o / 32);
    b.pool.assign(g.begin() + ptrdiff_t(pool), g.begin() + ptrdiff_t(project)), b.project.assign(g.begin() + ptrdiff_t(project), g.begin() + ptrdiff_t(directory)), b.directory.assign(g.begin() + ptrdiff_t(directory), g.begin() + ptrdiff_t(notes));
    const int64_t from = recordings + be32(&groups[o + 12]), long_ = be32(&groups[o + 16]);
    if (!musyxProject(b.project.data(), b.project.size()) || be16(&b.project[6]) != 0 || from + long_ > size) continue;
    b.samples = slice(file, from, std::min(size - from, long_ + 64));
    banks.emplace(be16(&b.project[4]), std::make_pair(int(out.banks.size()), size_t(o)));
    starts.push_back(data + be32(&groups[o + 4]) + int64_t(notes));
    out.banks.push_back(std::move(b));
  }
  for (size_t o = 0; o + 16 <= songs.size(); o += 16) {
    const auto it = banks.find(be16(&songs[o]));
    if (it == banks.end()) continue;
    MusyxNotes n;
    n.data = part(starts[size_t(it->second.first)] + be32(&songs[o + 4]), be32(&songs[o + 8]));
    if (!musyxNotes(n.data.data(), n.data.size())) continue;
    n.name = "Song " + std::to_string(o / 16 + 1), n.nameless = true, n.bank = it->second.first, n.setup = be16(&songs[o + 2]);
    out.songs.push_back(std::move(n));
  }
  return out;
}

// Resident Evil: eight pairs, where a part is and how long: the instruments, the project, the directory, nothing, a song, the recordings. Resident Evil 3: how long the
// instruments, the project and the directory are, then these, then the recordings. Its project has no songs but a list of sound effects (16 pairs
// of numbers; an effect's second number is what it plays), and the music is an effect that starts two recordings, left and right, waits and begins again.
// Tales of Symphonia: a 4, then four pairs, place and size: the project, the instruments, the directory, the recordings; the songs are files of their own (only the
// bank comes back, and only when its project is for songs).
MusyxParts musyxOwn(const std::shared_ptr<Source>& file, const std::string& named) {
  MusyxParts out;
  uint8_t h[64];
  if (!file || file->size() < 0x400 || !file->read(0, h, sizeof h)) return out;
  if (std::memcmp(h, "GSND", 4) == 0) return musyxHudson(file);
  const int64_t size = file->size();
  auto part = [&](int64_t at, int64_t long_) {
    std::vector<uint8_t> d;
    if (at < 12 || long_ < 16 || long_ > (4 << 20) || at + long_ > size) return d;
    d.resize(size_t(long_));
    if (!file->read(at, d.data(), d.size())) d.clear();
    return d;
  };
  MusyxBank b;
  b.name = named;
  int64_t recordings = 0;
  MusyxNotes song;
  song.name = named, song.nameless = true;
  if (be32(h) == 4 && be32(h + 4) == 0x40 && be32(h + 12) >= 0x40 + be32(h + 8) && be32(h + 20) >= be32(h + 12) + be32(h + 16) && be32(h + 28) >= be32(h + 20) + be32(h + 24) && int64_t(be32(h + 28)) + be32(h + 32) <= size) {
    b.project = part(be32(h + 4), be32(h + 8)), b.pool = part(be32(h + 12), be32(h + 16)), b.directory = part(be32(h + 20), be32(h + 24)), recordings = be32(h + 28);
    if (b.project.empty() || be16(&b.project[6]) != 0) return out;
  } else if (be32(h) == 0x40 && be32(h + 8) > 0x40 && be32(h + 16) > be32(h + 8) && be32(h + 32) >= be32(h + 16) && be32(h + 40) >= be32(h + 32) && int64_t(be32(h + 40)) + be32(h + 44) <= size) {
    b.pool = part(0x40, be32(h + 4)), b.project = part(be32(h + 8), be32(h + 12)), b.directory = part(be32(h + 16), be32(h + 20)), song.data = part(be32(h + 32), be32(h + 36)), recordings = be32(h + 40);
  } else if (be32(h + 12) == 16 && be32(h) > 0x20 && be32(h) < 0x10000 && be32(h + 4) >= 48 && be32(h + 4) < 0x10000 && be32(h + 8) >= 0x48 && be32(h + 8) < 0x10000) {
    const int64_t project = 12 + int64_t(be32(h)), directory = project + be32(h + 4);
    recordings = directory + be32(h + 8);
    b.pool = part(12, be32(h)), b.project = part(project, be32(h + 4)), b.directory = part(directory, be32(h + 8));
  } else return out;
  if (b.pool.empty() || b.directory.empty() || !musyxProject(b.project.data(), b.project.size()) || recordings + musyxExtent(b.directory) > size + 64) return out;
  b.samples = slice(file, recordings, size - recordings);
  out.banks.push_back(b);
  if (!song.data.empty()) {
    if (musyxNotes(song.data.data(), song.data.size())) out.songs.push_back(std::move(song));
    return out;
  }
  const std::vector<uint8_t>& p = out.banks[0].project;
  if (be16(&p[6]) != 1 || be32(h) == 4) return out;
  const size_t list = be32(&p[28]);
  if (list + 4 > p.size()) return out;
  out.banks[0].effects = true;
  std::set<int> seen;
  for (size_t i = 0, o = list + 4; i < be16(&p[list]) && o + 10 <= p.size(); ++i, o += 10) {
    const int object = be16(&p[o + 2]);
    if (!seen.insert(object).second) continue;
    MusyxNotes n;
    n.name = named, n.nameless = true, n.effect = object;
    out.songs.push_back(std::move(n));
  }
  return out;
}

char musyxPart(const std::vector<uint8_t>& b) {
  if (b.size() < 64) return 0;
  if (be32(&b[0]) == 0x10) return poolAt(b, 0) ? 'i' : 0;
  if (projectAt(b, 0) || oldProjectAt(b, 0)) return 'p';
  return directoryAt(b, 0, 28) || directoryAt(b, 0, 24) ? 'd' : 0;
}

int64_t musyxRecordingsAt(const std::vector<uint8_t>& directory, const std::vector<uint8_t>& image, size_t from) {
  // Each block of a recording names one of eight predictors, twice: the only place where all of them do is the right one.
  const size_t entry = musyxEntry(directory), k = entry == 24 ? 8 : 12;
  const int64_t extent = musyxExtent(directory);
  if (entry == 32 || extent <= 0 || extent > int64_t(image.size())) return -1;
  std::vector<std::pair<size_t, size_t>> parts;
  for (size_t o = 0; o + entry <= directory.size() && be32(&directory[o]) != 0xFFFFFFFF; o += entry)
    parts.emplace_back(be32(&directory[o + 4]) + size_t(256), (be32(&directory[o + k + 4]) & 0xFFFFFF) / 64);
  size_t blocks = 0;
  for (const auto& p : parts) blocks += p.second;
  if (blocks < 40) return -1;
  auto fits = [&](size_t base) {
    for (const auto& [at, count] : parts) for (size_t j = 0; j < std::min<size_t>(count, 40); ++j)
      if ((image[base + at + j * 40 + 8] | image[base + at + j * 40 + 24]) & 0x80) return false;
    return true;
  };
  const size_t last = image.size() - size_t(extent);
  from = std::min((from + 1) & ~size_t(1), last & ~size_t(1));
  for (size_t p = from; p <= last; p += 2) if (fits(p)) return int64_t(p);
  for (size_t p = 0; p < from; p += 2) if (fits(p)) return int64_t(p);
  return -1;
}

std::shared_ptr<MusyxArchive> openMusyx(std::vector<MusyxBank> banks, std::vector<MusyxNotes> songs) {
  auto a = std::make_shared<MusyxArchive>();
  std::vector<int> banked;
  for (const MusyxBank& b : banks) {
    auto one = std::make_unique<Bank>();
    const bool good = readBank(b, *one);
    banked.push_back(good ? int(a->banks.size()) : -1);
    if (good) a->banks.push_back(std::move(one));
  }
  if (a->banks.empty()) return nullptr;
  if (banks[0].shares) for (size_t i = 0; i < a->banks.size(); ++i) for (size_t k = 0; k < a->banks.size(); ++k) {
    Bank& to = *a->banks[i];
    const Bank& other = *a->banks[k];
    if (i == k) continue;
    to.macros.insert(other.macros.begin(), other.macros.end()), to.tables.insert(other.tables.begin(), other.tables.end());
    to.maps.insert(other.maps.begin(), other.maps.end()), to.layers.insert(other.layers.begin(), other.layers.end());
    for (const auto& [id, s] : other.samples) if (Sample there = s; s.home < 0) there.home = int(k), to.samples.emplace(id, there);
  }
  struct Place { Uses uses; int number = -1, order = 0, wanted = -1; bool exact = false; };
  std::vector<Place> places;
  std::vector<bool> unsure;
  std::map<int, int> surest;  // bank -> songs that are certainly its
  int order = -1, certain = 0, early = 0, late = 0;
  for (const MusyxNotes& n : songs) {
    Song song;
    song.name = n.name;
    if (n.effect >= 0) {
      // (Its own program of a group made up here, held for ever; 156.25 beats a minute make a tick a thousandth of a second.)
      Bank& b = *a->banks[0];
      int64_t from = -1, to = 0;
      if (!effectTimes(b, n.effect, from, to) || to < 10000) continue;
      bool part = false;  // (started by another one)
      for (const auto& [id, macro] : b.macros) for (const Command& c : macro) part = part || (id != n.effect && c[0] == 0x08 && u16(c, 2) == n.effect);
      if (part) continue;
      Group g;
      g.programs[0] = n.effect;
      Setup s;
      for (auto& channel : s.channels) channel = {0, 127, 64, 0, 0};
      g.setups.push_back(s);
      song.bank = 0, song.group = int(b.groups.size()), song.setup = 0;
      b.groups.push_back(std::move(g));
      NoteTrack t;
      Event note;
      note.a = 60, note.b = 127, note.value = 1 << 30;
      t.events.push_back(note);
      t.end = uint32_t(to), t.loopTo = from;
      song.tracks.push_back(std::move(t));
      song.tempo.push_back({0, 156.25});
      song.print = uint64_t(n.effect) + 1;
      a->songs.push_back(std::move(song)), unsure.push_back(false), places.push_back({});
      continue;
    }
    bool earlier = false;
    const bool good = readSong(n.data, song, &earlier);
    if (good) ++(earlier ? early : late);
    ++order;
    if (!good) continue;
    Place place{usesOf(song), -1, order, n.setup};
    for (size_t i = 0; !n.nameless && i < n.name.size(); ++i) if (std::isdigit(uint8_t(n.name[i])) && (!i || !std::isdigit(uint8_t(n.name[i - 1])))) place.number = std::atoi(n.name.c_str() + i);
    double best = 0, plain = 0, related = 0;
    std::map<int, double> serve;
    for (size_t i = 0; i < a->banks.size(); ++i) {
      if (n.bank >= 0 && size_t(n.bank) < banked.size() && banked[size_t(n.bank)] != int(i)) continue;
      const Bank& b = *a->banks[i];
      const double name = shares(b.name, n.name), folder = !n.folder.empty() && b.name.compare(0, n.folder.size(), n.folder) == 0 ? 0.05 : 0;
      for (size_t g = 0; g < b.groups.size(); ++g)
        for (size_t s = 0; s < b.groups[g].setups.size(); ++s) {
          const double share = fits(place.uses, b.groups[g], b.groups[g].setups[s]);
          const double all = share + 0.2 * agrees(place.uses, b.groups[g].setups[s]) + (name >= 0.6 ? 0.2 * name : 0) + folder;
          serve[int(i)] = std::max(serve[int(i)], share);
          if (all > best) best = all, plain = share, related = std::max(name >= 0.6 ? name : 0, folder), song.bank = int(i), song.group = int(g), song.setup = int(s);
        }
    }
    if (n.group >= 0 && n.bank >= 0) {
      const int home = size_t(n.bank) < banked.size() ? banked[size_t(n.bank)] : -1;
      song.bank = -1;
      if (home >= 0) for (size_t g = 0; g < a->banks[size_t(home)]->groups.size(); ++g) {
        const Group& group = a->banks[size_t(home)]->groups[g];
        for (size_t s = 0; group.id == n.group && s < group.setups.size(); ++s) if (group.setups[s].song == n.setup) song.bank = home, song.group = int(g), song.setup = int(s);
      }
      plain = song.bank < 0 ? 0 : 1, place.exact = true;
    }
    if (std::getenv("MUSYXDEBUG"))
      std::fprintf(stderr, "%s: tracks %zu, fit %.2f %.2f, bank %d group %d setup %d, %s\n", song.name.c_str(), song.tracks.size(), plain, best, song.bank, song.group, song.setup, song.bank < 0 ? "" : a->banks[size_t(song.bank)]->name.c_str());
    if (plain < 0.5) continue;
    // (Several banks would do and nothing says which: with the wrong one it would only be noise.)
    int others = 0;
    for (const auto& [i, share] : serve) others += i != song.bank && share >= plain - 0.02;
    const bool sure = !others || related > 0 || n.nameless;
    if (sure) ++surest[song.bank], ++certain;
    unsure.push_back(!sure);
    a->songs.push_back(std::move(song));
    places.push_back(std::move(place));
  }
  if (std::getenv("MUSYXDEBUG")) std::fprintf(stderr, "FORM %d earlier, %d later\n", early, late);
  // (With songs of the earlier form the wait's mark for thousandths of a second isn't reliably set, though they are meant:
  // Rogue Squadron's later printing has the same instruments with all the marks.)
  if (early > late) for (auto& b : a->banks) if (b->old) for (auto& [id, macro] : b->macros) for (Command& c : macro) if (c[0] == 0x04) c[5] = 1;
  // (Unless nearly all the others are of that bank: then these are too. Pokemon Colosseum's four without an instrument of their own.)
  for (size_t i = unsure.size(); i-- > 0;) {
    if (!unsure[i] || (certain >= 10 && surest[a->songs[i].bank] * 10 >= certain * 9)) continue;
    if (std::getenv("MUSYXDEBUG")) std::fprintf(stderr, "UNSURE %s\n", a->songs[i].name.c_str());
    a->songs.erase(a->songs.begin() + ptrdiff_t(i)), places.erase(places.begin() + ptrdiff_t(i));
  }
  // Which of a bank's setups is a song's: the one with the number in its name or with its place in the list, or one beside
  // that. Whichever of these rules serves the bank's songs nearly as well as the best choice for each does, is it.
  for (size_t b = 0; b < a->banks.size(); ++b) {
    const Bank& bank = *a->banks[b];
    std::map<int, std::pair<int, int>> ids;  // song number -> group, setup
    for (size_t g = 0; g < bank.groups.size(); ++g) for (size_t s = 0; s < bank.groups[g].setups.size(); ++s) ids.emplace(bank.groups[g].setups[s].song, std::make_pair(int(g), int(s)));
    auto worth = [&](const Place& p, int group, int setup) {
      const Group& g = bank.groups[size_t(group)];
      return fits(p.uses, g, g.setups[size_t(setup)]) + agrees(p.uses, g.setups[size_t(setup)]);
    };
    auto choice = [&](const Place& p, int rule) {
      const int from = rule < 3 ? p.order : p.number, id = p.wanted >= 0 ? p.wanted : from < 0 ? -1 : from + (rule % 3 == 1 ? -1 : rule % 3 == 2);
      const auto it = ids.find(id);
      return id >= 0 && it != ids.end() ? it->second : std::make_pair(-1, -1);
    };
    double most = 0, sums[6] = {};
    for (size_t i = 0; i < a->songs.size(); ++i) {
      if (a->songs[i].bank != int(b) || places[i].exact) continue;
      most += worth(places[i], a->songs[i].group, a->songs[i].setup);
      for (int rule = 0; rule < 6; ++rule) if (const auto c = choice(places[i], rule); c.first >= 0) sums[rule] += worth(places[i], c.first, c.second) * (rule % 3 ? 1 : 1.01);
    }
    const int rule = int(std::max_element(sums, sums + 6) - sums);
    if (std::getenv("MUSYXDEBUG") && most > 0) std::fprintf(stderr, "RULE %s%+d for %s: %.1f of %.1f\n", rule < 3 ? "place" : "number", rule % 3 == 1 ? -1 : int(rule % 3 == 2), bank.name.c_str(), sums[rule], most);
    if (sums[rule] < most * 0.88) continue;
    for (size_t i = 0; i < a->songs.size(); ++i) {
      if (a->songs[i].bank != int(b) || places[i].exact) continue;
      const auto c = choice(places[i], rule);
      if (c.first < 0 || fits(places[i].uses, bank.groups[size_t(c.first)], bank.groups[size_t(c.first)].setups[size_t(c.second)]) < 0.5) continue;
      a->songs[i].group = c.first, a->songs[i].setup = c.second;
    }
  }
  return a->songs.empty() ? nullptr : a;
}

std::vector<MusyxSong> musyxSongs(MusyxArchive& archive) {
  std::vector<MusyxSong> out;
  for (size_t i = 0; i < archive.songs.size(); ++i) out.push_back({int(i), archive.songs[i].name, archive.songs[i].print});
  return out;
}
uint64_t musyxPrint(const std::vector<uint8_t>& notes) {
  Song song;
  return readSong(notes, song) ? song.print : 0;
}

struct MusyxPlayer::State {
  std::shared_ptr<MusyxArchive> archive;
  const Song* song = nullptr;
  Bank* bank = nullptr;
  const Group* group = nullptr;
  const Setup* setup = nullptr;
  bool measuring = false;

  struct Channel { int program = 0; std::array<uint8_t, 128> control{}; double bend = 0; };
  struct Place { size_t next = 0; double shift = 0; bool ended = false; };
  struct Ramp { double from = 1, to = 1, left = 0, whole = 0; const std::vector<uint8_t>* curve = nullptr; };
  struct Voice {
    bool alive = false, off = false, held = false;  // held: by the pedal, its key let go
    int channel = 0, track = 0, note = 0, velocity = 127, pan = 64, group = 0;
    double keyLeft = 0;  // ticks until its key goes up; < 0: up
    uint64_t age = 0;
    // The sound program
    const std::vector<Command>* macro = nullptr;
    size_t step = 0;
    std::vector<std::pair<const std::vector<Command>*, size_t>> back;
    bool waits = false, forever = false, waitsKey = false, waitsSample = false;
    double wait = 0;  // ms
    int rounds = -1;
    int trapKeyMacro = -1, trapKeyStep = 0, trapEndMacro = -1, trapEndStep = 0;
    std::array<int, 32> vars{};
    // The recording
    std::shared_ptr<std::vector<int16_t>> data;
    double at = 0, rate = 32000;
    int key = 60;
    uint32_t loopFrom = 0, loopEnd = 0;
    bool playing = false, ended = false;
    // Loudness and pitch
    double cents = 6000, volume = 1;
    Ramp ramp;
    Envelope shape;
    int phase = 0;  // 0 none, 1 rising, 2 falling, 3 held, 4 dying
    double level = 1, phaseTime = 0, dyingFrom = 1;
    double vibrato = 0, vibratoPeriod = 0, vibratoTime = 0;
    bool vibratoWheel = false;
    double wheelRange = 0;
    double sweep = 0, sweepAdd = 0, sweepLeft = 0;
    int sweepTimes = 0, sweepCount = 0;
    double glideFrom = 0, glideLeft = 0, glideWhole = 0;
    double bendUp = 2, bendDown = 2;
    double panFrom = 0, panTo = 0, panLeft = 0, panWhole = 0;
    double volumeNow = 0, leftNow = 0, rightNow = 0, leftStep = 0, rightStep = 0, speed = 1;
  };
  std::array<Channel, 16> channels;
  std::vector<Place> places;
  std::vector<Voice> voices;
  double tick = 0, clock = 0;
  size_t tempoAt = 0;
  uint64_t births = 0;
  uint32_t dice = 0x2545F491;
  int64_t produced = 0, stopAt = -1, fadeFrom = -1, fadeSamples = 0;
  bool finished = false;
  int mainTrack = 0;  // the one with the longest round: the tempo follows it
  int version = 1;    // (see musyx.h)
  struct Section { bool used = false; double tick = 0; uint32_t end = 0; int64_t back = -1; };
  std::array<Section, 16> sections{};
  double sectionBeats(const Section& n) const {
    double v = song->tempo.front().second;
    for (const auto& [from, beats] : song->tempo) if (from <= n.tick) v = beats;
    return v;
  }

  int random(int n) { dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5; return n > 0 ? int(dice % uint32_t(n)) : 0; }

  void reset() {
    voices.assign(kVoices, {});
    places.assign(song ? song->tracks.size() : 0, {});
    for (size_t i = 0; i < 16 && setup; ++i) {
      Channel& c = channels[i];
      c = {};
      c.program = setup->channels[i][0];
      c.control[7] = setup->channels[i][1], c.control[10] = setup->channels[i][2], c.control[11] = 127;
      c.control[91] = setup->channels[i][3];
    }
    tick = 0, clock = 0, tempoAt = 0, births = 0, produced = 0, finished = false, dice = 0x2545F491;
    int64_t longest = -1;
    for (size_t i = 0; song && i < song->tracks.size(); ++i) {
      const NoteTrack& t = song->tracks[i];
      if (t.loopTo >= 0 && int64_t(t.end) - t.loopTo > longest) longest = int64_t(t.end) - t.loopTo, mainTrack = int(i);
    }
    // A section goes round when all its tracks have come to their end, back to its own loop point.
    sections = {};
    for (size_t i = 0; song && i < song->tracks.size(); ++i) {
      const NoteTrack& t = song->tracks[i];
      Section& n = sections[size_t(t.section)];
      n.used = true, n.end = std::max(n.end, t.loopTo >= 0 ? t.end : t.events.empty() ? 0 : t.events.back().tick);
      if (t.loopTo >= 0) n.back = song->loopPoints[size_t(t.section)];
    }
    for (Section& n : sections) if (n.back >= int64_t(n.end)) n.back = -1;
  }

  double beatsNow() const {
    if (version >= 2) return sectionBeats(sections[size_t(song->tracks[size_t(mainTrack)].section)]);
    const double local = tick - places[size_t(mainTrack)].shift;
    double v = song->tempo.front().second;
    for (const auto& [from, beats] : song->tempo) if (from <= local) v = beats;
    return v;
  }

  Voice* freeVoice() {
    Voice* oldest = nullptr;
    for (Voice& v : voices) {
      if (!v.alive) return &v;
      if (!oldest || (v.off && !oldest->off) || (v.off == oldest->off && v.age < oldest->age)) oldest = &v;
    }
    return oldest;
  }

  void start(int object, int channel, int track, int note, int velocity, int pan, double length, int depth) {
    if (depth > 4 || note < 0 || note > 127 || object == 0xFFFF) return;
    if ((object & 0xC000) == 0x4000) {
      const auto it = bank->maps.find(object);
      if (it == bank->maps.end() || size_t(note) >= it->second.size()) return;
      const Spread& s = it->second[size_t(note)];
      return start(s.object, channel, track, note + s.transpose, velocity, s.pan < 128 ? pan + s.pan - 64 : pan, length, depth + 1);
    }
    if (object & 0x8000) {
      const auto it = bank->layers.find(object);
      if (it == bank->layers.end()) return;
      for (const Spread& s : it->second)
        if (note >= s.low && note <= s.high) start(s.object, channel, track, note + s.transpose, velocity * s.volume / 127, s.pan < 128 ? pan + s.pan - 64 : pan, length, depth + 1);
      return;
    }
    const auto it = bank->macros.find(object);
    if (it == bank->macros.end()) return;
    Voice& v = *freeVoice();
    v = {};
    v.alive = true, v.channel = channel, v.track = track, v.note = note, v.velocity = velocity, v.pan = std::clamp(pan, 0, 127), v.keyLeft = length, v.age = ++births;
    v.macro = &it->second;
    v.cents = note * 100, v.volume = velocity / 127.0;
    run(v);
  }

  bool jump(Voice& v, int macro, int step) {
    const auto it = bank->macros.find(macro);
    if (it == bank->macros.end()) { v.alive = false; return false; }
    v.macro = &it->second, v.step = size_t(step);
    return true;
  }

  double milliseconds(const Command& c) const { return c[5] ? u16(c, 6) : u16(c, 6) * 60000.0 / (beatsNow() * kTicksPerBeat); }

  int value(const Voice& v, bool control, int which) const { return control ? channels[size_t(v.channel)].control[size_t(which & 127)] : v.vars[size_t(which & 31)]; }

  Envelope envelope(int table, bool later, const Voice& v) const {
    Envelope e;
    const auto it = bank->tables.find(table);
    if (it == bank->tables.end()) return e;
    const std::vector<uint8_t>& t = it->second;
    auto le16 = [&](size_t at) { return at + 2 <= t.size() ? t[at] | t[at + 1] << 8 : 0; };
    auto le32 = [&](size_t at) { return int32_t(uint32_t(le16(at)) | uint32_t(le16(at + 2)) << 16); };
    if (!later) {
      e.attack = le16(0) / 1000.0, e.decay = le16(2) / 1000.0, e.sustain = std::min(1.0, le16(4) / 4096.0), e.release = le16(6) / 1000.0;
    } else {
      auto seconds = [](double cents) { return cents < -1200.0 * 65536 * 20 ? 0.0 : std::min(60.0, std::exp2(cents / (1200.0 * 65536))); };
      e.attack = seconds(double(le32(0)) + v.velocity * double(le32(12)) / 128), e.decay = seconds(double(le32(4)) + v.note * double(le32(16)) / 128);
      if (uint32_t(le32(0)) == 0x80000000u) e.attack = 0;
      if (uint32_t(le32(4)) == 0x80000000u) e.decay = 0;
      e.sustain = std::min(1.0, le16(8) / 4096.0), e.release = le16(10) / 1000.0;
    }
    return e;
  }

  const std::vector<uint8_t>* curve(int table) const {
    const auto it = table == 0xFFFF || !table ? bank->tables.end() : bank->tables.find(table);
    return it != bank->tables.end() && it->second.size() >= 128 ? &it->second : nullptr;
  }
  static double through(const std::vector<uint8_t>* c, double v) {
    v = std::clamp(v, 0.0, 1.0);
    return c ? (*c)[size_t(std::lround(v * 127))] / 127.0 : v;
  }

  // Runs the voice's sound program up to where it has to wait.
  void run(Voice& v) {
    for (int guard = 0; v.alive && guard < 512; ++guard) {
      if (v.waits) {
        const bool over = (!v.forever && v.wait <= 0) || (v.waitsKey && v.off) || (v.waitsSample && (v.ended || !v.playing));
        if (!over) return;
        v.waits = false;
      }
      if (v.step >= v.macro->size()) { v.alive = false; return; }
      const Command& c = (*v.macro)[v.step++];
      switch (c[0]) {
        case 0x00: case 0x01: v.alive = false; return;
        case 0x02: if (v.note >= c[1]) jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x03: if (v.velocity >= c[1]) jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x04: case 0x07: {
          const int long_ = u16(c, 6);
          v.waits = true, v.waitsKey = c[1], v.waitsSample = c[3], v.forever = long_ == 0xFFFF;
          v.wait = c[0] == 7 || c[5] ? long_ : milliseconds(c);
          if (c[2] && !v.forever) v.wait = random(int(v.wait) + 1);
          break;
        }
        case 0x05: {
          if ((c[1] && v.off) || (c[3] && (v.ended || !v.playing))) { v.rounds = -1; break; }
          if (v.rounds < 0) v.rounds = u16(c, 6) == 0xFFFF ? 0x7FFFFFFF : c[2] ? random(u16(c, 6) + 1) : u16(c, 6);
          if (v.rounds > 0) --v.rounds, v.step = size_t(u16(c, 4));
          else v.rounds = -1;
          break;
        }
        case 0x06: jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x08: {
          const int object = u16(c, 2);
          const Voice me = v;  // (the new voice may take any place, this one's not: it lives)
          if (bank->macros.count(object)) start(object, me.channel, me.track, std::clamp(me.note + s8(c[1]), 0, 127), me.velocity, me.pan, me.keyLeft, 3);
          break;
        }
        case 0x0A: if (channels[size_t(v.channel)].control[1] >= c[1]) jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x0B: v.pan = std::clamp(s8(c[3]) + (v.note - s8(c[2])) * s8(c[1]) / 127, 0, 127); break;
        case 0x0C:
          v.shape = envelope(u16(c, 1), c[3] != 0, v);
          if (u16(c, 1) != 0xFFFF) v.phase = 1, v.phaseTime = 0, v.level = v.shape.attack > 0 ? 0 : 1;
          break;
        case 0x0D: v.volume = through(curve(c[3] | c[4] << 8), (c[5] ? v.velocity / 127.0 : v.volume) * s8(c[1]) / 127.0 + s8(c[2]) / 127.0), v.ramp.left = 0; break;
        case 0x0E: v.panFrom = v.pan, v.panTo = std::clamp<double>(s8(c[1]) + s8(c[4]), 0, 127), v.panWhole = v.panLeft = u16(c, 2); if (v.panLeft <= 0) v.pan = std::clamp(s8(c[1]), 0, 127); break;
        case 0x0F: case 0x14: {
          const double to = std::clamp(v.volume * s8(c[1]) / 127.0 + s8(c[2]) / 127.0, 0.0, 1.0), whole = milliseconds(c);
          v.ramp = {c[0] == 0x14 ? 0.0 : v.volume, to, whole, whole, curve(c[3] | c[4] << 8)};
          if (whole <= 0) v.volume = to; else if (c[0] == 0x14) v.volume = 0;
          break;
        }
        case 0x10: {
          const int id = u16(c, 1);
          const auto it = bank->samples.find(id);
          if (it == bank->samples.end()) { v.playing = false, v.ended = true; break; }
          v.data = archive->sound(*bank, id);
          uint32_t from = uint32_t(u16(c, 4)) | uint32_t(u16(c, 6)) << 16;
          if (c[3] == 1) from = uint32_t(uint64_t(from) * uint32_t(127 - v.velocity) / 127);
          else if (c[3] == 2) from = uint32_t(uint64_t(from) * uint32_t(v.velocity) / 127);
          v.at = std::min<uint32_t>(from, it->second.count ? it->second.count - 1 : 0), v.rate = it->second.rate, v.key = it->second.key;
          v.loopFrom = it->second.loopFrom, v.loopEnd = it->second.loopLength > 1 ? std::min<uint32_t>(it->second.loopFrom + it->second.loopLength, uint32_t(v.data->size())) : 0;
          v.playing = !v.data->empty(), v.ended = !v.playing;
          break;
        }
        case 0x11: v.playing = false; break;
        case 0x12: release(v); break;
        case 0x13: if (random(256) >= c[1]) jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x16: {
          const auto& k = channels[size_t(v.channel)].control;
          auto seconds = [](int x) { return std::pow(x / 127.0, 3) * 10; };
          v.shape = {seconds(k[c[1] & 127]), seconds(k[c[2] & 127]), k[c[3] & 127] / 127.0, seconds(k[c[4] & 127])};
          v.phase = 1, v.phaseTime = 0, v.level = v.shape.attack > 0 ? 0 : 1;
          break;
        }
        case 0x17: {
          int low = s8(c[1]), high = s8(c[3]);
          if (c[5]) low = v.note - low, high = v.note + high;
          if (high < low) std::swap(low, high);
          v.note = std::clamp(low + random(high - low + 1), 0, 127), v.cents = v.note * 100 + s8(c[2]);
          break;
        }
        case 0x18: case 0x19: case 0x1A: {
          const double old = v.cents;
          if (c[0] == 0x18) v.cents = (c[3] ? v.note * 100 : v.cents) + s8(c[1]) * 100 + s8(c[2]);
          else if (c[0] == 0x19) v.cents = s8(c[1]) * 100 + s8(c[2]);
          else v.cents = v.note * 100 + s8(c[1]) * 100 + s8(c[2]);
          if (u16(c, 6) && u16(c, 6) != 0xFFFF) v.waits = true, v.forever = v.waitsKey = v.waitsSample = false, v.wait = milliseconds(c);
          (void)old;
          break;
        }
        case 0x1C: v.vibrato = s8(c[1]) * 100 + s8(c[2]), v.vibratoWheel = c[3], v.vibratoPeriod = milliseconds(c), v.vibratoTime = 0; break;
        case 0x1D: case 0x1E: v.sweepAdd = s16(c, 2) / 128.0 * 100, v.sweepTimes = s8(c[1]), v.sweepCount = 0, v.sweep = 0, v.sweepLeft = milliseconds(c); break;
        case 0x1F: {
          const double hertz = double(c[1] | c[2] << 8 | c[3] << 16) + u16(c, 4) / 65536.0;
          if (hertz > 0 && v.rate > 0) v.cents = v.key * 100 + 1200 * std::log2(hertz / v.rate);
          break;
        }
        case 0x21: v.volume = std::clamp((c[3] ? v.velocity / 127.0 : v.volume) * s16(c, 1) / 4096.0, 0.0, 1.0); break;
        case 0x22: v.wheelRange = s8(c[1]) * 100 + s8(c[2]); break;
        case 0x24: if (!v.back.empty()) std::tie(v.macro, v.step) = v.back.back(), v.back.pop_back(); break;
        case 0x25: if (v.back.size() < 16) v.back.emplace_back(v.macro, v.step); jump(v, u16(c, 2), u16(c, 4)); break;
        case 0x28: if (c[1] == 0) v.trapKeyMacro = u16(c, 2), v.trapKeyStep = u16(c, 4); else if (c[1] == 1) v.trapEndMacro = u16(c, 2), v.trapEndStep = u16(c, 4); break;
        case 0x29: if (c[1] == 0) v.trapKeyMacro = -1; else if (c[1] == 1) v.trapEndMacro = -1; break;
        case 0x33: v.bendUp = std::abs(s8(c[1])), v.bendDown = std::abs(s8(c[2])); break;
        case 0x59:
          v.group = c[1];
          for (Voice& o : voices) if (&o != &v && o.alive && o.group == v.group && o.channel == v.channel && v.group) { if (c[2]) o.alive = false; else keyUp(o); }
          break;
        case 0x60: case 0x61: case 0x62: case 0x63: {
          const int a = value(v, c[3], c[4]), b = value(v, c[5], c[6]);
          const int r = c[0] == 0x60 ? a + b : c[0] == 0x61 ? a - b : c[0] == 0x62 ? a * b : b ? a / b : 0;
          if (c[1]) channels[size_t(v.channel)].control[c[2] & 127] = uint8_t(std::clamp(r, 0, 127)); else v.vars[c[2] & 31] = r;
          break;
        }
        case 0x64: { const int r = value(v, c[3], c[4]) + s16(c, 5); if (c[1]) channels[size_t(v.channel)].control[c[2] & 127] = uint8_t(std::clamp(r, 0, 127)); else v.vars[c[2] & 31] = r; break; }
        case 0x65: if (c[1]) channels[size_t(v.channel)].control[c[2] & 127] = uint8_t(std::clamp(s16(c, 4), 0, 127)); else v.vars[c[2] & 31] = s16(c, 4); break;
        case 0x70: case 0x71: {
          const int a = value(v, c[1], c[2]), b = value(v, c[3], c[4]);
          const bool yes = c[0] == 0x70 ? a == b : a < b;
          if (yes != (c[5] != 0)) v.step = size_t(u16(c, 6));
          break;
        }
        default: break;
      }
    }
  }

  void release(Voice& v) {
    if (v.phase == 0 || v.phase == 4) { if (!v.phase) v.phase = 4, v.dyingFrom = v.level, v.phaseTime = 0; return; }
    v.phase = 4, v.dyingFrom = v.level, v.phaseTime = 0;
  }
  void keyUp(Voice& v) {
    if (v.off) return;
    if (channels[size_t(v.channel)].control[64] >= 64) { v.held = true; return; }
    v.off = true, v.held = false;
    if (v.trapKeyMacro >= 0) v.waits = false, jump(v, v.trapKeyMacro, v.trapKeyStep), v.trapKeyMacro = -1;
    run(v);
  }

  void play(const Event& e, int track) {
    const int channel = song->tracks[size_t(track)].channel;
    Channel& c = channels[size_t(channel)];
    switch (e.kind) {
      case Event::Program: c.program = e.a; break;
      case Event::Control:
        c.control[e.a] = e.b;
        if (e.a == 64 && e.b < 64) for (Voice& v : voices) if (v.alive && v.held && v.channel == channel) keyUp(v);
        break;
      case Event::Bend: c.bend = std::clamp(e.value / 8191.0, -1.0, 1.0); break;
      case Event::Wheel: c.control[1] = uint8_t(std::clamp(e.value * 128 / 16384, 0, 127)); break;
      case Event::Note: {
        if (measuring || !e.b) break;
        static const bool say = std::getenv("MUSYXNOTES") != nullptr;
        static const char* solo = std::getenv("MUSYXSOLO");
        if (solo && std::atoi(solo) != channel) break;
        if (say) std::fprintf(stderr, "note %.3f %d %d %d %d %.3f\n", double(produced) / kRate, channel, c.program, e.a, e.b, e.value * 60 / (beatsNow() * kTicksPerBeat));
        const auto& list = channel == 9 ? group->drums : group->programs;
        const auto it = list.find(c.program);
        const int key = version < 2 ? e.a : std::clamp(e.a + e.higher, 0, 127), velocity = version < 2 ? e.b : std::clamp(e.b + e.louder, 0, 127);
        if (it != list.end()) start(it->second, channel, track, key, velocity, 64, e.value, 0);
        break;
      }
      case Event::Region: if (version >= 2) c.control[e.a] = e.b; break;
    }
  }

  // One step (1 ms): the notes that are due, then every voice's program, loudness and pitch.
  void advance() {
    const double beats = version < 2 ? beatsNow() : 0, ms = kStep * 1000 / kRate, ticks = beats * kTicksPerBeat / 60 * kStep / kRate;
    bool any = false;
    std::array<double, 16> passed{};
    if (version >= 2) for (size_t k = 0; k < sections.size(); ++k) {
      Section& n = sections[k];
      if (!n.used) continue;
      auto forward = [&] {
        bool more = false;
        for (size_t i = 0; i < places.size(); ++i) {
          const NoteTrack& t = song->tracks[i];
          Place& p = places[i];
          if (size_t(t.section) != k || p.ended) continue;
          while (p.next < t.events.size() && t.events[p.next].tick <= n.tick && (t.loopTo < 0 || t.events[p.next].tick < t.end)) play(t.events[p.next++], int(i));
          if (t.loopTo < 0 && p.next >= t.events.size()) p.ended = true;
          else more = true;
        }
        return more;
      };
      bool more = forward();
      if (n.back >= 0 && n.tick >= n.end) {
        n.tick = double(n.back) + (n.tick - n.end);
        for (size_t i = 0; i < places.size(); ++i) {
          const NoteTrack& t = song->tracks[i];
          if (size_t(t.section) != k || t.loopTo < 0) continue;
          places[i].next = size_t(std::lower_bound(t.events.begin(), t.events.end(), uint32_t(t.loopTo), [](const Event& e, uint32_t at) { return e.tick < at; }) - t.events.begin());
        }
        more = forward();
      }
      any = any || more;
      passed[k] = sectionBeats(n) * kTicksPerBeat / 60 * kStep / kRate;
      n.tick += passed[k];
    }
    else for (size_t i = 0; i < places.size(); ++i) {
      Place& p = places[i];
      const NoteTrack& t = song->tracks[i];
      for (int guard = 0; !p.ended && guard < 8; ++guard) {
        const double local = tick - p.shift;
        while (p.next < t.events.size() && t.events[p.next].tick <= local && (t.loopTo < 0 || t.events[p.next].tick < t.end)) play(t.events[p.next++], int(i));
        if (t.loopTo >= 0 && local >= t.end && int64_t(t.end) > t.loopTo) {
          p.shift += double(int64_t(t.end) - t.loopTo);
          p.next = size_t(std::lower_bound(t.events.begin(), t.events.end(), uint32_t(t.loopTo), [](const Event& e, uint32_t at) { return e.tick < at; }) - t.events.begin());
          continue;
        }
        if (t.loopTo < 0 && p.next >= t.events.size() && local >= t.end) p.ended = true;
        break;
      }
      any = any || !p.ended;
    }
    tick += ticks;
    for (Voice& v : voices) {
      if (!v.alive) continue;
      any = true;
      if (v.keyLeft >= 0) { v.keyLeft -= version < 2 ? ticks : passed[size_t(song->tracks[size_t(v.track)].section)]; if (v.keyLeft < 0) keyUp(v); }
      if (!v.alive) continue;
      if (v.waits && !v.forever) v.wait -= ms;
      if (v.ended && v.trapEndMacro >= 0) v.waits = false, jump(v, v.trapEndMacro, v.trapEndStep), v.trapEndMacro = -1;
      run(v);
      if (!v.alive) continue;
      shapeVoice(v, ms);
    }
    if (!any) finished = true;
  }

  void shapeVoice(Voice& v, double ms) {
    const Channel& c = channels[size_t(v.channel)];
    if (v.ramp.left > 0) {
      v.ramp.left -= ms;
      const double far = v.ramp.whole > 0 ? std::clamp(1 - v.ramp.left / v.ramp.whole, 0.0, 1.0) : 1;
      v.volume = v.ramp.from + (v.ramp.to - v.ramp.from) * (v.ramp.curve ? through(v.ramp.curve, far) : far);
    }
    if (v.panLeft > 0) v.panLeft -= ms, v.pan = int(std::clamp(v.panFrom + (v.panTo - v.panFrom) * (1 - std::max(0.0, v.panLeft) / v.panWhole), 0.0, 127.0));
    v.phaseTime += ms / 1000;
    if (v.phase == 1) {
      v.level = v.shape.attack > 0 ? std::min(1.0, v.phaseTime / v.shape.attack) : 1;
      if (v.level >= 1) v.phase = 2, v.phaseTime = 0;
    } else if (v.phase == 2) {
      const double far = v.shape.decay > 0 ? std::min(1.0, v.phaseTime / v.shape.decay) : 1;
      v.level = 1 + (v.shape.sustain - 1) * far;
      if (far >= 1) v.phase = 3;
    } else if (v.phase == 4) {
      v.level = v.shape.release > 0 ? v.dyingFrom * std::max(0.0, 1 - v.phaseTime / v.shape.release) : 0;
      if (v.level <= 0) { v.alive = false; return; }
    }
    double cents = v.cents + (c.bend >= 0 ? c.bend * v.bendUp : c.bend * v.bendDown) * 100;
    const double wheel = c.control[1] / 127.0;
    if (v.vibratoPeriod > 0) {
      v.vibratoTime += ms;
      cents += std::sin(v.vibratoTime / v.vibratoPeriod * 2 * 3.14159265358979) * (v.vibrato * (v.vibratoWheel ? wheel : 1) + v.wheelRange * wheel);
    }
    if (v.sweepTimes && v.sweepLeft > 0) {
      v.sweep += v.sweepAdd * ms / 1000 * 1;
      if (++v.sweepCount >= std::abs(v.sweepTimes)) v.sweep = 0, v.sweepCount = 0;
      cents += v.sweep;
    }
    v.speed = v.rate / kRate * std::exp2((cents - v.key * 100) / 1200);
    double loud = v.volume * v.level * c.control[7] / 127.0 * c.control[11] / 127.0;
    loud *= loud;
    const double pan = std::clamp((c.control[10] + v.pan - 64) / 127.0, 0.0, 1.0);
    const double left = loud * std::cos(pan * 1.5707963), right = loud * std::sin(pan * 1.5707963);
    v.leftStep = (left - v.leftNow) / kStep, v.rightStep = (right - v.rightNow) / kStep;
  }

  void mix(double& left, double& right) {
    for (Voice& v : voices) {
      if (!v.alive || !v.playing) continue;
      const std::vector<int16_t>& d = *v.data;
      const int64_t size = int64_t(d.size()), i = int64_t(v.at);
      auto get = [&](int64_t k) -> double {
        if (v.loopEnd && k >= int64_t(v.loopEnd)) k = v.loopFrom + (k - v.loopEnd) % std::max<int64_t>(1, int64_t(v.loopEnd) - v.loopFrom);
        return k >= 0 && k < size ? d[size_t(k)] : 0;
      };
      const double f = v.at - double(i), a = get(i - 1), b = get(i), e = get(i + 1), g = get(i + 2);
      const double x = b + 0.5 * f * (e - a + f * (2 * a - 5 * b + 4 * e - g + f * (3 * (b - e) + g - a)));
      v.leftNow += v.leftStep, v.rightNow += v.rightStep;
      left += x * v.leftNow, right += x * v.rightNow;
      v.at += v.speed;
      if (v.loopEnd) { if (v.at >= v.loopEnd) v.at = v.loopFrom + std::fmod(v.at - v.loopEnd, std::max(1.0, double(v.loopEnd - v.loopFrom))); }
      else if (v.at >= double(size)) v.playing = false, v.ended = true;
    }
  }
};

MusyxPlayer::MusyxPlayer(std::shared_ptr<MusyxArchive> archive, int index, int loops, double fadeSeconds, int version) : state_(std::make_unique<State>()) {
  state_->version = version;
  State& s = *state_;
  s.archive = std::move(archive);
  if (!s.archive || index < 0 || size_t(index) >= s.archive->songs.size()) return;
  s.song = &s.archive->songs[size_t(index)];
  s.bank = s.archive->banks[size_t(s.song->bank)].get();
  s.group = &s.bank->groups[size_t(s.song->group)];
  s.setup = &s.group->setups[size_t(s.song->setup)];
  s.reset();
  if (loops <= 0) return;
  int64_t length = 0, from = 0, to = 0;
  measure(length, from, to);
  if (to > from && from >= 0) s.fadeSamples = int64_t(fadeSeconds * kRate), s.fadeFrom = to + (to - from) * (loops - 1), s.stopAt = s.fadeFrom + s.fadeSamples;
  else s.stopAt = length > 0 ? length : -1;
}
MusyxPlayer::~MusyxPlayer() = default;
bool MusyxPlayer::ok() const { return state_->song != nullptr; }
int64_t MusyxPlayer::position() const { return state_->produced; }

void MusyxPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.song) return;
  if (sample < s.produced) s.reset();
  std::vector<int16_t> scratch(4096 * 2);
  while (s.produced < sample) if (render(scratch.data(), int(std::min<int64_t>(4096, sample - s.produced))) <= 0) break;
}

// From the notes alone: the longest round of any track is the song's.
void MusyxPlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) {
  const State& s = *state_;
  length = loopStart = loopEnd = -1;
  if (!s.song) return;
  auto samplesAt = [&](double tick) {
    double time = 0;
    const auto& t = s.song->tempo;
    for (size_t i = 0; i < t.size(); ++i) {
      const double from = t[i].first, to = i + 1 < t.size() ? std::min<double>(tick, t[i + 1].first) : tick;
      if (to > from) time += (to - from) * 60 / (t[i].second * kTicksPerBeat);
    }
    return int64_t(time * kRate);
  };
  int64_t from = -1, to = -1, last = 0;
  if (s.version >= 2) for (const auto& n : s.sections) if (n.back >= 0 && int64_t(n.end) - n.back > to - from) from = n.back, to = n.end;
  for (const NoteTrack& t : s.song->tracks) {
    if (s.version < 2 && t.loopTo >= 0 && int64_t(t.end) - t.loopTo > to - from) from = t.loopTo, to = t.end;
    for (const Event& e : t.events) last = std::max<int64_t>(last, int64_t(e.tick) + (e.kind == Event::Note ? e.value : 0));
  }
  if (to > from && from >= 0) loopStart = samplesAt(double(from)), length = loopEnd = samplesAt(double(to));
  else length = samplesAt(double(last)) + 2 * kRate;
  if (s.bank->streams.empty()) return;
  // (Rebel Strike's songs are one note that starts a long recording, then an empty stretch that goes round for ever. What is heard is up to the instrument: it
  // plays its recordings to their ends one after another and may begin again with one of them.)
  if (loopEnd >= 0) {
    for (const NoteTrack& t : s.song->tracks) for (const Event& e : t.events) if (e.kind == Event::Note && int64_t(e.tick) >= from && int64_t(e.tick) < to) return;
    loopStart = loopEnd = -1, length = samplesAt(double(last));
  }
  const auto isLong = [&](int id) { return std::any_of(s.bank->streams.begin(), s.bank->streams.end(), [&](const auto& x) { return x.first == id || (x.second.other >= 0 && x.second.other == id); }); };
  const std::function<void(int, int64_t&, int64_t&, int)> walk = [&](int number, int64_t& start, int64_t& end, int depth) {
    std::map<std::pair<int, size_t>, int64_t> seen;
    int64_t time = 0, playing = 0, others = 0;
    size_t step = 0;
    start = end = -1;
    for (int guard = 0; guard < 2000; ++guard) {
      const auto macro = s.bank->macros.find(number);
      if (macro == s.bank->macros.end() || step >= macro->second.size()) break;
      if (const auto [it, fresh] = seen.emplace(std::make_pair(number, step), time); !fresh) {
        end = std::max(time, others);
        if (time > it->second) start = it->second, end = time;
        return;
      }
      const Command& c = macro->second[step++];
      if (c[0] <= 1) break;
      if (c[0] == 0x10) {
        const auto sample = isLong(u16(c, 1)) ? s.bank->samples.find(u16(c, 1)) : s.bank->samples.end();
        playing = sample != s.bank->samples.end() ? int64_t(double(sample->second.count) * kRate / sample->second.rate) : 0;
      } else if ((c[0] == 0x04 || c[0] == 0x07) && c[3] && u16(c, 6) == 0xFFFF) {
        time += playing, playing = 0;
      } else if (c[0] == 0x04 || c[0] == 0x07) {
        if (u16(c, 6) != 0xFFFF) time += int64_t((c[0] == 7 || c[5] ? double(u16(c, 6)) : s.milliseconds(c)) * kRate / 1000);
      } else if (c[0] == 0x08 && depth < 4) {
        int64_t its = -1, until = -1;
        walk(u16(c, 2), its, until, depth + 1);
        others = std::max(others, time + until);
      } else if (c[0] == 0x06) {
        number = u16(c, 2), step = size_t(u16(c, 4));
      }
    }
    end = std::max(time + playing, others);
  };
  // (A short note may start a long recording that plays on to its end.)
  for (const NoteTrack& t : s.song->tracks) {
    int program = s.setup->channels[size_t(t.channel)][0];
    for (const Event& e : t.events) {
      if (e.kind == Event::Program) program = e.a;
      if (e.kind != Event::Note) continue;
      const auto it = (t.channel == 9 ? s.group->drums : s.group->programs).find(program);
      std::vector<int> objects;
      if (it != (t.channel == 9 ? s.group->drums : s.group->programs).end()) objects.push_back(it->second);
      for (size_t i = 0; i < objects.size() && i < 64; ++i) {
        if (const auto l = s.bank->layers.find(objects[i]); l != s.bank->layers.end()) for (const Spread& p : l->second) if (e.a >= p.low && e.a <= p.high) objects.push_back(p.object);
        if (const auto k = s.bank->maps.find(objects[i]); k != s.bank->maps.end() && e.a < k->second.size()) objects.push_back(k->second[e.a].object);
        if (!s.bank->macros.count(objects[i])) continue;
        int64_t start = -1, end = -1;
        walk(objects[i], start, end, 0);
        const int64_t here = samplesAt(double(e.tick));
        length = std::max(length, here + end);
        if (start >= 0 && here + end > loopEnd) loopStart = here + start, loopEnd = here + end;
      }
    }
  }
}

int MusyxPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.song) return 0;
  int written = 0;
  while (written < frames) {
    if (s.stopAt >= 0 && s.produced >= s.stopAt) break;
    if (s.finished && s.stopAt < 0) break;
    if (s.clock <= 0) s.advance(), s.clock += kStep;
    s.clock -= 1;
    double left = 0, right = 0;
    s.mix(left, right);
    double gain = 0.6;
    if (s.fadeFrom >= 0 && s.produced > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced - s.fadeFrom) / double(s.fadeSamples));
    stereo[written * 2] = int16_t(std::clamp(left * gain, -32768.0, 32767.0));
    stereo[written * 2 + 1] = int16_t(std::clamp(right * gain, -32768.0, 32767.0));
    ++s.produced, ++written;
  }
  return written;
}

} // namespace gamemusic
