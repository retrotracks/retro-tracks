#include "n64_music.h"
#include "diet.h"
#include "musyx.h"
#include "xm.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <unordered_map>

namespace gamemusic {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMostTracks = 32;

int16_t s16(const uint8_t* p) { return int16_t(p[0] << 8 | p[1]); }
uint16_t u16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

// One sample: nine bytes hold sixteen values (VADPCM), or plain 16-bit values.
struct Wave {
  uint32_t at = 0, length = 0;
  bool plain = false, loops = false;
  uint32_t loopStart = 0, loopEnd = 0;
  int order = 2, predictors = 0;
  std::vector<int16_t> book;
  std::vector<int16_t> pcm;  // filled when a song needs it
};

struct Sound {
  int32_t attack = 0, decay = 0, release = 0;  // millionths of a second; decay -1: holds its first level
  int attackLevel = 127, decayLevel = 127;
  int velocityMin = 0, velocityMax = 127, keyMin = 0, keyMax = 127, keyBase = 60, detune = 0;
  int pan = 64, volume = 127, wave = -1;
};

struct Instrument {
  int volume = 127, pan = 64, bendRange = 200;
  std::vector<int> sounds;
};

struct Bank {
  size_t where = 0;
  int place = 0;  // its number in that file
  int rate = 22050;
  int percussion = -1;
  std::vector<Instrument> instruments;
  std::vector<Sound> sounds;
  std::vector<Wave> waves;
  size_t samplesAt = 0;
};

struct Event {
  enum Kind : uint8_t { Note, Control, Program, Bend, Tempo, Jump, End };
  uint32_t tick = 0;
  Kind kind = End;
  uint8_t channel = 0, a = 0, b = 0;
  uint32_t value = 0;  // a note's length, a tempo, where a jump goes
  uint32_t round = 0;  // a jump: how long its loop is. (The first event after the loop's start may come late: a rest.)
  uint8_t count = 0, left = 0;  // a jump's turns; left 255: for ever
};

struct Sequence {
  size_t where = 0;
  int division = 480;
  int bank = -1;
  int noteCount = 0;
  int volume = 127;
  int list = 0;  // songs of one list mostly share a bank
  // Hudson's lists name each song's bank: its number, and in some the file and where its samples start.
  size_t bankFile = 0, samplesAt = 0;
  int bankPlace = -1;
  std::vector<std::vector<Event>> tracks;
};

// The console's echo: taps on one delay line, each {input, output, feedback, feedforward, gain, low pass}.
struct Tap {
  int input, output;
  float back, forward, gain, pass;
};
struct EchoShape {
  bool own = false;  // the game's settings, not one of Nintendo's ready-made rooms
  int length = 0;
  std::vector<Tap> taps;
};

// --- Reading the notes: Nintendo's compact MIDI ---

class CompactTrack {
public:
  CompactTrack(const uint8_t* data, size_t size, size_t start) : d_(data), size_(size), p_(start) {}

  // False when this is not a track of notes at all.
  bool read(std::vector<Event>& out, int& notes) {
    uint32_t tick = 0;
    int status = 0;
    struct Place { size_t at; uint32_t event, tick; };
    std::vector<Place> places;  // where each event starts (its rest first), and when that is: for the loops
    while (true) {
      if (broken_ || p_ > size_ || out.size() > 400000) return false;
      if (left_ == 0) places.push_back({p_, uint32_t(out.size()), tick});
      tick += length();
      int c = byte();
      if (broken_ || tick > 60000000) return false;
      Event e;
      e.tick = tick;
      if (c == 0xFF) {
        const int what = byte();
        if (what == 0x51) {
          e.kind = Event::Tempo;
          e.value = uint32_t(byte()) << 16;
          e.value |= uint32_t(byte()) << 8;
          e.value |= uint32_t(byte());
          if (e.value == 0) continue;
        } else if (what == 0x2F) {
          e.kind = Event::End;
          out.push_back(e);
          return !broken_;
        } else if (what == 0x2E) {
          byte(), byte();
          continue;
        } else if (what == 0x2D) {
          if (left_ || p_ + 6 > size_) return false;
          e.kind = Event::Jump;
          e.count = d_[p_];
          e.left = d_[p_ + 1];
          const uint32_t back = be32(d_ + p_ + 2);
          p_ += 6;
          if (back > p_) return false;
          const size_t target = p_ - back;
          auto at = std::lower_bound(places.begin(), places.end(), target, [](const Place& x, size_t to) { return x.at < to; });
          if (at == places.end()) return false;
          e.value = at->event, e.round = tick - at->tick;
        } else {
          return false;
        }
        out.push_back(e);
        // Nothing after an endless loop is ever reached, and some songs have old scraps there.
        if (e.kind == Event::Jump && e.left == 255) return true;
        continue;
      }
      int first;
      if (c >= 0x80) status = c, first = byte();
      else first = c;
      e.channel = uint8_t(status & 15);
      e.a = uint8_t(first & 127);
      switch (status >> 4) {
        case 9:
          e.kind = Event::Note;
          e.b = uint8_t(byte() & 127);
          e.value = length();
          ++notes;
          break;
        case 11:
          e.kind = Event::Control;
          e.b = uint8_t(byte() & 127);
          break;
        case 12: e.kind = Event::Program; break;
        case 14:
          e.kind = Event::Bend;
          e.value = uint32_t(byte() & 127) << 7 | uint32_t(first & 127);
          break;
        case 8: case 10: byte(); continue;
        case 13: continue;
        default: return false;
      }
      out.push_back(e);
    }
  }

private:
  // A byte of the track; FE points back at bytes that were there before.
  int byte() {
    if (left_) {
      --left_;
      if (back_ >= size_) return broken_ = true, 0;
      return d_[back_++];
    }
    if (p_ >= size_) return broken_ = true, 0;
    const int c = d_[p_++];
    if (c != 0xFE) return c;
    if (p_ >= size_) return broken_ = true, 0;
    if (d_[p_] == 0xFE) return ++p_, 0xFE;
    if (p_ + 3 > size_) return broken_ = true, 0;
    const size_t distance = size_t(d_[p_]) << 8 | d_[p_ + 1];
    left_ = d_[p_ + 2];
    p_ += 3;
    if (distance + 4 > p_ || left_ == 0) return broken_ = true, 0;
    back_ = p_ - 4 - distance;
    --left_;
    return d_[back_++];
  }
  uint32_t length() {
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
      const int c = byte();
      v = v << 7 | uint32_t(c & 127);
      if (c < 128) return v;
    }
    broken_ = true;
    return 0;
  }

  const uint8_t* d_;
  size_t size_, p_, back_ = 0, left_ = 0;
  bool broken_ = false;
};

// `head`: where the list of track places starts; `data`: everything up to the end of the song.
bool readCompact(const uint8_t* data, size_t size, size_t head, int count, int division, Sequence& out) {
  if (division < 24 || division > 4096 || head + size_t(count) * 4 > size) return false;
  out.division = division;
  bool any = false;
  for (int i = 0; i < count; ++i) {
    const uint32_t at = be32(data + head + size_t(i) * 4);
    out.tracks.emplace_back();
    if (at == 0) continue;
    if (at < head + size_t(count) * 4 || at >= size) return false;
    if (!CompactTrack(data, size, at).read(out.tracks.back(), out.noteCount)) return false;
    any = true;
  }
  return any;
}

// An ordinary MIDI file.
bool readMidi(const uint8_t* d, size_t size, Sequence& out) {
  if (size < 22 || std::memcmp(d, "MThd", 4) || be32(d + 4) != 6) return false;
  const int count = u16(d + 10);
  out.division = u16(d + 12);
  if (count < 1 || count > kMostTracks || out.division < 24 || out.division > 4096) return false;
  size_t p = 14;
  for (int i = 0; i < count; ++i) {
    if (p + 8 > size || std::memcmp(d + p, "MTrk", 4)) return false;
    size_t end = p + 8 + be32(d + p + 4);
    p += 8;
    if (end > size) end = size;
    std::vector<Event> track;
    std::map<int, size_t> open;
    uint32_t tick = 0;
    int status = 0;
    auto length = [&] {
      uint32_t v = 0;
      for (int k = 0; k < 4 && p < end; ++k) {
        const int c = d[p++];
        v = v << 7 | uint32_t(c & 127);
        if (c < 128) break;
      }
      return v;
    };
    bool over = false;
    while (p < end && !over) {
      tick += length();
      if (p >= end) break;
      if (d[p] >= 0x80) status = d[p++];
      Event e;
      e.tick = tick;
      e.channel = uint8_t(status & 15);
      if (status == 0xFF) {
        if (p >= end) break;
        const int what = d[p++];
        const uint32_t n = length();
        if (p + n > end) break;
        if (what == 0x51 && n == 3) e.kind = Event::Tempo, e.value = uint32_t(d[p]) << 16 | uint32_t(d[p + 1]) << 8 | d[p + 2], track.push_back(e);
        over = what == 0x2F;
        p += n;
        continue;
      }
      if (status == 0xF0 || status == 0xF7) {
        const uint32_t n = length();
        p += n;
        continue;
      }
      const int kind = status >> 4;
      const size_t need = kind == 12 || kind == 13 ? 1 : 2;
      if (kind < 8 || kind > 14 || p + need > end) return false;
      e.a = d[p] & 127;
      e.b = need > 1 ? d[p + 1] & 127 : 0;
      p += need;
      const int key = e.channel << 8 | e.a;
      if (kind == 8 || kind == 9) {
        if (auto on = open.find(key); on != open.end()) track[on->second].value = tick - track[on->second].tick, open.erase(on);
        if (kind == 9 && e.b) e.kind = Event::Note, open[key] = track.size(), track.push_back(e), ++out.noteCount;
      } else if (kind == 11) {
        e.kind = Event::Control, track.push_back(e);
      } else if (kind == 12) {
        e.kind = Event::Program, track.push_back(e);
      } else if (kind == 14) {
        e.kind = Event::Bend, e.value = uint32_t(e.b) << 7 | e.a, track.push_back(e);
      }
    }
    Event last;
    last.tick = tick;
    track.push_back(last);
    p = end;
    out.tracks.push_back(std::move(track));
  }
  return true;
}

} // namespace

struct H2oArchive;
std::shared_ptr<H2oArchive> openH2o(const std::vector<uint8_t>& image);
const std::vector<int>& h2oNumbers(const H2oArchive& archive);
std::vector<std::pair<size_t, size_t>> h2oParts(const H2oArchive& archive);

struct N64Rom {
  uint64_t print = 0;
  std::vector<uint8_t> image;  // the cartridge, its bytes in the console's own order
  std::vector<Bank> banks;
  std::vector<Sequence> sequences;
  std::vector<N64Song> songs;
  std::vector<N64Stream> streams;
  EchoShape echo;
  std::string way, found;  // how its music is kept, and where (n64Found)
  std::map<int, size_t> wanted;  // what the database says of it: which sample set each song has, by the song's number
  bool hal = false;  // HAL's player: controls 22 and 25 are the echo and a second volume, and an instrument leaves its channel's volume alone
  bool trackChannels = false;  // each track has its own volume, instrument and so on (Banjo-Tooie's 32)
  bool konami = false;  // Konami's songs: an instrument's volume and place are in its sounds
  bool steep = false;  // the older standard library: a level moves by the same share every moment, not by the same amount (steepFades)
  bool libmus = false;  // the developer kit's music library: a new instrument leaves volume and place alone, control 25 is a second volume
  std::mutex decoding;
  std::shared_ptr<MusyxArchive> musyx;  // Factor 5's songs (musyx.h), instead of all of the above
  std::shared_ptr<H2oArchive> h2o;  // H2O's songs (n64_h2o.inc), likewise
  std::vector<std::shared_ptr<XmSong>> xms;  // FastTracker 2's songs, each packed whole (Top Gear Rally), likewise
  std::vector<std::pair<size_t, size_t>> musyxParts;  // the parts of the cartridge these three need
  // For keeping (readers/keep.cpp): the parts of the cartridge the songs need, [from, to); worked out when first asked.
  std::vector<std::pair<size_t, size_t>> parts;
  bool partsKnown = false;
  // Packed files that were unpacked behind the cartridge's own bytes: where and how long there, and from where to where
  // they lie packed.
  struct Unpacked { size_t at, size, from, to; };
  std::vector<Unpacked> unpacked;
  std::string packing;
  // Where something lies in the cartridge, packed or not.
  size_t source(size_t at) const {
    for (const Unpacked& u : unpacked) if (at >= u.at && at < u.at + u.size) return u.from;
    return at;
  }

  size_t size() const { return image.size(); }
  const uint8_t* at(size_t where) const { return image.data() + where; }

  void decode(const Bank& bank, Wave& w) {
    if (!w.pcm.empty()) return;
    const size_t start = bank.samplesAt + w.at;
    if (start >= size()) return;
    // (Half a minute of sound at the console's best: more is a damaged list.)
    const size_t bytes = std::min({size_t(w.length), size() - start, size_t(4) << 20});
    const uint8_t* d = at(start);
    if (w.plain) {
      w.pcm.resize(bytes / 2);
      for (size_t i = 0; i < w.pcm.size(); ++i) w.pcm[i] = int16_t(s16(d + i * 2));
      return;
    }
    const int order = w.order;
    std::vector<int32_t> state(size_t(order), 0);  // the last values, oldest first
    w.pcm.reserve(bytes / 9 * 16);
    for (size_t f = 0; f + 9 <= bytes; f += 9) {
      const int shift = d[f] >> 4;
      int predictor = d[f] & 15;
      if (predictor >= w.predictors) predictor = 0;
      const int16_t* book = w.book.data() + size_t(predictor * order * 8);
      for (int half = 0; half < 2; ++half) {
        int32_t in[8], out[8];
        for (int j = 0; j < 8; ++j) {
          const uint8_t b = d[f + 1 + size_t(half * 4 + j / 2)];
          int v = j & 1 ? b & 15 : b >> 4;
          in[j] = (v > 7 ? v - 16 : v) * (1 << shift);
        }
        for (int j = 0; j < 8; ++j) {
          int64_t sum = int64_t(in[j]) << 11;
          for (int k = 0; k < order; ++k) sum += int64_t(book[k * 8 + j]) * state[size_t(k)];
          for (int k = 0; k < j; ++k) sum += int64_t(book[(order - 1) * 8 + j - 1 - k]) * in[k];
          out[j] = int32_t(std::clamp<int64_t>(sum >> 11, -32768, 32767));
        }
        for (int k = 0; k < order; ++k) state[size_t(k)] = out[8 - order + k];
        for (int j = 0; j < 8; ++j) w.pcm.push_back(int16_t(out[j]));
      }
    }
  }
};

namespace {

// --- Reading the standard instrument bank ---

// A bank file whose places were already turned into addresses in the console's memory (Acclaim's games): which address its
// start has, or 0. Where the bank's own record lies is found by its rate and by its instruments, all inside the file.
uint32_t linkedAt(const uint8_t* b, size_t size) {
  if (size < 0x60 || b[0] != 'B' || b[1] != '1' || b[2] || b[3] != 1) return 0;
  const uint32_t bank = be32(b + 4);
  size = std::min<size_t>(size, 4u << 20);
  if (bank < 0x1000 || (bank & 3)) return 0;
  for (size_t at = 8; at + 16 <= size && at <= bank; at += 4) {
    const uint32_t rate = be32(b + at + 4);
    const int count = u16(b + at);
    if (rate < 8000 || rate > 48000 || count < 1 || count > 1024 || b[at + 3] || at + 12 + size_t(count) * 4 > size) continue;
    const uint32_t base = bank - uint32_t(at);
    if (base < 0x100) continue;
    int fit = 0;
    bool wrong = false;
    for (int i = -1; i < count && !wrong; ++i) {
      const uint32_t o = be32(b + at + 12 + size_t(i) * 4);
      if (!o) continue;
      if (o < base || o - base + 20 > size) { wrong = true; break; }
      const uint8_t* in = b + (o - base);
      const int sounds = u16(in + 14);
      if (!sounds) continue;
      if (sounds > 512 || o - base + 16 + size_t(sounds) * 4 > size) { wrong = true; break; }
      const uint32_t first = be32(in + 16);
      if (first < base || first - base + 16 > size) { wrong = true; break; }
      ++fit;
    }
    if (!wrong && fit) return base;
  }
  return 0;
}

// (apart: the bank's file lies packed in the cartridge; this is what comes out of it. base: see linkedAt.)
bool readBank(const N64Rom& rom, size_t file, size_t bankAt, Bank& bank, const std::vector<uint8_t>* apart = nullptr, uint32_t base = 0) {
  const size_t size = apart ? apart->size() : rom.size();
  auto room = [&](uint32_t offset, size_t need) { return offset && offset % 2 == 0 && file + offset + need <= size && offset < (16u << 20); };
  const uint8_t* b = apart ? apart->data() + file : rom.at(file);
  auto place = [&](const uint8_t* p) { const uint32_t v = be32(p); return v > base ? v - base : 0; };
  if (!room(uint32_t(bankAt), 12)) return false;
  const int count = s16(b + bankAt);
  bank.where = file;
  bank.rate = int(be32(b + bankAt + 4));
  if (count < 1 || count > 1024 || bank.rate < 4000 || bank.rate > 48000) return false;
  const uint32_t drums = place(b + bankAt + 8);
  std::map<uint32_t, int> sounds, waves;

  auto waveOf = [&](uint32_t o) {
    if (auto known = waves.find(o); known != waves.end()) return known->second;
    if (!room(o, 20)) return -1;
    Wave w;
    const uint8_t* p = b + o;
    w.at = be32(p);
    w.length = be32(p + 4);
    w.plain = p[8] == 1;
    if (w.length == 0 || w.length > (16u << 20) || w.at > rom.size() || p[8] > 1) return waves[o] = -1;
    const uint32_t loop = place(p + 12), book = place(p + 16);
    if (loop && !room(loop, 12)) return waves[o] = -1;
    if (loop) {
      w.loopStart = be32(b + loop), w.loopEnd = be32(b + loop + 4);
      w.loops = be32(b + loop + 8) != 0 && w.loopEnd > w.loopStart;
    }
    if (!w.plain) {
      if (!room(book, 8)) return waves[o] = -1;
      w.order = int(be32(b + book)), w.predictors = int(be32(b + book + 4));
      if (w.order < 1 || w.order > 8 || w.predictors < 1 || w.predictors > 16 || !room(book, 8 + size_t(w.order * w.predictors * 16))) return waves[o] = -1;
      for (int i = 0; i < w.order * w.predictors * 8; ++i) w.book.push_back(s16(b + book + 8 + i * 2));
    }
    bank.waves.push_back(std::move(w));
    return waves[o] = int(bank.waves.size()) - 1;
  };
  auto soundOf = [&](uint32_t o) {
    if (auto known = sounds.find(o); known != sounds.end()) return known->second;
    if (!room(o, 15)) return -1;
    const uint32_t envelope = place(b + o), keys = place(b + o + 4), wave = place(b + o + 8);
    if (!room(envelope, 14) || !room(keys, 6)) return sounds[o] = -1;
    Sound s;
    s.pan = b[o + 12], s.volume = b[o + 13];
    const uint8_t* e = b + envelope;
    s.attack = int32_t(be32(e)), s.decay = int32_t(be32(e + 4)), s.release = int32_t(be32(e + 8)), s.attackLevel = e[12], s.decayLevel = e[13];
    const uint8_t* k = b + keys;
    s.velocityMin = k[0], s.velocityMax = k[1], s.keyMin = k[2], s.keyMax = k[3], s.keyBase = k[4], s.detune = int8_t(k[5]);
    s.wave = waveOf(wave);
    if (s.wave < 0) return sounds[o] = -1;
    bank.sounds.push_back(s);
    return sounds[o] = int(bank.sounds.size()) - 1;
  };
  auto instrumentOf = [&](uint32_t o) {
    Instrument in;
    if (!room(o, 16)) return in;
    const uint8_t* p = b + o;
    in.volume = p[0], in.pan = p[1], in.bendRange = s16(p + 12);
    const int n = s16(p + 14);
    if (n < 0 || n > 512 || !room(o, 16 + size_t(n) * 4)) return in;
    for (int i = 0; i < n; ++i)
      if (const int s = soundOf(place(p + 16 + i * 4)); s >= 0) in.sounds.push_back(s);
    return in;
  };

  if (!room(uint32_t(bankAt), 12 + size_t(count) * 4)) return false;
  for (int i = 0; i < count; ++i) bank.instruments.push_back(instrumentOf(place(b + bankAt + 12 + i * 4)));
  if (drums) bank.percussion = int(bank.instruments.size()), bank.instruments.push_back(instrumentOf(drums));
  return !bank.sounds.empty();
}

// The bank says where each sample lies from the start of the samples, but not where that start is. Every ninth byte of a
// sample names a predictor of its own short list: only one start fits them all.
bool findSamples(const N64Rom& rom, Bank& bank, const std::set<size_t>& known, bool thorough) {
  struct Check {
    uint32_t at;
    uint8_t predictors;
  };
  std::vector<const Wave*> packed;
  for (const Wave& w : bank.waves)
    if (!w.plain && w.length >= 27) packed.push_back(&w);
  if (packed.empty()) return false;
  std::sort(packed.begin(), packed.end(), [](const Wave* a, const Wave* b) { return a->length > b->length; });
  std::vector<Check> quick;
  for (size_t i = 0; i < packed.size() && i < 24; ++i) {
    const uint32_t frames = packed[i]->length / 9;
    for (uint32_t f : {frames / 2, frames / 3, frames - 1, 0u, frames * 3 / 4}) quick.push_back({packed[i]->at + f * 9, uint8_t(packed[i]->predictors)});
  }
  std::stable_sort(quick.begin(), quick.end(), [](const Check& a, const Check& b) { return a.predictors < b.predictors; });
  uint32_t last = 0;
  for (const Wave& w : bank.waves) last = std::max(last, w.at + std::min(w.length, 9u));
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  if (last >= size) return false;

  size_t best = 0;
  double bestScore = 0;
  auto look = [&](size_t base) {
    int bare = 0, looked = 0;
    for (const Check& c : quick) {
      const size_t p = base + c.at;
      if (p + 9 > size || (d[p] & 15) >= c.predictors || (d[p] >> 4) > 12) return;
      // (Stretches of nothing fit every sample.)
      bare += !(d[p + 1] | d[p + 3] | d[p + 5] | d[p + 7]);
      if (++looked == 6 && bare > 3) return;
    }
    size_t good = 0, all = 0, filled = 0;
    for (const Wave* w : packed) {
      for (uint32_t f = 0, n = std::min(w->length / 9, 400u); f < n; ++f) {
        const size_t p = base + w->at + f * 9;
        if (p + 9 > size) break;
        ++all;
        good += (d[p] & 15) < w->predictors && (d[p] >> 4) <= 12;
        filled += d[p + 2] || d[p + 4] || d[p + 6] || d[p + 8];
      }
    }
    if (!all || filled * 2 < all) return;
    const double score = double(good) / double(all);
    if (score > bestScore) bestScore = score, best = base;
  };
  for (size_t base : known)
    if (base + last < size) look(base);
  for (size_t base = 0x1000; base + last < size && bestScore < 0.9999; base += 16) look(base);
  if (bestScore < 0.98 && thorough)
    for (size_t base = 0x1002; base + last < size && bestScore < 0.9999; base += 2) look(base);
  if (bestScore < 0.98) return false;
  bank.samplesAt = best;
  return true;
}

const Sound* soundFor(const Bank& bank, int program, int key, int velocity) {
  if (program < 0 || size_t(program) >= bank.instruments.size()) return nullptr;
  for (int i : bank.instruments[size_t(program)].sounds) {
    const Sound& s = bank.sounds[size_t(i)];
    if (key >= s.keyMin && key <= s.keyMax && velocity >= s.velocityMin && velocity <= s.velocityMax) return &s;
  }
  return nullptr;
}

// How many of a song's notes a bank has an instrument for.
int playable(const Bank& bank, const Sequence& q) {
  std::array<int, 16> program{};
  if (bank.percussion >= 0) program[9] = bank.percussion;
  // Tracks keep to a channel each, so reading them one after the other is close enough here.
  int found = 0;
  for (const auto& track : q.tracks) {
    for (const Event& e : track) {
      if (e.kind == Event::Program) program[e.channel] = e.a;
      else if (e.kind == Event::Note && soundFor(bank, program[e.channel], e.a, e.b)) ++found;
    }
  }
  return found;
}

// The echo a game sets up itself, if its settings lie open in the cartridge; else Nintendo's "big room", the usual choice.
// {taps, length, then for each tap: input, output, feedback, feedforward, gain, two for a chorus, low pass}
bool echoIn(const uint8_t* d, size_t from, size_t end, EchoShape& found) {
  for (size_t o = from; o + 8 + 2 * 32 <= end; o += 4) {
    if (d[o] | d[o + 1] | d[o + 2] | d[o + 4] | d[o + 5] || d[o + 3] < 2 || d[o + 3] > 16) continue;
    const int taps = d[o + 3], length = int(be32(d + o + 4));
    if (length < 400 || length > 0x8000 || length % 8 || o + 8 + size_t(taps) * 32 > end) continue;
    EchoShape shape;
    shape.length = length, shape.own = true;
    bool fits = true, sounds = false;
    for (int i = 0; i < taps && fits; ++i) {
      const uint8_t* p = d + o + 8 + i * 32;
      int v[8];
      for (int k = 0; k < 8; ++k) v[k] = int(be32(p + k * 4));
      fits = v[0] >= 0 && v[1] > v[0] && v[1] <= length && v[0] % 8 == 0 && v[1] % 8 == 0 && v[5] >= 0 && v[5] <= 0x2000 && v[6] >= 0 && v[7] >= 0 && v[7] < 0x8000;
      for (int k = 2; k < 5; ++k) fits = fits && v[k] >= -32768 && v[k] <= 32767;
      sounds |= v[4] > 1000;
      shape.taps.push_back({v[0], v[1], float(v[2]) / 32768, float(v[3]) / 32768, float(v[4]) / 32768, float(v[7]) / 32768});
    }
    if (!fits || !sounds) continue;
    // Nintendo's two ready-made rooms are in every game, used or not.
    if (length == 4000 && (shape.taps[0].output == 2160 || shape.taps[0].output == 2640) && shape.taps[1].back < 0.2f) continue;
    found = std::move(shape);
    return true;
  }
  return false;
}

// The library's own room, for games that set none.
const EchoShape kUsualEcho{false, 4000, {{0, 2640, 0.3f, -0.3f, 0, 0}, {880, 2160, 0.1f, -0.1f, 0.5f, 0}, {2640, 3640, 0.1f, -0.1f, 0.5f, 0}, {0, 3760, 0.244f, 0, 0, 0.625f}}};

EchoShape echoOf(const N64Rom& rom) {
  EchoShape shape;
  if (echoIn(rom.at(0), 0x1000, std::min<size_t>(rom.size(), 8u << 20), shape)) return shape;
  return kUsualEcho;
}

// A raw deflate stream: up to `most` bytes of what it holds (fewer when it ends sooner); empty if it is broken.
std::vector<uint8_t> inflated(const uint8_t* from, size_t available, size_t most) {
  z_stream z{};
  if (inflateInit2(&z, -15) != Z_OK) return {};
  std::vector<uint8_t> out(std::min<size_t>(most, 0x10000));
  z.next_in = const_cast<uint8_t*>(from);
  z.avail_in = uInt(std::min<size_t>(available, 4u << 20));
  int status;
  do {
    if (z.total_out == out.size()) {
      if (out.size() >= most) break;
      out.resize(std::min(most, out.size() * 2));
    }
    z.next_out = out.data() + z.total_out;
    z.avail_out = uInt(out.size() - z.total_out);
    status = inflate(&z, Z_NO_FLUSH);
  } while (status == Z_OK);
  const bool whole = status == Z_STREAM_END || z.total_out == most;
  out.resize(z.total_out);
  inflateEnd(&z);
  return whole ? out : std::vector<uint8_t>{};
}

// Does a song in Nintendo's compact MIDI start here: the places of its sixteen tracks, the first right behind them?
bool compactHead(const std::vector<uint8_t>& s) {
  if (s.size() < 0x48 || be32(s.data() + 64) < 24 || be32(s.data() + 64) > 4096) return false;
  uint32_t first = 0, before = 0;
  for (int i = 0; i < 16; ++i) {
    const uint32_t at = be32(s.data() + i * 4);
    if (!at) continue;
    if (!first) first = at;
    if (first != 0x44 || at <= before || at >= (1u << 20)) return false;
    before = at;
  }
  return first != 0;
}

// Atari Games' racers (Rush 2, San Francisco Rush, California Speed) keep their MIDI files packed: a byte of eight
// flags, lowest first (1: a byte as it is; 0: two bytes, the low nibble of the first a length less two and the rest a
// place in a window of 4 KB whose first byte written is its second). Unpacked until the file's last track ends.
std::vector<uint8_t> packedMidi(const uint8_t* d, size_t available) {
  std::vector<uint8_t> out;
  std::array<uint8_t, 4096> ring{};
  size_t r = 1, p = 0, need = 0;
  auto complete = [&] {
    if (out.size() < 14) return false;
    if (!need) {
      if (std::memcmp(out.data(), "MThd", 4) || be32(out.data() + 4) != 6) return true;  // (not a MIDI file: stop)
      need = 14;
    }
    for (int i = 0, n = u16(out.data() + 10); i < n; ++i) {
      if (out.size() < need + 8) return false;
      if (std::memcmp(out.data() + need, "MTrk", 4)) return true;
      need += 8 + be32(out.data() + need + 4);
      if (out.size() < need) return false;
    }
    return true;
  };
  while (p < available && out.size() < (1u << 20) && !complete()) {
    const uint8_t flags = d[p++];
    for (int bit = 0; bit < 8 && p < available; ++bit) {
      if (flags & (1 << bit)) {
        out.push_back(ring[r] = d[p++]), r = (r + 1) & 4095;
        continue;
      }
      if (p + 2 > available) break;
      const size_t from = d[p + 1] | size_t(d[p] & 0xF0) << 4, n = size_t(d[p] & 0x0F) + 2;
      p += 2;
      for (size_t k = 0; k < n; ++k) out.push_back(ring[r] = ring[(from + k) & 4095]), r = (r + 1) & 4095;
    }
  }
  if (!need || out.size() < need) return {};
  out.resize(need);
  return out;
}

// --- Konami's songs (Castlevania, Goemon, Hybrid Heaven, International Superstar Soccer, Power Pro Baseball…) ---
// Each song is packed on its own with Konami's LZ (copies from up to 1 KB back, runs of a byte, runs of zeros) behind a
// word giving its packed size, at a 16-byte boundary. Unpacked, it starts with the places of its tracks; each track ends
// with 0xFF. 48 ticks a beat. The instruments are Nintendo's standard banks: a song picks among one file's banks.

bool konamiUnpack(const uint8_t* d, size_t size, size_t o, std::vector<uint8_t>& out) {
  out.clear();
  if (o + 8 > size) return false;
  const uint32_t head = be32(d + o), ways = head >> 28;
  size_t p = o + 4;
  auto section = [&](uint32_t length) {
    if (length < 5 || p + length - 4 > size) return false;
    const size_t end = p + length - 4;
    while (p < end) {
      const int i = d[p++];
      if (i < 0x80) {
        if (p >= end) return false;
        const size_t back = size_t(((i << 8) | d[p++]) & 0x3FF);
        if (back == 0 || back > out.size()) return false;
        for (int j = 0; j < (i >> 2) + 2; ++j) out.push_back(out[out.size() - back]);
      } else if (i < 0xA0) {
        const size_t n = size_t(i & 0x1F);
        if (p + n > end) return false;
        out.insert(out.end(), d + p, d + p + n), p += n;
      } else if (i < 0xE0) {
        if (p >= end) return false;
        out.insert(out.end(), size_t((i & 0x1F) + 2), d[p++]);
      } else if (i < 0xFF) {
        out.insert(out.end(), size_t((i & 0x1F) + 2), uint8_t(0));
      } else {
        if (p >= end) return false;
        out.insert(out.end(), size_t(d[p++]) + 2, uint8_t(0));
      }
      if (out.size() > 0x40000) return false;
    }
    return true;
  };
  if (!ways) return section(head & 0xFFFFFFF);
  for (uint32_t w = 0; w <= ways; ++w) {
    if (p + 4 > size) return false;
    const uint32_t length = be32(d + p) & 0xFFFFFFF;
    p += 4;
    if (!section(length)) return false;
  }
  return true;
}

// How many tracks an unpacked song has (0: not a song): a table of their places, each track but the first right after
// the 0xFF that ends the one before.
int konamiTracks(const std::vector<uint8_t>& b) {
  if (b.size() < 8 || b.back() != 0xFF) return 0;
  const size_t first = u16(b.data());
  if (first < 2 || first % 2 || first > 64 || first >= b.size()) return 0;
  int n = 1;
  size_t before = first;
  for (size_t x = 1; x < first / 2; ++x, ++n) {
    const size_t at = u16(b.data() + x * 2);
    if (at <= before || at >= b.size() || b[at - 1] != 0xFF) break;
    before = at;
  }
  return n;
}

struct KonamiTrack {
  std::vector<Event> events;
  uint32_t end = 0;
  int64_t loopFrom = -1;
  bool broken = false;
};

// What a note plays: a bank of the file (by its number there), and an instrument of it, or 1000 + a drum.
using KonamiProgram = std::pair<int, int>;

#include "n64_konami.inc"

// up: added to a note's number when the driver's own tables are missing (right for its most used sample alone).
KonamiTrack konamiTrack(const std::vector<uint8_t>& b, size_t start, int channel, bool tempo, std::map<KonamiProgram, int>& programs, int& notes, int up) {
  KonamiTrack t;
  static const int8_t kArgs[48] = {
    // D0 D1 D2 D3 D4 D5 D6 D7 D8 D9 DA DB DC DD DE DF
       1, 2, 1, 2, 3, 1, 2, 2, 1, 1, 2, -1, -1, 1, 2, 1,
    // E0 E1 E2 E3 E4 E5 E6 E7 E8 E9 EA EB EC ED EE EF
       1, 3, 1, 3, 3, 3, 1, 0, 3, 0, 3, 0, 0, 0, 0, 1,
    // F0 F1 F2 F3 F4 F5 F6 F7 F8 F9 FA FB FC FD FE FF
       1, 1, 1, 2, -1, -1, -1, -1, -1, -1, 1, 2, -1, -1, -1, -1};
  const size_t size = b.size();
  uint32_t tick = 0;
  int duration = 0, gate = 0, instrument = 0, bank = 0, transpose = 0, program = -1;
  size_t loopAt = 0, loopEnd = 0, innerAt = 0, innerEnd = 0, masterAt = 0, voltaAt = 0, voltaEnd = 0;
  int loopLeft = 0, innerLeft = 0, voltaTurn = 0;
  uint32_t loopTick = 0, innerTick = 0, masterTick = 0;
  size_t last = SIZE_MAX;  // the note before, by its place (the list moves while it grows)
  auto emit = [&](Event::Kind kind, int a, int value) {
    Event e;
    e.tick = tick, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(std::clamp(value, 0, 127));
    t.events.push_back(e);
  };
  auto length = [&](int g) { return g == 0 || g >= duration || g == 0x7F ? duration : g; };
  size_t p = start;
  for (int steps = 0; steps < 300000; ++steps) {
    if (p >= size) { t.broken = true; break; }
    const int c = b[p++];
    if (c < 0xD0) {
      int note = c, drum = -1;
      if ((c == 0x67 || c == 0xCF) && p < size) drum = b[p++] - 0x48;
      if (note >= 0x68) note -= 0x68;
      else if (p < size) duration = b[p++];
      if (p < size && b[p] < 0x80) gate = b[p++];
      const int velocity = p < size ? b[p++] & 0x7F : 0;
      const int heard = length(gate);
      KonamiProgram which{bank, instrument};
      int key = note + transpose + up;
      if (note >= 0x48 && note < 0x67) drum = note - 0x48;
      if (note >= 0x48) which = {bank, 1000 + drum}, key = 60;
      if ((note < 0x48 || drum >= 0) && heard > 0 && velocity > 0 && key >= 0 && key < 128) {
        auto [place, fresh] = programs.try_emplace(which, int(programs.size()));
        if (place->second < 256) {
          if (place->second != program) emit(Event::Program, place->second, 0), program = place->second;
          Event e;
          e.tick = tick, e.kind = Event::Note, e.channel = uint8_t(channel), e.a = uint8_t(key), e.b = uint8_t(velocity), e.value = uint32_t(heard);
          t.events.push_back(e);
          last = t.events.size() - 1;
          ++notes;
        }
      }
      tick += uint32_t(duration);
      if (tick > (1u << 24) || t.events.size() > 400000) { t.broken = true; break; }
      continue;
    }
    if (c == 0xFF || c == 0xDB || c == 0xDC) break;
    const int args = kArgs[c - 0xD0];
    if (args < 0) break;  // (the rest end a track too)
    if (p + size_t(args) > size) { t.broken = true; break; }
    const uint8_t* a = b.data() + p;
    p += size_t(args);
    switch (c) {
      case 0xD0: if (tempo && a[0]) { Event e; e.tick = tick, e.kind = Event::Tempo, e.channel = uint8_t(channel), e.value = 60000000u / a[0]; t.events.push_back(e); } break;
      case 0xD1: if (tempo && a[1]) { Event e; e.tick = tick, e.kind = Event::Tempo, e.channel = uint8_t(channel), e.value = 60000000u / a[1]; t.events.push_back(e); } break;
      case 0xD2: instrument = a[0]; break;
      case 0xD3: emit(Event::Control, 7, a[0] >> 1), instrument = a[1]; break;
      case 0xD4: emit(Event::Control, 7, a[0] >> 1), instrument = a[1], emit(Event::Control, 10, a[2] & 0x7F); break;
      case 0xD5: emit(Event::Control, 7, a[0] >> 1); break;
      case 0xD6: emit(Event::Control, 7, a[1] >> 1); break;
      case 0xDD: emit(Event::Control, 10, a[0] & 0x7F); break;
      case 0xDF: transpose = int8_t(a[0]); break;
      case 0xEF: emit(Event::Control, 91, a[0]); break;
      case 0xF0: bank = a[0]; break;
      case 0xF2: tick += a[0]; break;
      case 0xF3: {
        const int was = duration;
        duration = a[0];
        if (last < t.events.size()) t.events[last].value += uint32_t(length(a[1]));
        tick += a[0];
        duration = was;
        break;
      }
      case 0xE7: loopAt = p - 1, loopTick = tick; break;
      case 0xE9: innerAt = p - 1, innerTick = tick; break;
      case 0xEB: masterAt = p, masterTick = tick; break;
      case 0xE8: case 0xEA: {
        size_t& at = c == 0xE8 ? loopAt : innerAt;
        size_t& endAt = c == 0xE8 ? loopEnd : innerEnd;
        int& left = c == 0xE8 ? loopLeft : innerLeft;
        if (a[0] == 0) { t.loopFrom = c == 0xE8 ? loopTick : innerTick; goto done; }
        if (a[0] > 1) {
          if (endAt != p) endAt = p, p = at, left = a[0] - 1;
          else if (--left > 0) p = at;
          else endAt = 0;
        }
        break;
      }
      case 0xEC: if (masterAt) { t.loopFrom = masterTick; goto done; } break;
      case 0xED: voltaAt = p, voltaEnd = 0, voltaTurn = 0; break;
      case 0xEE:
        if (voltaTurn == 0) { if (voltaEnd) p = voltaEnd; voltaTurn = 1; }
        else { voltaEnd = p, p = voltaAt, voltaTurn = 0; }
        break;
      default: break;
    }
  }
done:
  t.end = tick;
  return t;
}

bool konami(N64Rom& rom, std::vector<Bank>& banks) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  // The songs.
  std::vector<std::pair<size_t, std::vector<uint8_t>>> songs;
  std::vector<uint8_t> b;
  for (size_t o = 0x1000; o + 16 < size; o += 16) {
    const uint32_t head = be32(d + o);
    if (head < 0x20 || head >= 0x20000 || d[o + 4] < 0x82 || d[o + 4] > 0x9F) continue;
    if (!konamiUnpack(d, size, o, b) || konamiTracks(b) < 2) continue;
    songs.emplace_back(o, b);
    o += ((head + 15) & ~15u) - 16;  // (the next can't start inside this one)
  }
  if (std::getenv("N64SONGS")) std::fprintf(stderr, "konami: %zu songs\n", songs.size());
  if (songs.empty()) return false;
  // A song's bank number counts the banks in the cartridge in order (each is often a file of its own).
  std::vector<int> order(banks.size());
  for (size_t i = 0; i < banks.size(); ++i) order[i] = int(i);
  std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return std::make_pair(banks[size_t(x)].where, banks[size_t(x)].place) < std::make_pair(banks[size_t(y)].where, banks[size_t(y)].place); });
  std::map<int, int> numbered;
  for (size_t n = 0; n < order.size(); ++n) numbered[int(n)] = order[n];
  std::map<size_t, std::map<int, int>> files = {{0, numbered}};
  std::map<int, int> ready;  // bank -> samples found (1) or not (0)
  std::set<size_t> known;
  auto usable = [&](int i) {
    auto [it, fresh] = ready.try_emplace(i, 0);
    if (fresh) it->second = findSamples(rom, banks[size_t(i)], known, true) ? 1 : 0, known.insert(banks[size_t(i)].samplesAt);
    return it->second == 1;
  };
  std::vector<Bank> made;
  const KonamiTables tables = konamiTables(rom);
  if (std::getenv("N64SONGS")) std::fprintf(stderr, "konami: %zu lists of instruments, %d drums at %zx\n", tables.instruments.size(), tables.drumCount, tables.drums);
  for (size_t number = 0; number < songs.size(); ++number) {
    const std::vector<uint8_t>& s = songs[number].second;
    const int count = konamiTracks(s);
    std::map<KonamiProgram, int> programs;
    int notes = 0, broken = 0;
    Sequence q;
    q.where = songs[number].first, q.division = 48;
    for (int i = 0; i < count && i < kMostTracks; ++i) {
      KonamiTrack t = konamiTrack(s, u16(s.data() + i * 2), i, i == 0, programs, notes, tables.instruments.empty() ? 24 : 0);
      broken += t.broken;
      if (t.loopFrom >= 0) {
        size_t to = 0;
        while (to < t.events.size() && int64_t(t.events[to].tick) < t.loopFrom) ++to;
        if (to < t.events.size()) {
          Event j;
          j.tick = t.end, j.kind = Event::Jump, j.channel = uint8_t(i), j.value = uint32_t(to), j.round = uint32_t(t.end - t.loopFrom), j.left = 255;
          t.events.push_back(j);
        }
      }
      Event last;
      last.tick = t.end;
      t.events.push_back(last);
      q.tracks.push_back(std::move(t.events));
    }
    static const bool tell = std::getenv("N64SONGS") != nullptr;
    if (notes < 8 || broken * 2 > count || programs.empty() || programs.size() > 256) { if (tell) std::fprintf(stderr, "konami %zu: notes %d broken %d/%d programs %zu\n", number + 1, notes, broken, count, programs.size()); continue; }
    q.noteCount = notes;
    // The file whose banks have every instrument and drum the song asks for.
    const std::map<int, int>* file = nullptr;
    for (const auto& [where, places] : files) {
      bool all = true;
      for (const auto& [program, n] : programs) {
        auto found = places.find(program.first);
        if (found == places.end()) { all = false; break; }
        const Bank& k = banks[size_t(found->second)];
        const int melodic = int(k.instruments.size()) - (k.percussion >= 0);
        if (program.second < 1000 && program.second >= melodic) { all = false; break; }
      }
      if (all) { file = &places; break; }
    }
    if (!file) {
      if (tell) { std::fprintf(stderr, "konami %zu: no file fits:", number + 1); for (const auto& [program, n] : programs) std::fprintf(stderr, " %d/%d", program.first, program.second); std::fprintf(stderr, "\n"); }
      continue;
    }
    bool fine = true;
    for (const auto& [program, n] : programs) fine = fine && usable(file->at(program.first));
    if (!fine) continue;
    // One bank for the song: the instruments it plays, in the order of its programs, each instrument's own volume and
    // place in the left-right folded into its sounds (the song's commands set the rest).
    Bank m;
    const Bank& lead = banks[size_t(file->at(programs.begin()->first.first))];
    // Konami's driver plays a sample at its base key as if it were recorded at 32 kHz, whatever the bank says (44.1 kHz
    // in theirs; checked against Castlevania and ISS 64 as the games play them).
    m.where = lead.where, m.place = int(number), m.rate = tables.instruments.empty() ? 32000 : lead.rate, m.samplesAt = SIZE_MAX;
    for (const auto& [program, n] : programs) m.samplesAt = std::min(m.samplesAt, banks[size_t(file->at(program.first))].samplesAt);
    m.instruments.resize(programs.size());
    std::map<std::pair<int, int>, int> waves;
    for (const auto& [program, n] : programs) {
      const int from = file->at(program.first);
      const Bank& k = banks[size_t(from)];
      Instrument in;
      if (Sound sound; !tables.instruments.empty()) {
        if (!konamiSound(rom, tables, k, program.first, program.second, sound)) continue;
        if (tell) {
          int played = 0, low = 127, high = 0;
          for (const auto& track : q.tracks) {
            int now = -1;
            for (const Event& x : track) if (x.kind == Event::Program) now = x.a; else if (x.kind == Event::Note && now == n) ++played, low = std::min<int>(low, x.a), high = std::max<int>(high, x.a);
          }
          const Instrument& own = k.instruments[size_t(program.second < 1000 ? program.second : 0)];
          const Sound& raw = k.sounds[size_t(own.sounds.empty() ? 0 : own.sounds[0])];
          std::fprintf(stderr, "konami %zu: bank %d instrument %d: %d notes %d-%d, table key %d%+d, bank key %d%+d rate %d, attack %d decay %d/%d release %d ms\n", number + 1, program.first, program.second, played, low, high,
                       sound.keyBase, sound.detune, raw.keyBase, raw.detune, k.rate, sound.attack / 1000, sound.decay < 0 ? -1 : sound.decay / 1000, sound.decayLevel, sound.release / 1000);
        }
        auto [w, fresh] = waves.try_emplace({from, sound.wave}, int(m.waves.size()));
        if (fresh) {
          Wave copy = k.waves[size_t(sound.wave)];
          copy.at = uint32_t(copy.at + (k.samplesAt - m.samplesAt));
          m.waves.push_back(std::move(copy));
        }
        sound.wave = w->second;
        in.sounds.push_back(int(m.sounds.size()));
        m.sounds.push_back(sound);
        in.volume = 127, in.pan = 64;
        m.instruments[size_t(n)] = std::move(in);
        continue;
      }
      // (The driver's tables not found: the banks' own keys, and drums only where a bank has a kit.)
      const bool drum = program.second >= 1000;
      if (drum && (k.percussion < 0 || program.second - 1000 >= int(k.instruments[size_t(k.percussion)].sounds.size()))) continue;
      const Instrument& own = drum ? k.instruments[size_t(k.percussion)] : k.instruments[size_t(program.second)];
      std::vector<int> picked = own.sounds;
      if (drum) picked = {own.sounds[size_t(program.second - 1000)]};
      for (int si : picked) {
        if (si < 0 || size_t(si) >= k.sounds.size()) continue;
        Sound sound = k.sounds[size_t(si)];
        if (sound.wave < 0 || size_t(sound.wave) >= k.waves.size()) continue;
        auto [w, fresh] = waves.try_emplace({from, sound.wave}, int(m.waves.size()));
        if (fresh) {
          Wave copy = k.waves[size_t(sound.wave)];
          copy.at = uint32_t(copy.at + (k.samplesAt - m.samplesAt));
          m.waves.push_back(std::move(copy));
        }
        sound.wave = w->second;
        sound.volume = sound.volume * own.volume / 127;
        sound.pan = std::clamp(sound.pan + own.pan - 64, 0, 127);
        if (program.second >= 1000) sound.keyBase = 60, sound.keyMin = 0, sound.keyMax = 127;  // (a drum: its sample's own pitch)
        in.sounds.push_back(int(m.sounds.size()));
        m.sounds.push_back(sound);
      }
      in.volume = 127, in.pan = 64, in.bendRange = own.bendRange;
      m.instruments[size_t(n)] = std::move(in);
    }
    q.bank = int(rom.banks.size() + made.size());
    made.push_back(std::move(m));
    N64Song song;
    song.number = int(number) + 1;
    song.title = "Song " + std::to_string(number + 1);
    song.sequence = int(rom.sequences.size());
    rom.songs.push_back(song);
    rom.sequences.push_back(std::move(q));
  }
  if (rom.songs.empty()) return false;
  for (Bank& m : made) rom.banks.push_back(std::move(m));
  rom.trackChannels = true, rom.konami = true;
  rom.way = "konami";
  rom.echo = echoOf(rom);
  return true;
}

