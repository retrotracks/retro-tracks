#include "ps2_music.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace gamemusic {
namespace {

constexpr int kRate = Ps2Player::kRate;

uint16_t u16(const std::vector<uint8_t>& d, size_t at) { return at + 2 <= d.size() ? uint16_t(d[at] | d[at + 1] << 8) : 0; }
uint32_t u32(const std::vector<uint8_t>& d, size_t at) { return at + 4 <= d.size() ? uint32_t(d[at] | d[at + 1] << 8 | d[at + 2] << 16) | uint32_t(d[at + 3]) << 24 : 0; }

// One part of an instrument: which keys and strengths it answers to, and the sound it plays.
struct Tone {
  int keyLow = 0, keyHigh = 127, strengthLow = 0, strengthHigh = 127;
  double root = 60;      // the key at which the sound plays at the chip's own speed
  uint32_t sound = 0;    // where it lies in the bank's body
  uint16_t adsr1 = 0x00FF, adsr2 = 0x5FC0;
  float volume = 1;
  bool placed = false;   // it has a place of its own, whatever the channel says
  int pan = 64;          // that place, or how far from the channel's (64: not at all)
  int panAlso = 64;      // (PlayStation 1: the program's, besides the tone's)
  bool alone = false;    // as loud as it says, whatever the track's expression
  int echo = 0;          // 0 without, 1 only the echo, 2 both
  double bendUp = -1, bendDown = -1;  // in keys; the channel's range when below zero
  bool sways = false;    // (The Legend of Dragoon: the channel's vibrato is for this tone)
  float release = 0;     // (GameCube: how many seconds it takes to fall silent)
};

// A sound in Nintendo's 4-bit form: where it lies in the bank, its samples, where it goes round from (-1: it doesn't), its filters.
struct CubeSound {
  size_t at = 0, count = 0;
  int64_t round = -1;
  int16_t filter[16] = {};
};

struct Wave {
  std::vector<float> pcm;
  bool loops = false;
  size_t loopStart = 0;
};

// A wavering of the pitch, the loudness or the place (target 0, 1, 2), a step 240 times a second.
struct Wobble {
  int32_t step = 0;
  int rate = 0, delay = 0, period = 0x400;  // (counts to a stretch, counts until it begins, how fast it grows to 0x400)
  uint8_t shape = 0, target = 0, flags = 0;  // (flags: 1 it goes, 2 it begins anew with every note)
};

struct Event {
  enum Kind : uint8_t { Note, Off, Program, Volume, Expression, Pan, Bend, BendRange, Echo, Pedal, Tempo, Fine, Attack, Sustain, Depth,
    // Square's PlayStation 1 songs: another key without a new start; slides to the key and away from it; the shape of the
    // sound (which part of it: b); a wavering pitch and how far; hiss in place of the sound.
    Tie, Glide, Lean, Shape, Sway, SwayDepth, Noise,
    // (Its other driver: what the chip is told of the rise and fall, and a wavering, one of `wobbles`.)
    Registers, Waver };
  uint32_t tick = 0;
  uint8_t kind = 0, channel = 0, a = 0, b = 0;
  double value = 0;
  uint32_t over = 0;  // reached slowly, in so many ticks
};
// (With an end: a damaged song of a few bytes that repeats itself could ask for any number of them.)
struct EventList : std::vector<Event> {
  void push_back(const Event& e) { if (size() < 1000000) std::vector<Event>::push_back(e); }
};

} // namespace

struct Ps2Score {
  std::vector<std::vector<Tone>> instruments;
  EventList events;
  std::vector<Wobble> wobbles;
  int channels = 16;
  int division = 48;
  double volume = 1;
  int echoKind = 5, echoDepth = 40;
  bool parabola = false;  // Square's way of placing a sound between the two sides
  bool circle = false;    // Kingdom Hearts II's way: a quarter of a circle over 128 steps
  bool nine = false;      // 989snd: places in degrees round the listener, and loudness squared
  char law = 0;           // s: Sony's PlayStation 1 library, a: Square's, h: HeartBeat's, m: Metal Gear Solid's, d: The Legend of Dragoon's, x: Xenogears', y: tri-Ace's (loudness and place as they reckon them)
  std::vector<uint8_t> ramp;  // (d: how loud each strength of a key is)
  double chip = kRate;    // how often a second the envelopes move
  double clock = 240;     // how often a second Square's PlayStation 1 driver counts
  int64_t loopStart = -1, loopEnd = -1, end = 0;  // in ticks

  std::vector<uint8_t> body;
  std::map<uint32_t, Wave> waves;
  std::map<uint32_t, uint32_t> loops;  // where a sound goes round, when the bank says it (in bytes from its start)
  std::vector<CubeSound> cube;         // (GameCube: the sounds by number)
  std::mutex decoding;

  const Wave& wave(uint32_t at) {
    std::lock_guard<std::mutex> hold(decoding);
    auto [found, fresh] = waves.try_emplace(at);
    Wave& w = found->second;
    if (!fresh) return w;
    if (!cube.empty()) {
      if (at >= cube.size()) return w;
      const CubeSound& c = cube[at];
      int one = 0, two = 0;
      w.pcm.reserve(c.count);
      for (size_t p = c.at; p + 8 <= body.size() && w.pcm.size() < c.count; p += 8) {
        const int f = body[p] >> 4 & 7, scale = 1 << (body[p] & 15);
        for (int i = 0; i < 14 && w.pcm.size() < c.count; ++i) {
          int nibble = body[p + 1 + size_t(i / 2)] >> (i & 1 ? 0 : 4) & 15;
          if (nibble > 7) nibble -= 16;
          const int s = std::clamp((nibble * scale * 2048 + 1024 + c.filter[f * 2] * one + c.filter[f * 2 + 1] * two) >> 11, -32768, 32767);
          two = one, one = s;
          w.pcm.push_back(float(s) / 32768.f);
        }
      }
      if (c.round >= 0 && size_t(c.round) < w.pcm.size()) w.loops = true, w.loopStart = size_t(c.round);
      return w;
    }
    static constexpr float kA[5] = {0, 60 / 64.f, 115 / 64.f, 98 / 64.f, 122 / 64.f}, kB[5] = {0, 0, -52 / 64.f, -55 / 64.f, -60 / 64.f};
    float h1 = 0, h2 = 0;
    for (size_t p = at; p + 16 <= body.size() && w.pcm.size() < size_t(kRate) * 60; p += 16) {
      const int filter = std::min(body[p] >> 4, 4), shift = std::min(body[p] & 15, 12), flags = body[p + 1];
      if (flags & 4) w.loopStart = w.pcm.size();
      for (int i = 0; i < 28; ++i) {
        const int nibble = body[p + 2 + size_t(i / 2)] >> (i & 1 ? 4 : 0) & 15;
        const float s = std::clamp(float(int16_t(nibble << 12) >> shift) + h1 * kA[filter] + h2 * kB[filter], -32768.f, 32767.f);
        h2 = h1, h1 = s;
        w.pcm.push_back(s / 32768.f);
      }
      if (flags & 1) {
        w.loops = flags & 2;
        break;
      }
    }
    if (const auto told = loops.find(at); told != loops.end() && told->second / 16 * 28 < w.pcm.size()) w.loopStart = told->second / 16 * 28;
    return w;
  }

  const std::vector<Tone>* instrument(int program) const { return program >= 0 && size_t(program) < instruments.size() ? &instruments[size_t(program)] : nullptr; }

  void finish() {
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
  }
};

// ---------------------------------------------------------------------------------------------------------------------
// Square: "WD" instruments and "BGM " songs.