// Donkey Kong 64 packs its bank in a way of its own: a bit says whether a byte follows, or where among the last 8,192 to
// copy 3 to 10 from; place 0 ends it. `end`: where it ends in the cartridge.
std::vector<uint8_t> packedBank(const uint8_t* d, size_t size, size_t at, size_t& end) {
  std::vector<uint8_t> out;
  std::array<uint8_t, 8192> ring{};
  uint32_t held = 0, put = 1;
  int left = 0;
  bool good = true;
  auto bits = [&](int n) {
    while (left < n) {
      if (at >= size) return good = false, 0u;
      held = held << 8 | d[at++], left += 8;
    }
    left -= n;
    return held >> left & ((1u << n) - 1);
  };
  auto give = [&](uint8_t c) { out.push_back(c), ring[put] = c, put = (put + 1) & 8191; };
  while (good && out.size() < (1u << 20)) {
    if (bits(1)) {
      give(uint8_t(bits(8)));
      continue;
    }
    const uint32_t from = bits(13);
    if (!from) {
      end = at;
      return good ? out : std::vector<uint8_t>{};
    }
    for (uint32_t i = 0, n = bits(3) + 3; i < n; ++i) give(ring[(from + i) & 8191]);
  }
  return {};
}

#include "n64_rare.inc"

void standard(N64Rom& rom) {
  // Stop is asked for once a megabyte.
  const auto stopped = [](size_t o) { return !(o & 0xFFFFE) && scanStopped(); };
  const size_t size = rom.size();
  const uint8_t* d = rom.at(0);
  std::vector<Bank> banks;
  std::vector<Sequence> found;
  int lists = 0;
  // (Beetle Adventure Racing's lie at odd halves of a word.)
  for (size_t o = 0x1000; o + 64 < size; o += 2) {
    if (stopped(o)) return;
    // Mario Party 2 and 3: {0, volume, bank, 0, 7, 0, 0, 0, place, length} for each song.
    if (d[o] == 'M' && d[o + 1] == 'B' && d[o + 2] == 'F' && d[o + 3] == '0') {
      const uint32_t count = be32(d + o + 4);
      if (count < 1 || count > 2048 || o + 0x40 + size_t(count) * 16 > size) continue;
      std::vector<Sequence> list;
      int read = 0;
      for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = d + o + 0x40 + size_t(i) * 16;
        const uint32_t at = be32(e + 8), length = be32(e + 12);
        Sequence q;
        if (length >= 0x44 && at >= 0x40 + count * 16 && at < (32u << 20) && length < (4u << 20) && o + at + length <= size && readCompact(d + o + at, length, 0, 16, int(be32(d + o + at + 64)), q)) ++read;
        else q = {};
        q.where = o + at, q.volume = e[1], q.bankPlace = e[2];
        list.push_back(std::move(q));
      }
      if (read) rom.way = "mbf0";
      if (read) ++lists, found.insert(found.end(), std::make_move_iterator(list.begin()), std::make_move_iterator(list.end()));
      continue;
    }
    // ("B1 00" packed as Donkey Kong 64 does; the samples lie right behind it.)
    if (d[o] == 0xA1 && d[o + 1] == 0x4C && d[o + 2] == 0x60) {
      size_t end = 0;
      const std::vector<uint8_t> file = packedBank(d, size, o, end);
      const int count = file.size() > 64 ? s16(file.data() + 2) : 0;
      for (int i = 0; i < count && 8 + size_t(i) * 4 <= file.size(); ++i) {
        Bank bank;
        const uint32_t at = be32(file.data() + 4 + i * 4);
        if (at < 4 + uint32_t(count) * 4 || !readBank(rom, 0, at, bank, &file)) continue;
        bank.where = o, bank.place = i, bank.samplesAt = (end + 15) & ~size_t(15);
        banks.push_back(std::move(bank));
      }
      continue;
    }
    if (d[o + 1] != '1' && d[o + 1] != '2') continue;
    const bool hudson = d[o + 1] == '2';
    const int count = s16(d + o + 2);
    if (d[o] == 'B' && !hudson && count >= 1 && count <= 512 && o + 4 + size_t(count) * 4 < size) {
      for (int i = 0; i < count; ++i) {
        Bank bank;
        const uint32_t at = be32(d + o + 4 + i * 4);
        if (at >= 4 + uint32_t(count) * 4 && at < (16u << 20) && readBank(rom, o, at, bank)) { bank.place = i, banks.push_back(std::move(bank)); continue; }
        if (count != 1) continue;
        if (const uint32_t base = linkedAt(d + o, size - o); base) {
          Bank linked;
          if (readBank(rom, o, at - base, linked, nullptr, base)) banks.push_back(std::move(linked));
        }
      }
    } else if (d[o] == 'S' && count >= 1 && count <= 2048 && o + 4 + size_t(count) * 8 < size) {
      std::vector<Sequence> list;
      int read = 0, filled = 0;
      for (int i = 0; i < count; ++i) {
        const uint32_t at = be32(d + o + 4 + i * 8), length = be32(d + o + 8 + i * 8);
        Sequence q;
        q.where = o + at;
        if (length >= 0x44 && at >= 4 + uint32_t(count) * 8 && at < (32u << 20) && o + at + length <= size && length < (4u << 20)) {
          ++filled;
          const uint8_t* s = d + o + at;
          if (be32(s) == 0x44 || be32(s + 64) <= 4096 ? readCompact(s, length, 0, 16, int(be32(s + 64)), q) : readMidi(s, length, q)) ++read;
          else q = {};
          const uint8_t* extra = d + o + 4 + size_t(count) * 8 + size_t(i) * 16;
          if (hudson && o + 4 + size_t(count) * 24 < size) q.bankPlace = extra[0], q.volume = extra[1], q.bankFile = o + be32(extra + 4), q.samplesAt = o + be32(extra + 12);
        }
        list.push_back(std::move(q));
      }
      // (An empty place in the list keeps its number.)
      if (read && read * 2 >= filled) ++lists, rom.way = hudson ? "s2" : rom.way.empty() ? "s1" : rom.way;
      for (Sequence& q : list) q.list = lists;
      if (read && read * 2 >= filled) found.insert(found.end(), std::make_move_iterator(list.begin()), std::make_move_iterator(list.end()));
    }
  }
  // (Many songs and no bank for them.)
  size_t behind = 0;
  if (banks.empty() && found.size() >= 20) {
    Bank bank;
    if (lonelyBank(rom, bank, behind)) {
      banks.push_back(std::move(bank)), rom.way += "+single";
      for (Sequence& q : found) lonelyPrograms(q);
    }
  }
  if (std::getenv("N64SONGS") && banks.empty()) std::fprintf(stderr, "standard: no banks\n");
  if (banks.empty()) return;

  // Other games keep the same songs without a list: a song starts with the places of its sixteen tracks, the first one
  // right behind that table.
  std::set<size_t> wrapped;
  for (const Sequence& q : found) wrapped.insert(q.where);
  int loose = 0;
  for (size_t o = 0x1000; o + 0x48 < size && loose < 2000; o += 2) {
    if (stopped(o)) return;
    if (d[o + 64] || d[o + 65] || d[o + 66] > 15) continue;
    uint32_t first = 0, before = 0;
    bool fits = true;
    for (int i = 0; i < 16 && fits; ++i) {
      const uint32_t at = be32(d + o + i * 4);
      if (!at) continue;
      if (!first) first = at;
      fits = first == 0x44 && at > before && at < (1u << 20);
      before = at;
    }
    if (!fits || !first || wrapped.count(o)) continue;
    Sequence q;
    q.where = o;
    if (!readCompact(d + o, std::min<size_t>(size - o, 2u << 20), 0, 16, int(be32(d + o + 64)), q) || q.noteCount == 0) continue;
    found.push_back(std::move(q));
    ++loose;
  }
  // Rare's games pack them: "11 72" or "11 73", sometimes a length, then a deflate stream (GoldenEye, Banjo-Kazooie,
  // Perfect Dark), or gzip (Donkey Kong 64).
  int packed = 0;
  for (size_t o = 0x1000; o + 0x40 < size && packed < 1000; ++o) {
    if (stopped(o)) return;
    size_t starts[3];
    int ways = 0;
    if (d[o] == 0x11 && (d[o + 1] == 0x72 || d[o + 1] == 0x73)) {
      starts[0] = o + 2, starts[1] = o + 5, starts[2] = o + 6, ways = 3;
    } else if (d[o] == 0x1F && d[o + 1] == 0x8B && d[o + 2] == 8 && !(d[o + 3] & 0xE0)) {
      size_t at = o + 10;
      const int flags = d[o + 3];
      if ((flags & 4) && at + 2 < size) at += 2 + size_t(d[at] | d[at + 1] << 8);
      for (int text = 8; text <= 16; text <<= 1)
        if (flags & text) {
          while (at < size && d[at]) ++at;
          ++at;
        }
      if (flags & 2) at += 2;
      if (at + 0x40 < size) starts[0] = at, ways = 1;
    }
    for (int w = 0; w < ways; ++w) {
      const size_t from = starts[w], left = size - from;
      if (!compactHead(inflated(d + from, std::min<size_t>(left, 512), 0x48))) continue;
      const std::vector<uint8_t> song = inflated(d + from, left, 1u << 20);
      Sequence q;
      q.where = o, q.list = 1 << 20;
      if (song.size() < 0x48 || !readCompact(song.data(), song.size(), 0, 16, int(be32(song.data() + 64)), q) || q.noteCount == 0) continue;
      found.push_back(std::move(q));
      ++packed;
      break;
    }
  }
  // Ordinary MIDI files lying in the cartridge with no list (Titus's games, Atari Games' Rush, BattleTanx, Premier
  // Manager): each one's length is in its own chunks.
  int midis = 0;
  // (A packed one may start at any byte.)
  for (size_t o = 0x1000; o + 22 < size && midis < 1000; ++o) {
    if (stopped(o)) return;
    if (d[o] != 'M' || std::memcmp(d + o, "MThd", 4) || wrapped.count(o)) continue;
    if (be32(d + o + 4) != 6) {
      // (Packed: the flags' byte comes first, and says the first four bytes are as they are.)
      if ((d[o - 1] & 15) != 15) continue;
      const std::vector<uint8_t> file = packedMidi(d + o - 1, std::min<size_t>(size - o + 1, 1u << 20));
      Sequence q;
      q.where = o, q.list = 1 << 21;
      if (file.empty() || !readMidi(file.data(), file.size(), q) || q.noteCount == 0) continue;
      found.push_back(std::move(q));
      ++midis;
      continue;
    }
    size_t end = o + 14;
    for (int i = 0, n = u16(d + o + 10); i < n && end + 8 <= size && !std::memcmp(d + end, "MTrk", 4); ++i) end += 8 + be32(d + end + 4);
    if (end > size || end - o > (2u << 20)) continue;
    Sequence q;
    q.where = o, q.list = 1 << 21;
    if (!readMidi(d + o, end - o, q) || q.noteCount == 0) continue;
    found.push_back(std::move(q));
    ++midis;
  }
  if (std::getenv("N64SONGS")) std::fprintf(stderr, "standard: %zu banks, %zu songs (%d loose, %d packed, %d midi)\n", banks.size(), found.size(), loose, packed, midis);
  if (!banks.empty() && found.empty() && konami(rom, banks)) return;
  if (banks.empty() || found.empty()) return;
  if (loose) rom.way += rom.way.empty() ? "loose" : "+loose";
  if (packed) rom.way += rom.way.empty() ? "packed" : "+packed";
  if (midis) rom.way += rom.way.empty() ? "midi" : "+midi";

  // Which bank goes with which song is in the game's code; the one that has an instrument for its notes is the one.
  std::vector<int> ready(banks.size(), -1);
  std::set<size_t> known;
  for (const Bank& b : banks) if (b.samplesAt) known.insert(b.samplesAt);
  if (behind) known.insert((behind + 7) & ~size_t(7)), known.insert((behind + 15) & ~size_t(15));
  int searches = 0;
  auto usable = [&](size_t i) {
    if (ready[i] < 0) {
      ready[i] = findSamples(rom, banks[i], known, ++searches < 12);
      if (ready[i]) known.insert(banks[i].samplesAt);
    }
    return ready[i] == 1;
  };
  std::map<const Sequence*, std::vector<int>> plays;
  auto playsOf = [&](const Sequence& q) -> const std::vector<int>& {
    std::vector<int>& n = plays[&q];
    if (n.empty()) for (const Bank& b : banks) n.push_back(playable(b, q));
    return n;
  };
  // A bank for music has its instruments split over the keyboard; a bank of noises has one sample each.
  auto split = [](const Bank& b) { return std::clamp(double(b.sounds.size()) / double(std::max<size_t>(1, b.instruments.size())), 1.0, 1.5); };
  std::map<int, int> leaders;
  auto leaderOf = [&](int list) {
    if (auto known = leaders.find(list); known != leaders.end()) return known->second;
    std::vector<int64_t> sum(banks.size());
    size_t from = size, to = 0;
    for (const Sequence& q : found) {
      if (q.list != list || q.noteCount == 0) continue;
      const std::vector<int>& n = playsOf(q);
      for (size_t i = 0; i < banks.size(); ++i) sum[i] += n[i];
      from = std::min(from, q.where), to = std::max(to, q.where);
    }
    auto away = [&](const Bank& b) { return b.where > to ? b.where - to : b.where < from ? from - b.where : 0; };
    int leader = -1;
    double best = 0;
    for (size_t i = 0; i < banks.size(); ++i) {
      const double score = double(sum[i]) * split(banks[i]);
      if (score <= 0 || score < best * 0.98) continue;
      const bool better = score > best * 1.02 || leader < 0 || away(banks[i]) < away(banks[size_t(leader)]);
      if (better && usable(i)) best = score, leader = int(i);
    }
    return leaders[list] = leader;
  };
  int at = 0;
  for (Sequence& q : found) {
    ++at;
    if (q.noteCount == 0) continue;
    int best = 0;
    for (size_t i = 0; i < banks.size() && q.bankPlace >= 0 && best == 0; ++i) {
      if (banks[i].place != q.bankPlace || (q.bankFile ? banks[i].where != q.bankFile : banks[i].where < q.where) || q.samplesAt >= size) continue;
      if (q.samplesAt) known.insert(q.samplesAt);
      if (usable(i)) best = std::max(1, playable(banks[i], q)), q.bank = int(i);
    }
    const bool told = best > 0;
    if (!told) {
      // The bank that serves its list best, unless another has clearly more of this song's notes.
      const std::vector<int>& plays = playsOf(q);
      const int own = leaderOf(q.list);
      double top = 0;
      for (size_t i = 0; i < banks.size(); ++i) {
        const double score = plays[i] * split(banks[i]) * (int(i) == own ? 1.2 : 1.0);
        if (score > top && usable(i)) top = score, best = plays[i], q.bank = int(i);
      }
    }
    if (std::getenv("N64SONGS")) std::fprintf(stderr, "song %d notes %d bank %d best %d told %d\n", at, q.noteCount, q.bank, best, int(told));
    if (q.bank < 0 || (!told && best * 10 < q.noteCount * 6)) continue;
    N64Song song;
    song.number = at;
    song.title = "Song " + std::to_string(at);
    song.sequence = int(rom.sequences.size());
    rom.songs.push_back(song);
    rom.sequences.push_back(std::move(q));
  }
  rom.banks = std::move(banks);

  rom.echo = echoOf(rom);

  // HAL's games (Kirby 64, Super Smash Bros.) number two of the controls their own way.
  int send = 0;
  for (const Sequence& q : rom.sequences)
    for (const auto& track : q.tracks)
      for (const Event& e : track) send += e.kind == Event::Control && e.a == 22;
  rom.hal = send >= 100;
}

// --- Banjo-Kazooie's places ---
//
// Its big songs hold the versions of several places at once. The game plays them all the time and lets only the channels
// be heard that belong to where the player stands (and whether they are under water). Here is what it lets be heard, place
// by place. The whole song, with everything at once, stays in the list too.
struct PlaceVersion {
  uint16_t channels;
  const char* place;
};
struct PlacedSong {
  int number, notes;  // our number, and how many notes it has: another song in its place (a changed game) is left alone
  const char* name;
  std::vector<PlaceVersion> versions;
};
const std::vector<PlacedSong>& kazooieSongs() {
  static const std::vector<PlacedSong> songs = {
#include "n64_kazooie.inc"
  };
  return songs;
}

void kazooiePlaces(N64Rom& rom) {
  if (rom.size() < 0x40 || std::memcmp(rom.at(0x3B), "NBK", 3)) return;
  std::vector<N64Song> songs;
  for (N64Song& song : rom.songs) {
    songs.push_back(song);
    for (const PlacedSong& p : kazooieSongs()) {
      if (p.number != song.number || std::abs(p.notes - rom.sequences[size_t(song.sequence)].noteCount) * 50 > p.notes) continue;
      int n = 0;
      for (const PlaceVersion& v : p.versions) {
        N64Song one = song;
        one.number = song.number + kPlaceVersion * ++n;
        one.parts = v.channels;
        one.title = std::string(p.name) + " (" + v.place + ")";
        songs.push_back(std::move(one));
      }
    }
  }
  rom.songs = std::move(songs);
}

// --- Banjo-Tooie ---

std::vector<uint8_t> unpack(const N64Rom& rom, size_t from, size_t to, size_t most = 4 << 20) {
  if (from + 3 > to || to > rom.size()) return {};
  z_stream z{};
  if (inflateInit2(&z, -15) != Z_OK) return {};
  std::vector<uint8_t> out(std::min<size_t>(most, size_t(u16(rom.at(from))) * 16 + 64));
  z.next_in = const_cast<uint8_t*>(rom.at(from + 2));
  z.avail_in = uInt(to - from - 2);
  int status;
  do {
    if (z.total_out == out.size()) {
      if (out.size() >= most) break;
      out.resize(std::min(most, out.size() * 2));
    }
    z.next_out = out.data() + z.total_out;
    z.avail_out = uInt(out.size() - z.total_out);
    status = inflate(&z, Z_NO_FLUSH);
  } while (status == Z_OK);
  out.resize(z.total_out);
  inflateEnd(&z);
  return status == Z_STREAM_END ? out : std::vector<uint8_t>{};
}

// Where each release keeps its things. The songs, instruments and the jukebox are the same in all four, only moved; the
// European one's table of versions has not been found, and is the same in the other three, so that one is used there.
struct TooieVersion {
  uint32_t parts, partsWater;
  int16_t tempo, tempoWater;
};
static const TooieVersion kTooieVersions[72] = {
    {0xffffffff, 0xffffffff, -1, -1}, {0x63ff, 0x1c00, 80, 80}, {0x1fe0000, 0x1c00, 80, 80}, {0x73ff, 0xc00, 120, 105},
    {0x41c00000, 0x0, 120, 105}, {0x41c00000, 0x0, 120, 105}, {0xbe200000, 0x0, 95, 105}, {0x401d0000, 0x0, 120, 105},
    {0x401f0000, 0x0, 120, 105}, {0x73df, 0x0, 120, 105}, {0xe108, 0x0, 120, 105}, {0x4ff, 0x300, 130, 100},
    {0x7ff0000, 0x300, 100, 100}, {0x7c610000, 0x300, 90, 100}, {0x7ef0000, 0x0, 100, 100}, {0x113800, 0x0, 100, 100},
    {0x80600000, 0x0, 110, 100}, {0xc090, 0x0, 117, 100}, {0x0, 0x0, 130, 100}, {0xff, 0x0, 180, 180},
    {0x1f00, 0x0, 165, 180}, {0x1ff0000, 0x1ff0000, 170, 170}, {0xfe080000, 0x0, 180, 180}, {0x60ff, 0x0, 180, 180},
    {0x13f0000, 0x0, 170, 180}, {0x72, 0x0, 180, 180}, {0x30098050, 0x0, 180, 180}, {0x0, 0x0, 180, 180},
    {0xe00, 0x0, 165, 180}, {0xcff, 0x3000, 100, 95}, {0xfff, 0x3000, 100, 95}, {0x3f0000, 0x0, 92, 92},
    {0x3f80000, 0x60000, 100, 100}, {0x0, 0x0, 95, 95}, {0x0, 0xfe, 95, 110}, {0x0, 0x1f00, 95, 100},
    {0x0, 0xe001, 95, 100}, {0xfe010000, 0x70000, 100, 100}, {0xc1ff, 0x600, 150, 143}, {0x7f0000, 0x600, 143, 143},
    {0xd000, 0x0, 150, 143}, {0x3f, 0xf00000, 142, 142}, {0x1fd0, 0xf00000, 137, 137}, {0xfe040, 0xf00000, 130, 130},
    {0xfff, 0x40000, 102, 95}, {0x2fe40, 0x40000, 95, 95}, {0x2fe40, 0x40000, 95, 95}, {0xff90000, 0x40000, 102, 95},
    {0xfd920000, 0x40000, 95, 95}, {0xffffffff, 0xffffffff, 80, 80}, {0x7fe, 0x1800, 125, 116}, {0xe001, 0x1800, 116, 116},
    {0x3f0000, 0x1800, 116, 116}, {0x3c80000, 0x1800, 116, 116}, {0x1c080000, 0x1800, 116, 116}, {0x41fe, 0xffffffff, 105, 105},
    {0x601, 0xffffffff, 102, 102}, {0x80fe, 0xffffffff, 115, 115}, {0xf00, 0xffffffff, 115, 115}, {0x7f, 0x80, 102, 102},
    {0x1f00, 0x80, 102, 102}, {0xe000, 0x80, 102, 102}, {0x70000, 0x80, 102, 102}, {0x1c0000, 0x80, 102, 102},
    {0xe00000, 0x80, 102, 102}, {0x3000a00, 0x80, 102, 102}, {0xc040000, 0x80, 102, 102}, {0x30800000, 0x80, 102, 102},
    {0xe0000000, 0x80, 102, 102}, {0xffffffff, 0xffffffff, 125, 125}, {0xb000, 0xffffffff, 75, 105}, {0xe060, 0xffffffff, 90, 105},
};
struct TooieRelease {
  char code[5];
  size_t files, bank, versions, versionsAt, jukebox, jukeboxAt, jukeboxCode;  // (versions 0: not found, the table above)
};
static const TooieRelease kTooieReleases[] = {
    {"NB7E", 0x5180, 0x1A14580, 0x1E86C76, 0xC224, 0x1F5A598, 0x1604, 0x110},
    {"NB7P", 0x5140, 0x1A1A890, 0, 0, 0x1F5E64C, 0x15E0, 0x120},
    {"NB7U", 0x5140, 0x19A59D0, 0x1E15DC2, 0xC1E4, 0x1EE9408, 0x15E0, 0x120},
    {"NB7J", 0x5140, 0x19BD800, 0x1E2DBA2, 0xC2B4, 0x1F00E74, 0x15E0, 0x120},
};

void tooie(N64Rom& rom) {
  if (rom.size() < (32u << 20)) return;
  const TooieRelease* release = nullptr;
  for (const TooieRelease& r : kTooieReleases)
    if (!std::memcmp(rom.at(0x3B), r.code, 4)) release = &r;
  if (!release) return;
  constexpr int kFirst = 7645, kLast = 7805;
  const size_t kCount = release->files, kList = kCount + 8, kBank = release->bank, kSounds = kBank + 0x868, kSamples = kBank + 0x31FE0;
  if (be32(rom.at(kCount)) < uint32_t(kLast) || be32(rom.at(kCount)) > 20000 || be32(rom.at(kCount + 4)) != 0xFFFFFFFF) return;
  const size_t kData = kList + size_t(be32(rom.at(kCount))) * 4;

  Bank bank;
  bank.where = kBank, bank.samplesAt = kSamples;
  const int instruments = u16(rom.at(kBank));
  bank.rate = int(be32(rom.at(kBank + 4)));
  if (instruments < 1 || instruments > 128 || bank.rate < 4000 || bank.rate > 48000) return;
  for (int i = 0; i < instruments; ++i) {
    const uint8_t* p = rom.at(kBank + 8 + size_t(i) * 18);
    Instrument in;
    in.volume = p[0], in.pan = p[1], in.bendRange = u16(p + 12);
    const int n = u16(p + 14), first = u16(p + 16);
    for (int k = first; k < first + n && k < 938; ++k) in.sounds.push_back(k);
    bank.instruments.push_back(std::move(in));
  }
  for (int i = 0; i < 938; ++i) {
    const uint8_t* p = rom.at(kSounds + size_t(i) * 216);
    Sound s;
    s.attack = int32_t(be32(p)), s.decay = int32_t(be32(p + 4)), s.release = int32_t(be32(p + 8)), s.attackLevel = p[12], s.decayLevel = p[13];
    s.velocityMin = p[16], s.velocityMax = p[17], s.keyMin = p[18], s.keyMax = p[19], s.keyBase = p[20], s.detune = int8_t(p[21]);
    Wave w;
    w.at = be32(p + 24), w.length = be32(p + 28), w.loopStart = be32(p + 32), w.loopEnd = be32(p + 36);
    w.loops = be32(p + 40) != 0 && w.loopEnd > w.loopStart;
    w.order = 2, w.predictors = 4;
    for (int k = 0; k < 64; ++k) w.book.push_back(s16(p + 80 + k * 2));
    s.wave = i;
    bank.sounds.push_back(s);
    bank.waves.push_back(std::move(w));
  }

  auto file = [&](int i) {
    const size_t from = size_t(be32(rom.at(kList + size_t(i) * 4)) >> 8) * 4 + kData, to = size_t(be32(rom.at(kList + size_t(i) * 4 + 4)) >> 8) * 4 + kData;
    return from + 12 < to && to <= rom.size() ? unpack(rom, from, to) : std::vector<uint8_t>{};
  };
  std::map<int, int> place;  // the game's number of a song, and where it is in the list
  for (int i = kFirst; i <= kLast; ++i) {
    const auto d = file(i);
    if (d.size() < 16) continue;
    const uint32_t tracks = be32(d.data() + 4);
    Sequence q;
    q.bank = 0;
    if (tracks < 1 || tracks > kMostTracks || !readCompact(d.data(), d.size(), 8, int(tracks), int(be32(d.data())), q) || q.noteCount == 0) continue;
    place[i - kFirst] = int(rom.sequences.size());
    rom.sequences.push_back(std::move(q));
  }
  if (place.empty()) return;
  rom.banks.push_back(std::move(bank));
  rom.trackChannels = true;
  rom.way = "tooie";

  // The game's own jukebox lists its songs by world; the big ones hold a version for every area, and a table says which
  // tracks a version is made of and how fast it goes, above and under water.
  static const char* worlds[12] = {"Spiral Mountain", "Mayahem Temple", "Glitter Gulch Mine", "Witchyworld", "Jolly Roger's Lagoon", "Terrydactyland",
                                   "Grunty Industries", "Hailfire Peaks", "Cloud Cuckooland", "Cauldron Keep", "Isle O' Hags", "Jukebox Extra"};
  const size_t kVersions = release->versionsAt, kJukebox = release->jukeboxAt, kCode = release->jukeboxCode;
  const auto versions = release->versions ? unpack(rom, release->versions, release->versions + 0x8000) : std::vector<uint8_t>{};
  const auto jukebox = unpack(rom, release->jukebox, release->jukebox + 0x2000);
  const bool ownVersions = versions.size() >= kVersions + 72 * 12;
  std::set<int> listed;
  if ((ownVersions || !release->versions) && jukebox.size() >= kJukebox + 12 * 8) {
    int number = 0;
    for (int world = 0; world < 12; ++world) {
      const size_t at = be32(jukebox.data() + kJukebox + size_t(world) * 8) + kCode;
      const int count = jukebox[kJukebox + size_t(world) * 8 + 4];
      std::string before;
      int ordinal = 0;
      for (int i = 0; i < count && at + size_t(i) * 4 + 4 <= jukebox.size(); ++i) {
        const uint8_t* p = jukebox.data() + at + i * 4;
        const int song = u16(p), version = p[3];
        const bool water = p[2] != 0;
        ++number;
        const std::string same = std::to_string(song) + "/" + std::to_string(version);
        // (The under water mix is listed next to the one it belongs to.)
        if (same != before || !water) ++ordinal;
        before = same;
        const auto found = place.find(song);
        if (found == place.end()) continue;
        N64Song s;
        s.number = number;
        s.sequence = found->second;
        s.title = std::string(worlds[world]) + " " + std::to_string(ordinal) + (water ? " (underwater)" : "");
        if (version < 72 && ownVersions) {
          const uint8_t* v = versions.data() + kVersions + size_t(version) * 12;
          s.parts = be32(v + (water ? 4 : 0));
          s.tempo = std::max<int>(0, s16(v + (water ? 10 : 8)));
        } else if (version < 72) {
          const TooieVersion& v = kTooieVersions[version];
          s.parts = water ? v.partsWater : v.parts;
          s.tempo = std::max<int>(0, water ? v.tempoWater : v.tempo);
        }
        listed.insert(song);
        if (s.parts) rom.songs.push_back(s);
      }
    }
  }
  for (const auto& [song, where] : place) {
    if (listed.count(song)) continue;
    N64Song s;
    s.number = 1000 + song;
    s.sequence = where;
    s.title = "Song " + std::to_string(song);
    rom.songs.push_back(s);
  }

  // The game's own echo.
  auto f = [](int v) { return float(v) / 32768.0f; };
  rom.echo = {true, 6720, {{0, 192, f(9830), f(-9830), 0, 0}, {192, 392, f(9830), f(-9830), f(11140), 0}, {880, 2816, f(16384), f(-16384), f(4587), 0},
                     {1056, 2112, f(8192), f(-8192), 0, 0}, {3528, 6168, f(16384), f(-16384), f(4587), 0}, {3704, 5288, f(8192), f(-8192), 0, 0},
                     {5288, 5952, f(8192), f(-8192), 0, 0}, {0, 6520, f(13000), f(-13000), 0, 0}}};
}

// --- Nintendo's own sound library: Super Mario 64, Mario Kart 64, Wave Race 64 ---
// Three tables in the cartridge's data: the instrument banks ("ctl"), their samples ("tbl") and the songs. A song is a
// little program: it starts up to sixteen channels, a channel starts up to four layers, and the layers play the notes,
// each with its own clock. The program is run here the way the console runs it, and what it plays is written down as
// notes for the player above; a jump back to where a channel (or the whole song) has been before is its loop.

struct EadSample {
  uint32_t at = 0, size = 0, loopStart = 0, loopEnd = 0;  // (at: its place in the cartridge)
  bool loops = false, plain = false;  // (plain: 16-bit samples, not packed)
  int order = 0, predictors = 0;
  std::vector<int16_t> book;
  size_t bookAt = 0;
};
struct EadTone {
  int sample = -1;
  float tuning = 1;
};
struct EadInstrument {
  bool present = false;
  int low = 0, high = 127, release = 0;
  std::vector<std::pair<int, int>> envelope;
  EadTone under, normal, over;
};
struct EadDrum {
  bool present = false;
  int release = 0, pan = 64;
  std::vector<std::pair<int, int>> envelope;
  EadTone tone;
};
struct EadBank {
  bool ok = false;
  size_t where = 0, samplesAt = 0;
  std::vector<EadSample> samples;
  std::vector<EadInstrument> instruments;
  std::vector<EadDrum> drums;
};