namespace {

bool squareBank(Ps2Score& score, std::vector<uint8_t> d) {
  if (d.size() < 0x40 || d[0] != 'W' || d[1] != 'D') return false;
  const uint32_t count = u32(d, 8), parts = u32(d, 12);
  if (count == 0 || count > 1024 || parts == 0 || parts > 4096 || 0x20 + count * 4 > d.size()) return false;
  const uint32_t first = u32(d, 0x20);
  const size_t sounds = size_t(first) + parts * 32;
  if (first < 0x20 + count * 4 || sounds > d.size()) return false;
  std::vector<uint32_t> starts(count);
  for (uint32_t i = 0; i < count; ++i) starts[i] = u32(d, 0x20 + i * 4);
  score.instruments.assign(count, {});
  for (uint32_t i = 0; i < count; ++i) {
    size_t from = starts[i], to = sounds;
    if (from < first || from >= sounds) continue;
    for (uint32_t k = 0; k < count; ++k) if (starts[k] > from && starts[k] < to) to = starts[k];
    int below = -1, group = -1, groupLow = 0;
    for (size_t p = from; p + 32 <= to; p += 32) {
      Tone t;
      t.sound = u32(d, p + 4) & ~15u;
      // Where the sound goes round from: this table alone says it, and the driver tells the chip. (The sounds hold no
      // mark for it. Going round from their very beginning struck every held note again and again, like an echo.)
      if (const uint32_t round = u32(d, p + 8)) score.loops[t.sound] = round;
      t.adsr1 = u16(d, p + 12), t.adsr2 = u16(d, p + 14);
      // The pitch is a whole number of keys and a fraction, in 32 bits: added to the note played, 60 is the chip's speed.
      t.root = 60 - double(int32_t(u32(d, p + 16))) / 16777216.0;
      t.keyHigh = d[p + 20] & 127;
      if (d[p + 1] & 1) below = group = -1;
      // Parts that end at the same key sound together (the two sides of a stereo sound).
      if (t.keyHigh != group) groupLow = below + 1;
      t.keyLow = groupLow;
      group = below = t.keyHigh;
      t.volume = float(d[p + 22] & 127) * 2 / 256.f;
      t.placed = d[p + 23] & 128, t.pan = t.placed ? d[p + 23] & 127 : 64;
      t.echo = d[p + 24] & 3;
      if (sounds + t.sound < d.size()) score.instruments[i].push_back(t);
    }
    if (!score.instruments[i].empty()) {
      // The last key range goes on to the top.
      const int top = score.instruments[i].back().keyHigh;
      for (Tone& t : score.instruments[i]) if (t.keyHigh == top) t.keyHigh = 127;
    }
  }
  score.body.assign(d.begin() + std::ptrdiff_t(sounds), d.end());
  return true;
}

// How many bytes follow each command; 100 and more: a length of time comes first (and then so many bytes less 100).
int squareBytes(int command) {
  static const std::array<int, 128> table = [] {
    std::array<int, 128> t{};
    for (int one : {0x05, 0x08, 0x0A, 0x0D, 0x0E, 0x12, 0x13, 0x1A, 0x1B, 0x20, 0x22, 0x24, 0x26, 0x2D, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x3C, 0x3E, 0x42, 0x44, 0x46, 0x4A, 0x4C, 0x4E, 0x52,
                    0x54, 0x56, 0x58, 0x59, 0x5A, 0x5B, 0x5D, 0x66, 0x67, 0x6A, 0x6B, 0x6C, 0x70, 0x72, 0x74, 0x76, 0x79}) t[size_t(one)] = 1;
    for (int two : {0x09, 0x0B, 0x0C, 0x11, 0x19, 0x21, 0x39, 0x47, 0x4F, 0x5C, 0x62, 0x78}) t[size_t(two)] = 2;
    for (int three : {0x40, 0x48, 0x50}) t[size_t(three)] = 3;
    t[0x28] = 100;
    for (int slow : {0x23, 0x25, 0x27, 0x2C, 0x43, 0x45, 0x4B, 0x4D, 0x53, 0x55}) t[size_t(slow)] = 101;
    return t;
  }();
  return table[size_t(command)];
}

} // namespace

static std::shared_ptr<Ps2Score> squareSong(const std::vector<uint8_t>& d, std::shared_ptr<Ps2Score> score, bool circle);

std::shared_ptr<Ps2Score> squareScore(const std::vector<uint8_t>& d, std::vector<uint8_t> bank, bool circle) {
  if (d.size() < 0x28 || std::memcmp(d.data(), "BGM ", 4) != 0) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  return squareBank(*score, std::move(bank)) ? squareSong(d, std::move(score), circle) : nullptr;
}

bool squareCube(const uint8_t* h) { return !std::memcmp(h, "BGM ", 4) && !h[14] && h[15] >= 24 && h[8] && h[8] <= 64 && !h[12]; }