float floatAt(const uint8_t* p) {
  const uint32_t v = be32(p);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

// An "ALSeqFile": a revision, a count, then (place, length) for each entry, from the start of the file.
bool eadTable(const uint8_t* d, size_t size, size_t o, int revision, int& count) {
  if (o + 4 > size || u16(d + o) != revision) return false;
  count = u16(d + o + 2);
  if (count < 2 || count > 256 || o + 4 + size_t(count) * 8 > size) return false;
  if (be32(d + o + 4) != ((4 + uint32_t(count) * 8 + 15) & ~15u)) return false;
  for (int i = 0; i < count; ++i) {
    const uint32_t at = be32(d + o + 4 + i * 8), length = be32(d + o + 8 + i * 8);
    // (The samples of a hack with music of its own may be many: only the cartridge's end limits them.)
    if ((revision != 2 && (length > (4u << 20) || at > (16u << 20))) || at > size || length > size || o + at + length > size) return false;
  }
  return true;
}

EadBank eadBank(const uint8_t* d, size_t size, size_t ctl, int index, size_t samplesAt) {
  EadBank bank;
  const size_t entry = ctl + be32(d + ctl + 4 + index * 8), length = be32(d + ctl + 8 + index * 8);
  if (length < 20 || entry + length > size) return bank;
  const uint32_t instruments = be32(d + entry), drums = be32(d + entry + 4);
  const size_t body = entry + 16, end = entry + length;
  if (instruments > 128 || drums > 128 || body + 4 + size_t(instruments) * 4 > end) return bank;
  bank.where = entry, bank.samplesAt = samplesAt;
  auto room = [&](uint32_t offset, size_t need) { return offset != 0 && body + offset + need <= end; };
  std::map<uint32_t, int> known;
  auto sampleAt = [&](uint32_t offset) -> int {
    if (auto found = known.find(offset); found != known.end()) return found->second;
    if (!room(offset, 20)) return known[offset] = -1;
    const uint8_t* p = d + body + offset;
    EadSample s;
    s.at = uint32_t(samplesAt + be32(p + 4)), s.size = be32(p + 16);
    const uint32_t loop = be32(p + 8), book = be32(p + 12);
    if (s.size == 0 || s.size > (4u << 20) || !room(loop, 16) || !room(book, 8)) return known[offset] = -1;
    s.order = int(be32(d + body + book)), s.predictors = int(be32(d + body + book + 4));
    if (s.order < 1 || s.order > 8 || s.predictors < 1 || s.predictors > 16 || !room(book, 8 + size_t(s.order * s.predictors) * 16)) return known[offset] = -1;
    for (int i = 0; i < s.order * s.predictors * 8; ++i) s.book.push_back(s16(d + body + book + 8 + i * 2));
    s.loopStart = be32(d + body + loop), s.loopEnd = be32(d + body + loop + 4);
    s.loops = be32(d + body + loop + 8) != 0 && s.loopEnd > s.loopStart;
    bank.samples.push_back(std::move(s));
    return known[offset] = int(bank.samples.size()) - 1;
  };
  auto envelopeAt = [&](uint32_t offset) {
    std::vector<std::pair<int, int>> steps;
    for (int i = 0; i < 16 && room(offset + uint32_t(i) * 4, 4); ++i) {
      const int time = s16(d + body + offset + i * 4), level = s16(d + body + offset + i * 4 + 2);
      steps.emplace_back(time, level);
      if (time <= 0) break;
    }
    return steps;
  };
  auto toneAt = [&](const uint8_t* p) {
    EadTone t;
    if (be32(p)) t.sample = sampleAt(be32(p)), t.tuning = floatAt(p + 4);
    if (!(t.tuning > 0.001f && t.tuning < 1000.0f)) t.sample = -1;
    return t;
  };
  for (uint32_t i = 0; i < instruments; ++i) {
    EadInstrument in;
    const uint32_t at = be32(d + body + 4 + i * 4);
    if (room(at, 32)) {
      const uint8_t* p = d + body + at;
      in.low = p[1], in.high = p[2], in.release = p[3];
      in.envelope = envelopeAt(be32(p + 4));
      in.under = toneAt(p + 8), in.normal = toneAt(p + 16), in.over = toneAt(p + 24);
      in.present = in.normal.sample >= 0;
    }
    bank.instruments.push_back(std::move(in));
  }
  const uint32_t list = be32(d + body);
  for (uint32_t i = 0; i < drums && room(list, size_t(drums) * 4); ++i) {
    EadDrum drum;
    const uint32_t at = be32(d + body + list + i * 4);
    if (room(at, 16)) {
      const uint8_t* p = d + body + at;
      drum.release = p[0], drum.pan = p[1];
      drum.tone = toneAt(p + 4);
      drum.envelope = envelopeAt(be32(p + 12));
      drum.present = drum.tone.sample >= 0;
    }
    bank.drums.push_back(std::move(drum));
  }
  bank.ok = !bank.samples.empty();
  return bank;
}

// The later library's banks ("sound fonts": Ocarina of Time, Majora's Mask). A list of places at the font's start: its
// drums, its sound effects, then each instrument; instruments and drums as above, but a sample says itself how it is
// kept, how long it is and from which of the font's two sample banks it comes.
EadBank ootBank(const uint8_t* d, size_t size, size_t font, size_t length, int instruments, int drums, size_t first, size_t second, bool effects = true) {
  // (effects: the font's header has a place for its sound effects, as from Ocarina of Time on; Star Fox 64's and
  // Yoshi's Story's go straight from the drums to the instruments.)
  const size_t list = effects ? 8 : 4;
  EadBank bank;
  if (length < 8 || font + length > size) return bank;
  const size_t end = font + length;
  bank.where = font;
  auto room = [&](uint32_t offset, size_t need) { return offset != 0 && font + offset + need <= end; };
  std::map<uint32_t, int> known;
  auto sampleAt = [&](uint32_t offset) -> int {
    if (auto found = known.find(offset); found != known.end()) return found->second;
    if (!room(offset, 16)) return known[offset] = -1;
    const uint8_t* p = d + font + offset;
    const uint32_t bits = be32(p);
    const int codec = int(bits >> 28), medium = int(bits >> 26 & 3);
    EadSample s;
    s.size = bits & 0xFFFFFF;
    const size_t base = medium == 0 ? first : medium == 1 ? second : SIZE_MAX;
    // (0: packed four bits a sample; 2 and 5: 16-bit. Others, the two-bit packing and the echo's own, aren't played.)
    if (base == SIZE_MAX || s.size == 0 || (codec != 0 && codec != 2 && codec != 5) || base + be32(p + 4) + s.size > size) return known[offset] = -1;
    s.at = uint32_t(base + be32(p + 4)), s.plain = codec != 0;
    const uint32_t loop = be32(p + 8), book = be32(p + 12);
    if (!room(loop, 16)) return known[offset] = -1;
    s.loopStart = be32(d + font + loop), s.loopEnd = be32(d + font + loop + 4);
    s.loops = be32(d + font + loop + 8) != 0 && s.loopEnd > s.loopStart;
    if (!s.plain) {
      if (!room(book, 8)) return known[offset] = -1;
      s.bookAt = font + book;
      s.order = int(be32(d + font + book)), s.predictors = int(be32(d + font + book + 4));
      if (s.order < 1 || s.order > 8 || s.predictors < 1 || s.predictors > 16 || !room(book, 8 + size_t(s.order * s.predictors) * 16)) return known[offset] = -1;
      for (int i = 0; i < s.order * s.predictors * 8; ++i) s.book.push_back(s16(d + font + book + 8 + i * 2));
    }
    bank.samples.push_back(std::move(s));
    return known[offset] = int(bank.samples.size()) - 1;
  };
  auto envelopeAt = [&](uint32_t offset) {
    std::vector<std::pair<int, int>> steps;
    for (int i = 0; i < 16 && room(offset + uint32_t(i) * 4, 4); ++i) {
      const int time = s16(d + font + offset + i * 4), level = s16(d + font + offset + i * 4 + 2);
      steps.emplace_back(time, level);
      if (time <= 0) break;
    }
    return steps;
  };
  auto toneAt = [&](const uint8_t* p) {
    EadTone t;
    if (be32(p)) t.sample = sampleAt(be32(p)), t.tuning = floatAt(p + 4);
    if (!(t.tuning > 0.001f && t.tuning < 1000.0f)) t.sample = -1;
    return t;
  };
  for (int i = 0; i < instruments; ++i) {
    EadInstrument in;
    if (font + list + size_t(i) * 4 + 4 > end) break;
    const uint32_t at = be32(d + font + list + size_t(i) * 4);
    if (room(at, 32)) {
      const uint8_t* p = d + font + at;
      in.low = p[1], in.high = p[2], in.release = p[3];
      in.envelope = envelopeAt(be32(p + 4));
      if (in.low != 0) in.under = toneAt(p + 8);
      in.normal = toneAt(p + 16);
      if (in.high != 127) in.over = toneAt(p + 24);
      in.present = in.normal.sample >= 0;
    }
    bank.instruments.push_back(std::move(in));
  }
  const uint32_t drumList = be32(d + font);
  for (int i = 0; i < drums && room(drumList, size_t(drums) * 4); ++i) {
    EadDrum drum;
    const uint32_t at = be32(d + font + drumList + i * 4);
    if (room(at, 16)) {
      const uint8_t* p = d + font + at;
      drum.release = p[0], drum.pan = p[1];
      drum.tone = toneAt(p + 4);
      drum.envelope = envelopeAt(be32(p + 12));
      drum.present = drum.tone.sample >= 0;
    }
    bank.drums.push_back(std::move(drum));
  }
  bank.ok = !bank.samples.empty();
  return bank;
}

// The library's envelope (time, level) steps, in 240ths of a second, and its release, as our player's two levels.
void eadShape(const std::vector<std::pair<int, int>>& steps, int release, Sound& s, bool later, bool timed) {
  std::vector<std::pair<int, int>> ramps;
  for (const auto& [time, level] : steps) {
    if (time <= 0) break;
    ramps.emplace_back(time, std::clamp(level, 0, 32767));
  }
  const double unit = 1e6 / 240;
  // (The player squares a level. The later library squares its own, so it is given as it is.)
  const bool squared = later;
  auto strength = [squared](int level) { return int(std::lround(squared ? 127.0 * level / 32767 : 127 * std::sqrt(level / 32767.0))); };
  if (ramps.empty()) {
    s.attack = 0, s.decay = -1, s.attackLevel = 127, s.decayLevel = 127;
  } else {
    s.attack = int32_t(ramps[0].first * unit), s.attackLevel = strength(ramps[0].second);
    if (ramps.size() == 1) {
      s.decay = -1, s.decayLevel = s.attackLevel;
    } else {
      int time = 0;
      for (size_t i = 1; i < ramps.size(); ++i) time += ramps[i].first;
      s.decay = int32_t(time * unit), s.decayLevel = strength(ramps.back().second);
    }
  }
  if (!timed) {
    s.release = int32_t(256.0 / std::max(1, release) / 60.0 * 1e6);
    return;
  }
  // From Ocarina of Time on, a release is a number standing for a time, in sixtieths of a second (0: none at all).
  // (Star Fox 64 and Yoshi's Story still give a speed, as Mario 64 did: on Star Fox 64 the times rang on for seconds.)
  static const double kFastest[5] = {0.75, 0.66, 0.5, 0.33, 0.25};
  const int i = std::clamp(release, 0, 255);
  const double frames = i == 0 ? 600 : i < 16 ? 60.0 * (23 - i) : i < 128 ? 4.0 * (143 - i) : i < 251 ? 251.0 - i : kFastest[i - 251];
  s.release = int32_t(frames / 60 * 1e6);
}

// A note's pitch: the library plays a sample at tuning x 2^((note - 39) / 12) of the 32000 Hz output.
void eadPitch(Sound& s, double key, float tuning) {
  const double real = key - 12.0 * std::log2(double(tuning));
  s.keyBase = int(std::lround(real));
  s.detune = int(std::lround((s.keyBase - real) * 100));
}

struct EadMachine {
  const uint8_t* s;
  size_t size;
  const std::vector<int>& set;           // the banks this song may use, the last one first
  const std::vector<EadBank>& banks;
  // What is written down: a track for each channel and one for the tempo.
  std::vector<std::vector<Event>> tracks = std::vector<std::vector<Event>>(17);
  // (bank, instrument or 1000 for its drums, release or -1 for the instrument's own, envelope's place or 0) -> our instrument
  std::map<std::tuple<int, int, int, size_t>, int> programs;
  int notes = 0, dropped[4] = {};

  struct Script {
    bool on = false;
    size_t pc = 0;
    int wait = 0, depth = 0;
    size_t stack[8] = {};
    int turns[8] = {};
    std::map<size_t, int64_t> seen;
  };
  struct Layer : Script {
    int transpose = 0, velocity = 127, length = 0x80, step = 0, last = 0, instrument = -1, release = -1;
    size_t envelope = 0;
    bool legato = false;
    bool finished = true;
  };
  struct Channel : Script {
    int instrument = -1, bank = -1, volume = 127, scale = 128, pan = 64, transpose = 0, echo = 0, value = 0, release = -1;
    size_t envelope = 0;
    bool large = false;
    int io[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    size_t table = 0;
    Layer layers[4];
    int program = -1, sentVolume = -1, sentPan = -1, sentEcho = -1;
    int64_t loopFrom = -1, loopTo = -1;
    bool done = false;
  };
  Script seq;
  Channel channels[16];
  int transpose = 0, volume = 127, value = 0, variation = -1;
  int velocities[16] = {12, 25, 38, 51, 57, 64, 71, 76, 83, 89, 96, 102, 109, 115, 121, 127};
  int lengths[16] = {229, 203, 177, 151, 139, 126, 113, 100, 87, 74, 61, 48, 36, 23, 10, 0};
  int64_t tick = 0, acted = -1, loopFrom = -1, loopTo = -1;
  bool ended = false;

  EadMachine(const uint8_t* data, size_t length, const std::vector<int>& banksOfSong, const std::vector<EadBank>& all) : s(data), size(length), set(banksOfSong), banks(all) {}

  int u8(Script& c) { return c.pc < size ? s[c.pc++] : (c.on = false, 0); }
  int s8(Script& c) { return int8_t(u8(c)); }
  int u16_(Script& c) { const int a = u8(c); return a << 8 | u8(c); }
  int var(Script& c) { int v = u8(c); return v & 0x80 ? (v & 0x7F) << 8 | u8(c) : v; }

  // Calls, loops, jumps and branches are the same at every level. True when the command was one of them.
  bool flow(Script& c, int cmd, int value, bool& jumpedBack, size_t& target) {
    switch (cmd) {
      case 0xFC: { const int to = u16_(c); if (c.depth < 8) c.stack[c.depth++] = c.pc; c.pc = size_t(to); return true; }
      case 0xF8: { const int n = u8(c); if (c.depth < 8) c.turns[c.depth] = n ? n : 256, c.stack[c.depth++] = c.pc; return true; }
      case 0xF7:
        if (c.depth > 0) {
          if (--c.turns[c.depth - 1] > 0) c.pc = c.stack[c.depth - 1];
          else --c.depth;
        }
        return true;
      case 0xF6: if (c.depth > 0) --c.depth; return true;
      // (Mario Kart 64 and Wave Race 64: short jumps, forward or back from where the next command is.)
      case 0xF4: case 0xF3: case 0xF2: {
        if (cmd == 0xF2 && !newer) return false;
        const int by = s8(c);
        if ((cmd == 0xF3 && int8_t(value) != 0) || (cmd == 0xF2 && int8_t(value) >= 0)) return true;
        const size_t to = size_t(int64_t(c.pc) + by);
        if (by < 0) jumpedBack = true, target = to;
        c.pc = to;
        return true;
      }
      case 0xFB: case 0xFA: case 0xF9: case 0xF5: {
        const size_t to = size_t(u16_(c));
        const int v = int8_t(value);
        if ((cmd == 0xFA && v != 0) || (cmd == 0xF9 && v >= 0) || (cmd == 0xF5 && v < 0)) return true;
        if (cmd == 0xFB && to < c.pc) jumpedBack = true, target = to;
        c.pc = to;
        return true;
      }
    }
    return false;
  }

  int bankFor(int choice) const {
    if (set.empty()) return -1;
    return choice < 0 || size_t(choice) >= set.size() ? set.back() : set[set.size() - 1 - size_t(choice)];
  }

  void control(int track, int which, int amount) {
    Event e;
    e.tick = uint32_t(tick), e.kind = Event::Control, e.a = uint8_t(which), e.b = uint8_t(std::clamp(amount, 0, 127));
    tracks[size_t(track)].push_back(e);
  }
  void mixOf(int i, bool always = false) {
    Channel& c = channels[i];
    const int v = int(std::lround(127 * std::sqrt(std::clamp(c.volume / 127.0 * c.scale / 128.0 * volume / 127.0, 0.0, 1.0))));
    if (always || v != c.sentVolume) control(i, 7, v), c.sentVolume = v;
    if (always || c.pan != c.sentPan) control(i, 10, c.pan), c.sentPan = c.pan;
    if (always || c.echo != c.sentEcho) control(i, 91, c.echo), c.sentEcho = c.echo;
  }

  void play(int i, Layer& l, int cmdNote, int delay, int velocity, int gap) {
    Channel& c = channels[i];
    const int instrument = l.instrument >= 0 ? l.instrument : c.instrument;
    const int bank = c.bank >= 0 ? c.bank : bankFor(-1);
    if (later && instrument == 0x7E) return;  // (sound effects played as an instrument)
    if (instrument < 0 || bank < 0) { if (++dropped[0] < 6 && std::getenv("EADDEBUG")) std::fprintf(stderr, "  drop: tick %lld channel %d on %d pc %zx layer pc %zx instrument %d/%d bank %d\n", (long long)tick, i, int(c.on), c.pc, l.pc, l.instrument, c.instrument, bank); return; }
    if (velocity <= 0) return;
    int key;
    std::tuple<int, int, int, size_t> which;
    if (instrument == 0x7F) {
      key = cmdNote + c.transpose + l.transpose;
      which = {bank, 1000, -1, 0};
      if (key < 0 || size_t(key) >= banks[size_t(bank)].drums.size() || !banks[size_t(bank)].drums[size_t(key)].present) { ++dropped[1]; return; }
    } else {
      key = cmdNote + transpose + c.transpose + l.transpose;
      // A layer with an instrument of its own has its shape; otherwise the channel's, which may have been changed.
      const bool own = l.instrument >= 0;
      which = {bank, instrument, own ? l.release : (l.release >= 0 ? l.release : c.release), own ? l.envelope : (l.envelope ? l.envelope : c.envelope)};
      if (instrument >= 0x80 || size_t(instrument) >= banks[size_t(bank)].instruments.size() || !banks[size_t(bank)].instruments[size_t(instrument)].present) { ++dropped[2]; return; }
    }
    if (key < 0 || key > 127) { ++dropped[3]; return; }
    auto [place, fresh] = programs.try_emplace(which, int(programs.size()));
    (void)fresh;
    if (place->second > 255) return;
    if (c.program != place->second) {
      Event p;
      p.tick = uint32_t(tick), p.kind = Event::Program, p.a = uint8_t(place->second);
      tracks[size_t(i)].push_back(p);
      c.program = place->second;
      mixOf(i, true);
    }
    int length = l.legato ? delay : delay - (gap * delay >> 8);
    Event e;
    e.tick = uint32_t(tick), e.kind = Event::Note, e.a = uint8_t(key), e.b = uint8_t(std::clamp(velocity, 1, 127));
    e.value = uint32_t(std::max(1, length));
    tracks[size_t(i)].push_back(e);
    ++notes;
    if (trace && tick >= 769 && tick < 1600) std::fprintf(stderr, "n t%lld ch%d key %d vel %d len %d prog %d\n", (long long)tick, i, key, velocity, length, c.program);
  }

  void layer(int i, Layer& l) {
    Channel& c = channels[i];
    for (int guard = 0; guard < 4096 && l.on; ++guard) {
      const int cmd = u8(l);
      if (!l.on) break;
      if (cmd == 0xFF) {
        if (l.depth == 0) { l.on = false, l.finished = true; break; }
        l.pc = l.stack[--l.depth];
        continue;
      }
      bool back = false;
      size_t to = 0;
      if (flow(l, cmd, 0, back, to)) continue;
      if (cmd >= 0xC0) {
        switch (cmd & 0xF0) {
          case 0xD0: l.velocity = velocities[cmd & 15]; continue;
          case 0xE0: l.length = lengths[cmd & 15]; continue;
        }
        switch (cmd) {
          case 0xC0: l.wait = std::max(1, var(l)); return;
          case 0xC1: l.velocity = u8(l); continue;
          case 0xC2: l.transpose = s8(l); continue;
          case 0xC3: l.step = var(l); continue;
          case 0xC4: l.legato = true; continue;
          case 0xC5: l.legato = false; continue;
          case 0xC6: l.instrument = u8(l), l.release = -1, l.envelope = 0; continue;
          case 0xC7: { const int mode = u8(l); u8(l); if (mode & 0x80) u8(l); else var(l); continue; }
          case 0xC8: continue;
          case 0xC9: l.length = u8(l); continue;
          case 0xCA: u8(l); continue;
          case 0xCB: l.envelope = size_t(u16_(l)), l.release = u8(l); continue;
          case 0xCC: continue;
          case 0xCD: case 0xCE: u8(l); continue;
          case 0xCF: l.release = u8(l); continue;
          case 0xF1: if (newer) u8(l); continue;
          case 0xF0: continue;
          default: ++unknown; if (trace) std::fprintf(stderr, "t%lld channel %d layer: unknown %02x at %04zx\n", (long long)tick, i, cmd, l.pc - 1); l.on = false; return;  // not known: the layer stops rather than read rubbish
        }
      }
      // A note: the low six bits, with a delay, a velocity and a gap in one of three ways.
      const int note = cmd & 0x3F, kind = cmd & 0xC0;
      int delay, velocity = l.velocity, gap = l.length;
      if (c.large) {
        if (kind == 0x00) delay = var(l), velocity = u8(l), gap = u8(l);
        else if (kind == 0x40) delay = var(l), velocity = u8(l), gap = 0;
        else delay = l.last, velocity = u8(l), gap = u8(l);
      } else {
        delay = kind == 0x00 ? var(l) : kind == 0x40 ? (l.step ? l.step : l.last) : l.last;
      }
      if (delay <= 0) delay = 1;
      l.last = delay;
      play(i, l, note, delay, velocity, gap);
      l.wait = delay;
      return;
    }
    l.on = false;
  }

  void channel(int i) {
    Channel& c = channels[i];
    for (int guard = 0; guard < 4096 && c.on; ++guard) {
      const size_t at = c.pc;
      c.seen.try_emplace(at, tick);
      const int cmd = u8(c);
      if (!c.on) break;
      if (cmd == 0xFF) {
        if (c.depth == 0) { stopChannel(i); break; }
        c.pc = c.stack[--c.depth];
        continue;
      }
      if (cmd == 0xFE) { c.wait = 1; return; }
      if (cmd == 0xFD) { c.wait = std::max(1, var(c)); return; }
      if (cmd == 0xF3) { c.wait = 1 << 30; return; }
      bool back = false;
      size_t to = 0;
      if (flow(c, cmd, c.value, back, to)) {
        if (trace && back) std::fprintf(stderr, "t%lld channel %d jumps back to %04zx (seen %lld)\n", (long long)tick, i, to, c.seen.count(to) ? (long long)c.seen[to] : -1LL);
        if (back && cmd == 0xF4) back = true;
        if (back && c.loopTo < 0) {
          auto first = c.seen.find(to);
          if (first != c.seen.end() && first->second < tick) { c.loopFrom = first->second, c.loopTo = tick, c.on = false; return; }
        }
        continue;
      }
      if (cmd >= 0xC0 || (later && cmd >= 0xB0)) {
        switch (cmd) {
          case 0xF2: u8(c); continue;
          case 0xF1: if (newer) u8(c); continue;
          case 0xF0: continue;
          case 0xEF: if (!later) break; u16_(c), u8(c); continue;
          // (Filters, random numbers and the song's own tables: the numbers are read, none of it changes the notes.)
          case 0xB0: case 0xB2: case 0xB7: case 0xBC: if (!later) break; u16_(c); continue;
          case 0xB1: case 0xB4: case 0xB5: case 0xB6: if (!later) break; continue;
          case 0xB3: case 0xB8: case 0xB9: case 0xBA: if (!later) break; u8(c); if (cmd == 0xB8) c.value = 0; continue;
          case 0xBB: if (!later) break; u8(c), u16_(c); continue;
          case 0xCF: case 0xCE: if (!later) break; u16_(c); continue;
          case 0xCD: if (!later) break; { const int which = u8(c); if (which < 16) stopChannel(which); } continue;
          case 0xEE: {
            Event b;
            b.tick = uint32_t(tick), b.kind = Event::Bend, b.value = uint32_t(std::clamp(8192 + s8(c) * 64 / 12, 0, 16383));
            tracks[size_t(i)].push_back(b);
            continue;
          }
          case 0xED: u8(c); continue;
          case 0xEC: continue;
          case 0xEB: { const int b = u8(c), in = u8(c); c.bank = bankFor(b), c.instrument = in, c.release = -1, c.envelope = 0; continue; }
          case 0xEA: continue;
          case 0xE9: u8(c); continue;
          case 0xE8: case 0xE7: {
            Script from = c;
            Script& r = cmd == 0xE8 ? c : from;
            if (cmd == 0xE7) from.pc = size_t(u16_(c));
            u8(r), u8(r), u8(r);
            c.transpose = s8(r), c.pan = u8(r);
            u8(r);
            c.echo = std::min(127, u8(r));
            u8(r);
            mixOf(i);
            continue;
          }
          case 0xE6: case 0xE5: u8(c); continue;
          case 0xE4: if (c.table) { const size_t p = c.table + size_t(c.value) * 2; if (p + 2 <= size) { if (c.depth < 8) c.stack[c.depth++] = c.pc; c.pc = size_t(u16(s + p)); } } continue;
          case 0xE3: u8(c); continue;
          case 0xE2: case 0xE1: u8(c), u8(c), u8(c); continue;
          case 0xE0: c.scale = u8(c); mixOf(i); continue;
          case 0xDF: c.volume = u8(c); mixOf(i); continue;
          case 0xDE: u16_(c); continue;
          case 0xDD: c.pan = u8(c); mixOf(i); continue;
          case 0xDC: u8(c); continue;
          case 0xDB: c.transpose = s8(c); continue;
          case 0xDA: c.envelope = size_t(u16_(c)); continue;
          case 0xD9: c.release = u8(c); continue;
          case 0xD8: case 0xD7: case 0xD6: u8(c); continue;
          case 0xD4: c.echo = std::min(127, u8(c)); mixOf(i); continue;
          case 0xD3: {
            Event b;
            b.tick = uint32_t(tick), b.kind = Event::Bend, b.value = uint32_t(std::clamp(8192 + s8(c) * 64, 0, 16383));
            tracks[size_t(i)].push_back(b);
            continue;
          }
          case 0xD2: case 0xD1: case 0xD0: u8(c); continue;
          case 0xCC: c.value = s8(c); continue;
          case 0xCB: { const size_t p = size_t(u16_(c)) + size_t(uint8_t(c.value)); c.value = p < size ? int8_t(s[p]) : 0; continue; }
          case 0xCA: u8(c); continue;
          case 0xC9: c.value &= u8(c); continue;
          case 0xC8: c.value -= u8(c); continue;
          case 0xC7: { const int v = u8(c); const size_t p = size_t(u16_(c)); (void)v; (void)p; continue; }  // (the song writes into itself; not followed)
          case 0xC6: c.bank = bankFor(u8(c)); continue;
          case 0xC5: if (c.table) { const size_t p = c.table + size_t(c.value) * 2; if (p + 2 <= size) c.table = u16(s + p); } continue;
          case 0xC4: c.large = true; continue;
          case 0xC3: c.large = false; continue;
          case 0xC2: c.table = size_t(u16_(c)); continue;
          case 0xC1: c.instrument = u8(c), c.release = -1, c.envelope = 0; continue;
          default: break;
        }
        ++unknown;
        if (trace) std::fprintf(stderr, "t%lld channel %d: unknown %02x at %04zx\n", (long long)tick, i, cmd, c.pc - 1);
        stopChannel(i);
        return;
      }
      const int low = cmd & 15;
      if (later) {
        switch (cmd & 0xF0) {
          case 0x00: c.wait = std::max(1, low); return;  // a short wait
          case 0x10: continue;  // (a sample made ready)
          case 0x20: { const size_t to2 = size_t(u16_(c)); startChannel(low, to2); continue; }
          case 0x30: u8(c); continue;
          case 0x40: { const int k = u8(c); c.value = k < 8 ? channels[low].io[k] : -1; continue; }
          case 0x50: c.value -= low < 8 ? c.io[low] : 0; continue;
          case 0x60: c.value = low < 8 ? c.io[low] : 0; if (low < 2) c.io[low] = -1; continue;
          case 0x70:
            if (low < 8) { c.io[low] = c.value; continue; }
            { const int by = int16_t(u16_(c)); if (low - 8 < 4) startLayer(c.layers[low - 8], size_t(int64_t(c.pc) + by)); }  // a layer, by a place counted from here
            continue;
        }
        const int n = cmd & 7;
        switch (cmd & 0xF8) {
          case 0x80: c.value = n < 4 ? (c.layers[n].on ? 0 : 1) : -1; continue;
          case 0x88: { const size_t to2 = size_t(u16_(c)); if (n < 4) startLayer(c.layers[n], to2); continue; }
          case 0x90: if (n < 4) c.layers[n].on = false; continue;
          case 0x98: if (n < 4 && c.table && c.value != -1) { const size_t p = c.table + size_t(uint8_t(c.value)) * 2; if (p + 2 <= size) startLayer(c.layers[n], u16(s + p)); } continue;
        }
        ++unknown;
        if (trace) std::fprintf(stderr, "t%lld channel %d: unknown low %02x\n", (long long)tick, i, cmd);
        stopChannel(i);
        return;
      }
      switch (cmd & 0xF0) {
        case 0x00: c.value = low < 4 ? (c.layers[low].on ? 0 : 1) : 0; continue;
        case 0x10: { const size_t to2 = size_t(u16_(c)); startChannel(low, to2); continue; }
        case 0x20: stopChannel(low); continue;
        case 0x30: { const int v = u8(c); (void)v; continue; }
        case 0x40: u8(c); continue;
        case 0x50: c.value -= low < 8 ? c.io[low] : 0; continue;
        case 0x60: continue;
        case 0x70: if (low < 8) c.io[low] = c.value; continue;
        case 0x80: c.value = low < 8 ? c.io[low] : 0; if (low < 4 && low < 8) c.io[low] = -1; continue;
        case 0x90: { const size_t to2 = size_t(u16_(c)); if (low < 4) startLayer(c.layers[low], to2); continue; }
        case 0xA0: if (low < 4) c.layers[low].on = false; continue;
        case 0xB0: if (low < 4 && c.table) { const size_t p = c.table + size_t(c.value) * 2; if (p + 2 <= size) startLayer(c.layers[low], u16(s + p)); } continue;
      }
      ++unknown;
      if (trace) std::fprintf(stderr, "t%lld channel %d: unknown low %02x\n", (long long)tick, i, cmd);
      stopChannel(i);
      return;
    }
  }

  // A layer starts afresh; a channel started again keeps its instrument, volume and so on, but not its layers.
  void startLayer(Layer& l, size_t at) {
    l = Layer{};
    l.velocity = 0, l.length = 0x80;
    l.on = true, l.finished = false, l.pc = at;
  }
  void startChannel(int i, size_t at) {
    Channel& c = channels[i];
    c.on = true, c.pc = at, c.depth = 0, c.wait = 0, c.loopFrom = c.loopTo = -1;
    if (c.bank < 0) c.bank = bankFor(-1);
    for (Layer& l : c.layers) l.on = false;
    acted = tick;
  }
  void resetChannel(int i) {
    Channel& c = channels[i];
    const int sentVolume = c.sentVolume, sentPan = c.sentPan, sentEcho = c.sentEcho, program = c.program;
    c = Channel{};
    c.sentVolume = sentVolume, c.sentPan = sentPan, c.sentEcho = sentEcho, c.program = program;
    c.bank = bankFor(-1);
  }
  void stopChannel(int i) {
    channels[i].on = false;
    for (Layer& l : channels[i].layers) l.on = false;
  }

  bool trace = false;
  // Later games (Mario Kart 64, Wave Race 64) moved a few commands: F1 / F0 keep notes, F2 is a short jump.
  bool newer = false;
  bool later = false;  // and Ocarina of Time's library moved more: a channel's layers, waits and channel starts
  int unknown = 0;
  void sequence() {
    Script& c = seq;
    for (int guard = 0; guard < 4096 && c.on; ++guard) {
      const size_t at = c.pc;
      c.seen.try_emplace(at, tick);
      const int cmd = u8(c);
      if (trace) std::fprintf(stderr, "t%lld seq %04zx: %02x %02x %02x\n", (long long)tick, at, cmd, at + 1 < size ? s[at + 1] : 0, at + 2 < size ? s[at + 2] : 0);
      if (!c.on) break;
      if (cmd == 0xFF) {
        if (c.depth == 0) { ended = true; break; }
        c.pc = c.stack[--c.depth];
        continue;
      }
      if (cmd == 0xFE) { c.wait = 1; return; }
      if (cmd == 0xFD) { c.wait = std::max(1, var(c)); return; }
      bool back = false;
      size_t to = 0;
      if (flow(c, cmd, value, back, to)) {
        if (back) {
          auto first = c.seen.find(to);
          // (A loop of waiting alone is not the song's loop: only one in which a channel was started.)
          if (first != c.seen.end() && first->second < tick && acted >= first->second) { loopFrom = first->second, loopTo = tick, ended = true; return; }
        }
        continue;
      }
      if (cmd >= 0xC0) {
        switch (cmd) {
          case 0xF2: u8(c); continue;
          case 0xF1: if (newer) u8(c); continue;
          case 0xF0: continue;
          case 0xDF: transpose = s8(c); continue;
          case 0xDE: transpose += s8(c); continue;
          case 0xDD: base = u8(c); tempo(base + added); continue;
          case 0xDC: added = s8(c); tempo(base + added); continue;
          case 0xDB: volume = u8(c); for (int i = 0; i < 16; ++i) if (channels[i].on) mixOf(i); continue;
          case 0xDA: u8(c); u16_(c); continue;
          case 0xD9: u8(c); continue;
          case 0xD7: { const int mask = u16_(c); for (int i = 0; i < 16; ++i) if (mask >> i & 1) resetChannel(i); continue; }
          case 0xD6: { const int mask = u16_(c); for (int i = 0; i < 16; ++i) if (mask >> i & 1) stopChannel(i); continue; }
          case 0xD5: u8(c); continue;
          case 0xD4: continue;
          case 0xD3: u8(c); continue;
          case 0xD2: { const size_t p = size_t(u16_(c)); for (int k = 0; k < 16 && p + 16 <= size; ++k) velocities[k] = s[p + size_t(k)]; continue; }
          case 0xD1: { const size_t p = size_t(u16_(c)); for (int k = 0; k < 16 && p + 16 <= size; ++k) lengths[k] = s[p + size_t(k)]; continue; }
          case 0xD0: u8(c); continue;
          case 0xCC: value = s8(c); continue;
          case 0xC9: value &= u8(c); continue;
          case 0xC8: value -= u8(c); continue;
          default:
            if (later) {
              switch (cmd) {
                case 0xC4: u8(c), u8(c); continue;  // (starts another song: not followed)
                case 0xC5: u16_(c); continue;
                case 0xC6: ended = true; return;
                case 0xC7: u8(c), u16_(c); continue;
                case 0xCD: {
                  const size_t p = size_t(u16_(c)) + size_t(uint8_t(value)) * 2;
                  if (p + 2 <= size) { if (c.depth < 8) c.stack[c.depth++] = c.pc; c.pc = size_t(u16(s + p)); }
                  continue;
                }
                case 0xCE: u8(c); value = 0; continue;  // (a random number: the first)
              }
            }
            ++unknown;
            ended = true;
            return;
        }
      }
      const int low = cmd & 15;
      switch (cmd & 0xF0) {
        case 0x00: value = channels[low].on ? 0 : 1; continue;
        case 0x50: value -= variation; continue;
        case 0x70: variation = value; continue;
        case 0x80: value = variation; continue;
        case 0x90: { const size_t to2 = size_t(u16_(c)); startChannel(low, to2); continue; }
      }
      if (later) {
        switch (cmd & 0xF0) {
          case 0x40: stopChannel(low); continue;
          case 0x60: u8(c), u8(c); continue;
          case 0xA0: { const int by = int16_t(u16_(c)); startChannel(low, size_t(int64_t(c.pc) + by)); continue; }
          case 0xB0: u8(c), u16_(c); continue;
        }
      }
      ++unknown;
      ended = true;
      return;
    }
  }

  int bpm = 120, base = 120, added = 0;
  void tempo(int beats) {
    bpm = std::max(1, beats);
    Event e;
    e.tick = uint32_t(tick), e.kind = Event::Tempo, e.value = uint32_t(60000000 / bpm);
    tracks[16].push_back(e);
  }

  bool run(int64_t most) {
    seq.on = true;
    tempo(120);
    for (tick = 0; tick < most; ++tick) {
      if (!ended && seq.on) {
        if (seq.wait > 1) --seq.wait;
        else seq.wait = 0, sequence();
      }
      if (ended && loopTo >= 0) break;
      bool busy = !ended;
      for (int i = 0; i < 16; ++i) {
        Channel& c = channels[i];
        if (c.on) {
          if (c.wait > 1) --c.wait;
          else c.wait = 0, channel(i);
        }
        for (Layer& l : c.layers) {
          if (!l.on) continue;
          if (l.wait > 1) --l.wait;
          else l.wait = 0, layer(i, l);
        }
        bool layers = false;
        for (Layer& l : c.layers) layers |= l.on;
        busy |= c.on || layers;
      }
      if (ended && seq.on && loopTo < 0) {
        // The song's own program came to its end: everything stops.
        seq.on = false;
        break;
      }
      if (!busy) break;
    }
    return notes > 0;
  }

  // Each channel loops by itself, or all of them with the song.
  void close(Sequence& out) {
    const int64_t end = tick;
    for (int i = 0; i < 17; ++i) {
      auto& list = tracks[size_t(i)];
      int64_t from = -1, to = -1;
      if (i < 16 && channels[i].loopTo >= 0) from = channels[i].loopFrom, to = channels[i].loopTo;
      else if (loopTo >= 0) from = loopFrom, to = loopTo;
      if (to < 0 || list.empty()) continue;
      // Nothing after the loop's end; something right at its start, for the jump to land on.
      while (!list.empty() && int64_t(list.back().tick) > to) list.pop_back();
      size_t first = 0;
      while (first < list.size() && int64_t(list[first].tick) < from) ++first;
      Event mark;
      mark.tick = uint32_t(from), mark.kind = Event::Control, mark.a = 3, mark.b = 0;
      list.insert(list.begin() + ptrdiff_t(first), mark);
      Event jump;
      jump.tick = uint32_t(to), jump.kind = Event::Jump, jump.value = uint32_t(first), jump.round = uint32_t(to - from), jump.left = 255;
      list.push_back(jump);
    }
    (void)end;
    out.division = 48;
    out.tracks = std::move(tracks);
    out.noteCount = notes;
  }
};

// What a game of either library gives the song player below: where its songs are, which banks each song may use, and
// how to read a bank.
struct EadGame {
  std::vector<std::pair<size_t, size_t>> songs;  // place and length of each song in the cartridge (length 0: none)
  std::vector<std::vector<int>> sets;            // the banks each song may use, as the song numbers them
  std::function<EadBank(int)> read;              // reads a bank (each only once, when first needed)
  size_t banks = 0, where = 0;                   // how many banks; and the bank table's place, as a name for them
  bool later = false;                            // the later library (Star Fox 64 on)
  bool timed = false;                            // its releases are times (Ocarina of Time on), not speeds
  const char* way = "ead";
};

void eadSongs(N64Rom& rom, EadGame& game) {
  const uint8_t* d = rom.at(0);
  std::vector<EadBank> parsed(game.banks);
  std::vector<bool> tried(game.banks);
  auto setOf = [&](size_t n) {
    std::vector<int> set;
    for (int b : game.sets[n])
      if (b >= 0 && size_t(b) < game.banks) {
        if (!tried[size_t(b)]) tried[size_t(b)] = true, parsed[size_t(b)] = game.read(b);
        set.push_back(b);
      }
    return set;
  };
  // Which commands the songs use: Mario 64's, Mario Kart 64's (Star Fox 64 still has these, with the later fonts)
  // or Ocarina of Time's. Whichever leaves the fewest commands not understood in the first songs.
  bool newer = false, later = false;
  {
    int faults[3] = {0, 0, 0};
    for (size_t n = 0, tested = 0; n < game.songs.size() && tested < 8; ++n) {
      const auto [at, length] = game.songs[n];
      if (length < 64 || at + length > rom.size()) continue;
      ++tested;
      const std::vector<int> set = setOf(n);
      for (int way = game.later ? 1 : 0; way < (game.later ? 3 : 2); ++way) {
        EadMachine m(d + at, length, set, parsed);
        m.newer = way >= 1, m.later = way == 2;
        m.run(20000);
        faults[way] += m.unknown;
      }
    }
    const int way = game.later ? (faults[2] <= faults[1] ? 2 : 1) : (faults[1] < faults[0] ? 1 : 0);
    newer = way >= 1, later = way == 2;
    if (std::getenv("EADDEBUG")) std::fprintf(stderr, "ead faults older %d newer %d later %d\n", faults[0], faults[1], faults[2]);
  }

  for (size_t n = 0; n < game.songs.size(); ++n) {
    const auto [at, length] = game.songs[n];
    if (length < 4 || at + length > rom.size()) continue;
    const std::vector<int> set = setOf(n);
    if (set.empty()) continue;
    EadMachine m(d + at, length, set, parsed);
    m.newer = newer, m.later = later;
    if (const char* tr = std::getenv("EADTRACE")) m.trace = std::atoi(tr) == int(n);
    const bool ran = m.run(200000);
    if (std::getenv("EADDEBUG")) std::fprintf(stderr, "song %zu: set %zu banks, notes %d (dropped %d %d %d %d), unknown %d, ticks %lld, loop %lld-%lld\n", n, set.size(), m.notes, m.dropped[0], m.dropped[1], m.dropped[2], m.dropped[3], m.unknown, (long long)m.tick, (long long)m.loopFrom, (long long)m.loopTo);
    if (!ran || m.notes < 4) continue;
    Sequence q;
    m.close(q);
    q.where = at;
    // The instruments this song plays, in a bank of its own.
    Bank bank;
    bank.where = game.where, bank.place = int(n), bank.rate = 32000, bank.samplesAt = 0;
    std::map<std::pair<int, int>, int> waves;
    // An envelope the song itself holds: (time, level) steps at that place in its data.
    auto songEnvelope = [&](size_t place) {
      std::vector<std::pair<int, int>> steps;
      for (int k = 0; k < 16 && place + size_t(k) * 4 + 4 <= length; ++k) {
        const int time = s16(d + at + place + size_t(k) * 4), level = s16(d + at + place + size_t(k) * 4 + 2);
        steps.emplace_back(time, level);
        if (time <= 0) break;
      }
      return steps;
    };
    auto waveOf = [&](int b, int sample) {
      auto [place, fresh] = waves.try_emplace({b, sample}, int(bank.waves.size()));
      if (fresh) {
        const EadSample& e = parsed[size_t(b)].samples[size_t(sample)];
        Wave w;
        w.at = e.at, w.length = e.size, w.plain = e.plain;
        w.loops = e.loops, w.loopStart = e.loopStart, w.loopEnd = e.loopEnd;
        w.order = e.order, w.predictors = e.predictors, w.book = e.book;
        bank.waves.push_back(std::move(w));
      }
      return place->second;
    };
    bank.instruments.resize(m.programs.size());
    for (const auto& [which, program] : m.programs) {
      const auto& [bankIndex, instrumentIndex, releaseOverride, envelopePlace] = which;
      const EadBank& from = parsed[size_t(bankIndex)];
      Instrument& in = bank.instruments[size_t(program)];
      in.volume = 127, in.pan = 64, in.bendRange = 1200;  // (a bend reaches an octave either way)
      auto add = [&](const EadTone& tone, int keyMin, int keyMax, double key, const std::vector<std::pair<int, int>>& envelope, int release, int pan) {
        if (tone.sample < 0 || keyMin > keyMax) return;
        Sound s;
        s.keyMin = keyMin, s.keyMax = keyMax, s.pan = pan;
        eadPitch(s, key, tone.tuning);
        eadShape(envelope, release, s, game.later, game.timed);
        s.wave = waveOf(bankIndex, tone.sample);
        in.sounds.push_back(int(bank.sounds.size()));
        bank.sounds.push_back(s);
      };
      if (instrumentIndex == 1000) {
        for (size_t k = 0; k < from.drums.size() && k < 128; ++k) {
          const EadDrum& drum = from.drums[k];
          if (!drum.present) continue;
          // A drum sounds at its tuning whatever the note.
          add(drum.tone, int(k), int(k), double(k), drum.envelope, drum.release, drum.pan);
        }
        continue;
      }
      const EadInstrument& e = from.instruments[size_t(instrumentIndex)];
      const auto envelope = envelopePlace ? songEnvelope(envelopePlace) : e.envelope;
      const int release = releaseOverride >= 0 ? releaseOverride : e.release;
      const bool under = e.under.sample >= 0 && e.low > 0, over = e.over.sample >= 0 && e.high < 127;
      if (under) add(e.under, 0, e.low - 1, 39, envelope, release, 64);
      add(e.normal, under ? e.low : 0, over ? e.high : 127, 39, envelope, release, 64);
      if (over) add(e.over, e.high + 1, 127, 39, envelope, release, 64);
    }
    if (bank.sounds.empty()) continue;
    q.bank = int(rom.banks.size());
    rom.banks.push_back(std::move(bank));
    N64Song song;
    song.number = int(n) + 1;
    song.title = "Song " + std::to_string(n + 1);
    song.sequence = int(rom.sequences.size());
    rom.songs.push_back(song);
    rom.sequences.push_back(std::move(q));
  }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "%s songs %zu banks %zu\n", game.way, rom.songs.size(), rom.banks.size());
  if (rom.songs.empty()) return;
  rom.trackChannels = true;
  rom.way = game.way;
  rom.echo = echoOf(rom);
}

void ead(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  size_t ctl = 0, tbl = 0, seq = 0;
  int banks = 0, songs = 0;
  for (size_t o = 0x1000; o + 16 < size && !(ctl && tbl && seq); o += 16) {
    int n = 0;
    if (!ctl && eadTable(d, size, o, 1, n)) ctl = o, banks = n;
    else if (!seq && eadTable(d, size, o, 3, n)) seq = o, songs = n;
  }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "ead tables ctl=%zx seq=%zx\n", ctl, seq);
  if (!ctl || !seq) return;
  for (size_t o = 0x1000; o + 16 < size; o += 16) {
    int n = 0;
    if (eadTable(d, size, o, 2, n) && n == banks) { tbl = o; break; }
  }
  if (!tbl) return;
  // Which banks a song uses: a list of places, one for each song, to a count and that many banks.
  size_t sets = 0;
  for (size_t o = 0x1000; o + size_t(songs) * 2 < size && !sets; o += 2) {
    if (u16(d + o) != songs * 2) continue;
    bool fits = true;
    for (int i = 0; i < songs && fits; ++i) {
      const int at = u16(d + o + i * 2);
      if (o + size_t(at) >= size) { fits = false; break; }
      const int next = i + 1 < songs ? u16(d + o + i * 2 + 2) : at + 1 + d[o + size_t(at)];
      const int count = o + size_t(at) < size ? d[o + size_t(at)] : 0;
      fits = count >= 1 && count <= 20 && next == at + 1 + count && o + size_t(next) <= size;
      for (int k = 0; k < count && fits; ++k) fits = d[o + size_t(at) + 1 + size_t(k)] < banks;
    }
    if (fits) sets = o;
  }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "ead ctl=%zx tbl=%zx seq=%zx sets=%zx banks=%d songs=%d\n", ctl, tbl, seq, sets, banks, songs);
  if (!sets) return;
  EadGame game;
  game.banks = size_t(banks), game.where = ctl;
  for (int n = 0; n < songs; ++n) {
    game.songs.emplace_back(seq + be32(d + seq + 4 + n * 8), be32(d + seq + 8 + n * 8));
    std::vector<int> set;
    const size_t list = sets + u16(d + sets + n * 2);
    for (int k = 0; k < d[list]; ++k) set.push_back(d[list + 1 + size_t(k)]);
    game.sets.push_back(std::move(set));
  }
  game.read = [&](int i) { return eadBank(d, size, ctl, i, tbl + be32(d + tbl + 4 + i * 8)); };
  eadSongs(rom, game);
}

// --- Nintendo's later sound library: Ocarina of Time, Majora's Mask ---
// The songs, instrument banks ("fonts") and samples are three files of the cartridge, kept as they are; the tables
// that say where each one is sit in the game's code, which is packed (Yaz0). So: the cartridge's own list of files,
// then each large packed file unpacked until the tables are found in one.

// LZO1X, which newer hacks pack their files with: "LZO0", the unpacked size, then the stream. An instruction copies
// from what is already out and may bring up to three plain bytes along; how the lowest instructions (0-15) read depends
// on how many the one before brought (`plain`; 4 after a run of plain bytes).
std::vector<uint8_t> lzo(const uint8_t* d, size_t available) {
  std::vector<uint8_t> out;
  if (available < 12) return out;
  const size_t size = be32(d + 4);
  if (size > (32u << 20)) return out;
  out.reserve(size);
  size_t p = 8;
  bool good = true;
  auto byte = [&]() -> size_t { return p < available ? d[p++] : (good = false, 0); };
  auto literals = [&](size_t n) {
    if (n > available - p || n > size - out.size()) { good = false; return; }
    out.insert(out.end(), d + p, d + p + n), p += n;
  };
  auto copy = [&](size_t distance, size_t n) {
    if (distance > out.size() || n > size - out.size()) { good = false; return; }
    for (size_t k = 0; k < n; ++k) out.push_back(out[out.size() - distance]);
  };
  // A length that doesn't fit its bits goes on in the next bytes: each 0 is 255 more.
  auto longer = [&](size_t base) {
    size_t b;
    while ((b = byte()) == 0 && good) base += 255;
    return base + b;
  };
  size_t plain = 0;
  if (d[p] > 17) {
    const size_t n = byte() - 17;
    literals(n), plain = n < 4 ? n : 4;
  }
  while (good) {
    const size_t t = byte();
    size_t next;
    if (t >= 64) {
      const size_t high = byte();
      copy((high << 3) + ((t >> 2) & 7) + 1, t >= 128 ? 5 + ((t >> 5) & 3) : 3 + ((t >> 5) & 1)), next = t & 3;
    } else if (t >= 16) {
      const bool nearby = t >= 32;  // ("far" is a word of Android's zlib)
      const size_t bits = nearby ? t & 31 : t & 7, n = bits ? bits + 2 : longer(nearby ? 33 : 9);
      const size_t low = byte(), high = byte(), back = (high << 6) | (low >> 2);
      const size_t distance = nearby ? back + 1 : 16384 + ((t & 8) << 11) + back;
      if (!nearby && distance == 16384) break;  // the end
      copy(distance, n), next = low & 3;
    } else if (plain == 0) {
      literals(t ? t + 3 : longer(18)), plain = 4;
      continue;
    } else {
      const size_t high = byte();
      copy((high << 2) + (t >> 2) + (plain == 4 ? 2049 : 1), plain == 4 ? 3 : 2), next = t & 3;
    }
    if (good && next) literals(next);
    plain = next;
  }
  if (!good || out.size() != size) out.clear();
  return out;
}

std::vector<uint8_t> yaz0(const uint8_t* d, size_t available) {
  std::vector<uint8_t> out;
  if (available >= 12 && std::memcmp(d, "LZO0", 4) == 0) return lzo(d, available);
  if (available < 16 || std::memcmp(d, "Yaz0", 4) != 0) return out;
  const size_t size = be32(d + 4);
  if (size > (32u << 20)) return out;
  out.reserve(size);
  size_t p = 16;
  while (out.size() < size) {
    if (p >= available) return {};
    const uint8_t code = d[p++];
    for (int bit = 0; bit < 8 && out.size() < size; ++bit) {
      if (code & (0x80 >> bit)) {
        if (p >= available) return {};
        out.push_back(d[p++]);
        continue;
      }
      if (p + 2 > available) return {};
      const uint8_t b1 = d[p], b2 = d[p + 1];
      p += 2;
      const size_t distance = size_t((b1 & 15) << 8 | b2) + 1;
      size_t n = b1 >> 4;
      if (n == 0) {
        if (p >= available) return {};
        n = size_t(d[p++]) + 0x12;
      } else {
        n += 2;
      }
      if (distance > out.size()) return {};
      for (size_t k = 0; k < n && out.size() < size; ++k) out.push_back(out[out.size() - distance]);
    }
  }
  return out;
}

struct OotFile {
  uint32_t start = 0, end = 0, at = 0, packedEnd = 0;  // where it belongs, where it is in the cartridge (end 0: not packed)
};

// The cartridge's list of files: it begins with the first file, 0x1060 bytes at the very start.
std::vector<OotFile> ootFiles(const uint8_t* d, size_t size) {
  static const uint8_t kFirst[16] = {0, 0, 0, 0, 0, 0, 0x10, 0x60, 0, 0, 0, 0, 0, 0, 0, 0};
  for (size_t o = 0x1000; o + 32 <= std::min<size_t>(size, 0x200000); o += 16) {
    if (std::memcmp(d + o, kFirst, 16) != 0) continue;
    std::vector<OotFile> files;
    for (size_t e = o; e + 16 <= size && files.size() < 4096; e += 16) {
      const OotFile f{be32(d + e), be32(d + e + 4), be32(d + e + 8), be32(d + e + 12)};
      if (e > o && f.start == 0 && f.end == 0) break;
      if (f.end < f.start) { files.clear(); break; }
      files.push_back(f);
    }
    if (files.size() >= 8) return files;
  }
  return {};
}

// One of the tables: a count, twelve bytes of nothing, then sixteen bytes for each entry (place, length, where it is
// kept, and three numbers more). A length of 0 is another entry's name for the same thing: its place is that entry.
struct OotTable {
  size_t at = 0;
  int count = 0;
  uint32_t reach = 0;  // how far into its file the entries reach
};
bool ootTableAt(const uint8_t* c, size_t n, size_t o, OotTable& table) {
  if (o + 32 > n) return false;
  const int count = u16(c + o);
  if (count < 2 || count > 1024 || u16(c + o + 2) != 0 || be32(c + o + 4) != 0 || be32(c + o + 8) != 0 || be32(c + o + 12) != 0) return false;
  if (o + 16 + size_t(count) * 16 > n) return false;
  int real = 0;
  uint32_t reach = 0;
  for (int i = 0; i < count; ++i) {
    const uint8_t* e = c + o + 16 + size_t(i) * 16;
    const uint32_t place = be32(e), length = be32(e + 4);
    if (length > (16u << 20) || place > (64u << 20) || e[8] > 5 || e[9] > 5) return false;
    if (length) ++real, reach = std::max(reach, place + length);
    else if (place >= uint32_t(count)) return false;
  }
  if (real < 1) return false;
  table = {o, count, reach};
  return true;
}

// The three tables (songs, fonts, sample banks) and the list of fonts for each song, in a stretch of code.
bool ootFind(const uint8_t* c, size_t size, OotTable& songs, OotTable& fonts, OotTable& samples, size_t& sets) {
  sets = 0;
  std::vector<OotTable> found;
  for (size_t o = 0; o + 32 <= size; o += 16) {
    OotTable table;
    if (ootTableAt(c, size, o, table)) found.push_back(table), o += size_t(table.count) * 16;
  }
  // A font table's entries say how many instruments and drums the font has; a song table's don't. (When the two have
  // as many entries, as in Yoshi Story (Japan), that is what tells them apart.)
  auto fontLike = [&](const OotTable& t) {
    int used = 0, counted = 0;
    for (int i = 0; i < t.count; ++i) {
      const uint8_t* e = c + t.at + 16 + size_t(i) * 16;
      if (!be32(e + 4)) continue;
      ++used, counted += e[12] || e[13];
    }
    return used > 0 && counted * 2 > used;
  };
  // The song table is the one with a list of font numbers for each of its songs: a place for each song first. (The
  // list sits near the tables; looked for in the 64 KB round them.)
  for (const OotTable& candidate : found) {
    if (fontLike(candidate)) continue;
    const int n = candidate.count;
    const size_t from = candidate.at > 0x10000 ? candidate.at - 0x10000 : 0, to = std::min(size, candidate.at + 0x10000);
    for (size_t o = from; o + size_t(n) * 2 < to && !sets; o += 2) {
      if (u16(c + o) != n * 2) continue;
      bool fits = true;
      int highest = -1;
      for (int i = 0; i < n && fits; ++i) {
        const size_t list = o + u16(c + o + size_t(i) * 2);
        fits = list < size && c[list] >= 1 && c[list] <= 32 && list + 1 + c[list] <= size;  // (a sound-effects song may use 20 fonts)
        for (int k = 0; fits && k < c[list]; ++k) highest = std::max<int>(highest, c[list + 1 + size_t(k)]);
      }
      if (!fits || highest < 0) continue;
      // The fonts: another table with more entries than the highest font number, whose sample banks are in a third.
      for (const OotTable& f2 : found) {
        if (f2.at == candidate.at || f2.count <= highest || !fontLike(f2)) continue;
        int bankHighest = -1;
        bool sane = true;
        for (int i = 0; i < f2.count && sane; ++i) {
          const uint8_t* e = c + f2.at + 16 + size_t(i) * 16;
          if (!be32(e + 4)) continue;
          for (int k : {e[10], e[11]})
            if (k != 0xFF) bankHighest = std::max(bankHighest, k);
          sane = be32(e) < (16u << 20);
        }
        if (!sane || bankHighest < 0) continue;
        // The samples' files start and end at a multiple of 16; other lists of numbers that pass for a table don't. (Only
        // when there is none like that, any table.)
        auto whole = [&](const OotTable& t) {
          for (int i = 0; i < t.count; ++i) {
            const uint8_t* e = c + t.at + 16 + size_t(i) * 16;
            if (be32(e + 4) && ((be32(e) | be32(e + 4)) & 15)) return false;
          }
          return true;
        };
        for (const bool strict : {true, false}) {
          for (const OotTable& b : found)
            if (b.at != candidate.at && b.at != f2.at && b.count > bankHighest && (!sets || b.count < samples.count) && (!strict || whole(b))) songs = candidate, fonts = f2, samples = b, sets = o;
          if (sets) break;
        }
        if (sets) break;
      }
    }
    if (sets) break;
  }
  return sets != 0;
}

// An entry of one of the tables, following another entry's name for it (but not round in circles).
const uint8_t* ootEntry(const uint8_t* c, const OotTable& table, int i) {
  for (int hops = 0; hops < 4 && i >= 0 && i < table.count; ++hops) {
    const uint8_t* e = c + table.at + 16 + size_t(i) * 16;
    if (be32(e + 4)) return e;
    i = int(be32(e));
  }
  return nullptr;
}

// The songs, once the tables and the places of the three files are known.
void ootPlay(N64Rom& rom, const uint8_t* c, const OotTable& songs, const OotTable& fonts, const OotTable& samples, size_t sets, size_t fontBase, size_t songBase, size_t sampleBase, const char* way, bool effects = true) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  EadGame game;
  game.banks = size_t(fonts.count), game.where = fontBase, game.later = true, game.timed = effects, game.way = way;
  for (int n = 0; n < songs.count; ++n) {
    const uint8_t* e = c + songs.at + 16 + size_t(n) * 16;
    // (A song that is another's name is that song again: left out.)
    game.songs.emplace_back(be32(e + 4) ? songBase + be32(e) : 0, be32(e + 4));
    std::vector<int> set;
    const size_t list = sets + u16(c + sets + size_t(n) * 2);
    for (int k = 0; k < c[list]; ++k) set.push_back(c[list + 1 + size_t(k)]);
    game.sets.push_back(std::move(set));
  }
  game.read = [&](int i) {
    const uint8_t* e = ootEntry(c, fonts, i);
    if (!e) return EadBank{};
    auto bankPlace = [&](int k) -> size_t {
      const uint8_t* b = k == 0xFF ? nullptr : ootEntry(c, samples, k);
      return b ? sampleBase + be32(b) : SIZE_MAX;
    };
    return ootBank(d, size, fontBase + be32(e), be32(e + 4), e[12], e[13], bankPlace(e[10]), bankPlace(e[11]), effects);
  };
  eadSongs(rom, game);
}

// Where the three files are, when nothing says so (Star Fox 64, Yoshi's Story, 1080...): found by what is in them.
// The fonts by their own headers, the songs by their first command, the samples by their packed sound's frames.
bool ootPlaces(const uint8_t* d, size_t size, const uint8_t* c, const OotTable& songs, const OotTable& fonts, const OotTable& samples, size_t& fontBase, size_t& songBase, size_t& sampleBase, bool& effects) {
  fontBase = songBase = sampleBase = SIZE_MAX;
  size_t list = 8;
  // A font whose header fits: its drums' list and each instrument inside it, and the first instrument's tuning sane.
  auto fontFits = [&](size_t p, uint32_t length, int instruments, int drums) {
    if (p + length > size || length < 8) return false;
    if (drums > 0) {
      const uint32_t list = be32(d + p);
      if (list == 0 || list % 4 || size_t(list) + size_t(drums) * 4 > length) return false;
    }
    int present = 0;
    for (int i = 0; i < instruments; ++i) {
      if (list + size_t(i) * 4 + 4 > length) return false;
      const uint32_t at = be32(d + p + list + size_t(i) * 4);
      if (at == 0) continue;
      if (at % 4 || size_t(at) + 32 > length) return false;
      if (present++ == 0) {
        const uint8_t* in = d + p + at;
        const float tuning = floatAt(in + 20);
        if (in[1] > 127 || in[2] > 127 || !(tuning > 0.01f && tuning < 100.0f)) return false;
      }
    }
    return present > 0 || drums > 0;
  };
  std::vector<const uint8_t*> firstFonts;
  for (int i = 0; i < fonts.count && firstFonts.size() < 6; ++i) {
    const uint8_t* e = c + fonts.at + 16 + size_t(i) * 16;
    // (One with sound effects only has nothing to go by: Pokemon Stadium 2.)
    if (be32(e + 4) && (e[12] || e[13])) firstFonts.push_back(e);
  }
  // (1080 Snowboarding: the three begin at a multiple of 8.)
  for (size_t step = 16; step >= 8 && fontBase == SIZE_MAX; step -= 8)
  for (list = 8; list >= 4 && fontBase == SIZE_MAX; list -= 4)
    for (size_t b = 0; b + fonts.reach <= size && fontBase == SIZE_MAX; b += step) {
      bool all = !firstFonts.empty();
      for (const uint8_t* e : firstFonts)
        if (!(all = fontFits(b + be32(e), be32(e + 4), e[12], e[13]))) break;
      if (all) fontBase = b, effects = list == 8;
    }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later font file at %zx (effects list %d)\n", fontBase, int(effects));
  if (fontBase == SIZE_MAX) return false;
  // Songs begin by setting themselves up: commands from 0xC4 to 0xDF.
  std::vector<uint32_t> firstSongs;
  for (int i = 0; i < songs.count && firstSongs.size() < 12; ++i) {
    const uint8_t* e = c + songs.at + 16 + size_t(i) * 16;
    if (be32(e + 4) >= 16) firstSongs.push_back(be32(e));
  }
  const size_t step = fontBase % 16 ? 8 : 16;
  for (size_t b = fontBase % 16 ? 8 : 0; b + songs.reach <= size && songBase == SIZE_MAX && firstSongs.size() >= 3; b += step) {
    size_t good = 0;
    for (uint32_t at : firstSongs) good += d[b + at] >= 0xC4 && d[b + at] <= 0xDF;
    if (good + 1 >= firstSongs.size()) songBase = b;
  }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later song file at %zx\n", songBase);
  if (songBase == SIZE_MAX) return false;
  // Samples: a packed sample's frames each begin with a byte whose low half picks one of its predictors.
  struct Probe { uint32_t at, size; int predictors; };
  std::vector<Probe> probes;
  for (const uint8_t* e : firstFonts) {
    if (e[10] == 0xFF) continue;
    const uint8_t* bank = ootEntry(c, samples, e[10]);
    if (!bank) continue;
    const EadBank font = ootBank(d, size, fontBase + be32(e), be32(e + 4), e[12], e[13], be32(bank), SIZE_MAX, effects);
    for (const EadSample& s : font.samples)
      if (!s.plain && s.size >= 64 && probes.size() < 10) probes.push_back({s.at, s.size, s.predictors});
  }
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later sample probes %zu\n", probes.size());
  if (probes.size() < 3) return false;
  for (size_t b = 0; b + samples.reach <= size && sampleBase == SIZE_MAX; b += step) {
    bool all = true;
    for (const Probe& p : probes) {
      if (b + p.at + p.size > size) { all = false; break; }
      for (int k = 0; k < 4 && all; ++k) all = (d[b + p.at + size_t(k) * 9] & 15) < p.predictors;
      if (!all) break;
    }
    if (all) sampleBase = b;
  }
  return sampleBase != SIZE_MAX;
}

// A game with next to no notes: its songs are among the samples. The three files lie one after the other.
void recordings(N64Rom& rom, const OotTable& songs, const OotTable& fonts, const OotTable& samples, size_t fontBase, bool effects) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size(), songBase = (fontBase + fonts.reach + 15) & ~size_t(15), sampleBase = (songBase + songs.reach + 15) & ~size_t(15);
  if (sampleBase + samples.reach > size) return;
  std::set<uint32_t> seen;
  for (int f = 0; f < fonts.count; ++f) {
    const uint8_t* e = ootEntry(d, fonts, f);
    if (!e) continue;
    auto bankPlace = [&](int k) -> size_t {
      const uint8_t* b = k == 0xFF ? nullptr : ootEntry(d, samples, k);
      return b ? sampleBase + be32(b) : SIZE_MAX;
    };
    const EadBank font = ootBank(d, size, fontBase + be32(e), be32(e + 4), e[12], e[13], bankPlace(e[10]), bankPlace(e[11]), effects);
    for (const EadInstrument& in : font.instruments) {
      if (!in.present) continue;
      const EadSample& s = font.samples[size_t(in.normal.sample)];
      if (s.plain || s.size < 90 || !seen.insert(s.at).second) continue;
      // (Every frame begins with one of the predictors' numbers; else these are not the places.)
      for (uint32_t k = 0; k < 40 && k * 9 < s.size; ++k) if ((d[s.at + k * 9] & 15) >= s.predictors) { rom.streams.clear(); return; }
      N64Stream t;
      t.at = s.at, t.size = s.size / 9 * 9, t.book = int64_t(s.bookAt), t.samples = std::min<int64_t>(t.size / 9 * 16, s.loopEnd ? s.loopEnd : INT64_MAX);
      if (s.loops) t.loopStart = s.loopStart;
      t.rate = int(std::lround(in.normal.tuning * 32000 / 50) * 50);
      if (t.rate >= 4000 && t.rate <= 48000) rom.streams.push_back(t);
    }
  }
}

// The same library in a GameCube game (Animal Crossing; containers.cpp puts the program and the sound file together): a fourth list beside the three says how
// long the three parts of the sound file are. Their places there are known by it, and the lists count from the program's beginning.
void ootOnGameCube(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size(), at = be32(d + 4), length = be32(d + 8);
  if (at + length >= size) return;
  const uint8_t* c = d + at;
  const size_t sound = at + length;
  OotTable songs, fonts, samples, parts;
  size_t sets = 0;
  if (!ootFind(c, length, songs, fonts, samples, sets)) return;
  for (size_t o = 0; o + 64 <= length; o += 16) {
    if (!ootTableAt(c, length, o, parts) || parts.count != 3 || parts.reach + sound > size) continue;
    const uint8_t* e = c + o + 16;
    if (be32(e) || be32(e + 16) != be32(e + 4) || be32(e + 32) != be32(e + 16) + be32(e + 20)) continue;
    if (be32(e + 4) < songs.reach || be32(e + 20) < fonts.reach || be32(e + 36) < samples.reach) continue;
    ootPlay(rom, c, songs, fonts, samples, sets, sound + be32(e + 16), sound, sound + be32(e + 32), "jaudio");
    return;
  }
}

void oot(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  OotTable songs, fonts, samples;
  size_t sets = 0;
  const std::vector<OotFile> files = ootFiles(d, size);
  if (!files.empty()) {
    // The tables, looked for in the packed files from the largest down.
    std::vector<size_t> order;
    for (size_t i = 0; i < files.size(); ++i) {
      const OotFile& f = files[i];
      if (f.packedEnd && f.packedEnd != 0xFFFFFFFF && f.packedEnd > f.at && f.packedEnd <= size && f.end - f.start >= 0x40000 && f.end - f.start <= 0x400000) order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return files[a].end - files[a].start > files[b].end - files[b].start; });
    std::vector<uint8_t> code;
    for (size_t tries = 0; tries < order.size() && tries < 12 && !sets; ++tries) {
      const OotFile& f = files[order[tries]];
      code = yaz0(d + f.at, f.packedEnd - f.at);
      if (!code.empty()) ootFind(code.data(), code.size(), songs, fonts, samples, sets);
    }
    if (std::getenv("EADDEBUG")) std::fprintf(stderr, "oot files %zu songs %zx (%d) fonts %zx (%d) samples %zx (%d) sets %zx\n", files.size(), songs.at, songs.count, fonts.at, fonts.count, samples.at, samples.count, sets);
    if (sets) {
      // Which files the three tables point into: the unpacked file each fits, the earliest such (in these games, the
      // three right after the list of files).
      auto fileFor = [&](const OotTable& table) -> size_t {
        for (size_t i = 1; i < files.size(); ++i) {
          const OotFile& f = files[i];
          if (f.packedEnd == 0 && size_t(f.at) + (f.end - f.start) <= size && f.end - f.start >= table.reach && f.end - f.start - table.reach < 0x10000) return i;
        }
        return SIZE_MAX;
      };
      size_t fontFile = fileFor(fonts), songFile = fileFor(songs), sampleFile = fileFor(samples);
      // A hack that puts its own songs or samples behind the game reaches out of the file. The three lie one after the other.
      if ((fontFile == SIZE_MAX) + (songFile == SIZE_MAX) + (sampleFile == SIZE_MAX) < 3) {
        const size_t first = fontFile != SIZE_MAX ? fontFile : songFile != SIZE_MAX ? songFile - 1 : sampleFile - 2;
        if (first >= 1 && first + 2 < files.size() && !files[first].packedEnd && !files[first + 1].packedEnd && !files[first + 2].packedEnd) {
          if (fontFile == SIZE_MAX && files[first].at + size_t(fonts.reach) <= size) fontFile = first;
          if (songFile == SIZE_MAX && files[first + 1].at + size_t(songs.reach) <= size) songFile = first + 1;
          if (sampleFile == SIZE_MAX && files[first + 2].at + size_t(samples.reach) <= size) sampleFile = first + 2;
        }
      }
      if (std::getenv("EADDEBUG")) std::fprintf(stderr, "oot font file %zu song file %zu sample file %zu\n", fontFile, songFile, sampleFile);
      if (fontFile == SIZE_MAX || songFile == SIZE_MAX || sampleFile == SIZE_MAX) return;
      ootPlay(rom, code.data(), songs, fonts, samples, sets, files[fontFile].at, files[songFile].at, files[sampleFile].at, "oot");
      return;
    }
  }
  // No list of files, or the tables weren't in it: the tables as they lie in the cartridge.
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later: looking\n");
  if (!ootFind(d, size, songs, fonts, samples, sets)) return;
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later tables songs %zx fonts %zx samples %zx sets %zx\n", songs.at, fonts.at, samples.at, sets);
  size_t fontBase, songBase, sampleBase;
  bool effects = true;
  const bool placed = ootPlaces(d, size, d, songs, fonts, samples, fontBase, songBase, sampleBase, effects);
  if (std::getenv("EADDEBUG")) std::fprintf(stderr, "later songs %zx (%d) fonts %zx (%d) samples %zx (%d) sets %zx; files at %zx %zx %zx\n", songs.at, songs.count, fonts.at, fonts.count, samples.at, samples.count, sets, fontBase, songBase, sampleBase);
  if (!placed && fontBase != SIZE_MAX && songs.count <= 4) recordings(rom, songs, fonts, samples, fontBase, effects);
  if (!placed) return;
  ootPlay(rom, d, songs, fonts, samples, sets, fontBase, songBase, sampleBase, "later", effects);
}

#include "n64_wess.inc"
#include "n64_paper.inc"

// Each way of keeping music in turn, and where it was found (n64Found).
// --- The developer kit's own music library (libmus, by Software Creations) ---
// Harvest Moon 64, Mario Golf, Glover, Dr. Mario 64, Custom Robo, LEGO Racers… Its samples come in a pair of files: "N64
// PtrTables" (each sample's place, loop, coefficients and tuning) and "N64 WaveTables" (the samples). A song is a list
// of tracks, each with a stream of volumes and one of bends beside it, in one of two layouts: the first library's
// (Harvest Moon 64, Glover: the first track gives the tempo) and the later one's (headed 0x215, with a table that turns
// the songs' instrument numbers into samples and a track of its own for the tempo). 48 ticks a beat.

struct MusWaves {
  size_t ptr = 0, data = 0;
  std::vector<int> base, fine;  // each sample's tuning: semitones, and cents
  std::vector<Wave> waves;
};

bool musWaves(const N64Rom& rom, size_t ptr, size_t data, MusWaves& out) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  if (ptr + 0x30 > size || data >= size) return false;
  uint32_t count = be32(d + ptr + 0x20), baseAt = be32(d + ptr + 0x24), fineAt = be32(d + ptr + 0x28), listAt = be32(d + ptr + 0x2C);
  // The library's first version ("N64 PtrTables", no V2) has a count and the places, and no tunings (GT 64, Milo's Astro
  // Lanes, City-Tour GP).
  const bool plain = d[ptr + 13] != 'V';
  if (plain) count = be32(d + ptr + 0x10), listAt = 0x14, baseAt = fineAt = 0;
  if (count == 0 || count > 4096 || ptr + size_t(listAt) + count * 4 > size || ptr + size_t(baseAt) + count > size || ptr + size_t(fineAt) + count * 4 > size) return false;
  out.ptr = ptr, out.data = data;
  for (uint32_t k = 0; k < count; ++k) {
    out.base.push_back(plain ? 0 : int8_t(d[ptr + baseAt + k]));
    out.fine.push_back(plain ? 0 : int8_t(d[ptr + fineAt + k * 4]));
    Wave w;
    const uint32_t at = be32(d + ptr + listAt + k * 4);
    if (at && ptr + at + 0x14 <= size) {
      const uint8_t* p = d + ptr + at;
      w.at = be32(p), w.length = be32(p + 4), w.plain = p[8] == 1;
      const uint32_t loop = be32(p + 12), book = be32(p + 16);
      if (loop && ptr + loop + 12 <= size) {
        const uint8_t* l = d + ptr + loop;
        if (be32(l + 8) && be32(l + 4) > be32(l)) w.loops = true, w.loopStart = be32(l), w.loopEnd = be32(l + 4);
      }
      if (!w.plain) {
        if (book && ptr + book + 8 <= size) {
          const uint8_t* b = d + ptr + book;
          w.order = int(be32(b)), w.predictors = int(be32(b + 4));
          if (w.order < 1 || w.order > 8 || w.predictors < 1 || w.predictors > 16 || ptr + book + 8 + size_t(w.order * w.predictors) * 16 > size) w.length = 0;
          else for (int i = 0; i < w.order * w.predictors * 8; ++i) w.book.push_back(s16(b + 8 + i * 2));
        } else {
          w.length = 0;
        }
      }
      if (w.length > (8u << 20) || data + w.at + w.length > size) w.length = 0;
    }
    out.waves.push_back(std::move(w));
  }
  return true;
}

// Do these samples lie in that file? Each packed frame begins with a byte whose low half picks one of the sample's predictors.
double musFits(const N64Rom& rom, const MusWaves& w) {
  const uint8_t* d = rom.at(0);
  int good = 0, all = 0, seen = 0;
  for (const Wave& s : w.waves) {
    if (s.plain || s.length < 90) continue;
    for (size_t k = 0; k < 10; ++k, ++all) good += (d[w.data + s.at + k * 9] & 15) < s.predictors;
    if (++seen >= 24) break;
  }
  return all ? double(good) / all : 0;
}

// A level of the library's (velocity, volume, envelope), given to our player as it is: squared there, as Nintendo's own
// library does, it matched Zophar's recordings of Harvest Moon 64 and Dr. Mario 64 far better than taken plainly.
int musLevel(int v) { return std::clamp(v, 0, 127); }

struct MusSong {
  size_t where = 0;
  bool later = false;
  std::vector<size_t> tracks, volumes, bends;  // places in the cartridge, 0 for none
  size_t master = 0, envelopes = 0, drums = 0;
  std::vector<int> lookup;  // the later library: instrument number -> sample
};

// What a note is played with: a sample, an envelope (the place of its 7 bytes, 0 for none) and a drum's own place in the
// left-right (-1 when it has none).
using MusProgram = std::tuple<int, size_t, int>;

struct MusTrack {
  std::vector<Event> events;
  uint32_t end = 0;          // the tick it stops at (where it goes round, if it does)
  int64_t loopFrom = -1;     // the tick it goes round to, for ever
  std::vector<std::pair<uint32_t, int>> ranges;  // (tick, semitones) a bend reaches from then on
  bool broken = false;
};

MusTrack musTrack(const uint8_t* d, size_t size, size_t at, const MusSong& s, int channel, bool tempo,
                  std::map<MusProgram, int>& programs, int& notes) {
  MusTrack t;
  t.ranges.emplace_back(0, 2);
  auto length = [&](size_t& p) -> int {
    if (p >= size) return 0;
    if (d[p] & 0x80) { const int v = (d[p] & 0x7F) << 8 | (p + 1 < size ? d[p + 1] : 0); p += 2; return v; }
    return d[p++];
  };
  struct For { size_t at; uint32_t tick; size_t event; int left; };
  std::vector<For> fors;
  uint32_t tick = 0;
  int sample = 0, velocity = 127, fixedLength = 0, cut = -1, transpose = 0, drum = -1, program = -1;
  bool fixedVelocity = false;
  size_t envelope = 0;
  size_t p = at;
  for (int steps = 0; steps < 400000 && p < size; ++steps) {
    const int c = d[p++];
    if (c < 0x80) {
      int v = velocity;
      if (!fixedVelocity && p < size) {
        v = d[p] & 0x7F;
        if (d[p] & 0x80) fixedVelocity = true, velocity = v;
        ++p;
      }
      const int n = fixedLength ? fixedLength : length(p);
      if (c < 0x60 && n > 0 && v > 0) {
        int key = c + transpose, which = sample, pan = -1;
        size_t shape = envelope;
        if (drum >= 0 && s.drums) {
          const size_t e = s.drums + size_t(drum + c) * 6;
          if (e + 6 > size) { t.broken = true; break; }
          which = s.later && d[e + 1] < s.lookup.size() ? s.lookup[d[e + 1]] : d[e + 1];
          shape = s.envelopes ? s.envelopes + size_t(d[e + 3]) * 7 : 0;
          pan = d[e + 4] >> 1, key = d[e + 5] + transpose;
        }
        auto [place, fresh] = programs.try_emplace(MusProgram{which, shape, pan}, int(programs.size()));
        if (place->second < 256) {
          if (place->second != program) {
            Event e;
            e.tick = tick, e.kind = Event::Program, e.channel = uint8_t(channel), e.a = uint8_t(place->second);
            t.events.push_back(e);
            program = place->second;
          }
          Event e;
          e.tick = tick, e.kind = Event::Note, e.channel = uint8_t(channel);
          e.a = uint8_t(std::clamp(key + 24, 0, 127)), e.b = uint8_t(musLevel(v));
          e.value = uint32_t(cut >= 0 ? std::max(1, cut) : n);
          t.events.push_back(e);
          ++notes;
        }
      }
      tick += uint32_t(n);
      if (tick > (1u << 24)) { t.broken = true; break; }
      continue;
    }
    auto control = [&](int which, int value) {
      Event e;
      e.tick = tick, e.kind = Event::Control, e.channel = uint8_t(channel), e.a = uint8_t(which), e.b = uint8_t(std::clamp(value, 0, 127));
      t.events.push_back(e);
    };
    if (c == 0x80) break;
    if (c == 0x81) { const int v = length(p); sample = s.later && size_t(v) < s.lookup.size() ? s.lookup[size_t(v)] : v; continue; }
    if (c == 0x8B) { fixedLength = length(p); continue; }
    if (c == 0xA7) { length(p); continue; }
    if (c == 0x96) {
      if (fors.empty()) continue;
      For& f = fors.back();
      if (f.left == 255) { t.loopFrom = f.tick; break; }
      if (--f.left > 0) { p = f.at; continue; }
      fors.pop_back();
      continue;
    }
    static const int8_t kArgs[48] = {
      // 80  81  82  83  84  85  86  87  88  89  8A  8B  8C  8D  8E  8F
      0, 0, 1, 0, 7, 1, 2, 1, 3, 3, 0, 0, 0, 1, 0, 1,
      // 90  91  92  93  94  95  96  97  98  99  9A  9B  9C  9D  9E  9F
      1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 0, 1, 1, 0, 1, 0,
      // A0  A1  A2  A3  A4  A5  A6  A7  A8  A9  AA  AB  AC  AD  AE  AF
      0, -1, 1, 2, 2, 2, 1, 0, 1, 1, 1, 1, 0, -1, -1, -1};
    const int args = c < 0xB0 ? kArgs[c - 0x80] : c == 0xB0 ? 1 : -1;
    if (args < 0 || p + size_t(args) > size) { t.broken = true; break; }
    const uint8_t* a = d + p;
    p += size_t(args);
    switch (c) {
      case 0x84: envelope = size_t(a - d); break;
      case 0x85:
        if (tempo && a[0]) {
          Event e;
          e.tick = tick, e.kind = Event::Tempo, e.channel = uint8_t(channel), e.value = uint32_t(60000000 / a[0]);
          t.events.push_back(e);
        }
        break;
      case 0x86: cut = u16(a); break;
      case 0x87: cut = -1; break;
      case 0x8D: transpose = int8_t(a[0]); break;
      case 0x90: envelope = s.envelopes ? s.envelopes + size_t(a[0]) * 7 : 0; break;
      case 0x95: fors.push_back({p, tick, t.events.size(), a[0] ? a[0] : 255}); break;
      case 0x99: fixedVelocity = false; break;
      case 0x9A: fixedVelocity = true; break;
      case 0x9B: velocity = a[0] & 0x7F, fixedVelocity = true; break;
      case 0x9C: control(10, a[0] >> 1); break;
      case 0x9E: drum = a[0]; break;
      case 0x9F: drum = -1; break;
      case 0xA2: control(91, a[0]); break;
      case 0xA6: control(25, musLevel(a[0])); break;
      case 0xA8: t.ranges.emplace_back(tick, a[0]); break;
      case 0xAC: fixedLength = 0; break;
      default: break;
    }
    if (fors.size() > 16) { t.broken = true; break; }
  }
  t.end = tick;
  return t;
}