// A region there: marks (third byte: the first, the last of several; fourth: one side of a stereo sound), where the sound lies, where it goes round from and where
// it ends (in half bytes; all bits set: not round), its size, the pitch as on the PlayStation 2 (60 is 32,000 a second), the highest key and strength, loudness,
// place, from 0x22 the sixteen filters, and at 0x56 how long it takes to fall silent (taken as the sound chip's own steps of 5 ms).
std::shared_ptr<Ps2Score> squareCubeScore(std::vector<uint8_t> d, std::vector<uint8_t> b) {
  if (d.size() < 0x28 || !squareCube(d.data()) || b.size() < 0x80 || b[0] != 'W' || b[1] != 'D') return nullptr;
  const auto b16 = [](const std::vector<uint8_t>& x, size_t p) { return p + 2 <= x.size() ? uint32_t(x[p] << 8 | x[p + 1]) : 0u; };
  const auto b32 = [&](const std::vector<uint8_t>& x, size_t p) { return b16(x, p) << 16 | b16(x, p + 2); };
  const uint32_t count = b32(b, 8), parts = b32(b, 12), first = b32(b, 0x20);
  if (!count || count > 1024 || !parts || parts > 4096 || first < 0x20 + count * 4 || size_t(first) + parts * 0x60 > b.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  score->instruments.assign(count, {});
  const size_t sounds = size_t(first) + parts * 0x60;
  score->cube.resize(parts);
  for (uint32_t i = 0; i < count; ++i) {
    int below = -1, group = -1, groupLow = 0;
    size_t stop = sounds;
    const size_t from = b32(b, 0x20 + i * 4);
    if (from < first || (from - first) % 0x60) continue;
    for (uint32_t k = 0; k < count; ++k) if (const size_t other = b32(b, 0x20 + k * 4); other > from && other < stop) stop = other;
    for (size_t p = from; p + 0x60 <= stop; p += 0x60) {
      const uint32_t at = b32(b, p + 4), round = b32(b, p + 8), end = b32(b, p + 12);
      const auto sample = [](uint32_t half) { return int64_t(half / 16) * 14 + std::max<int>(int(half % 16) - 2, 0); };
      Tone t;
      t.sound = uint32_t((p - first) / 0x60);
      CubeSound& c = score->cube[t.sound];
      c.at = sounds + at, c.count = size_t(std::min<int64_t>(sample(end) + 1, 32000 * 120)), c.round = round == 0xFFFFFFFFu ? -1 : sample(round);
      for (size_t k = 0; k < 16; ++k) c.filter[k] = int16_t(b16(b, p + 0x22 + k * 2));
      t.root = 60 - double(int32_t(b32(b, p + 20))) / 16777216.0 + 12 * std::log2(double(kRate) / 32000);
      t.keyHigh = b[p + 24] & 127;
      if (t.keyHigh != group) groupLow = below + 1;
      t.keyLow = groupLow;
      group = below = t.keyHigh;
      t.volume = float(b[p + 26] & 127) * 2 / 256.f;
      t.placed = b[p + 27] & 128, t.pan = t.placed ? b[p + 27] & 127 : 64;
      t.echo = 2;
      t.adsr1 = 0x000F, t.adsr2 = 0x1FC0;
      t.release = std::max(0.005f, float(b16(b, p + 0x56)) * 0.005f);
      if (c.at < b.size()) score->instruments[i].push_back(t);
    }
    if (!score->instruments[i].empty()) {
      const int top = score->instruments[i].back().keyHigh;
      for (Tone& t : score->instruments[i]) if (t.keyHigh == top) t.keyHigh = 127;
    }
  }
  score->body = std::move(b);
  // The song itself is the PlayStation 2's, but for the order of the bytes in its head (not in the tracks' lengths).
  for (const size_t p : {4, 6, 10, 12, 14}) std::swap(d[p], d[p + 1]);
  return squareSong(d, std::move(score), false);
}

static std::shared_ptr<Ps2Score> squareSong(const std::vector<uint8_t>& d, std::shared_ptr<Ps2Score> score, bool circle) {
  Ps2Score& s = *score;
  const int tracks = d[8];
  s.channels = std::max(tracks, 1);
  s.echoKind = d[9];
  const int depth = u16(d, 10);
  s.echoDepth = depth > 255 ? depth >> 8 : depth;
  s.volume = u16(d, 12) > 0 ? std::min<int>(u16(d, 12), 127) / 127.0 : 1;
  s.division = std::max<int>(u16(d, 14), 1);
  s.parabola = true, s.circle = circle;
  size_t at = 0x20;
  for (int t = 0; t < tracks && at + 4 <= d.size(); ++t) {
    const size_t size = u32(d, at);
    size_t p = at + 4;
    if (size > d.size()) break;
    const size_t stop = std::min(d.size(), p + size);
    at = p + size;
    uint32_t tick = 0;
    int key = 60, strength = 127;
    std::vector<std::pair<size_t, int>> marks;  // repeated parts: where they begin and how often they have been played
    const auto time = [&] {
      uint32_t v = 0;
      while (p < stop) {
        const uint8_t b = d[p++];
        v = v << 7 | (b & 127);
        if (!(b & 128)) break;
      }
      return v;
    };
    size_t most = 400000;
    while (p < stop && most-- > 0) {
      tick += time();
      if (p >= stop) break;
      const int command = d[p++];
      if (command == 0 || command > 127) break;
      int bytes = squareBytes(command);
      Event e;
      e.tick = tick, e.channel = uint8_t(t);
      if (bytes >= 100) e.over = time(), bytes -= 100;
      if (p + size_t(bytes) > stop) break;
      const uint8_t* x = d.data() + p;
      p += size_t(bytes);
      const auto add = [&](Event::Kind kind, double value) { e.kind = kind, e.value = value, s.events.push_back(e); };
      const auto play = [&] { e.kind = Event::Note, e.a = uint8_t(key), e.b = uint8_t(strength), s.events.push_back(e); };
      const auto letGo = [&] { e.kind = Event::Off, e.a = uint8_t(key), s.events.push_back(e); };
      switch (command) {
        case 0x02: if (s.loopStart < 0) s.loopStart = tick; break;
        case 0x03: if (s.loopEnd < 0) s.loopEnd = tick; break;
        case 0x04: marks.emplace_back(p, 0); break;
        case 0x05:
          if (marks.empty()) break;
          if (++marks.back().second == x[0]) marks.pop_back();
          else p = marks.back().first;
          break;
        case 0x06: p = stop; break;  // round and round for ever: once is enough
        case 0x08: add(Event::Tempo, x[0]); break;
        case 0x0A: add(Event::Depth, x[0]); break;
        case 0x10: play(); break;
        case 0x11: key = x[0] & 127, strength = x[1] & 127; play(); break;
        case 0x12: key = x[0] & 127; play(); break;
        case 0x13: strength = x[0] & 127; play(); break;
        case 0x18: letGo(); break;
        case 0x19: case 0x1A: key = x[0] & 127; letGo(); break;
        case 0x20: add(Event::Program, x[0]); break;
        case 0x21: add(Event::Program, x[1]); break;
        case 0x22: case 0x23: add(Event::Volume, x[0] & 127); break;
        case 0x24: case 0x25: add(Event::Expression, x[0] & 127); break;
        case 0x26: case 0x27: add(Event::Pan, x[0] & 127); break;
        case 0x31: add(Event::Attack, x[0] & 127); break;
        case 0x34: add(Event::Sustain, x[0] & 127); break;
        case 0x3C: add(Event::Pedal, x[0]); break;
        case 0x3E: strength = x[0] & 127; break;
        case 0x58: add(Event::Fine, int8_t(x[0]) / 128.0); break;
        case 0x5C: add(Event::Bend, (x[0] + x[1] * 128 - 8192) / 8192.0); break;
        case 0x5D: add(Event::BendRange, x[0]); break;
        case 0x60: add(Event::Echo, 1); break;
        case 0x61: add(Event::Echo, 0); break;
        default: break;
      }
    }
    s.end = std::max<int64_t>(s.end, tick);
  }
  if (s.loopStart >= 0 && s.loopEnd < 0) s.loopEnd = s.end;
  if (s.loopEnd <= s.loopStart || s.loopStart < 0) s.loopStart = s.loopEnd = -1;
  s.finish();
  return score;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sony: every part begins with "IECS" and four letters that say what it is.

namespace {

size_t chunk(const std::vector<uint8_t>& d, size_t at, const char* what) { return at != 0 && at + 16 <= d.size() && std::memcmp(d.data() + at, "IECS", 4) == 0 && std::memcmp(d.data() + at + 4, what, 4) == 0 ? at : 0; }

// Where the sequences' table lies, 0 when there is none.
size_t sonyMidi(const std::vector<uint8_t>& d) {
  if (d.size() < 0x40 || std::memcmp(d.data(), "IECSsreV", 8) != 0) return 0;
  const size_t head = chunk(d, u32(d, 8), "uqeS");
  if (!head) return 0;
  const size_t said = chunk(d, u32(d, head + 20), "idiM");
  return said ? said : chunk(d, head + u32(d, head + 8), "idiM");
}

bool sonyBank(Ps2Score& score, const std::vector<uint8_t>& d, std::vector<uint8_t> body) {
  if (d.size() < 0x50 || std::memcmp(d.data(), "IECSsreV", 8) != 0) return false;
  const size_t head = chunk(d, u32(d, 8), "daeH");
  if (!head) return false;
  const size_t programs = chunk(d, u32(d, head + 20), "gorP"), sets = chunk(d, u32(d, head + 24), "tesS"), samples = chunk(d, u32(d, head + 28), "lpmS"), sounds = chunk(d, u32(d, head + 32), "igaV");
  if (!programs || !sets || !samples || !sounds) return false;
  const uint32_t count = std::min<uint32_t>(u32(d, programs + 12) + 1, 512);
  score.instruments.assign(count, {});
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t offset = u32(d, programs + 16 + i * 4);
    if (offset == 0xFFFFFFFF || programs + offset + 36 > d.size()) continue;
    const size_t p = programs + offset;
    const size_t blocks = p + u32(d, p);
    const int splits = d[p + 4], size = std::max<int>(d[p + 5], 20);
    for (int k = 0; k < splits; ++k) {
      const size_t b = blocks + size_t(k * size);
      if (b + 20 > d.size()) break;
      const uint32_t setOffset = u16(d, b) <= u32(d, sets + 12) ? u32(d, sets + 16 + u16(d, b) * 4u) : 0xFFFFFFFF;
      if (setOffset == 0xFFFFFFFF || sets + setOffset + 4 > d.size()) continue;
      const size_t set = sets + setOffset;
      for (int n = 0; n < d[set + 3]; ++n) {
        const uint32_t index = u16(d, set + 4 + size_t(n) * 2);
        if (index > u32(d, samples + 12)) continue;
        const uint32_t sampleOffset = u32(d, samples + 16 + index * 4);
        if (sampleOffset == 0xFFFFFFFF || samples + sampleOffset + 42 > d.size()) continue;
        const size_t q = samples + sampleOffset;
        const uint32_t vag = u16(d, q);
        if (vag > u32(d, sounds + 12)) continue;
        const uint32_t vagOffset = u32(d, sounds + 16 + vag * 4);
        if (vagOffset == 0xFFFFFFFF || sounds + vagOffset + 8 > d.size()) continue;
        const size_t v = sounds + vagOffset;
        Tone t;
        t.sound = u32(d, v);
        const double speed = std::max<int>(u16(d, v + 4), 1000);
        t.keyLow = d[b + 2], t.keyHigh = d[b + 4];
        t.strengthLow = std::max(d[set + 1], d[q + 2]);
        t.strengthHigh = std::min(d[set + 2] ? d[set + 2] : uint8_t(127), d[q + 4] ? d[q + 4] : uint8_t(127));
        const double up = int8_t(d[p + 8]) + int8_t(d[b + 18]) + (int8_t(d[p + 9]) + int8_t(d[b + 19]) + int8_t(d[q + 12])) / 128.0;
        t.root = d[q + 11] - up - 12 * std::log2(speed / kRate);
        t.adsr1 = u16(d, q + 18), t.adsr2 = u16(d, q + 20);
        t.volume = d[p + 6] / 128.f * d[b + 16] / 128.f * d[q + 16] / 128.f;
        t.pan = std::clamp(int8_t(d[p + 7]) + int8_t(d[b + 17]) + int8_t(d[q + 13]) - 128, 0, 127);
        t.echo = d[q + 41] & 12 ? 2 : 0;
        t.bendDown = u16(d, b + 6) / 128.0, t.bendUp = u16(d, b + 8) / 128.0;
        if (t.sound < body.size()) score.instruments[i].push_back(t);
      }
    }
  }
  score.body = std::move(body);
  return true;
}

} // namespace

void scoreFit(const Ps2Score& score, double& played, double& used) {
  std::array<int, 256> program{};
  std::set<int> heard;
  int good = 0, all = 0, filled = 0;
  for (const Event& e : score.events) {
    if (e.kind == Event::Program) program[e.channel] = int(e.value);
    if (e.kind != Event::Note) continue;
    ++all;
    const int p = program[e.channel];
    if (p < 0 || size_t(p) >= score.instruments.size()) continue;
    for (const Tone& t : score.instruments[size_t(p)]) if (e.a >= t.keyLow && e.a <= t.keyHigh) { ++good, heard.insert(p); break; }
  }
  for (const auto& tones : score.instruments) filled += !tones.empty();
  played = all ? double(good) / all : 0, used = filled ? double(heard.size()) / filled : 0;
}

#include "ps2_nine.inc"
#include "psx_notes.inc"
#include "psx_akao.inc"
#include "psx_heart.inc"
#include "psx_smds.inc"
#include "psx_ace.inc"
#include "psx_gear.inc"
#include "psx_hosa.inc"
#include "psx_howl.inc"
#include "psx_crystal.inc"

int sonySequences(const std::vector<uint8_t>& d) {
  const size_t midi = sonyMidi(d);
  return midi ? int(std::min<uint32_t>(u32(d, midi + 12) + 1, 1024)) : 0;
}

std::shared_ptr<Ps2Score> sonyScore(const std::vector<uint8_t>& d, int index, const std::vector<uint8_t>& head, std::vector<uint8_t> body) {
  const size_t midi = sonyMidi(d);
  if (!midi || index < 0 || index >= sonySequences(d)) return nullptr;
  const uint32_t offset = u32(d, midi + 16 + size_t(index) * 4);
  if (offset == 0xFFFFFFFF || midi + offset + 8 > d.size()) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  if (!sonyBank(s, head, std::move(body))) return nullptr;
  const size_t block = midi + offset;
  s.division = std::max<int>(u16(d, block + 4), 1);
  size_t p = block + u32(d, block);
  s.echoKind = 5, s.echoDepth = 40;
  uint32_t tick = 0;
  int status = 0;
  bool together = false;
  int loopNumber = -1;
  std::map<int, int64_t> begins;
  Event tempo;
  tempo.kind = Event::Tempo, tempo.value = 120;
  s.events.push_back(tempo);
  const auto next = [&]() -> int { return p < d.size() ? d[p++] : 0; };
  // The last byte of an event says whether the next comes at the same moment.
  const auto last = [&] {
    const int v = next();
    together = v & 128;
    return v & 127;
  };
  size_t most = 1000000;
  while (p < d.size() && most-- > 0) {
    if (!together) {
      uint32_t v = 0;
      for (int i = 0; i < 5; ++i) {
        const int b = next();
        v = v << 7 | uint32_t(b & 127);
        if (!(b & 128)) break;
      }
      tick += v;
    }
    together = false;
    int b = next();
    if (b < 128) {
      if (b == 0 && u32(d, p) == 0) break;
      b = status, --p;
    } else if (b != 0xFF) {
      status = b;
    }
    Event e;
    e.tick = tick, e.channel = uint8_t(b & 15);
    const auto add = [&](Event::Kind kind, double value) { e.kind = kind, e.value = value, s.events.push_back(e); };
    const int kind = b & 0xF0;
    if (kind == 0x80) {
      e.kind = Event::Off, e.a = uint8_t(last());
      s.events.push_back(e);
    } else if (kind == 0x90) {
      e.a = uint8_t(next() & 127), e.b = uint8_t(last());
      e.kind = e.b > 0 ? Event::Note : Event::Off;
      s.events.push_back(e);
    } else if (kind == 0xB0) {
      const int control = next(), value = last();
      if (control == 7) add(Event::Volume, value);
      else if (control == 11) add(Event::Expression, value);
      else if (control == 10) add(Event::Pan, value);
      else if (control == 64) add(Event::Pedal, value);
      else if (control == 91) add(Event::Echo, value > 0);
      else if (control == 6) loopNumber = value, begins.emplace(value, tick);
      else if (control == 38 && value == 0 && s.loopEnd < 0) {
        const auto from = begins.find(loopNumber);
        if (from != begins.end() && tick > from->second) s.loopStart = from->second, s.loopEnd = tick;
      }
    } else if (kind == 0xC0) {
      add(Event::Program, last());
    } else if (kind == 0xD0) {
      last();
    } else if (kind == 0xE0) {
      const int low = next(), high = last();
      add(Event::Bend, ((low & 127) + high * 128 - 8192) / 8192.0);
    } else if (b == 0xFF) {
      if (next() != 0x51) break;
      next();
      const uint32_t high = uint32_t(next()), middle = uint32_t(next()), low = uint32_t(next());
      const uint32_t micro = high << 16 | middle << 8 | low;
      if (micro > 0) add(Event::Tempo, 60000000.0 / micro);
    } else {
      break;
    }
  }
  s.end = tick;
  if (s.loopEnd <= s.loopStart || s.loopStart < 0) s.loopStart = s.loopEnd = -1;
  s.finish();
  return score;
}

// ---------------------------------------------------------------------------------------------------------------------
// The sound chip.

namespace {

// How loud a voice is from its start to its end, worked out the way the chip does it.
struct Envelope {
  enum Phase : uint8_t { Attack, Decay, Sustain, Release, Over } phase = Attack;
  int level = 0, wait = 0;
  uint16_t one = 0, two = 0;
  float fall = 0, left = 0;  // (GameCube: straight down, so much a step)

  void step(int shift, int by, bool down, bool curved) {
    int every = 1 << std::max(0, shift - 11);
    int change = by * (1 << std::max(0, 11 - shift));
    if (curved && !down && level > 0x6000) every *= 4;
    if (curved && down) change = change * level >> 15;
    if (++wait < every) return;
    wait = 0;
    level = std::clamp(level + change, 0, 0x7FFF);
  }
  int next() {
    switch (phase) {
      case Attack:
        step(one >> 10 & 31, 7 - (one >> 8 & 3), false, one & 0x8000);
        if (level >= 0x7FFF) phase = Decay, wait = 0;
        break;
      case Decay:
        step(one >> 4 & 15, -8, true, true);
        if (level <= ((one & 15) + 1) * 0x800) phase = Sustain, wait = 0;
        break;
      case Sustain: {
        const bool down = two & 0x4000;
        const int by = two >> 6 & 3;
        step(two >> 8 & 31, down ? -8 + by : 7 - by, down, two & 0x8000);
        break;
      }
      case Release:
        if (fall > 0) {
          left -= fall, level = std::max(0, int(left));
          if (level <= 0) phase = Over;
          break;
        }
        step(two & 31, -8, true, two & 0x20);
        if (level <= 0) phase = Over;
        break;
      case Over: return 0;
    }
    return level;
  }
  void let() {
    if (phase != Over && phase != Release) phase = Release, wait = 0, left = float(level);
  }
};

// The chip's echo, at half its speed: sound runs round a line of memory through walls, combs and passes.
struct Echo {
  struct Shape { uint16_t v[32]; };
  static const Shape* shapeOf(int kind) {
    static const Shape kShapes[6] = {
        {{0x007D, 0x005B, 0x6D80, 0x54B8, 0xBED0, 0x0000, 0x0000, 0xBA80, 0x5800, 0x5300, 0x04D6, 0x0333, 0x03F0, 0x0227, 0x0374, 0x01EF, 0x0334, 0x01B5, 0, 0, 0, 0, 0, 0, 0, 0, 0x01B4, 0x0136, 0x00B8, 0x005C, 0x8000, 0x8000}},
        {{0x0033, 0x0025, 0x70F0, 0x4FA8, 0xBCE0, 0x4410, 0xC0F0, 0x9C00, 0x5280, 0x4EC0, 0x03E4, 0x031B, 0x03A4, 0x02AF, 0x0372, 0x0266, 0x031C, 0x025D, 0x025C, 0x018E, 0x022F, 0x0135, 0x01D2, 0x00B7, 0x018F, 0x00B5, 0x00B4, 0x0080, 0x004C, 0x0026, 0x8000, 0x8000}},
        {{0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0, 0x5280, 0x4EC0, 0x0904, 0x076B, 0x0824, 0x065F, 0x07A2, 0x0616, 0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305, 0x0462, 0x02B7, 0x042F, 0x0265, 0x0264, 0x01B2, 0x0100, 0x0080, 0x8000, 0x8000}},
        {{0x00E3, 0x00A9, 0x6F60, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xA680, 0x5680, 0x52C0, 0x0DFB, 0x0B58, 0x0D09, 0x0A3C, 0x0BD9, 0x0973, 0x0B59, 0x08DA, 0x08D9, 0x05E9, 0x07EC, 0x04B0, 0x06EF, 0x03D2, 0x05EA, 0x031D, 0x031C, 0x0238, 0x0154, 0x00AA, 0x8000, 0x8000}},
        {{0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000, 0x6000, 0x5C00, 0x15BA, 0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1, 0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1, 0x0A00, 0x06CD, 0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000}},
        {{0x033D, 0x0231, 0x7E00, 0x5000, 0xB400, 0xB000, 0x4C00, 0xB000, 0x6000, 0x5400, 0x1ED6, 0x1A31, 0x1D14, 0x183B, 0x1BC2, 0x16B2, 0x1A32, 0x15EF, 0x15EE, 0x1055, 0x1334, 0x0F2D, 0x11F6, 0x0C5D, 0x1056, 0x0AE1, 0x0AE0, 0x07A2, 0x0464, 0x0232, 0x8000, 0x8000}}};
    return kind >= 1 && kind <= 6 ? &kShapes[kind - 1] : nullptr;
  }
  const Shape* shape = nullptr;
  std::vector<float> line;
  size_t at = 0;
  float gather[2] = {}, old[2] = {}, now[2] = {};
  bool half = false;

  void set(int kind) {
    static constexpr int kSize[6] = {0x26C0, 0x1F40, 0x4840, 0x6FE0, 0xADE0, 0xF6C0};
    shape = shapeOf(kind);
    line.assign(shape ? size_t(kSize[kind - 1] / 2) : 0, 0.f);
    at = 0, half = false;
    for (int c = 0; c < 2; ++c) gather[c] = old[c] = now[c] = 0;
  }
  float& cell(int units, int off = 0) {
    const int64_t size = int64_t(line.size());
    const int64_t w = (int64_t(at) + int64_t(units) * 4 + off) % size;
    return line[size_t(w < 0 ? w + size : w)];
  }
  void tick(const float* in, float* out) {
    const uint16_t* v = shape->v;
    const auto g = [&](int i) { return int16_t(v[i]) / 32768.f; };
    const auto keep = [](float x) { return std::fabs(x) < 1e-15f ? 0.f : std::clamp(x, -1.f, 1.f); };
    const float iir = g(2), wall = g(7);
    const float l = in[0] * g(30), r = in[1] * g(31);
    const auto wallTo = [&](int to, int from, float x) {
      const float before = cell(to, -1);
      cell(to) = keep((x + cell(from) * wall - before) * iir + before);
    };
    wallTo(v[10], v[16], l), wallTo(v[11], v[17], r), wallTo(v[18], v[25], l), wallTo(v[19], v[24], r);
    for (int c = 0; c < 2; ++c) {
      float o = g(3) * cell(v[12 + c]) + g(4) * cell(v[14 + c]) + g(5) * cell(v[20 + c]) + g(6) * cell(v[22 + c]);
      for (int pass = 0; pass < 2; ++pass) {
        const int where = v[26 + pass * 2 + c], back = v[pass];
        const float k = g(8 + pass), before = cell(where - back);
        o -= k * before;
        cell(where) = keep(o);
        o = o * k + before;
      }
      out[c] = o;
    }
    if (++at >= line.size()) at = 0;
  }
  void run(float left, float right, float& outLeft, float& outRight) {
    outLeft = outRight = 0;
    if (!shape) return;
    if (!half) {
      gather[0] = left, gather[1] = right;
      outLeft = (old[0] + now[0]) / 2, outRight = (old[1] + now[1]) / 2;
    } else {
      const float in[2] = {(gather[0] + left) / 2, (gather[1] + right) / 2};
      outLeft = now[0], outRight = now[1];
      old[0] = now[0], old[1] = now[1];
      tick(in, now);
    }
    half = !half;
  }
};

const std::array<std::array<float, 4>, 256>& between() {
  static const auto table = [] {
    std::array<std::array<float, 4>, 256> t{};
    for (size_t i = 0; i < 256; ++i) {
      const float x = float(i) / 256.f;
      t[i] = {((-0.5f * x + 1) * x - 0.5f) * x, (1.5f * x - 2.5f) * x * x + 1, ((-1.5f * x + 2) * x + 0.5f) * x, (0.5f * x - 0.5f) * x * x};
    }
    return t;
  }();
  return table;
}

// The PlayStation's own way between two samples: a soft bell over four of them, which takes the edge off high sounds.
// (Worked out by formula, as is done for the Super Nintendo's sound chip, by the same maker.)
const std::array<std::array<float, 4>, 256>& bell() {
  static const auto table = [] {
    std::array<double, 1024> half{};
    for (int n = 0; n < 1024; ++n) {
      const double k = (0.5 + n) / 2, pi = 3.14159265358979;
      const double s = std::sin(pi * k * 1.280 / 1024), t = (std::cos(pi * k * 2 / 1023) - 1) * 0.5, u = (std::cos(pi * k * 4 / 1023) - 1) * 0.08;
      half[size_t(1023 - n)] = s * (t + u + 1) / k;
    }
    std::array<std::array<float, 4>, 256> t{};
    for (size_t i = 0; i < 256; ++i) {
      // (half[1023]: the middle of the bell; 512 steps to a sample.)
      const double a = half[511 - i * 2], b = half[1023 - i * 2], c = half[512 + i * 2], d = half[i * 2], sum = a + b + c + d;
      t[i] = {float(a / sum), float(b / sum), float(c / sum), float(d / sum)};
    }
    return t;
  }();
  return table;
}

// The whole mix, a little quieter than the console's so that loud moments fit; the very loudest are rounded off.
int16_t rounded(double x) {
  x *= 0.65;
  const double size = std::fabs(x);
  if (size > 0.8) x = std::copysign(0.8 + 0.2 * std::tanh((size - 0.8) / 0.2), x);
  return int16_t(std::clamp(x * 32767, -32768.0, 32767.0));
}

// The shapes by which Square's driver lets a pitch waver, a step at a time (-1 to 1). The even ones grow to their full
// size over four waves, the odd ones have it at once.
double sway(int shape, int64_t step) {
  struct Kind { int length; char form; };  // q: a square both ways, u and d: one way, s: a sine, t: a triangle
  static constexpr Kind kKinds[8] = {{2, 'q'}, {2, 'u'}, {2, 'd'}, {39, 's'}, {16, 't'}, {20, 's'}, {1, 'n'}, {10, 's'}};
  const Kind& kind = kKinds[shape >> 1 & 7];
  const double size = shape & 1 || kind.form == 'n' ? 1 : std::min<int64_t>(step / kind.length + 1, 4) / 4.0;
  const int at = int(step % kind.length);
  switch (kind.form) {
    case 'q': return at ? -size : size;
    case 'u': return at ? 0 : size;
    case 'd': return at ? 0 : -size;
    case 's': return size * std::sin(6.283185307 * at / kind.length);
    case 't': return size * (at <= 4 ? at / 4.0 : at <= 12 ? 2 - at / 4.0 : at / 4.0 - 4);
    default: return double(uint32_t(step * 2654435761u) >> 16 & 0xFFFF) / 32768.0 - 1;
  }
}

// A value that may take its time to change.
struct Slide {
  double value = 0, target = 0, by = 0;
  void set(double v, double frames) {
    target = v;
    if (frames <= 1) value = v, by = 0;
    else by = (v - value) / frames;
  }
  void move(double frames) {
    if (by == 0) return;
    value += by * frames;
    if ((by > 0) == (value >= target)) value = target, by = 0;
  }
};

struct Wobbling : Wobble {
  int count = 1, waiting = 0, grown = 0x400;
  int32_t phase = 0, slope = 0;
  bool turned = false, begun = false;
  uint32_t chance = 0x12345678;

  void anew() { count = 1, phase = 0, turned = begun = false, waiting = delay, grown = period; }
  int random() {
    chance ^= chance << 17, chance ^= chance >> 15;
    return int(chance & 0x7FFF);
  }
  int32_t next() {
    const auto turn = [&] { const int32_t to = turned ? -step : step; turned = !turned; return to; };
    const auto on = [&](int32_t by) { phase = int32_t(uint32_t(phase) + uint32_t(by)); };
    switch (shape) {
      case 0: if (--count <= 0) count = rate, phase = phase ? 0 : step; break;
      case 1: if (--count <= 0) count = rate, phase = turn(); break;
      case 2: if (--count <= 0) count = rate, slope = turn(); on(slope); break;
      case 3: if (--count <= 0) count = begun ? rate * 2 : rate, begun = true, slope = turn(); on(slope); break;
      case 4: case 5: if (--count <= 0) count = rate, phase = 0; else on(step); break;
      case 6: if (--count <= 0) count = rate, phase = (step >> 15) * random(); break;
      case 7: if (--count <= 0) count = rate, phase = int32_t(int64_t(step >> 14) * random() - step); break;
      default: flags &= 0xFE; return 0;
    }
    return phase;
  }
};

struct Channel {
  int program = 0;
  Slide volume{127, 127, 0}, expression{127, 127, 0}, pan{64, 64, 0};
  double bend = 0, bendRange = 2, fine = 0;
  int attack = -1, sustain = -1;
  bool echo = false, pedal = false;
  // (Square's PlayStation 1 songs)
  std::array<int, 8> shape{-1, -1, -1, -1, -1, -1, -1, -1};
  Slide glide, lean, depth;
  int every = 0, wait = 0, wave = 0;  // the wavering pitch: how long each step is, how long until it begins, its shape
  bool deep = false;
  double since = 0;                   // (seconds since the note began)
  bool noise = false;
  // (its other driver)
  uint16_t one = 0, two = 0;
  std::array<Wobbling, 4> wobbles;
  double wavered[3] = {};
};

struct Voice {
  const Tone* tone = nullptr;
  const Wave* wave = nullptr;
  int channel = 0, key = 0;
  float strength = 1;
  double position = 0;
  Envelope envelope;
  bool held = true, waiting = false;  // the key is down; or only the pedal keeps it
  float gain[2] = {};
  bool fresh = true;
  double moved = 0;  // of the envelope's next step
  float level = 0;
  // (tri-Ace's songs: its place, and the wavering it began with, in counts of the song)
  double side = 64, ticks = 0;
  int wait = 0, deep = 0, step = 0;
};

} // namespace

namespace { double gearPan(double at); }  // (psx_gear.inc)

struct Ps2Player::State {
  std::shared_ptr<Ps2Score> score;
  std::vector<Channel> channels, kept;
  std::vector<Voice> voices;
  size_t next = 0, loopFrom = 0;
  int64_t tick = 0, produced = 0;
  double toNext = 0, perTick = 0, keptTempo = 0;
  Echo echo;
  float depth = 0.3f;
  bool ended = false, measuring = false;
  int64_t stopAt = -1, fadeFrom = -1, fadeSamples = 0, lastSound = 0;
  int64_t startSample = -1, endSample = -1;
  int found = 0, missing = 0;
  double beats = 0;  // (x: of the driver's clock)

  void start() {
    channels.assign(size_t(score->channels), Channel{});
    if (score->nine) for (Channel& c : channels) c.pan = {0, 0, 0};
    else if (score->law == 'a') for (Channel& c : channels) c.volume = {127, 127, 0}, c.expression = {127, 127, 0}, c.pan = {64, 64, 0};
    else if (!score->parabola && !score->law) for (Channel& c : channels) c.volume = {100, 100, 0}, c.echo = true;
    kept.clear(), voices.clear();
    next = loopFrom = 0, tick = 0, produced = 0, toNext = 0, ended = false, lastSound = 0, beats = 0;
    setTempo(120);
    echo.set(score->echoKind);
    depth = float(score->echoDepth) / 127.f;
  }
  // (Never more than one step a sample, whatever a damaged song says.)
  void setTempo(double beats) { perTick = std::max(1.0, 60.0 * kRate / std::max(beats, 1.0) / score->division); }

  void note(const Event& e) {
    Channel& c = channels[e.channel];
    const auto* tones = score->instrument(c.program);
    bool any = false;
    if (tones) {
      for (const Tone& t : *tones) {
        if (e.a < t.keyLow || e.a > t.keyHigh || e.b < t.strengthLow || e.b > t.strengthHigh) continue;
        any = true;
        if (measuring) break;
        Voice v;
        v.tone = &t;
        v.wave = &score->wave(t.sound);
        if (v.wave->pcm.empty()) continue;
        v.channel = e.channel, v.key = e.a;
        v.strength = (e.b < score->ramp.size() ? float(score->ramp[e.b]) : float(e.b)) * 2 / 256.f * t.volume;
        v.envelope.one = t.adsr1, v.envelope.two = t.adsr2;
        if (t.release > 0) v.envelope.fall = float(32767 / (t.release * score->chip));
        if (score->law == 'a' || score->law == 'h' || score->law == 'm' || score->law == 'o') {
          // What the track says of attack, decay, the level held, how it goes on and how it ends.
          const auto& s = c.shape;
          uint16_t &one = v.envelope.one, &two = v.envelope.two;
          if (s[0] >= 0) one = uint16_t((one & 0x80FF) | (s[0] & 127) << 8);
          if (s[1] >= 0) one = uint16_t((one & 0xFF0F) | (s[1] & 15) << 4);
          if (s[2] >= 0) one = uint16_t((one & 0xFFF0) | (s[2] & 15));
          if (s[3] >= 0) two = uint16_t((two & 0xE03F) | (s[3] & 127) << 6);
          if (s[4] >= 0) two = uint16_t((two & 0xFFE0) | (s[4] & 31));
          if (s[5] >= 0) one = uint16_t((one & 0x7FFF) | ((s[5] >> 2) & 1) << 15);
          if (s[6] >= 0) two = uint16_t((two & 0x3FFF) | ((s[6] >> 1) & 3) << 14);
          if (s[7] >= 0) two = uint16_t((two & 0xFFDF) | ((s[7] >> 2) & 1) << 5);
        }
        if (score->law == 'x' || score->law == 'y') v.envelope.one = c.one, v.envelope.two = c.two;
        if (score->law == 'y') v.side = c.pan.value, v.wait = c.wait, v.deep = c.depth.target > 0 ? c.wave : 0, v.step = c.every;
        if (c.attack >= 0) v.envelope.one = uint16_t((t.adsr1 & 0x80FF) | c.attack << 8);
        if (c.sustain >= 0) v.envelope.two = uint16_t((t.adsr2 & 0xE03F) | c.sustain << 6);
        if (voices.size() >= 96) voices.erase(voices.begin());
        voices.push_back(v);
      }
    }
    if (measuring) ++(any ? found : missing);
  }

  void let(int channel, int key) {
    for (Voice& v : voices) {
      if (v.channel != channel || v.key != key || !v.held) continue;
      v.held = false;
      if (channels[size_t(channel)].pedal) v.waiting = true;
      else v.envelope.let();
    }
  }

  // Another key for the track's one voice, with or without a new start.
  void begun(Channel& c) {
    c.lean = {}, c.glide = {};
    for (Wobbling& w : c.wobbles) if ((w.flags & 3) == 3) w.anew();
  }
  // Once for each count of the driver's clock.
  void beat() {
    for (Channel& c : channels) {
      c.wavered[0] = c.wavered[1] = c.wavered[2] = 0;
      for (Wobbling& w : c.wobbles) {
        if (!(w.flags & 1)) continue;
        if (w.waiting > 0) { --w.waiting; continue; }
        int32_t v = w.next();
        if (w.grown < 0x400) v = (v >> 10) * w.grown, w.grown += w.period;
        if (w.target < 3) c.wavered[w.target] += v >> 16;
      }
    }
  }

  void run(const Event& e) {
    if (e.channel >= channels.size()) return;
    Channel& c = channels[e.channel];
    const double over = e.over * perTick;
    if (score->law == 'x') {
      // (A track is one voice, and an order may reach it while it sounds.)
      switch (e.kind) {
        case Event::Note:
          std::erase_if(voices, [&](const Voice& v) { return v.channel == e.channel; });
          begun(c), note(e), lastSound = produced;
          return;
        case Event::Tie:
          for (Voice& v : voices) if (v.channel == e.channel) v.key = e.a;
          begun(c), lastSound = produced;
          return;
        case Event::Off:
          for (Voice& v : voices) if (v.channel == e.channel) v.held = false, v.envelope.let();
          return;
        case Event::Lean: c.lean.set(c.lean.value + e.value, over); return;
        case Event::Registers:
          c.one = uint16_t(uint32_t(e.value) & 0xFFFF), c.two = uint16_t(uint32_t(e.value) >> 16);
          for (Voice& v : voices) if (v.channel == e.channel) v.envelope.one = c.one, v.envelope.two = c.two;
          return;
        case Event::Waver:
          if (size_t(e.value) < score->wobbles.size()) {
            Wobbling& w = c.wobbles[e.a & 3];
            static_cast<Wobble&>(w) = score->wobbles[size_t(e.value)];
            if (e.b & 1) w.anew();
            if (e.b & 2) w.grown = w.period;
          }
          return;
        default: break;
      }
    }
    if (score->law == 'y' && e.kind == Event::Registers) {
      c.one = uint16_t(uint32_t(e.value) & 0xFFFF), c.two = uint16_t(uint32_t(e.value) >> 16);
      for (Voice& v : voices) if (v.channel == e.channel && v.held) v.envelope.one = c.one, v.envelope.two = c.two;
      return;
    }
    switch (e.kind) {
      case Event::Note:
        if (score->law == 'a' || score->law == 'm') {
          // (A track is one voice: a new note cuts the one before. A slide begins with the note it was written before.)
          for (size_t i = 0; i < voices.size();) if (voices[i].channel == e.channel) voices.erase(voices.begin() + std::ptrdiff_t(i)); else ++i;
          c.lean = {}, c.since = 0;
        }
        if (score->law == 'd') c.since = 0;
        note(e);
        lastSound = produced;
        break;
      case Event::Tie: {
        bool any = false;
        for (Voice& v : voices) if (v.channel == e.channel && v.held) v.key = e.a, any = true;
        c.lean = {};
        if (!any) note(e);
        lastSound = produced;
        break;
      }
      case Event::Glide: c.glide.value = e.value, c.glide.set(0, over); break;
      case Event::Lean: c.lean.set(c.lean.target + e.value, over); break;
      case Event::Shape:
        if (e.b == 255) c.shape.fill(-1);
        else if (e.b < 8) c.shape[e.b] = int(e.value);
        break;
      case Event::Sway: c.every = int(e.value), c.wait = e.a, c.wave = e.b, c.since = 0; break;
      case Event::SwayDepth:
        if (e.b == 1) c.every = 0;
        else c.deep = int(e.value) & 128, c.depth.set(int(e.value) & 127, over);
        break;
      case Event::Noise: c.noise = e.value > 0; break;
      case Event::Off: let(e.channel, e.a); lastSound = produced; break;
      case Event::Program: c.program = int(e.value); break;
      case Event::Volume: c.volume.set(e.value, over); break;
      case Event::Expression: c.expression.set(e.value, over); break;
      case Event::Pan: c.pan.set(e.value, over); break;
      case Event::Bend: c.bend = e.value; break;
      case Event::BendRange: c.bendRange = e.value; break;
      case Event::Fine: c.fine = e.value; break;
      case Event::Attack: c.attack = int(e.value); break;
      case Event::Sustain: c.sustain = int(e.value); break;
      case Event::Echo: c.echo = e.value > 0; break;
      case Event::Depth: depth = float(e.value) / 127.f; break;
      case Event::Pedal:
        c.pedal = e.value >= 1;
        if (!c.pedal)
          for (Voice& v : voices) if (v.channel == e.channel && v.waiting) v.waiting = false, v.envelope.let();
        break;
      case Event::Tempo: setTempo(e.value); break;
    }
  }

  // Everything that happens at this moment; then how long it is to the next.
  void events() {
    const auto& list = score->events;
    if (score->loopStart >= 0 && kept.empty() && tick >= score->loopStart) {
      kept = channels, keptTempo = perTick, loopFrom = next, startSample = produced;
    }
    while (next < list.size() && int64_t(list[next].tick) <= tick) run(list[next++]);
    if (score->loopEnd >= 0 && tick >= score->loopEnd) {
      if (measuring) {
        endSample = produced, ended = true;
        return;
      }
      tick = score->loopStart, next = loopFrom, channels = kept, perTick = keptTempo;
      while (next < list.size() && int64_t(list[next].tick) <= tick) run(list[next++]);
    }
    int64_t to = next < list.size() ? int64_t(list[next].tick) : INT64_MAX;
    if (score->loopStart > tick && kept.empty()) to = std::min(to, score->loopStart);
    if (score->loopEnd > tick) to = std::min(to, score->loopEnd);
    if (to == INT64_MAX) {
      ended = true;
      return;
    }
    toNext += double(to - tick) * perTick;
    tick = to;
  }

  static void place(bool parabola, double pan, double& l, double& r) {
    if (parabola) {
      const double u = std::clamp((pan - 1) / 126.0, 0.0, 1.0);
      l = 1 - u * u, r = 1 - (1 - u) * (1 - u);
    } else {
      const double u = std::clamp(pan / 127.0, 0.0, 1.0) * 1.5707963;
      l = std::cos(u), r = std::sin(u);
    }
  }

  void mix(float* out, float* wet, int frames) {
    const auto& table = score->law ? bell() : between();
    const double chip = score->chip / kRate;
    for (Channel& c : channels) c.volume.move(frames), c.expression.move(frames), c.pan.move(frames);
    if (score->law == 'd') for (Channel& c : channels) c.since += frames / double(kRate);
    if (score->law == 'x') {
      for (Channel& c : channels) c.glide.move(frames), c.lean.move(frames);
      for (beats += frames * 240.0 / kRate; beats >= 1; beats -= 1) beat();
    }
    if (score->law == 'a' || score->law == 'h' || score->law == 'm' || score->law == 'o') for (Channel& c : channels) c.glide.move(frames), c.lean.move(frames), c.depth.move(frames), c.since += frames / double(kRate);
    for (size_t n = 0; n < voices.size();) {
      Voice& v = voices[n];
      const Channel& c = channels[size_t(v.channel)];
      const Tone& t = *v.tone;
      const double range = c.bend >= 0 ? (t.bendUp >= 0 ? t.bendUp : c.bendRange) : (t.bendDown >= 0 ? t.bendDown : c.bendRange);
      double key = v.key + c.fine + c.bend * range - t.root;
      if (score->law == 'a' || score->law == 'h' || score->law == 'm' || score->law == 'o') key += c.glide.value + c.lean.value;
      if (score->law == 'x') key += c.glide.value + c.lean.value + c.wavered[0] / 256;
      if (score->law == 'y' && v.deep) {
        // (A sine in 64 steps, so many of them at each count, that grows until it is as deep as it was told.)
        const double k = std::floor(v.ticks) - v.wait + 1;
        if (k > 0) key += std::sin(6.283185307 * std::fmod(k * v.step, 64.0) / 64) * std::min(double(v.deep), k * (1 + (v.deep >> 5))) / 128;
        v.ticks += frames / perTick;
      }
      // (Its vibrato: from one wave a second to thirty, up to a key either way.)
      if (score->law == 'd' && t.sways && c.depth.value > 0) key += c.depth.value / 128 * std::sin(6.283185307 * c.since * 60 / (60 - 58 * c.every / 127.0));
      if (score->law == 'm' && c.every > 0 && c.depth.value > 0 && c.since > c.wait / 50.0) key += c.depth.value * std::sin(6.283185307 * c.every / 1000.0 * (c.since - c.wait / 50.0));
      if (score->law == 'h' && c.every > 0 && c.depth.value > 0) {
        // (A triangle, a step for each picture.)
        const double at = std::fmod(c.since * 60 / c.every, 1.0);
        key += c.depth.value * (at < 0.25 ? at * 4 : at < 0.75 ? 2 - at * 4 : at * 4 - 4);
      }
      double speed = std::exp2(key / 12.0);
      if (score->law == 'a' && c.every > 0 && c.depth.value > 0) {
        // (A step for each count of the driver's clock; how far was measured against recordings of the driver itself:
        // Final Fantasy VII's lead wavers 6.3 times a second, by 15 hundredths of a key at depth 30.)
        const double steps = (c.since * score->clock - c.wait) / c.every;
        if (steps >= 0) speed *= 1 + 0.8 * c.depth.value / 128 * (c.deep ? 1 : 15 / 256.0) * sway(c.wave, int64_t(steps));
      }
      speed = std::min(4.0, speed);
      double l, r;
      const double at = t.placed ? t.pan : c.pan.value + t.pan - 64;
      if (score->circle) {
        const double u = std::clamp(at / 128.0, 0.0, 1.0) * 1.5707963;
        l = std::cos(u), r = std::sin(u);
      } else {
        place(score->parabola, at, l, r);
      }
      const double strength = v.strength * c.volume.value * 2 / 256 * c.expression.value * 2 / 256 * score->volume;
      float to[2] = {float(strength * l), float(strength * r)};
      if (score->nine) {
        double side = std::fmod(c.pan.value + t.pan + 720 + 90, 360.0);
        const bool behind = side >= 180;
        side = (behind ? side - 180 : side) / 180 * 1.5707963;
        const double x = v.strength * (128 / 127.0) * c.volume.value / 127 * score->volume, ahead = std::cos(side), aside = std::sin(side);
        to[0] = float(x * x * (behind ? aside * aside : ahead * ahead)), to[1] = float(x * x * (behind ? ahead * ahead : aside * aside));
      }
      if (score->law == 'a') {
        const double x = (t.volume * c.volume.value / 127) * (t.alone ? 1 : c.expression.value / 127) * score->volume;
        const double u = (t.placed ? t.pan : c.pan.value) / 127.0 * 1.5707963;
        to[0] = float(x * std::cos(u)), to[1] = float(x * std::sin(u));
      }
      if (score->law == 'm') {
        // The note's loudness by the track's, less what the sound is softer by; then a table for either side.
        const double x = std::max(0.0, v.strength * 128 * c.volume.value / 256 - t.pan) / 16383 * score->volume;
        to[0] = float(x * gearPan(40 - c.pan.value)), to[1] = float(x * gearPan(c.pan.value));
      }
      if (score->law == 'h') {
        // All that is loud multiplied, then squared; the places multiplied too, a quarter of a circle from left to right.
        const double x = v.strength * (128 / 127.0) * c.volume.value / 127 * c.expression.value / 127 * score->volume;
        const double u = std::min(127.0, std::min(127.0, c.pan.value * t.panAlso / 64.0) * t.pan / 64.0) / 127 * 1.5707963;
        to[0] = float(x * x * std::cos(u)), to[1] = float(x * x * std::sin(u));
      }
      if (score->law == 's') {
        // Each place takes from the side it is away from; what is left of a side counts squared.
        double x = v.strength * (128 / 127.0) * c.volume.value / 127 * c.expression.value / 127 * score->volume, side[2] = {x, x};
        for (const double pan : {double(t.pan), double(t.panAlso), c.pan.value}) {
          if (pan < 64) side[1] *= pan / 64;
          else side[0] *= std::min(1.0, (127 - pan) / 63);
        }
        to[0] = float(side[0] * side[0]), to[1] = float(side[1] * side[1]);
      }
      if (score->law == 'x') {
        // The note's strength by the track's loudness; from the middle on one side falls to nothing, the other rises a little.
        const double loud = std::clamp(c.volume.value * 256 * (1 - c.wavered[1] / 32768), 0.0, 32767.0);
        const double x = c.expression.value * 256 * loud / 32768 * (0x7F00 / 65536.0) / 16384 * score->volume;
        const double at = std::clamp(c.pan.value * 256 + c.wavered[2], 0.0, 32512.0), in = (at < 0x4000 ? at : 0x8000 - at) / 0x4000;
        const double less = in * 0x5A00 / 32768, more = (0x7F00 - in * 0x2500) / 32768;
        to[0] = float(x * (at < 0x4000 ? more : less)), to[1] = float(x * (at < 0x4000 ? less : more));
      }
      if (score->law == 'y') {
        // Everything multiplied; what one side gets the other loses. A side can be turned upside down.
        const double x = v.strength * (c.volume.value * c.expression.value * (16129 / 2097152.0) * (2048383 / 2097152.0)) * score->volume;
        to[0] = float(x * (127 - v.side) * (c.shape[0] > 0 && c.shape[0] & 1 ? -1 : 1)), to[1] = float(x * v.side * (c.shape[0] > 0 && c.shape[0] & 2 ? -1 : 1));
      }
      if (score->law == 'o') {
        // Multiplied; what one side gets the other loses.
        const double x = v.strength * (128 / 127.0) * c.volume.value / 127 * c.expression.value / 127 * score->volume;
        const double at = std::clamp(t.placed ? double(t.pan) : c.pan.value, 0.0, 127.0) / 127;
        to[0] = float(x * (1 - at)), to[1] = float(x * at);
      }
      if (score->law == 'd') {
        // Multiplied, not squared; the three places added up, each side whole from the middle on.
        const double x = v.strength * c.volume.value / 128 * score->volume;
        const auto both = [](double a, double b) { return std::clamp(a + b - 60, 0.0, 127.0); };
        const double at = both(c.pan.value, both(t.panAlso, t.pan));
        to[0] = float(x * std::min(1.0, (127 - at) / 64)), to[1] = float(x * std::min(1.0, at / 64));
      }
      if (v.fresh) v.gain[0] = to[0], v.gain[1] = to[1], v.fresh = false;
      const float step[2] = {(to[0] - v.gain[0]) / float(frames), (to[1] - v.gain[1]) / float(frames)};
      const int echoes = c.echo ? 2 : t.echo;
      const std::vector<float>& pcm = v.wave->pcm;
      const size_t size = pcm.size(), from = v.wave->loops ? std::min(v.wave->loopStart, size - 1) : 0;
      bool over = false;
      const auto value = [&](size_t at) { return at < size ? pcm[at] : v.wave->loops ? pcm[from + (at - size) % (size - from)] : 0.f; };
      for (int i = 0; i < frames; ++i) {
        const size_t p = size_t(v.position);
        const auto& k = table[size_t((v.position - double(p)) * 256.0)];
        for (v.moved += chip; v.moved >= 1; v.moved -= 1) v.level = float(v.envelope.next()) / 32767.f;
        const float level = v.level;
        const float s = ((p ? pcm[p - 1] : 0.f) * k[0] + pcm[p] * k[1] + value(p + 1) * k[2] + value(p + 2) * k[3]) * level;
        v.gain[0] += step[0], v.gain[1] += step[1];
        if (echoes != 1) out[i * 2] += s * v.gain[0], out[i * 2 + 1] += s * v.gain[1];
        if (echoes != 0) wet[i * 2] += s * v.gain[0], wet[i * 2 + 1] += s * v.gain[1];
        v.position += speed;
        if (v.position >= double(size)) {
          if (!v.wave->loops) { over = true; break; }
          v.position = double(from) + std::fmod(v.position - double(size), double(size - from));
        }
        if (v.envelope.phase == Envelope::Over) { over = true; break; }
      }
      if (over) {
        if (n + 1 < voices.size()) voices[n] = voices.back();
        voices.pop_back();
      } else {
        ++n;
      }
    }
  }
};

Ps2Player::Ps2Player(std::shared_ptr<Ps2Score> score, int loops, double fadeSeconds) : state_(std::make_unique<State>()) {
  State& s = *state_;
  if (!score || score->events.empty()) return;
  s.score = std::move(score);
  s.start();
  if (loops <= 0) return;
  int64_t length = 0, loopStart = 0, loopEnd = 0;
  Ps2Player(s.score, 0, 0).measure(length, loopStart, loopEnd);
  // The sounds of every instrument the song calls for, made ready now so that playing never waits for them.
  std::vector<bool> used(s.score->instruments.size());
  if (!used.empty()) used[0] = true;
  for (const Event& e : s.score->events) if (e.kind == Event::Program && size_t(e.value) < used.size()) used[size_t(e.value)] = true;
  for (size_t i = 0; i < used.size(); ++i) if (used[i]) for (const Tone& t : s.score->instruments[i]) s.score->wave(t.sound);
  if (loopEnd > loopStart && loopStart >= 0) {
    s.fadeSamples = int64_t(fadeSeconds * kRate);
    s.fadeFrom = loopEnd + (loopEnd - loopStart) * (loops - 1);
    s.stopAt = s.fadeFrom + s.fadeSamples;
  } else {
    s.stopAt = std::max<int64_t>(length, 1);
  }
}

Ps2Player::~Ps2Player() = default;
bool Ps2Player::ok() const { return state_->score != nullptr; }
int64_t Ps2Player::position() const { return state_->produced; }
void Ps2Player::notes(int& found, int& missing) const { found = state_->found, missing = state_->missing; }

void Ps2Player::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) {
  State& s = *state_;
  length = loopStart = loopEnd = -1;
  if (!ok()) return;
  s.measuring = true;
  const int64_t limit = int64_t(30 * 60) * kRate;
  double exact = 0;
  while (!s.ended && s.produced < limit) {
    s.events();
    exact += s.toNext, s.toNext = 0;
    s.produced = int64_t(exact);
  }
  if (s.endSample > s.startSample && s.startSample >= 0) loopStart = s.startSample, loopEnd = length = s.endSample;
  else length = std::min(limit, s.lastSound + 2 * kRate);  // (two seconds for the echo to die away)
}