// A stream of volumes or bends: a value lasts one tick, or (top bit set) as long as the length after it, plus two.
void musStream(const uint8_t* d, size_t size, size_t at, size_t stop, uint32_t end, int channel, bool bend, const MusTrack& track,
               std::vector<Event>& out) {
  uint32_t tick = 0;
  int last = -1;
  for (size_t p = at; p < std::min(size, stop) && tick < end;) {
    const int b = d[p++];
    uint32_t n = 1;
    if (b & 0x80) {
      if (p >= size) break;
      n = d[p] & 0x80 ? uint32_t((d[p] & 0x7F) << 8 | (p + 1 < size ? d[p + 1] : 0)) + 2 : uint32_t(d[p]) + 2;
      p += d[p] & 0x80 ? 2 : 1;
    }
    const int v = b & 0x7F;
    Event e;
    e.tick = tick, e.channel = uint8_t(channel);
    if (bend) {
      int range = 2;
      for (const auto& [from, semitones] : track.ranges) if (from <= tick) range = semitones;
      // Our instruments all reach 24 semitones: the bend is scaled to the range the track asked for.
      e.kind = Event::Bend, e.value = uint32_t(std::clamp(8192 + (v - 64) * 128 * range / 24, 0, 16383));
      if (int(e.value) != last) out.push_back(e), last = int(e.value);
    } else {
      e.kind = Event::Control, e.a = 7, e.b = uint8_t(musLevel(v));
      if (e.b != last) out.push_back(e), last = e.b;
    }
    tick += n;
  }
}

#include "n64_unpack.inc"

// The rate the game mixes its sound at: the library's pitches count from it (Gex 64 at 22050 played 6.4 semitones too high
// when taken for 32000, as Harvest Moon 64 is). A game gives it to the library in a struct of a dozen numbers, written with
// one store after another: the rate is a constant whose store has others right before and after its place.
int musRate(const N64Rom& rom, int otherwise = 32000) {
  static const int kRates[] = {11025, 16000, 18900, 19200, 20000, 22050, 22500, 24000, 28800, 32000, 44100, 48000};
  const uint8_t* d = rom.at(0);
  const size_t from = 0x1000, count = (std::min<size_t>(rom.size(), 0x401000) - std::min<size_t>(rom.size(), from)) / 4;
  auto word = [&](size_t i) { return be32(d + from + i * 4); };
  int best = 0, sure = 0;
  std::map<int, int> loaded;
  std::set<int> stored;
  for (size_t i = 0; i < count; ++i) {
    const uint32_t x = word(i);
    if ((x >> 21) != 0x120 && (x >> 21) != 0x1A0) continue;  // addiu / ori rt, zero, value
    const int value = int(x & 0xFFFF);
    if (std::find(std::begin(kRates), std::end(kRates), value) == std::end(kRates)) continue;
    ++loaded[value];
    const uint32_t rt = x >> 16 & 31;
    for (size_t j = i + 1; j < std::min(count, i + 26); ++j) {
      const uint32_t y = word(j);
      if (y >> 26 == 0x2B && (y >> 16 & 31) == rt) {
        std::set<uint32_t> near;
        for (size_t k = i > 40 ? i - 40 : 0; k < std::min(count, j + 40); ++k) if (const uint32_t z = word(k); z >> 26 == 0x2B && (z >> 21 & 31) == (y >> 21 & 31)) near.insert(z & 0xFFFF);
        int beside = 0;
        for (int q : {-3, -2, -1, 1, 2, 3, 4}) beside += int(near.count((y + uint32_t(q * 4)) & 0xFFFF));
        if (beside > sure) sure = beside, best = value;
        stored.insert(value);
        break;
      }
      if ((y >> 26 == 9 || y >> 26 == 13 || y >> 26 == 15) && (y >> 16 & 31) == rt) break;
    }
  }
  if (sure >= 5) return best;
  // Not told that way: the one usual rate its code has at all.
  std::vector<int> usual;
  for (int v : {22050, 32000, 44100}) if (loaded.count(v)) usual.push_back(v);
  if (usual.size() == 1 && stored.count(usual[0])) return usual[0];
  // The library's settings, kept as plain numbers (mus_config): how many updates, the output's speed, how many commands, the
  // frames between two pieces, and how many buffers of which size. (Only when the code doesn't say: Custom Robo has such a
  // block and stores another speed over it; Evangelion's code names 32,000 only for something else. Checked by the songs' tuning, scratch/n64/tune2.py.)
  const auto at = [&](size_t o) { return be32(rom.at(0) + o); };
  for (size_t o = 0x1000; o + 24 < std::min<size_t>(rom.size(), 0x400000); o += 4) {
    const uint32_t v = at(o);
    if (v < 8000 || v > 48000 || std::find(std::begin(kRates), std::end(kRates), int(v)) == std::end(kRates)) continue;
    const uint32_t updates = at(o - 4), commands = at(o + 4), frames = at(o + 8), buffers = at(o + 12), bytes = at(o + 16);
    if (updates >= 16 && updates <= 2048 && commands >= 512 && commands <= 0x8000 && frames >= 1 && frames <= 4 && buffers >= 4 && buffers <= 1024 && bytes >= 128 && bytes <= 8192 && bytes % 64 == 0) return int(v);
  }
  return usual.size() == 1 ? usual[0] : otherwise;
}

// The library's sample tables, each with the file its samples lie in.
std::vector<MusWaves> musSets(const N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  std::vector<MusWaves> sets;
  auto all = [&](const char* tag) {
    std::vector<size_t> at;
    const size_t n = std::strlen(tag);
    for (const uint8_t* p = d; (p = static_cast<const uint8_t*>(std::memchr(p, tag[0], size_t(d + size - p)))) && size_t(p - d) + 16 <= size; ++p)
      if (!std::memcmp(p, tag, n)) at.push_back(size_t(p - d));
    return at;
  };
  const std::vector<size_t> ptrs = all("N64 PtrTables"), datas = all("N64 WaveTables");
  if (ptrs.empty() || datas.empty()) return sets;
  for (size_t i = 0; i < ptrs.size(); ++i) {
    if (scanStopped()) return {};
    MusWaves w;
    if (ptrs.size() == datas.size() && rom.unpacked.empty()) {
      if (musWaves(rom, ptrs[i], datas[i], w)) sets.push_back(std::move(w));
      continue;
    }
    // (Mia Hamm Soccer 64: six lists of samples and five files. Mega Man 64: 91 packed lists, their files lie open.) The
    // file after the list, when the list fits it; else the nearest that it fits.
    std::vector<size_t> near = datas;
    const size_t here = rom.source(ptrs[i]);
    auto away = [&](size_t at) { at = rom.source(at); return at >= here ? at - here : (here - at) * 4; };
    std::sort(near.begin(), near.end(), [&](size_t a, size_t b) { return away(a) < away(b); });
    for (size_t at : near) {
      MusWaves one;
      if (!musWaves(rom, ptrs[i], at, one) || musFits(rom, one) < 0.97) continue;
      w = std::move(one);
      break;
    }
    if (!w.waves.empty()) sets.push_back(std::move(w));
  }
  if (std::getenv("N64DEBUG")) for (const MusWaves& w : sets) std::fprintf(stderr, "set %zx (%zx) %zx %zu samples\n", w.ptr, rom.source(w.ptr), w.data, w.waves.size());
  return sets;
}

// How long one wave of a sample lasts, in samples; 0 when it has no pitch.
double musPeriod(const std::vector<int16_t>& pcm, bool loops, size_t loopStart) {
  constexpr int kWindow = 1024, kMost = 600;
  if (int(pcm.size()) < kWindow + kMost + 64) return 0;
  const size_t last = pcm.size() - kWindow - kMost, at = loops ? std::min<size_t>(loopStart, last) : last / 3;
  const int16_t* x = pcm.data() + at;
  double sum = 0, power = 0;
  for (int k = 0; k < kWindow; ++k) power += double(x[k]) * x[k];
  if (power < 5e7) return 0;
  std::vector<double> d(size_t(kMost) + 1);
  for (int lag = 1; lag <= kMost; ++lag) {
    double all = 0;
    for (int k = 0; k < kWindow; ++k) { const double e = double(x[k]) - x[k + lag]; all += e * e; }
    sum += all, d[size_t(lag)] = all * lag / std::max(sum, 1.0);
  }
  for (int lag = 8; lag < kMost; ++lag) {
    if (d[size_t(lag)] >= 0.15 || d[size_t(lag)] > d[size_t(lag) + 1]) continue;
    const double a = d[size_t(lag) - 1], b = d[size_t(lag)], c = d[size_t(lag) + 1];
    return a - 2 * b + c > 1e-9 ? lag + 0.5 * (a - c) / (a - 2 * b + c) : lag;
  }
  return 0;
}

// A song as it was read, before its instruments are known.
struct MusFound {
  size_t number = 0;                   // which of the songs
  Sequence notes;
  std::map<MusProgram, int> programs;  // what it asks for, and the program number that got
  std::map<int, double> suits;         // the sets that have every sample it asks for, and how well each one suits
};

// How well a sample set suits a song: what each sign says, 0 to 1.
struct MusSigns {
  double reach = 1;  // of its notes, how many play their sample no faster than the console can (twice)
  double hold = 1;   // of the time they last, how much the samples can sound (they go round, or are long enough)
  double drums = 1;  // of its drum strokes, how many hit a sample that does not go round
  double clear = 1;  // of its notes, how many have a sample with a pitch
  double tune = 1;   // how well these agree on one tuning
};

// A song's notes, each kind once: instrument, key and how long it lasts (seconds), and how often.
struct MusNote { MusProgram program; int key; double time; int times; };

std::vector<MusNote> musNotes(const MusFound& f) {
  std::vector<MusProgram> byPlace(f.programs.size());
  for (const auto& [program, place] : f.programs) byPlace[size_t(place)] = program;
  double beat = 0.5;
  std::map<std::tuple<int, int, uint32_t>, int> notes;
  bool timed = false;
  for (const auto& track : f.notes.tracks) {
    int place = -1;
    for (const Event& e : track) {
      if (e.kind == Event::Tempo && e.value && !timed) beat = e.value / 1e6, timed = true;
      if (e.kind == Event::Program) place = e.a;
      if (e.kind == Event::Note && place >= 0 && size_t(place) < byPlace.size()) ++notes[{place, e.a, e.value}];
    }
  }
  std::vector<MusNote> out;
  for (const auto& [note, times] : notes) out.push_back({byPlace[size_t(std::get<0>(note))], std::get<1>(note), std::get<2>(note) * beat / 48, times});
  return out;
}

template <class Period>
MusSigns musSigns(const std::vector<MusNote>& notes, const MusWaves& set, int rate, Period&& period) {
  double lasts = 0, sounds = 0, strokes = 0, single = 0, all = 0, near = 0, pitched = 0, re = 0, im = 0;
  for (const auto& [program, key, time, times] : notes) {
    const auto& [which, shape, pan] = program;
    const Wave& w = set.waves[size_t(which)];
    if (pan >= 0) { strokes += times, single += w.loops ? 0 : times; continue; }
    const double speed = std::pow(2.0, (key - 24 + set.base[size_t(which)] + set.fine[size_t(which)] / 100.0 - 48) / 12);
    const double has = w.loops ? time : double(w.plain ? w.length / 2 : w.length / 9 * 16) / (rate * speed);
    lasts += times * time, sounds += times * std::min(time, has), all += times, near += speed < 2.02 ? times : 0;
    if (const double one = period(which); one > 0) {
      const double turn = 12 * std::log2(rate * speed / one / 440) * 2 * kPi;
      pitched += times, re += times * std::cos(turn), im += times * std::sin(turn);
    }
  }
  MusSigns s;
  if (lasts > 0) s.hold = sounds / lasts;
  if (strokes > 0) s.drums = single / strokes;
  if (all > 0) s.reach = near / all, s.clear = pitched / all;
  if (pitched > 0) s.tune = std::sqrt(re * re + im * im) / pitched;
  return s;
}

// Which sample set each song was written for. A game may have many: the sound effects' (whose samples answer to the same
// numbers), one for every place of the game, one a song. Each song asks for its samples by number only, so that all sets with
// enough samples would do. Weighed against recordings of sixteen games' soundtracks (docs/soundtrack-methods.md): how the
// notes suit the samples; how much of a set the game's songs use at all; the set in front of the song (or behind it), where
// the two take turns in the cartridge; and what the other songs choose.
std::vector<int> musChoose(N64Rom& rom, const std::vector<MusWaves>& sets, const std::vector<MusSong>& songs, std::vector<MusFound>& found, int rate) {
  const size_t count = sets.size();
  std::map<std::pair<int, int>, double> periods;  // by set and sample
  auto period = [&](int set, int which) {
    const auto [it, fresh] = periods.try_emplace({set, which}, 0.0);
    if (fresh) {
      Wave w = sets[size_t(set)].waves[size_t(which)];
      Bank b;
      b.samplesAt = sets[size_t(set)].data;
      w.length = std::min<uint32_t>(w.length, w.plain ? 40000 : 11250);
      rom.decode(b, w);
      it->second = musPeriod(w.pcm, w.loops, w.loopStart);
    }
    return it->second;
  };
  std::vector<size_t> place(count), order(count), real(count);
  std::vector<std::set<int>> asked(count);
  for (size_t k = 0; k < count; ++k) {
    place[k] = rom.source(sets[k].ptr), order[k] = k;
    for (const Wave& w : sets[k].waves) real[k] += w.length > 0;
  }
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return place[a] < place[b]; });
  for (MusFound& f : found) {
    for (size_t k = 0; k < count; ++k) {
      const bool fits = std::all_of(f.programs.begin(), f.programs.end(), [&](const auto& p) {
        const int which = std::get<0>(p.first);
        return which >= 0 && size_t(which) < sets[k].waves.size() && sets[k].waves[size_t(which)].length;
      });
      if (!fits) continue;
      f.suits[int(k)] = 0;
      for (const auto& [program, number] : f.programs) asked[k].insert(std::get<0>(program));
    }
  }
  std::vector<int> nearest(found.size(), -1), chosen = nearest, side[2] = {nearest, nearest};
  for (size_t i = 0; i < found.size(); ++i) {
    const size_t at = rom.source(songs[found[i].number].where);
    size_t away = SIZE_MAX;
    for (const auto& [k, suit] : found[i].suits) if (const size_t apart = place[size_t(k)] > at ? place[size_t(k)] - at : at - place[size_t(k)]; apart < away) nearest[i] = k, away = apart;
  }
  // The database knows better: the set each song was checked with.
  if (!rom.wanted.empty() && !std::getenv("N64SET")) {
    for (size_t i = 0; i < found.size(); ++i) {
      chosen[i] = nearest[i];
      const auto wanted = rom.wanted.find(int(found[i].number));
      if (wanted != rom.wanted.end()) for (const auto& [k, suit] : found[i].suits) if (sets[size_t(k)].ptr == wanted->second) chosen[i] = k;
    }
    return chosen;
  }
  // Songs and sets taking turns: every song has its set right in front of it, or right behind.
  std::pair<size_t, size_t> turns[2] = {};
  for (int way = 0; way < 2; ++way) {
    std::set<int> different;
    for (size_t i = 0; i < found.size(); ++i) {
      const size_t at = rom.source(songs[found[i].number].where);
      for (size_t k : order) {
        if (way == 0 && place[k] < at) side[0][i] = int(k);
        if (way == 1 && place[k] > at && side[1][i] < 0) side[1][i] = int(k);
      }
      if (side[way][i] >= 0 && found[i].suits.count(side[way][i])) ++turns[way].first, different.insert(side[way][i]);
    }
    turns[way].second = different.size();
  }
  const int way = turns[1] > turns[0];
  const bool taking = turns[way].second >= 3 && turns[way].second * 4 >= found.size();
  auto nextTo = [&](size_t i, int k) { return side[way][i] == k || (side[1 - way][i] == k && !found[i].suits.count(side[way][i])); };
  for (size_t i = 0; i < found.size(); ++i) {
    MusFound& f = found[i];
    if (f.suits.size() < 2) continue;
    std::set<int> own;
    for (const auto& [program, number] : f.programs) own.insert(std::get<0>(program));
    const std::vector<MusNote> notes = musNotes(f);
    for (auto& [k, suit] : f.suits) {
      const MusSigns s = musSigns(notes, sets[size_t(k)], rate, [&, set = k](int which) { return period(set, which); });
      const double size = double(sets[size_t(k)].waves.size());
      suit = 4 * std::max(0.0, 1 - 5 * (1 - s.reach)) + 2 * s.hold + s.drums + s.tune * std::min(1.0, 4 * s.clear) +
             1.5 * std::min(1.0, double(asked[size_t(k)].size()) / double(std::max<size_t>(1, real[size_t(k)]))) + double(own.size()) / size * std::min(1.0, size / 8) +
             (taking && nextTo(i, k) ? 2.5 : 0) + (nearest[i] == k ? 0.2 : 0);
      if (std::getenv("N64DEBUG")) std::fprintf(stderr, "SUITS song %zu set %d@%zx reach %.2f hold %.2f drums %.2f clear %.2f tune %.2f: %.2f\n", f.number + 1, k, sets[size_t(k)].ptr, s.reach, s.hold, s.drums, s.clear, s.tune, suit);
    }
  }
  // The songs decide together: a set that suits many of them is likelier for the next one too. (Not where each has its own.)
  std::vector<double> share(count, 1.0 / double(count));
  auto weigh = [&](const MusFound& f, int k, double most) { return share[size_t(k)] * std::exp(5 * (f.suits.at(k) - most)); };
  for (int round = 0; round <= 10; ++round) {
    std::vector<double> next(count, 0.02);
    double total = 0;
    for (size_t i = 0; i < found.size(); ++i) {
      const MusFound& f = found[i];
      double most = -1, all = 0, best = -1;
      for (const auto& [k, suit] : f.suits) most = std::max(most, suit);
      for (const auto& [k, suit] : f.suits) {
        const double w = weigh(f, k, most);
        all += w;
        if (w > best) best = w, chosen[i] = k;
      }
      for (const auto& [k, suit] : f.suits) next[size_t(k)] += weigh(f, k, most) / all;
    }
    if (taking) break;
    for (double v : next) total += v;
    for (size_t k = 0; k < count; ++k) share[k] = next[k] / total;
  }
  if (const char* ask = std::getenv("N64SET")) {  // (for tests: "nearest", or a set's number)
    for (size_t i = 0; i < found.size(); ++i) {
      if (ask[0] == 'n') chosen[i] = nearest[i];
      else if (ask[0] >= '0' && ask[0] <= '9') chosen[i] = found[i].suits.count(std::atoi(ask)) ? std::atoi(ask) : -1;
    }
  }
  if (std::getenv("N64DEBUG")) {
    if (taking) std::fprintf(stderr, "TURNS the set %s\n", way ? "behind" : "in front");
    for (size_t i = 0; i < found.size(); ++i) {
      std::fprintf(stderr, "CHOICE song %zu at %zx: set %d", found[i].number + 1, songs[found[i].number].where, chosen[i]);
      if (chosen[i] >= 0) std::fprintf(stderr, "@%zx", sets[size_t(chosen[i])].ptr);
      std::fprintf(stderr, " of %zu%s\n", found[i].suits.size(), chosen[i] != nearest[i] ? " CHANGED" : "");
    }
  }
  return chosen;
}

void libmusIn(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  const std::vector<MusWaves> sets = musSets(rom);
  if (sets.empty()) return;
  // The songs, by their heads.
  std::vector<MusSong> songs;
  auto inside = [&](size_t o, uint32_t v) { return v >= 0x18 && v < 0x100000 && o + v < size; };
  size_t open = size;  // (of what was unpacked, every second place)
  for (const auto& u : rom.unpacked) open = std::min(open, size_t(u.at));
  for (size_t o = 0; o + 0x40 <= size; o += o < open ? 4 : 2) {
    const uint8_t* h = d + o;
    const uint32_t a = be32(h);
    MusSong s;
    s.where = o;
    size_t tp, vp, pp;
    uint32_t n;
    if (a == 0x215) {
      n = be32(h + 4);
      const uint32_t m = be32(h + 8);
      bool fits = n >= 1 && n <= 32 && m < 2048;
      for (int k = 0x0C; k < 0x28 && fits; k += 4) fits = inside(o, be32(h + k));
      if (!fits) continue;
      s.later = true;
      tp = be32(h + 12), vp = be32(h + 16), pp = be32(h + 20);
      s.envelopes = o + be32(h + 24), s.drums = o + be32(h + 28), s.master = o + be32(h + 36);
      const size_t look = o + be32(h + 32);
      if (look + m * 2 > size) continue;
      for (uint32_t k = 0; k < m; ++k) s.lookup.push_back(u16(d + look + k * 2));
    } else if (a >= 1 && a <= 32 && be32(h + 4) == 0x18 && be32(h + 8) == 0x18 + 4 * a && be32(h + 12) == 0x18 + 8 * a &&
               be32(h + 16) >= 0x18 + 12 * a && be32(h + 20) >= 0x18 + 12 * a && inside(o, be32(h + 16)) && inside(o, be32(h + 20))) {
      n = a;
      tp = be32(h + 4), vp = be32(h + 8), pp = be32(h + 12);
      s.drums = o + be32(h + 16), s.envelopes = o + be32(h + 20);
      // (Snowboard Kids: the two the other way round; its songs without drums have four empty bytes there.)
      auto sane = [&](size_t at) { const uint8_t* e = d + at; return at + 7 <= size && e[0] >= 1 && e[1] < 128 && e[3] < 128 && e[5] < 128 && (e[1] || e[3] || e[5]); };
      if (!sane(s.envelopes) && sane(s.drums)) std::swap(s.drums, s.envelopes);
    } else if (a >= 1 && a <= 32 && be32(h + 4) == 0x10 + 4 * a && be32(h + 12) == 0x10 + 8 * a && be32(h + 8) >= 0x10 + 8 * a && inside(o, be32(h + 8))) {
      // (Hexen, the oldest: the tracks, then one stream beside each.)
      n = a;
      tp = 0x10, vp = be32(h + 4), pp = 0;
      s.envelopes = o + be32(h + 8), s.drums = o + be32(h + 12);
    } else {
      continue;
    }
    if (o + tp + n * 4 > size || o + vp + n * 4 > size || o + pp + n * 4 > size) continue;
    bool fits = true;
    for (uint32_t i = 0; i < n && fits; ++i) {
      const uint32_t t = be32(d + o + tp + i * 4), v = be32(d + o + vp + i * 4), b = pp ? be32(d + o + pp + i * 4) : 0;
      fits = (!t || inside(o, t)) && (!v || inside(o, v)) && (!b || inside(o, b));
      s.tracks.push_back(t ? o + t : 0), s.volumes.push_back(v ? o + v : 0), s.bends.push_back(b ? o + b : 0);
    }
    if (fits) songs.push_back(std::move(s));
  }
  if (std::getenv("N64DEBUG")) std::fprintf(stderr, "sets %zu songs %zu\n", sets.size(), songs.size());
  if (songs.empty()) return;
  const int rate = musRate(rom);
  if (std::getenv("N64DEBUG")) std::fprintf(stderr, "rate %d\n", rate);
  std::vector<MusFound> found;
  for (size_t number = 0; number < songs.size(); ++number) {
    const MusSong& s = songs[number];
    std::map<MusProgram, int> programs;
    int notes = 0, broken = 0;
    std::vector<MusTrack> read;
    // Where each stream and track starts: a stream ends where the next thing begins.
    std::vector<size_t> starts;
    for (size_t i = 0; i < s.tracks.size(); ++i) for (size_t v : {s.tracks[i], s.volumes[i], s.bends[i]}) if (v) starts.push_back(v);
    if (s.master) starts.push_back(s.master);
    std::sort(starts.begin(), starts.end());
    auto next = [&](size_t at) { auto it = std::upper_bound(starts.begin(), starts.end(), at); return it == starts.end() ? std::min(size, at + 0x10000) : *it; };
    Sequence q;
    q.where = s.where, q.division = 48;
    auto finish = [&](MusTrack& t, size_t volumes, size_t bends, int channel) {
      std::vector<Event> streams;
      const uint32_t end = t.loopFrom >= 0 || t.end ? t.end : 0;
      if (volumes) musStream(d, size, volumes, next(volumes), end, channel, false, t, streams);
      if (bends) musStream(d, size, bends, next(bends), end, channel, true, t, streams);
      std::vector<Event> merged;
      merged.reserve(t.events.size() + streams.size() + 2);
      size_t a = 0;
      for (const Event& e : streams) {
        while (a < t.events.size() && t.events[a].tick < e.tick) merged.push_back(t.events[a++]);
        merged.push_back(e);
      }
      while (a < t.events.size()) merged.push_back(t.events[a++]);
      if (t.loopFrom >= 0) {
        size_t to = 0;
        while (to < merged.size() && int64_t(merged[to].tick) < t.loopFrom) ++to;
        Event j;
        j.tick = t.end, j.kind = Event::Jump, j.channel = uint8_t(channel), j.value = uint32_t(to), j.round = uint32_t(t.end - t.loopFrom), j.left = 255;
        if (to < merged.size()) merged.push_back(j);
      }
      Event last;
      last.tick = t.end;
      merged.push_back(last);
      q.tracks.push_back(std::move(merged));
    };
    if (s.later && s.master) {
      MusTrack m = musTrack(d, size, s.master, s, 0, true, programs, notes);
      finish(m, 0, 0, 0);
    }
    for (size_t i = 0; i < s.tracks.size() && q.tracks.size() < size_t(kMostTracks); ++i) {
      if (!s.tracks[i]) continue;
      const int channel = int(q.tracks.size());
      MusTrack t = musTrack(d, size, s.tracks[i], s, channel, !s.later && i == 0, programs, notes);
      broken += t.broken;
      finish(t, s.volumes[i], s.bends[i], channel);
    }
    // (A few notes can be a song all the same, when each holds a long recording.)
    uint32_t reach = 0;
    for (const auto& track : q.tracks) if (!track.empty()) reach = std::max(reach, track.back().tick);
    if (notes < (reach >= 48 * 24 ? 1 : 8) || broken * 2 > int(s.tracks.size())) continue;
    q.noteCount = notes;
    found.push_back({number, std::move(q), std::move(programs), {}});
  }
  const std::vector<int> choice = musChoose(rom, sets, songs, found, rate);
  for (size_t i = 0; i < found.size(); ++i) {
    const int chosen = choice[i];
    const size_t number = found[i].number;
    Sequence& q = found[i].notes;
    const std::map<MusProgram, int>& programs = found[i].programs;
    if (chosen < 0) continue;
    const MusWaves& set = sets[size_t(chosen)];
    Bank bank;
    bank.where = set.ptr, bank.place = int(number), bank.rate = rate, bank.samplesAt = set.data;
    bank.instruments.resize(std::min<size_t>(programs.size(), 256));
    std::map<int, int> waves;
    for (const auto& [program, place] : programs) {
      if (place >= 256) continue;
      const auto& [which, shape, pan] = program;
      auto [w, fresh] = waves.try_emplace(which, int(bank.waves.size()));
      if (fresh) bank.waves.push_back(set.waves[size_t(which)]);
      Sound sound;
      sound.wave = w->second;
      sound.pan = pan >= 0 ? pan : 64;
      // A sample plays at the game's rate (musRate) x 2^((note + its semitones + its cents / 100 - 48) / 12), note being the song's own
      // number (ours is 24 higher). Measured against Zophar's recordings of Harvest Moon 64 and Dr. Mario 64: within 10
      // cents for both, though their samples are tuned quite differently.
      const double real = 72.0 - (set.base[size_t(which)] + set.fine[size_t(which)] / 100.0);
      sound.keyBase = int(std::lround(real));
      sound.detune = int(std::lround((sound.keyBase - real) * 100));
      // An envelope: up to a level, on to a second, on to a third that is held, and how long it takes to die away once
      // let go; each time in the library's steps (1/240 s fitted Zophar's recordings best, as for Nintendo's library).
      if (shape && shape + 7 <= size) {
        const uint8_t* e = d + shape;
        const double step = 1e6 / 240;
        sound.attack = int32_t(e[0] * step), sound.attackLevel = musLevel(e[1]);
        sound.decay = e[2] + e[4] ? int32_t((e[2] + e[4]) * step) : -1, sound.decayLevel = musLevel(e[5]);
        // (Our player knows two ways, not three: where the second goes on upwards the first two are one. Eight of
        // Snowboard Kids' songs start every note at 1 and were silent.)
        if (e[3] > e[1]) sound.attack = int32_t((e[0] + e[2]) * step), sound.attackLevel = musLevel(e[3]), sound.decay = e[4] ? int32_t(e[4] * step) : -1;
        sound.release = int32_t(std::max(1, int(e[6])) * step);
      } else {
        sound.attack = 0, sound.decay = -1, sound.release = 50000;
      }
      Instrument& in = bank.instruments[size_t(place)];
      in.volume = 127, in.pan = 64, in.bendRange = 2400;
      in.sounds.push_back(int(bank.sounds.size()));
      bank.sounds.push_back(sound);
    }
    q.bank = int(rom.banks.size());
    rom.banks.push_back(std::move(bank));
    N64Song song;
    song.number = int(number) + 1;
    song.title = "Song " + std::to_string(number + 1);
    song.sequence = int(rom.sequences.size());
    rom.songs.push_back(song);
    rom.sequences.push_back(std::move(q));
  }
  if (rom.songs.empty()) return;
  rom.trackChannels = true, rom.libmus = true;
  rom.way = "libmus" + rom.packing;
  rom.echo = echoOf(rom);
}

// Sin and Punishment: thirteen songs as recordings of one sample each, "N64 PTR by matsu" between them. The tag's list is
// the library's (places from the tag on: one sample, its semitones, its cents, the sample's record); the samples lie in
// front of it, and a song of one note, played at the game's own rate, between the two.
void matsu(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  int rate = 0;
  for (size_t o = 0x1000; o + 0x120 < size; o += 4) {
    if (d[o] != 'N' || std::memcmp(d + o, "N64 PTR by mats", 15) || be32(d + o + 0x20) != 1) continue;
    const uint32_t list = be32(d + o + 0x2C);
    if (list > 0x100 || be32(d + o + list) > 0x100) continue;
    const size_t wave = o + be32(d + o + list);
    const uint32_t length = be32(d + wave + 4), loop = be32(d + wave + 12), book = be32(d + wave + 16);
    if (d[wave + 8] || length < 90 || length + 0x38 > o || loop > 0x200 || book > 0x200 || be32(d + o + book) != 2) continue;
    if (!rate) rate = musRate(rom);
    N64Stream t;
    t.size = length / 9 * 9, t.book = int64_t(o + book), t.at = int64_t((o - 0x38 - length) & ~size_t(7));
    const uint32_t predictors = be32(d + o + book + 4);
    bool fits = predictors >= 1 && predictors <= 16;
    for (int64_t k = 0; k < 400 && k * 9 < t.size && fits; ++k) fits = (d[t.at + k * 9] & 15) < predictors;
    if (!fits) continue;
    t.samples = t.size / 9 * 16, t.rate = rate ? rate : 22050;
    if (loop && be32(d + o + loop + 8)) t.loopStart = be32(d + o + loop), t.samples = std::min<int64_t>(t.samples, be32(d + o + loop + 4));
    rom.streams.push_back(t);
  }
}

// No songs at all, but recordings among the sounds: a standard bank ("B1", see readBank) in which some samples go on for
// many seconds (Shadows of the Empire, Episode I Racer: up to half a megabyte each). The library plays a sound at the
// output's own speed, changed by the key it was recorded at (middle C: as it is).
void longSounds(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  std::set<size_t> known, listed;
  int rate = 0;
  // One sample, long enough for music: `from` is where its tables begin (the book, whose place we don't keep, lies behind).
  auto add = [&](const Wave& w, size_t samplesAt, size_t from, int speed) {
    N64Stream t;
    t.at = int64_t(samplesAt + w.at), t.size = w.length / 9 * 9, t.samples = t.size / 9 * 16, t.rate = speed;
    if (w.plain || w.order != 2 || t.size < 9000 || t.at + t.size > int64_t(size)) return;
    if (t.rate < 4000 || t.rate > 48000 || t.samples < t.rate * 8 || !listed.insert(size_t(t.at)).second) return;
    std::vector<uint8_t> head;
    for (uint32_t v : {uint32_t(w.order), uint32_t(w.predictors)}) for (int k = 24; k >= 0; k -= 8) head.push_back(uint8_t(v >> k));
    for (size_t k = 0; k < 8 && k < w.book.size(); ++k) head.push_back(uint8_t(w.book[k] >> 8)), head.push_back(uint8_t(w.book[k]));
    const uint8_t* end = d + std::min(size, from + (size_t(1) << 20));
    const uint8_t* book = std::search(d + from, end, head.begin(), head.end());
    if (book == end) return;
    t.book = int64_t(book - d);
    if (w.loops) t.loopStart = w.loopStart, t.samples = std::min<int64_t>(t.samples, w.loopEnd);
    if (std::getenv("N64DEBUG")) std::fprintf(stderr, "  %llx %lld bytes, %d Hz, %.1f s\n", (long long)t.at, (long long)t.size, t.rate, double(t.samples) / t.rate);
    rom.streams.push_back(t);
  };
  // The other library's tables: a sample's tuning is its own speed against the output's (Magical Tetris Challenge, Hot Wheels
  // Turbo Racing, Ready 2 Rumble).
  for (const MusWaves& set : musSets(rom)) {
    if (rom.source(set.ptr) != set.ptr) continue;  // (unpacked: its books are not in the cartridge)
    if (!rate) rate = musRate(rom, 22050);
    for (size_t i = 0; i < set.waves.size(); ++i) add(set.waves[i], set.data, set.ptr, int(std::lround(rate * std::pow(2.0, (set.base[i] + set.fine[i] / 100.0) / 12.0))));
  }
  for (size_t o = 0x1000; o + 64 < size; o += 4) {
    if (!(o & 0xFFFFC) && scanStopped()) return;
    if (d[o] != 'B' || d[o + 1] != '1') continue;
    const int count = s16(d + o + 2);
    if (count < 1 || count > 64) continue;
    for (int i = 0; i < count; ++i) {
      Bank bank;
      const uint32_t at = be32(d + o + 4 + i * 4);
      if (at < 4 + uint32_t(count) * 4 || at >= (16u << 20) || !readBank(rom, o, at, bank)) continue;
      const bool any = std::any_of(bank.waves.begin(), bank.waves.end(), [](const Wave& w) { return !w.plain && w.length > 60000; });
      if (!any || !findSamples(rom, bank, known, true) || bank.samplesAt == o) continue;  // (Space Invaders: a song's own instruments)
      known.insert(bank.samplesAt);
      if (!rate) rate = musRate(rom, 22050);
      if (std::getenv("N64DEBUG")) std::fprintf(stderr, "bank %zx samples %zx rate %d\n", o, bank.samplesAt, rate);
      std::set<int> keys;
      for (const Sound& s : bank.sounds) keys.insert(s.keyBase);
      const bool same = keys.size() == 1 && *keys.begin() && std::abs(*keys.begin() - 60) > 12;
      for (const Sound& s : bank.sounds) {
        // (Jeopardy!: every sound has a key of its own, and is played with it. Elsewhere all of a bank have the same one, or
        // none: Midway's Greatest Arcade Hits.)
        const bool own = keys.size() >= 3 && s.keyMin == s.keyMax && s.keyMin == s.keyBase;
        // (One and the same far key on every sound says nothing. Shadows of the Empire and Racer play them at half the speed, as
        // recordings and the Dreamcast's songs show; PGA European Tour, whose sounds take every key, as they are: the PlayStation's.)
        if (same) { add(bank.waves[size_t(s.wave)], bank.samplesAt, o, s.keyMin == s.keyMax ? rate / 2 : rate); continue; }
        add(bank.waves[size_t(s.wave)], bank.samplesAt, o, own || !s.keyBase ? rate : int(std::lround(rate * std::pow(2.0, ((s.keyBase - 60) * 100 + s.detune) / 1200.0))));
      }
    }
  }
}

void libmus(N64Rom& rom) {
  struct Kept {
    std::vector<Bank> banks;
    std::vector<Sequence> sequences;
    std::vector<N64Song> songs;
    std::string way;
    bool trackChannels = false, libmus = false, konami = false;
    EchoShape echo;
  } best;
  auto better = [&] {
    if (rom.songs.size() > best.songs.size()) best = {rom.banks, rom.sequences, rom.songs, rom.way, rom.trackChannels, rom.libmus, rom.konami, rom.echo};
    rom.banks.clear(), rom.sequences.clear(), rom.songs.clear(), rom.way.clear();
    rom.trackChannels = rom.libmus = rom.konami = false;
    return best.songs.size() >= 5;
  };
  rom.way.clear();
  libmusIn(rom);
  if (!better()) {
    if (best.songs.empty()) standard(rom);
    // Few songs or none: what is packed is unpacked, and looked through the same two ways. (Gex 64: one short song lies
    // open and the others are packed. Blast Corps: the notes lie open and the instruments are packed.)
    if (!better() && unpackAhead(rom)) {
      libmusIn(rom);
      if (!better()) standard(rom), rom.way += rom.packing, better();
    }
  }
  rom.banks = std::move(best.banks), rom.sequences = std::move(best.sequences), rom.songs = std::move(best.songs), rom.way = std::move(best.way);
  rom.trackChannels = best.trackChannels, rom.libmus = best.libmus, rom.konami = best.konami, rom.echo = best.echo;
  kazooiePlaces(rom);
}

// Factor 5's MusyX: project, instruments, directory and recordings one behind the other, the songs after them (The World
// Is Not Enough).
class ImageSource : public Source {
public:
  ImageSource(const uint8_t* from, const uint8_t* to) : bytes_(from, to) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (offset < 0 || uint64_t(offset) + length > bytes_.size()) return false;
    std::memcpy(destination, bytes_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};
// The cartridge's zlib blocks, each with where it lay.
struct Block { size_t from = 0, to = 0; std::vector<uint8_t> data; };
std::vector<Block> zlibBlocks(const std::vector<uint8_t>& image) {
  std::vector<Block> blocks;
  std::vector<uint8_t> plain(256 << 10);
  for (size_t p = 0; p + 64 < image.size();) {
    if (image[p] != 0x78 || (image[p + 1] != 0xDA && image[p + 1] != 0x9C) || scanStopped()) { ++p; continue; }
    z_stream z{};
    if (inflateInit(&z) != Z_OK) break;
    z.next_in = const_cast<uint8_t*>(&image[p]), z.avail_in = uInt(std::min<size_t>(image.size() - p, 4 << 20));
    size_t made = 0;
    int state = Z_OK;
    while (state == Z_OK && made < (8u << 20)) {
      if (made == plain.size()) plain.resize(plain.size() * 2);
      z.next_out = &plain[made], z.avail_out = uInt(plain.size() - made);
      state = inflate(&z, Z_NO_FLUSH);
      made = plain.size() - z.avail_out;
      if (state == Z_BUF_ERROR && made == plain.size()) state = Z_OK;
    }
    const size_t used = z.total_in;
    inflateEnd(&z);
    if (state != Z_STREAM_END || made < 64) { ++p; continue; }
    blocks.push_back({p, p + used, std::vector<uint8_t>(plain.begin(), plain.begin() + ptrdiff_t(made))});
    p += used;
  }
  return blocks;
}

// Boss Game Studios keep each file in pieces of 16,000 bytes, every piece packed by itself: how long all of it is packed
// and unpacked, then a length and a zlib block each time, to even places. Some of the files are FastTracker 2's songs.
void packedXms(N64Rom& rom) {
  const std::vector<uint8_t>& b = rom.image;
  auto word = [&](size_t o) { return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | b[o + 3]; };
  for (size_t p = 12; p + 16 < b.size(); p += 2) {
    if (b[p] != 0x78 || b[p + 1] != 0xDA) continue;
    if (scanStopped()) return;
    const size_t whole = word(p - 8);
    if (whole < 400 || whole > (8u << 20)) continue;
    std::vector<uint8_t> file(whole);
    size_t made = 0, at = p - 4;
    while (made < whole && at + 4 < b.size()) {
      const size_t packed = word(at);
      if (packed < 8 || packed > (1u << 20) || at + 4 + packed > b.size()) break;
      z_stream z{};
      if (inflateInit(&z) != Z_OK) break;
      z.next_in = const_cast<uint8_t*>(&b[at + 4]), z.avail_in = uInt(packed), z.next_out = &file[made], z.avail_out = uInt(whole - made);
      const int state = inflate(&z, Z_FINISH);
      const size_t got = whole - made - z.avail_out;
      inflateEnd(&z);
      if (state != Z_STREAM_END || !got) break;
      // (Other files aren't unpacked any further than their first piece.)
      if (!made && (got < 80 || std::memcmp(file.data(), "Extended Module: ", 17))) break;
      made += got, at = (at + 4 + packed + 1) & ~size_t(1);
    }
    if (made != whole) continue;
    const std::shared_ptr<XmSong> song = xmSong(file.data(), file.size());
    if (!song) continue;
    N64Song one;
    one.number = one.sequence = int(rom.xms.size()), one.title = "Song " + std::to_string(rom.xms.size() + 1);
    rom.songs.push_back(std::move(one)), rom.xms.push_back(song), rom.musyxParts.emplace_back(p - 12, at);
    p = at + 10;
  }
  if (rom.xms.empty()) return;
  rom.way = "xm";
  char text[64];
  std::snprintf(text, sizeof text, "xm:songs=%zu@%zx-%zx", rom.xms.size(), rom.musyxParts.front().first, rom.musyxParts.back().second);
  rom.found = text;
}

void factor5(N64Rom& rom) {
  MusyxParts parts = musyxParts(rom.image, "Song 1");
  std::vector<std::pair<size_t, size_t>> needed;
  bool packed = false;
  if (parts.songs.empty() || parts.banks.empty()) {
    // Each part packed by itself, the songs too (Rogue Squadron, Battle for Naboo, Indiana Jones).
    parts = {}, packed = true;
    const std::vector<Block> blocks = zlibBlocks(rom.image);
    std::vector<size_t> pools, projects, directories;
    for (size_t i = 0; i < blocks.size(); ++i) {
      const char kind = musyxPart(blocks[i].data);
      if (kind) (kind == 'i' ? pools : kind == 'p' ? projects : directories).push_back(i);
    }
    if (std::getenv("MUSYXDEBUG")) std::fprintf(stderr, "PACKED %zu blocks: %zu pools, %zu projects, %zu directories\n", blocks.size(), pools.size(), projects.size(), directories.size());
    if (pools.empty() || projects.empty() || directories.empty()) return;
    auto nearest = [](const std::vector<size_t>& list, size_t to) {
      return *std::min_element(list.begin(), list.end(), [&](size_t a, size_t b) { return std::max(a, to) - std::min(a, to) < std::max(b, to) - std::min(b, to); });
    };
    for (const size_t i : pools) {
      const Block &pool = blocks[i], &project = blocks[nearest(projects, i)], &directory = blocks[nearest(directories, i)];
      MusyxBank b;
      b.name = "Song 1", b.project = project.data, b.pool = pool.data, b.directory = directory.data;
      b.at = musyxRecordingsAt(directory.data, rom.image, directory.to);
      if (std::getenv("MUSYXDEBUG")) std::fprintf(stderr, "PACKED pool %zx project %zx directory %zx recordings %llx\n", pool.from, project.from, directory.from, static_cast<long long>(b.at));
      if (b.at < 0) continue;
      for (const Block* k : {&pool, &project, &directory}) needed.emplace_back(k->from, k->to);
      parts.banks.push_back(std::move(b));
    }
    if (parts.banks.empty()) return;
    for (const Block& block : blocks) {
      if (scanStopped()) return;
      MusyxParts inside = musyxParts(block.data, "Song 1");
      if (!inside.songs.empty()) needed.emplace_back(block.from, block.to);
      for (MusyxNotes& n : inside.songs) n.from = block.from, parts.songs.push_back(std::move(n));
    }
    for (size_t i = 0; i < parts.songs.size(); ++i) parts.songs[i].name = "Song " + std::to_string(i + 1);
  }
  if (parts.songs.empty()) return;
  std::vector<MusyxBank> banks;
  for (MusyxBank& b : parts.banks) {
    const int64_t end = b.at + musyxExtent(b.directory);
    if (b.at < 0 || end > int64_t(rom.image.size())) continue;
    b.samples = std::make_shared<ImageSource>(rom.image.data() + b.at, rom.image.data() + end);
    needed.emplace_back(packed ? size_t(b.at) : b.from, size_t(end));
    banks.push_back(std::move(b));
  }
  if (banks.empty()) return;
  size_t first = rom.image.size(), last = 0;
  for (const MusyxNotes& n : parts.songs) {
    first = std::min(first, n.from), last = std::max(last, n.from);
    if (!packed) needed.emplace_back(n.from, std::min(rom.image.size(), n.from + n.data.size()));
  }
  rom.musyx = openMusyx(std::move(banks), std::move(parts.songs));
  if (!rom.musyx) return;
  std::sort(needed.begin(), needed.end());
  for (const auto& [from, to] : needed) {
    if (!rom.musyxParts.empty() && from <= rom.musyxParts.back().second) rom.musyxParts.back().second = std::max(rom.musyxParts.back().second, to);
    else rom.musyxParts.emplace_back(from, to);
  }
  for (const MusyxSong& s : musyxSongs(*rom.musyx)) {
    N64Song one;
    one.number = s.index + 1, one.sequence = s.index, one.title = "Song " + std::to_string(one.number);
    rom.songs.push_back(one);
  }
  char text[96];
  std::snprintf(text, sizeof text, "musyx:songs=%zu@%zx-%zx", rom.songs.size(), first, last);
  rom.way = "musyx", rom.found = text;
}

#include "n64_speed.inc"

// The echo of a game whose program is packed (Banjo-Kazooie and Rare's others: "11 72"; gzip; Nintendo's three): looked for
// in every packed piece. (Checked with recordings: tools/soundtracks/echo_check.py.)
void packedEcho(N64Rom& rom) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  size_t total = 0;
  // (Rare's pieces lie right behind each other, at odd places too.)
  for (size_t o = 0x1000; o + 0x40 <= size && total < (64u << 20); ++o) {
    if (!(o & 0xFFFFF) && scanStopped()) return;
    std::function<std::vector<uint8_t>(size_t)> open;
    size_t end = 0;
    if (d[o] == 0x11 && (d[o + 1] == 0x72 || d[o + 1] == 0x73)) {
      // (With the length in front, or without.)
      const size_t behind = d[o + 2] ? 2 : 6;
      open = [&, behind](size_t most) { return inflated(d + o + behind, size - o - behind, most); };
    } else if (d[o] == 0x1F && d[o + 1] == 0x8B && d[o + 2] == 8 && !(d[o + 3] & 0xE4)) {
      size_t at = o + 10;
      for (int text = 8; text <= 16; text <<= 1) if (d[o + 3] & text) { while (at < size && d[at]) ++at; ++at; }
      if (at + 0x40 > size) continue;
      open = [&, at](size_t most) { return inflated(d + at, size - at, most); };
    } else if (!(o & 3) && (d[o] == 'Y' || d[o] == 'M') && d[o + 3] == '0') {
      if (!std::memcmp(d + o, "Yaz0", 4)) open = [&](size_t) { return yaz0(d + o, size - o); };
      else if (!std::memcmp(d + o, "Yay0", 4) || !std::memcmp(d + o, "MIO0", 4)) open = [&](size_t) { return threeStreams(d + o, size - o, end); };
      else continue;
    } else if (!(o & 1) && rncMark(d + o)) {
      open = [&](size_t) { return rncUnpack(d + o, size - o, end); };
    } else continue;
    const auto x = open(4u << 20);
    total += x.size();
    EchoShape shape;
    if (echoIn(x.data(), 0, x.size(), shape)) {
      if (std::getenv("N64DEBUG")) std::fprintf(stderr, "echo in the piece at %zx, %zu taps, length %d\n", o, shape.taps.size(), shape.length);
      rom.echo = std::move(shape);
      return;
    }
  }
}

// Is it the console's first sound program (aspMain), whose levels move by multiplying? In the later ones they move in a
// straight line. What runs is a program for the sound chip, and each has a table of its own behind the same sixteen bytes
// (the word 40 bytes in tells them apart, as in the emulators). Checked against recordings: Body Harvest, Mario Party,
// Bomberman 64, BattleTanx the one way, Chameleon Twist 2, Blast Corps (1E3C1390) and GoldenEye the other.
bool steepFades(const N64Rom& rom) {
  constexpr uint8_t kHead[16] = {0, 0, 0, 1, 0, 2, 0xFF, 0xFF, 0, 0x20, 8, 0, 0x7F, 0xFF, 0x40, 0};
  const uint8_t* d = rom.image.data();
  for (size_t at = 0x1000; at + 48 <= rom.size(); at += 8)
    if (d[at + 3] == 1 && d[at + 5] == 2 && !std::memcmp(d + at, kHead, sizeof kHead) && be32(d + at + 40) == 0x1E24138C) return true;
  return false;
}

void findSongs(N64Rom& rom) {
  // (Stopped in between: what there is then is no answer, see n64Rom and markParts.)
  if (rom.size() > 64 && std::memcmp(rom.at(0), "JNES", 4) == 0) {
    ootOnGameCube(rom);
    if (rom.songs.empty()) return;
  } else {
    tooie(rom);
  }
  if (rom.songs.empty() && !scanStopped()) rom.banks.clear(), rom.sequences.clear(), ead(rom);
  if (rom.songs.empty() && !scanStopped()) rom.banks.clear(), rom.sequences.clear(), oot(rom);
  if (rom.songs.empty() && !scanStopped()) rom.banks.clear(), rom.sequences.clear(), wess(rom);
  if (rom.songs.empty() && !scanStopped()) rom.banks.clear(), rom.sequences.clear(), paper(rom);
  if (rom.songs.empty() && !scanStopped()) rom.banks.clear(), rom.sequences.clear(), rom.trackChannels = false, libmus(rom);
  if (rom.songs.empty() && rom.streams.empty() && !scanStopped()) matsu(rom);
  if (rom.songs.empty() && rom.streams.empty() && !scanStopped()) factor5(rom);
  if (rom.songs.empty() && rom.streams.empty() && !rom.musyx && !scanStopped()) rom.h2o = openH2o(rom.image);
  if (rom.h2o) {
    for (const int n : h2oNumbers(*rom.h2o)) {
      N64Song song;
      song.number = song.sequence = n, song.title = "Song " + std::to_string(n + 1);
      rom.songs.push_back(std::move(song));
    }
    rom.musyxParts = h2oParts(*rom.h2o), rom.way = "h2o";
    rom.found = "h2o:songs=" + std::to_string(rom.songs.size());
    return;
  }
  if (rom.songs.empty() && rom.streams.empty() && !rom.musyx && !scanStopped()) packedXms(rom);
  if (!rom.xms.empty()) return;
  if (rom.songs.empty() && rom.streams.empty() && !rom.musyx && !scanStopped()) longSounds(rom);
  if (rom.musyx) return;
  char text[96];
  size_t first = rom.size(), last = 0;
  if (!rom.streams.empty()) {
    rom.way = "recordings";
    for (const N64Stream& s : rom.streams) first = std::min(first, size_t(s.at)), last = std::max(last, size_t(s.at + s.size));
    std::snprintf(text, sizeof text, ":songs=%zu@%zx-%zx", rom.streams.size(), first, last);
    rom.found = rom.way + text;
    return;
  }
  // (The standard library's banks. Libmus is told its speed by musRate; the others have their own ways.)
  static const std::set<std::string> kStandard = {"s1", "s2", "loose", "midi", "mbf0", "packed"};
  const std::string plainWay = rom.way.substr(0, rom.way.find('+'));
  rom.steep = kStandard.count(plainWay) && !rom.hal && steepFades(rom);
  if (kStandard.count(plainWay) && !rom.hal && !scanStopped()) if (const int speed = outputSpeed(rom)) for (Bank& b : rom.banks) b.rate = speed;
  if (plainWay == "libmus") if (const int speed = heardSpeed(rom)) for (Bank& b : rom.banks) b.rate = speed;
  if (!rom.echo.own && (kStandard.count(plainWay) || plainWay == "libmus" || plainWay == "konami") && !scanStopped()) {
    const auto t0 = std::chrono::steady_clock::now();
    packedEcho(rom);
    if (std::getenv("N64DEBUG")) std::fprintf(stderr, "ECHO %s %s %d %zu taps %.3f s\n", plainWay.c_str(), rom.echo.own ? "packed" : "usual", rom.echo.length, rom.echo.taps.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  } else if (std::getenv("N64DEBUG")) std::fprintf(stderr, "ECHO %s %s %d %zu taps\n", plainWay.c_str(), rom.echo.own ? "open" : "other", rom.echo.length, rom.echo.taps.size());
  std::set<int> used;
  for (const Sequence& q : rom.sequences) {
    if (q.where) first = std::min(first, q.where), last = std::max(last, q.where);
    if (q.bank >= 0) used.insert(q.bank);
  }
  std::snprintf(text, sizeof text, last ? ":songs=%zu@%zx-%zx" : ":songs=%zu", rom.sequences.size(), first, last);
  rom.found = rom.way + (rom.hal ? "+hal" : "") + text;
  for (int i : used) {
    const Bank& b = rom.banks[size_t(i)];
    std::snprintf(text, sizeof text, ",bank=%zx+%d/%d/%zx", b.where, b.place, b.rate, b.samplesAt);
    rom.found += text;
  }
}

// Everything that was found: songs, notes, instruments, samples' places. The same with part of the cartridge blanked
// out: that part is not needed to find them again.
uint64_t songsPrint(const N64Rom& rom) {
  uint64_t h = 1469598103934665603ull;
  auto add = [&](uint64_t v) { for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (i * 8)) & 0xFF)) * 1099511628211ull; };
  auto addFloat = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); add(u); };
  for (char c : rom.found) add(uint8_t(c));
  add(rom.hal), add(rom.trackChannels), add(rom.steep), add(uint64_t(rom.echo.length));
  for (const Tap& p : rom.echo.taps) add(uint64_t(p.input)), add(uint64_t(p.output)), addFloat(p.back), addFloat(p.forward), addFloat(p.gain), addFloat(p.pass);
  for (const Sequence& q : rom.sequences) {
    add(q.where), add(uint64_t(q.division)), add(uint64_t(q.bank)), add(uint64_t(q.noteCount)), add(uint64_t(q.volume)), add(uint64_t(q.list));
    add(q.bankFile), add(q.samplesAt), add(uint64_t(q.bankPlace)), add(q.tracks.size());
    for (const auto& track : q.tracks) {
      add(track.size());
      for (const Event& e : track) add(e.tick), add(e.kind), add(e.channel), add(e.a), add(e.b), add(e.value), add(e.count), add(e.left);
    }
  }
  for (const Bank& b : rom.banks) {
    add(b.where), add(uint64_t(b.place)), add(uint64_t(b.rate)), add(uint64_t(b.percussion)), add(b.samplesAt);
    for (const Instrument& i : b.instruments) {
      add(uint64_t(i.volume)), add(uint64_t(i.pan)), add(uint64_t(i.bendRange)), add(i.sounds.size());
      for (int s : i.sounds) add(uint64_t(s));
    }
    for (const Sound& s : b.sounds) {
      for (int v : {s.attack, s.decay, s.release, s.attackLevel, s.decayLevel, s.velocityMin, s.velocityMax, s.keyMin, s.keyMax, s.keyBase, s.detune, s.pan, s.volume, s.wave}) add(uint64_t(v));
    }
    for (const Wave& w : b.waves) {
      add(w.at), add(w.length), add(w.plain), add(w.loops), add(w.loopStart), add(w.loopEnd), add(uint64_t(w.order)), add(uint64_t(w.predictors)), add(w.book.size());
      for (int16_t v : w.book) add(uint16_t(v));
    }
  }
  for (const N64Song& s : rom.songs) {
    for (char c : s.title) add(uint8_t(c));
    add(uint64_t(s.number)), add(uint64_t(s.sequence)), add(s.parts), add(uint64_t(s.tempo));
  }
  return h;
}

// The parts of the cartridge (in the console's byte order, `whole`) its songs need: their samples, and what finding
// them again takes. Found by blanking the rest 64 KB at a time (halves first) and looking again: what can go without
// changing anything that was found, goes. All of it when that does not settle.
std::vector<std::pair<size_t, size_t>> neededParts(const std::vector<uint8_t>& whole, const std::map<int, size_t>& wanted) {
  const size_t size = whole.size();
  const std::vector<std::pair<size_t, size_t>> all = {{0, size}};
  // (The image is lent, not copied: what is found only adds to its end.)
  auto look = [&](std::vector<uint8_t>& image, N64Rom& into) {
    into.image = std::move(image), into.wanted = wanted;
    findSongs(into);
    image = std::move(into.image);
    image.resize(size);
    into.image = {};
    return songsPrint(into);
  };
  N64Rom first;
  std::vector<uint8_t> image = whole;
  const uint64_t want = look(image, first);
  if (first.songs.empty()) return all;
  if (first.musyx || first.h2o || !first.xms.empty()) return first.musyxParts;
  // The samples are always needed (to be heard; finding the songs does not read them).
  std::vector<std::pair<size_t, size_t>> parts;
  for (const Bank& b : first.banks) {
    for (const Wave& w : b.waves) {
      const size_t from = b.samplesAt + w.at, to = std::min(size, from + w.length);
      if (from < to) parts.emplace_back(from, to);
      // (Samples that lie packed: the packed file.)
      for (const auto& u : first.unpacked) if (from >= u.at && from < u.at + u.size) parts.emplace_back(u.from, std::min(size, u.to));
    }
  }
  constexpr size_t kChunk = 64 << 10;
  const size_t chunks = (size + kChunk - 1) / kChunk;
  std::vector<uint8_t> in(chunks, 1);
  auto set = [&](size_t lo, size_t hi, bool on) {
    const size_t a = lo * kChunk, b = std::min(size, hi * kChunk);
    if (on) return void(std::memcpy(image.data() + a, whole.data() + a, b - a));
    std::memset(image.data() + a, 0, b - a);
    for (const auto& [from, to] : parts) {
      const size_t x = std::max(a, from), y = std::min(b, to);
      if (x < y) std::memcpy(image.data() + x, whole.data() + x, y - x);
    }
  };
  // (Blank already: nothing to try.)
  set(0, chunks, false);
  for (size_t c = 0; c < chunks; ++c) {
    const size_t from = c * kChunk, to = std::min(size, from + kChunk);
    if (std::memcmp(whole.data() + from, image.data() + from, to - from) == 0) in[c] = 0;
  }
  set(0, chunks, true);
  for (size_t c = 0; c < chunks; ++c) if (!in[c]) set(c, c + 1, false);
  int looks = 0;
  bool gaveUp = false;
  const auto began = std::chrono::steady_clock::now();
  std::function<void(size_t, size_t)> trim = [&](size_t lo, size_t hi) {
    while (lo < hi && !in[lo]) ++lo;
    while (hi > lo && !in[hi - 1]) --hi;
    if (scanStopped()) gaveUp = true;
    if (lo >= hi || gaveUp) return;
    if (++looks > 600 || std::chrono::steady_clock::now() - began > std::chrono::seconds(180)) { gaveUp = true; return; }
    set(lo, hi, false);
    N64Rom test;
    if (look(image, test) == want) {
      for (size_t c = lo; c < hi; ++c) in[c] = 0;
      return;
    }
    set(lo, hi, true);
    if (hi - lo == 1) return;
    const size_t mid = (lo + hi) / 2;
    trim(lo, mid), trim(mid, hi);
  };
  trim(0, chunks);
  if (gaveUp) return all;
  // (Each step was looked at; the last state is the one kept. Once more, to be sure.)
  N64Rom last;
  if (look(image, last) != want) return all;
  for (size_t c = 0; c < chunks; ++c) if (in[c]) parts.emplace_back(c * kChunk, std::min(size, (c + 1) * kChunk));
  std::sort(parts.begin(), parts.end());
  std::vector<std::pair<size_t, size_t>> joined;
  for (const auto& p : parts) {
    if (!joined.empty() && p.first <= joined.back().second) joined.back().second = std::max(joined.back().second, p.second);
    else joined.push_back(p);
  }
  if (std::getenv("N64_PARTS")) {
    size_t bytes = 0;
    for (const auto& [from, to] : joined) bytes += to - from;
    std::fprintf(stderr, "n64 parts: %zu bytes of %zu in %zu parts, %d looks, %.1f s\n", bytes, size, joined.size(), looks,
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
  }
  return joined;
}

// Marks the parts of the cartridge that keeping needs (`whole` is the cartridge in the console's byte order, or empty
// when it has to be read again from `image`).
void markParts(N64Rom& rom, const std::vector<uint8_t>& whole, std::vector<uint8_t>& marks) {
  if (!rom.partsKnown) {
    auto parts = neededParts(whole, rom.wanted);
    if (scanStopped()) return;  // (no answer: not to be remembered)
    rom.parts = std::move(parts);
    rom.partsKnown = true;
  }
  for (const auto& [from, to] : rom.parts) {
    for (size_t p = from / size_t(kUsedPage); p * size_t(kUsedPage) < to && p < marks.size(); ++p) marks[p] = 1;
  }
}

// The whole cartridge in the console's byte order; empty when it cannot be read.
std::vector<uint8_t> wholeCartridge(Source& image) {
  std::vector<uint8_t> d(size_t(image.size()) & ~size_t(3));
  for (size_t at = 0; at < d.size(); at += 1 << 20) {
    if (!image.read(int64_t(at), d.data() + at, std::min<size_t>(1 << 20, d.size() - at))) return {};
  }
  if (!d.empty() && d[0] == 0x37) for (size_t i = 0; i < d.size(); i += 2) std::swap(d[i], d[i + 1]);
  else if (!d.empty() && d[0] == 0x40) for (size_t i = 0; i < d.size(); i += 4) std::swap(d[i], d[i + 3]), std::swap(d[i + 1], d[i + 2]);
  return d;
}

uint64_t printOf(Source& image) {
  // (Of a big cartridge in a zip it is worked out once: Conker's 148 songs each unpacked all 64 MB for it.)
  static std::mutex lock;
  static std::map<uint64_t, uint64_t> seen;
  const uint64_t mark = image.likeness();
  if (mark) {
    std::lock_guard<std::mutex> hold(lock);
    if (const auto known = seen.find(mark); known != seen.end()) return known->second;
  }
  uint64_t h = 1469598103934665603ull ^ uint64_t(image.size());
  std::array<uint8_t, 64> b;
  for (int i = 0; i < 64; ++i) {
    if (!image.read(i == 0 ? 0 : image.size() / 64 * i, b.data(), b.size())) return 0;
    for (uint8_t c : b) h = (h ^ c) * 1099511628211ull;
  }
  if (mark) {
    std::lock_guard<std::mutex> hold(lock);
    if (seen.size() > 100) seen.clear();
    seen[mark] = h | 1;
  }
  return h | 1;
}

} // namespace