int Ps2Player::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!ok()) return 0;
  int written = 0;
  while (written < frames) {
    if (s.stopAt >= 0 && s.produced >= s.stopAt) break;
    while (!s.ended && s.toNext <= 0) s.events();
    int n = std::min(frames - written, 64);
    if (!s.ended) n = int(std::min(double(n), std::ceil(s.toNext)));
    if (s.stopAt >= 0) n = int(std::min<int64_t>(n, s.stopAt - s.produced));
    float out[128] = {}, wet[128] = {};
    s.mix(out, wet, n);
    for (int i = 0; i < n; ++i) {
      float l, r;
      s.echo.run(wet[i * 2], wet[i * 2 + 1], l, r);
      double gain = 1;
      if (s.fadeFrom >= 0 && s.produced + i > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced + i - s.fadeFrom) / double(s.fadeSamples));
      stereo[(written + i) * 2] = rounded((out[i * 2] + l * s.depth) * gain);
      stereo[(written + i) * 2 + 1] = rounded((out[i * 2 + 1] + r * s.depth) * gain);
    }
    s.toNext -= n;
    s.produced += n;
    written += n;
  }
  return written;
}

void Ps2Player::seek(int64_t sample) {
  State& s = *state_;
  if (!ok()) return;
  if (s.stopAt >= 0) sample = std::min(sample, s.stopAt);
  if (sample < s.produced) s.start();
  // Most of the way only the notes are followed; the last two seconds are played so that what still sounds is there.
  const int64_t quiet = sample - 2 * int64_t(kRate);
  while (s.produced < sample) {
    while (!s.ended && s.toNext <= 0) s.events();
    const bool silent = s.produced < quiet;
    int64_t n = std::min<int64_t>(sample - s.produced, silent ? 1 << 20 : 64);
    if (!s.ended) n = std::min<int64_t>(n, int64_t(std::ceil(s.toNext)));
    if (silent) {
      n = std::min(n, quiet - s.produced);
      s.voices.clear();
      for (Channel& c : s.channels) c.volume.move(double(n)), c.expression.move(double(n)), c.pan.move(double(n));
    } else {
      float out[128] = {}, wet[128] = {}, l, r;
      s.mix(out, wet, int(n));
      for (int i = 0; i < n; ++i) s.echo.run(wet[i * 2], wet[i * 2 + 1], l, r);
    }
    s.toNext -= double(n);
    s.produced += n;
  }
}

} // namespace gamemusic