std::shared_ptr<N64Rom> n64Rom(Source& image, const std::string& recipe) {
  // (Two are kept: the game that plays and the one being looked through, each with a lock of its own, so that a song never
  // waits for the look at another game.)
  struct Slot {
    uint64_t print = 0;
    std::mutex lock;
    std::shared_ptr<N64Rom> rom;
  };
  static std::mutex lock;
  static std::vector<std::shared_ptr<Slot>> slots;  // the one asked for last first
  // (Homebrew cartridges can be small: Bike Race '98 (v1.2) is 821 KB.)
  if (image.size() < (256 << 10) || image.size() > (128 << 20)) return nullptr;
  const uint64_t print = printOf(image);
  if (!print) return nullptr;
  // Keeping the music without the game (readers/keep.cpp) asks which parts of the cartridge the songs need; asking first
  // means that reading all of it below does not count as needing all of it.
  const auto marks = image.pages();
  std::shared_ptr<Slot> slot;
  {
    std::lock_guard<std::mutex> hold(lock);
    const auto known = std::find_if(slots.begin(), slots.end(), [&](const auto& s) { return s->print == print; });
    if (known != slots.end()) slot = *known, slots.erase(known);
    else slot = std::make_shared<Slot>(), slot->print = print;
    slots.insert(slots.begin(), slot);
    if (slots.size() > 2) slots.pop_back();
  }
  std::lock_guard<std::mutex> hold(slot->lock);
  std::shared_ptr<N64Rom>& last = slot->rom;
  if (last && last->print == print) {
    if (marks && !last->songs.empty()) markParts(*last, last->partsKnown ? std::vector<uint8_t>() : wholeCartridge(image), *marks);
    return last->songs.empty() && last->streams.empty() ? nullptr : last;
  }
  last.reset();
  auto rom = std::make_shared<N64Rom>();
  rom->print = print;
  // (The sets the database gives the songs of this library: "…,bank=<the set's place>+<the song's number>/…".)
  if (recipe.rfind("libmus", 0) == 0) {
    for (size_t at = recipe.find(",bank="); at != std::string::npos; at = recipe.find(",bank=", at + 1)) {
      size_t set = 0;
      int song = 0;
      if (std::sscanf(recipe.c_str() + at, ",bank=%zx+%d/", &set, &song) == 2) rom->wanted[song] = set;
    }
  }
  rom->image.resize(size_t(image.size()) & ~size_t(3));
  // In pieces, so that Stop is heard while a slow archive is being unpacked.
  for (size_t at = 0; at < rom->image.size(); at += 1 << 20) {
    if (!image.read(int64_t(at), rom->image.data() + at, std::min<size_t>(1 << 20, rom->image.size() - at))) return nullptr;
  }
  uint8_t* d = rom->image.data();
  const size_t size = rom->image.size();
  if (d[0] == 0x37) for (size_t i = 0; i < size; i += 2) std::swap(d[i], d[i + 1]);
  else if (d[0] == 0x40) for (size_t i = 0; i < size; i += 4) std::swap(d[i], d[i + 3]), std::swap(d[i + 1], d[i + 2]);
  findSongs(*rom);
  // (Stopped in the middle of it: that is no answer, and must not be remembered as one.)
  if (scanStopped()) return nullptr;
  if (marks && !rom->songs.empty()) markParts(*rom, rom->image, *marks);

  // Only the samples are still needed: the rest of the cartridge goes.
  size_t low = size, high = 0;
  for (const Bank& b : rom->banks) {
    // (Nintendo's own libraries give each sample's place in the cartridge, with samplesAt 0.)
    if (!b.samplesAt && b.waves.empty()) continue;
    for (const Wave& w : b.waves) low = std::min(low, b.samplesAt + w.at), high = std::max(high, std::min(size, b.samplesAt + w.at + w.length));
  }
  if (rom->musyx || rom->h2o || !rom->xms.empty()) {
    rom->image = {};
  } else if (rom->songs.empty() || low >= high) {
    rom->songs.clear();
    rom->image = {};
  } else {
    rom->image = std::vector<uint8_t>(rom->image.begin() + ptrdiff_t(low), rom->image.begin() + ptrdiff_t(high));
    // (samplesAt may come out "below zero"; adding a sample's own place brings it back.)
    for (Bank& b : rom->banks) b.samplesAt -= low;
  }
  last = rom;
  return rom->songs.empty() && rom->streams.empty() ? nullptr : rom;
}

const std::vector<N64Stream>& n64Streams(const N64Rom& rom) { return rom.streams; }
const std::vector<N64Song>& n64Songs(const N64Rom& rom) { return rom.songs; }
const std::string& n64Found(const N64Rom& rom) { return rom.found; }

namespace {

struct Channel {
  int program = 0, volume = 127, pan = 64, echo = 0, bend = 8192, bendRange = 200, second = 127;
  bool pedal = false;
};

struct Voice {
  const Wave* wave = nullptr;
  const Sound* sound = nullptr;
  int channel = 0;
  double position = 0, step = 0;  // without the bend
  double strength = 0;            // velocity and the sample's own volume
  int64_t age = 0, off = 0;       // in samples; off: when its key is let go
  double attack = 0, decay = 0, release = 0;
  double first = 0, second = 0;   // the two levels
  float gain[4] = {};             // left, right, and what goes to the echo, as they were at the end of the last block
  bool fresh = true, held = false;

  // The level at a moment of the note's life: up to the first level, down to the second, and away once let go.
  // floor: above 0, the older standard library's way, whose lowest level that is. There every level is reached by
  // multiplying: a note let go has lost most of its loudness at once, and one that comes in slowly is heard late.
  double level(int64_t t, double floor = 0) const {
    const int64_t off = held ? INT64_MAX / 2 : this->off;
    if (floor > 0) {
      const auto move = [&](double from, double to, double part) {
        from = std::max(from, floor), to = std::max(to, floor);
        return from * std::pow(to / from, std::clamp(part, 0.0, 1.0));
      };
      const auto held = [&](double at) {
        if (at < attack) return move(0, first, at / attack);
        if (decay < 0) return first;
        return at < attack + decay ? move(first, second, (at - attack) / decay) : second;
      };
      if (t < off) return held(double(t));
      return double(t - off) >= release ? 0.0 : move(held(double(off)), 0, double(t - off) / release);
    }
    const auto held = [&](double at) {
      if (at < attack) return first * at / attack;
      if (decay < 0) return first;
      if (at < attack + decay) return first + (second - first) * (at - attack) / decay;
      return second;
    };
    if (t < off) return held(double(t));
    return std::max(0.0, held(double(off)) * (1.0 - double(t - off) / release));
  }
  bool over(int64_t t) const { return !held && double(t) >= double(off) + release; }
};

struct Reading {
  size_t next = 0;
  int64_t shift = 0;
  int64_t jumped = -1;
  bool ended = true;
  std::unordered_map<size_t, int> turns;
};

struct Playback {
  std::vector<Reading> tracks;
  std::vector<Channel> channels;
  std::vector<Voice> voices;
  int64_t tick = 0, produced = 0;
  double toNext = 0, perTick = 0;
  bool ended = false;
  int64_t lastSound = 0;
  std::vector<float> line;
  size_t head = 0;
  std::vector<float> passed;
};

// How a sample is read between two of its values: the console's own four-point curve, close to this one.
const std::array<std::array<float, 4>, 257>& curve() {
  static const auto table = [] {
    std::array<std::array<float, 4>, 257> t;
    const double B = 0.58, C = 0.21;
    auto k = [&](double x) {
      x = std::fabs(x);
      if (x < 1) return ((12 - 9 * B - 6 * C) * x * x * x + (-18 + 12 * B + 6 * C) * x * x + (6 - 2 * B)) / 6;
      if (x < 2) return ((-B - 6 * C) * x * x * x + (6 * B + 30 * C) * x * x + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6;
      return 0.0;
    };
    for (int i = 0; i <= 256; ++i)
      for (int j = 0; j < 4; ++j) t[size_t(i)][size_t(j)] = float(k(i / 256.0 + 1 - j));
    return t;
  }();
  return table;
}

} // namespace

#include "n64_h2o.inc"

struct N64Player::State : Playback {
  std::unique_ptr<MusyxPlayer> other;  // Factor 5's songs have a player of their own
  std::unique_ptr<TrackerPlayer> tracker;  // and so have H2O's and FastTracker 2's
  std::shared_ptr<N64Rom> rom;
  const Sequence* notes = nullptr;
  const Bank* bank = nullptr;
  N64Song song;
  int rate = 22050, version = 0;
  int found = 0, missing = 0;
  int64_t stopAt = -1, fadeFrom = -1, fadeSamples = 0;
  // Only counting: no sound is made.
  bool measuring = false;
  struct Round {
    int64_t end = 0, period = 0;
    bool done = false;
    int notes = 0;  // that are heard in one round
  };
  std::vector<Round> rounds;
  std::vector<std::pair<int64_t, int64_t>> clock;  // (tick, sample) at every change of tempo and jump
  std::vector<std::pair<int64_t, double>> pace;    // (tick, samples a tick), the same

  // (Parts are tracks where each track has its own volume, and else the channels of the notes.)
  bool heard(size_t track, int channel) const {
    const size_t part = rom->trackChannels ? track : size_t(channel);
    return part >= 32 || (song.parts >> part & 1);
  }

  void start() {
    static_cast<Playback&>(*this) = Playback{};
    tracks.resize(notes->tracks.size());
    channels.resize(rom->trackChannels ? notes->tracks.size() : 16);
    if (!rom->trackChannels && bank->percussion >= 0) instrument(channels[9], bank->percussion);
    if (!bank->instruments.empty())
      for (size_t i = 0; i < channels.size(); ++i)
        if (i != 9 || rom->trackChannels || bank->percussion < 0) instrument(channels[i], 0);
    for (size_t i = 0; i < tracks.size(); ++i) tracks[i].ended = notes->tracks[i].empty();
    setTempo(song.tempo > 0 ? uint32_t(60000000 / song.tempo) : 500000);
    // Super Smash Bros. has a room of its own, but not on its main menu (22 other songs fit their recordings best with it).
    room = rom->hal && rom->echo.own && song.number == 45 ? &kUsualEcho : &rom->echo;
    line.assign(size_t(room->length) + 1, 0.0f);
    passed.assign(room->taps.size(), 0.0f);
  }

  // (Never more than one step a sample, whatever a damaged song says.)
  void setTempo(uint32_t microseconds) { perTick = std::max(1.0, double(microseconds) * rate / 1e6 / notes->division); }

  // A new instrument brings its own volume, place and bend with it.
  void instrument(Channel& c, int program) {
    c.program = program;
    if (program < 0 || size_t(program) >= bank->instruments.size()) return;
    const Instrument& in = bank->instruments[size_t(program)];
    c.bendRange = in.bendRange;
    if (!rom->hal && !rom->libmus && !rom->konami) c.volume = in.volume, c.pan = in.pan;
  }

  // The sustain pedal: notes let go while it is down sound on until it comes up.
  void hold(int channel, bool down) {
    channels[size_t(channel)].pedal = down;
    if (down) return;
    for (Voice& v : voices)
      if (v.channel == channel && v.held) v.held = false, v.off = std::max<int64_t>(v.off, v.age);
  }

  void note(size_t track, const Event& e) {
    if (!heard(track, e.channel)) return;
    const size_t where = rom->trackChannels ? track : e.channel;
    const Channel& c = channels[where];
    if (e.b == 0) return;
    const Sound* s = soundFor(*bank, c.program, e.a, e.b);
    if (measuring) ++(s ? found : missing);
    if (!s) return;
    Voice v;
    v.sound = s;
    v.wave = &bank->waves[size_t(s->wave)];
    v.channel = int(where);
    v.step = std::exp2(((e.a - s->keyBase) * 100 + s->detune) / 1200.0);
    v.strength = e.b / 127.0 * s->volume / 127.0;
    const double perMicro = rate / 1e6;
    v.off = std::max<int64_t>(1, int64_t(double(e.value) * perTick));
    v.attack = std::max(0, s->attack) * perMicro;
    v.decay = s->decay < 0 ? -1 : s->decay * perMicro;
    v.release = std::max(rate / 250.0, std::max(0, s->release) * perMicro);
    v.first = s->attackLevel / 127.0 * s->attackLevel / 127.0;
    v.second = s->decayLevel / 127.0 * s->decayLevel / 127.0;
    const int64_t end = produced + v.off + int64_t(std::min(v.release, rate * 2.0));
    const bool short_ = !v.wave->loops;
    const int64_t own = short_ ? produced + int64_t(double(v.wave->length) / (v.wave->plain ? 2 : 9.0 / 16) / v.step) : end;
    lastSound = std::max(lastSound, std::min(end, own));
    if (measuring || v.wave->pcm.empty()) return;
    if (voices.size() >= 64) voices.erase(voices.begin());
    v.held = c.pedal;
    voices.push_back(v);
  }

  // Everything that happens at this tick; then how long it is to the next.
  void events() {
    bool going = false;
    int64_t next = INT64_MAX;
    for (size_t i = 0; i < tracks.size(); ++i) {
      Reading& t = tracks[i];
      const auto& list = notes->tracks[i];
      while (!t.ended) {
        if (t.next >= list.size()) { t.ended = true; break; }
        const Event& e = list[t.next];
        if (int64_t(e.tick) + t.shift > tick) break;
        ++t.next;
        Channel* c = &channels[rom->trackChannels ? i : e.channel];
        switch (e.kind) {
          case Event::Note: note(i, e); break;
          case Event::Control:
            if (e.a == 7) c->volume = e.b;
            else if (e.a == 10) c->pan = e.b;
            else if (e.a == 91 || (rom->hal && e.a == 22)) c->echo = e.b;
            else if (e.a == 64) hold(int(rom->trackChannels ? i : e.channel), e.b >= 64);
            else if ((rom->hal || rom->libmus) && e.a == 25) c->second = e.b;
            break;
          case Event::Program: if (size_t(e.a) < bank->instruments.size()) instrument(*c, e.a); break;
          case Event::Bend: c->bend = int(e.value); break;
          case Event::Tempo:
            if (song.tempo > 0) break;
            setTempo(e.value);
            if (measuring) clock.emplace_back(tick, produced), pace.emplace_back(tick, perTick);
            break;
          case Event::Jump: {
            const size_t self = t.next - 1;
            bool go = e.left == 255;
            if (!go) {
              auto turn = t.turns.try_emplace(self, e.left).first;
              if (turn->second == 0) t.turns.erase(turn), t.turns.emplace(self, e.count);
              else --turn->second, go = true;
            }
            if (!go) break;
            const int64_t period = version >= 2 ? int64_t(e.round) : int64_t(e.tick) - int64_t(list[std::min<size_t>(e.value, list.size() - 1)].tick);
            // A loop in which no time passes would never end.
            if (t.jumped == tick) { t.ended = true; break; }
            t.jumped = tick;
            t.shift += period;
            t.next = e.value;
            if (measuring && e.left == 255 && !rounds[i].done) {
              int sounds = 0;
              for (size_t k = e.value; k < self; ++k) sounds += list[k].kind == Event::Note && heard(i, list[k].channel);
              rounds[i] = {tick, sounds ? period : 0, true, sounds};
            }
            break;
          }
          case Event::End: t.ended = true; break;
        }
      }
      if (!t.ended) going = true, next = std::min(next, int64_t(list[std::min(t.next, list.size() - 1)].tick) + t.shift);
    }
    if (!going) {
      ended = true;
      return;
    }
    next = std::max(next, tick + 1);
    toNext += double(next - tick) * perTick;
    tick = next;
  }

  // The echo: one value in, one out.
  const EchoShape* room = nullptr;
  float echoed(float in) {
    const auto& shape = *room;
    const size_t size = line.size();
    head = head + 1 == size ? 0 : head + 1;
    line[head] = in;
    auto tap = [&](int back) -> float& { return line[head >= size_t(back) ? head - size_t(back) : head + size - size_t(back)]; };
    float out = 0;
    for (size_t i = 0; i < shape.taps.size(); ++i) {
      const Tap& t = shape.taps[i];
      float &from = tap(t.input), &to = tap(t.output);
      float b = to + t.forward * from;
      if (t.back != 0) from += t.back * b;
      if (t.pass != 0) b = passed[i] = (1 - t.pass) * b + t.pass * passed[i];
      to = std::fabs(b) < 1e-15f ? 0.0f : b;
      out += t.gain * b;
    }
    return out;
  }

  // Frames of sound added to `left`, `right` and `wet`; nothing is heard when they are null (moving forward only).
  void mix(float* left, float* right, float* wet, int frames) {
    const auto& table = curve();
    for (size_t n = 0; n < voices.size();) {
      Voice& v = voices[n];
      const Channel& c = channels[size_t(v.channel)];
      const std::vector<int16_t>& pcm = v.wave->pcm;
      const double length = double(pcm.size());
      const double step = v.step * std::exp2((c.bend - 8192) / 8192.0 * c.bendRange / 1200.0);
      const bool loops = v.wave->loops && v.wave->loopEnd <= pcm.size();
      const double loopStart = v.wave->loopStart, loopEnd = v.wave->loopEnd;
      if (left) {
        const double strength = v.strength * c.volume / 127.0 * c.second / 127.0 * notes->volume / 127.0;
        const int pan = std::clamp(c.pan - 64 + v.sound->pan, 0, 127);
        const auto gains = [&](int64_t t, float* g) {
          const double loud = strength * strength;
          const double all = loud * v.level(t, rom->steep ? std::min(1.0, 1 / std::max(1.0, 32767 * loud)) : 0), dry = all * std::cos(c.echo / 127.0 * kPi / 2), send = all * std::sin(c.echo / 127.0 * kPi / 2);
          const double l = std::cos(pan / 127.0 * kPi / 2), r = std::sin(pan / 127.0 * kPi / 2);
          g[0] = float(dry * l), g[1] = float(dry * r), g[2] = float(send * (l + r) * 0.70710678);
        };
        if (v.fresh) gains(v.age, v.gain), v.fresh = false;
        float to[3];
        gains(v.age + frames, to);
        const float dl = (to[0] - v.gain[0]) / float(frames), dr = (to[1] - v.gain[1]) / float(frames), dw = (to[2] - v.gain[2]) / float(frames);
        const size_t whole = pcm.size();
        for (int i = 0; i < frames; ++i) {
          const size_t p = size_t(v.position);
          if (p >= whole) break;
          const auto& k = table[size_t((v.position - double(p)) * 256.0)];
          auto value = [&](size_t at) -> float {
            if (loops && at >= size_t(loopEnd)) at = size_t(loopStart) + (at - size_t(loopEnd)) % std::max<size_t>(1, size_t(loopEnd - loopStart));
            return at < whole ? float(pcm[at]) : 0.0f;
          };
          const float s = ((p ? float(pcm[p - 1]) : 0.0f) * k[0] + float(pcm[p]) * k[1] + value(p + 1) * k[2] + value(p + 2) * k[3]) * (1 / 32768.0f);
          v.gain[0] += dl, v.gain[1] += dr, v.gain[2] += dw;
          left[i] += s * v.gain[0], right[i] += s * v.gain[1], wet[i] += s * v.gain[2];
          v.position += step;
          if (loops && v.position >= loopEnd) v.position -= loopEnd - loopStart;
        }
      } else {
        v.position += step * frames;
        if (loops && v.position >= loopEnd) v.position = loopStart + std::fmod(v.position - loopStart, loopEnd - loopStart);
        v.fresh = true;
      }
      v.age += frames;
      if (v.position >= length || v.over(v.age)) {
        if (n + 1 < voices.size()) voices[n] = voices.back();
        voices.pop_back();
      } else {
        ++n;
      }
    }
  }

  // The sample a tick falls on, from what measuring wrote down.
  int64_t sampleAt(int64_t at, int64_t lastTick, int64_t lastSample) const {
    std::pair<int64_t, int64_t> a{0, 0}, b{lastTick, lastSample};
    for (const auto& c : clock) {
      if (c.first <= at) a = c;
      else { b = c; break; }
    }
    if (b.first <= a.first) return a.second;
    return a.second + int64_t(double(b.second - a.second) * double(at - a.first) / double(b.first - a.first));
  }
};

// (For tools/soundtracks/n64_speed.py: every ready sample's own pitch beside the key its bank gives it. At the game's real
// output speed the two agree, for most of the instruments, to the octave.)
void sayKeys(const Bank& bank) {
  for (size_t i = 0; i < bank.sounds.size(); ++i) {
    const Sound& s = bank.sounds[i];
    if (s.wave < 0) continue;
    const Wave& w = bank.waves[size_t(s.wave)];
    constexpr int kWindow = 2048, kMost = 1100;
    if (int(w.pcm.size()) < kWindow + kMost + 64) continue;
    const size_t last = w.pcm.size() - kWindow - kMost, at = w.loops ? std::min<size_t>(w.loopStart, last) : last / 3;
    const int16_t* x = w.pcm.data() + at;
    std::vector<double> d(kMost + 1);
    double sum = 0, power = 0;
    for (int k = 0; k < kWindow; ++k) power += double(x[k]) * x[k];
    if (power < 1e8) continue;
    for (int lag = 1; lag <= kMost; ++lag) {
      for (int k = 0; k < kWindow; ++k) { const double e = double(x[k]) - x[k + lag]; d[size_t(lag)] += e * e; }
      sum += d[size_t(lag)];
      d[size_t(lag)] = d[size_t(lag)] * lag / std::max(sum, 1.0);  // (YIN's measure: 0 = the same again, 1 = nothing in common)
    }
    int best = 0;
    for (int lag = 12; lag < kMost; ++lag) if (d[size_t(lag)] < 0.12 && d[size_t(lag)] <= d[size_t(lag) + 1]) { best = lag; break; }
    if (!best) continue;
    const double a = d[size_t(best) - 1], b = d[size_t(best)], c = d[size_t(best) + 1], fine = a - 2 * b + c > 1e-9 ? best + 0.5 * (a - c) / (a - 2 * b + c) : best;
    std::fprintf(stderr, "KEY %zu key %d detune %d range %d-%d rate %d period %.2f clear %.3f\n", i, s.keyBase, s.detune, s.keyMin, s.keyMax, bank.rate, fine, 1 - b);
  }
}

N64Player::N64Player(std::shared_ptr<N64Rom> rom, const N64Song& song, int loops, double fadeSeconds, int version) : state_(std::make_unique<State>()) {
  State& s = *state_;
  s.version = version;
  if (rom && rom->musyx) {
    s.other = std::make_unique<MusyxPlayer>(rom->musyx, song.sequence, loops, fadeSeconds, version), s.rate = MusyxPlayer::kRate;
    return;
  }
  if (rom && rom->h2o) {
    s.tracker = std::make_unique<H2oPlayer>(rom->h2o, song.sequence, loops, fadeSeconds), s.rate = H2oPlayer::kRate;
    return;
  }
  if (rom && !rom->xms.empty()) {
    if (song.sequence >= 0 && size_t(song.sequence) < rom->xms.size()) s.tracker = xmPlayer(rom->xms[size_t(song.sequence)], loops, fadeSeconds), s.rate = kXmRate;
    return;
  }
  if (!rom || song.sequence < 0 || size_t(song.sequence) >= rom->sequences.size()) return;
  s.rom = rom;
  s.song = song;
  const Sequence& q = rom->sequences[size_t(song.sequence)];
  if (q.bank < 0 || size_t(q.bank) >= rom->banks.size()) return;
  s.notes = &q;
  s.bank = &rom->banks[size_t(q.bank)];
  s.rate = s.bank->rate;
  s.start();
  if (loops <= 0) return;

  int64_t length = 0, loopStart = 0, loopEnd = 0;
  N64Player(rom, song, 0, 0, version).measure(length, loopStart, loopEnd);
  // The samples this song plays, made ready now so that playing never waits for them.
  {
    std::lock_guard<std::mutex> hold(rom->decoding);
    std::vector<int> program(std::max<size_t>(16, q.tracks.size()), 0);
    if (!rom->trackChannels && s.bank->percussion >= 0) program[9] = s.bank->percussion;
    std::set<std::pair<int, int>> used;
    for (size_t t = 0; t < q.tracks.size(); ++t) {
      for (const Event& e : q.tracks[t]) {
        const size_t c = rom->trackChannels ? t : e.channel;
        if (e.kind == Event::Program) program[c] = e.a;
        if (e.kind == Event::Note && s.heard(t, e.channel)) used.emplace(program[c], e.a << 8 | e.b);
      }
    }
    // A channel shared by tracks may have another instrument when a note comes than the order above says: take every one.
    std::set<int> programs, keys;
    for (const auto& [p, k] : used) programs.insert(p), keys.insert(k);
    Bank& bank = rom->banks[size_t(q.bank)];
    for (int p : programs)
      for (int k : keys)
        if (const Sound* found = soundFor(bank, p, k >> 8, k & 255)) rom->decode(bank, bank.waves[size_t(found->wave)]);
    if (std::getenv("N64KEYS")) sayKeys(bank);
  }
  if (loopEnd > loopStart && loopStart >= 0) {
    s.fadeSamples = int64_t(fadeSeconds * s.rate);
    s.fadeFrom = loopEnd + (loopEnd - loopStart) * (loops - 1);
    s.stopAt = s.fadeFrom + s.fadeSamples;
  } else {
    s.stopAt = std::max<int64_t>(length, 1);
  }
}

N64Player::~N64Player() = default;
bool N64Player::ok() const { return state_->other ? state_->other->ok() : state_->tracker ? state_->tracker->ok() : state_->notes != nullptr; }
int N64Player::rate() const { return state_->rate; }
int64_t N64Player::position() const { return state_->other ? state_->other->position() : state_->tracker ? state_->tracker->position() : state_->produced; }
void N64Player::notes(int& found, int& missing) const { found = state_->found, missing = state_->missing; }

void N64Player::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) {
  State& s = *state_;
  if (s.other) return s.other->measure(length, loopStart, loopEnd);
  if (s.tracker) return s.tracker->measure(length, loopStart, loopEnd);
  length = loopStart = loopEnd = -1;
  if (!ok()) return;
  s.measuring = true;
  s.rounds.assign(s.tracks.size(), {});
  const double before = s.perTick;
  const int64_t limit = int64_t(20 * 60) * s.rate;
  double exact = 0;
  while (!s.ended && s.produced < limit) {
    s.events();
    bool waiting = false;
    for (size_t i = 0; i < s.tracks.size(); ++i) waiting |= !s.tracks[i].ended && !s.rounds[i].done;
    if (!waiting && s.version < 2) break;
    exact += s.toNext;
    s.toNext = 0;
    s.produced = int64_t(exact);
    if (!waiting) break;  // (time and tick stand at the same moment, for sampleAt)
  }
  if (std::getenv("N64ROUNDS")) {
    std::fprintf(stderr, "ROUNDS song %d:", s.song.number);
    int tempos = 0;
    for (size_t i = 0; i < s.notes->tracks.size(); ++i)
      for (const Event& e : s.notes->tracks[i])
        if (e.kind == Event::Tempo && ++tempos <= 12) std::fprintf(stderr, " [%zu@%u %.1f]", i, e.tick, 60000000.0 / e.value);
    if (tempos > 12) std::fprintf(stderr, " [%d tempos]", tempos);
    for (size_t i = 0; i < s.rounds.size(); ++i) {
      if (!s.rounds[i].done) continue;
      int notes = 0, high = 0, sum = 0, program = -1, volume = -1, most = 0;
      uint32_t first = 0;
      for (const Event& e : s.notes->tracks[i]) {
        if (e.kind == Event::Note) { if (!notes++) first = e.tick; high = std::max(high, int(e.a)), sum += e.b; }
        if (e.kind == Event::Program) program = e.a;
        if (e.kind == Event::Control && e.a == 7) volume = e.b, most = std::max(most, volume);
      }
      std::fprintf(stderr, " %zu=%lld+%lld(%dn@%u p%d v%d<%d%s)", i, (long long)(s.rounds[i].end - s.rounds[i].period), (long long)s.rounds[i].period, notes, first, program, volume, most, s.heard(i, int(s.notes->tracks[i][0].channel)) ? "" : " off");
    }
    std::fprintf(stderr, "\n");
  }
  int64_t end = 0, period = 0;
  for (const auto& r : s.rounds) {
    if (!r.done || r.period <= 0) continue;
    period = std::max(period, r.period), end = std::max(end, r.end);
  }
  if (period > 0 && s.version >= 2) {
    // Not every instrument has the same loop: drops of water or a wind go round by themselves. The song's is the one most of
    // its notes keep to. (Not a few seconds of accompaniment under a melody that takes longer.)
    int64_t all = 0, most = 0, best = 0;
    for (const auto& r : s.rounds) if (r.done && r.period > 0) all += r.notes;
    for (const auto& r : s.rounds) {
      if (!r.done || r.period <= 0) continue;
      int64_t with = 0;
      for (const auto& o : s.rounds) if (o.done && o.period > 0 && r.period % o.period == 0) with += o.notes;
      if (with > most || (with == most && r.period < best)) most = with, best = r.period;
    }
    int64_t least = 0;
    for (const auto& r : s.rounds) if (r.done && r.period == best) least = s.sampleAt(r.end, s.tick, s.produced) - s.sampleAt(r.end - best, s.tick, s.produced);
    if (best > 0 && most * 3 >= all * 2 && least >= int64_t(12) * s.rate && best != period) {
      period = best, end = 0;
      for (const auto& r : s.rounds) if (r.done && r.period > 0 && period % r.period == 0) end = std::max(end, r.end);
      end = std::max(end, period);
    }
  }
  int64_t from = std::max<int64_t>(0, end - period);
  if (period > 0 && s.version >= 2 && !s.pace.empty() && s.produced < limit / 2) {
    // A tempo that is set once, a moment after the loop's start, still holds when the song comes round: the first round is longer or
    // shorter than all others. The loop then begins where both go at the same speed from there on.
    while (!s.ended && s.tick < end + period && s.produced < limit) {
      s.events();
      exact += s.toNext, s.toNext = 0, s.produced = int64_t(exact);
    }
    auto speed = [&](int64_t at) {
      double v = before;
      for (const auto& p : s.pace) if (p.first <= at) v = p.second;
      return v;
    };
    std::vector<int64_t> steps{0};
    for (const auto& p : s.pace) for (const int64_t at : {p.first - from, p.first - end}) if (at > 0 && at < period) steps.push_back(at);
    std::sort(steps.begin(), steps.end());
    int64_t settled = 0;
    for (size_t i = 0; i < steps.size(); ++i)
      if (std::abs(speed(from + steps[i]) - speed(end + steps[i])) > 1e-6 * before) settled = i + 1 < steps.size() ? steps[i + 1] : period;
    if (settled < period && s.tick >= end + settled) from += settled, end += settled;
  }
  if (period > 0) {
    loopEnd = s.sampleAt(end, s.tick, s.produced);
    loopStart = s.sampleAt(from, s.tick, s.produced);
    length = loopEnd;
  } else {
    // (A second for the echo to die away.)
    length = std::min(limit, s.lastSound + s.rate);
  }
}

int N64Player::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (s.other) return s.other->render(stereo, frames);
  if (s.tracker) return s.tracker->render(stereo, frames);
  if (!ok()) return 0;
  int written = 0;
  while (written < frames) {
    if (s.stopAt >= 0 && s.produced >= s.stopAt) break;
    while (!s.ended && s.toNext <= 0) s.events();
    int n = std::min(frames - written, 64);
    if (!s.ended) n = int(std::min(double(n), std::ceil(s.toNext)));
    if (s.stopAt >= 0) n = int(std::min<int64_t>(n, s.stopAt - s.produced));
    float left[64] = {}, right[64] = {}, wet[64] = {};
    s.mix(left, right, wet, n);
    for (int i = 0; i < n; ++i) {
      const float echo = s.echoed(wet[i]);
      double gain = 16384;  // half of the whole scale: the game's own songs reach a little over it at their loudest
      if (s.fadeFrom >= 0 && s.produced + i > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced + i - s.fadeFrom) / double(s.fadeSamples));
      stereo[(written + i) * 2] = int16_t(std::clamp((left[i] + echo) * gain, -32768.0, 32767.0));
      stereo[(written + i) * 2 + 1] = int16_t(std::clamp((right[i] + echo) * gain, -32768.0, 32767.0));
    }
    s.toNext -= n;
    s.produced += n;
    written += n;
  }
  return written;
}

void N64Player::seek(int64_t sample) {
  State& s = *state_;
  if (s.other) return s.other->seek(sample);
  if (s.tracker) return s.tracker->seek(sample);
  if (!ok()) return;
  if (s.stopAt >= 0) sample = std::min(sample, s.stopAt);
  if (sample < s.produced) s.start();
  while (s.produced < sample) {
    while (!s.ended && s.toNext <= 0) s.events();
    int64_t n = sample - s.produced;
    if (!s.ended) n = std::min<int64_t>(n, int64_t(std::ceil(s.toNext)));
    n = std::min<int64_t>(n, 1 << 20);
    s.mix(nullptr, nullptr, nullptr, int(n));
    s.toNext -= double(n);
    s.produced += n;
  }
}

std::vector<uint8_t> unpackLzo(const uint8_t* packed, size_t available, size_t size) {
  std::vector<uint8_t> whole{'L', 'Z', 'O', '0', uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)};
  whole.insert(whole.end(), packed, packed + available);
  return lzo(whole.data(), whole.size());
}

std::vector<uint8_t> rncPlain(const uint8_t* packed, size_t available, size_t& end) { return rncUnpack(packed, available, end); }

} // namespace gamemusic
