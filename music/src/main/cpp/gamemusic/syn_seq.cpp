// See syn_seq.h.
#include "syn_seq.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

namespace gamemusic {

struct SynSong {
  struct Region {
    int key = 60, group = 0, fine = 0;
    double quieter = 0;  // tenths of a decibel
    uint32_t loopFrom = 0, loopLength = 0, shape = 0, sample = 0;
  };
  struct Shape {  // (times in timecents, 1200 = twice as long, 0 = a second; levels in tenths of a decibel; kNever: at once)
    double lfoSpeed = 0, lfoDelay = 0, lfoPitch = 0, lfoWheel = 0;
    double attack = 0, decay = 0, sustain = 0, release = 0, attackByVelocity = 0, decayByKey = 0;
    int pan = 64;
  };
  struct Event {
    int64_t tick = 0;
    uint8_t status = 0, a = 0, b = 0;
  };
  std::string name;
  std::vector<std::array<uint16_t, 128>> drums, tunes;
  std::vector<Region> regions;
  std::vector<Shape> shapes;
  std::vector<std::shared_ptr<std::vector<int16_t>>> sounds;
  std::vector<int> rates;
  std::vector<Event> events;
  std::vector<std::pair<int64_t, double>> tempo;  // from which tick, how many seconds a tick lasts
  int64_t end = 0, loopFrom = -1, loopTo = -1;

  double secondsAt(int64_t tick) const {
    double time = 0;
    for (size_t i = 0; i < tempo.size(); ++i) {
      const int64_t from = tempo[i].first, to = i + 1 < tempo.size() ? std::min(tick, tempo[i + 1].first) : tick;
      if (to > from) time += double(to - from) * tempo[i].second;
    }
    return time;
  }
};

namespace {

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
constexpr double kNever = -2147483648.0 / 65536;
int s16at(const uint8_t* p) { return int16_t(be16(p)); }
double fixed(const uint8_t* p) { return int32_t(be32(p)) / 65536.0; }

// Where its six parts begin: drums, instruments (256 bytes each, a region for every key), regions (24), shapes (80), samples (16), decoding numbers (46).
bool partsOf(const std::vector<uint8_t>& w, std::array<size_t, 6>& at) {
  if (w.size() < 0x100) return false;
  for (size_t i = 0; i < 6; ++i) at[i] = be32(&w[i * 4]);
  if (at[0] != 0x18 || at[5] > w.size()) return false;
  for (size_t i = 1; i < 6; ++i) if (at[i] < at[i - 1]) return false;
  return (at[1] - at[0]) % 256 == 0 && (at[2] - at[1]) % 256 == 0 && at[3] - at[2] >= 24 && at[4] - at[3] >= 80 && at[5] - at[4] >= 16;
}

bool readTrack(const std::vector<uint8_t>& d, size_t at, size_t to, double beat, SynSong& song, std::vector<std::pair<int64_t, double>>& tempo) {
  int64_t tick = 0;
  uint8_t running = 0;
  auto number = [&] { uint32_t v = 0; while (at < to) { const uint8_t b = d[at++]; v = v << 7 | (b & 127); if (!(b & 128)) break; } return v; };
  while (at < to) {
    tick += number();
    if (at >= to) break;
    if (d[at] & 0x80) running = d[at++];
    if (running == 0xFF) {
      if (at >= to) return false;
      const uint8_t kind = d[at++];
      const size_t size = number();
      if (at + size > to) return false;
      if (kind == 0x51 && size == 3) tempo.push_back({tick, (d[at] << 16 | d[at + 1] << 8 | d[at + 2]) / 1e6 / beat});
      at += size;
      if (kind == 0x2F) break;
    } else if (running == 0xF0 || running == 0xF7) {
      at += number();
    } else if (running >= 0x80 && running < 0xF0) {
      SynSong::Event e;
      e.tick = tick, e.status = running;
      if (at >= to) return false;
      e.a = d[at++] & 127;
      if ((running & 0xE0) != 0xC0) { if (at >= to) return false; e.b = d[at++] & 127; }
      song.events.push_back(e);
    } else return false;
  }
  song.end = std::max(song.end, tick);
  return true;
}

} // namespace

bool synTable(const std::vector<uint8_t>& table) { std::array<size_t, 6> at{}; return partsOf(table, at); }

std::shared_ptr<SynSong> openSyn(const SynParts& parts) {
  const std::vector<uint8_t>& w = parts.table;
  std::array<size_t, 6> at{};
  if (!partsOf(w, at) || !parts.samples || parts.notes.size() < 16) return nullptr;
  auto song = std::make_shared<SynSong>();
  song->name = parts.name;
  auto book = [&](size_t from, size_t to, std::vector<std::array<uint16_t, 128>>& list) {
    for (size_t o = from; o + 256 <= to; o += 256) {
      list.emplace_back();
      for (size_t k = 0; k < 128; ++k) list.back()[k] = uint16_t(be16(&w[o + k * 2]));
    }
  };
  book(at[0], at[1], song->drums), book(at[1], at[2], song->tunes);
  for (size_t o = at[2]; o + 24 <= at[3]; o += 24) {
    SynSong::Region r;
    r.key = w[o], r.group = w[o + 1], r.fine = s16at(&w[o + 2]), r.quieter = fixed(&w[o + 4]), r.loopFrom = be32(&w[o + 8]), r.loopLength = be32(&w[o + 12]), r.shape = be32(&w[o + 16]), r.sample = be32(&w[o + 20]);
    song->regions.push_back(r);
  }
  for (size_t o = at[3]; o + 80 <= at[4]; o += 80) {
    SynSong::Shape s;
    s.lfoSpeed = fixed(&w[o]), s.lfoDelay = fixed(&w[o + 4]), s.lfoPitch = fixed(&w[o + 12]), s.lfoWheel = fixed(&w[o + 20]);
    s.attack = fixed(&w[o + 24]), s.decay = fixed(&w[o + 28]), s.sustain = fixed(&w[o + 32]), s.release = fixed(&w[o + 36]), s.attackByVelocity = fixed(&w[o + 40]), s.decayByKey = fixed(&w[o + 44]);
    s.pan = int(be32(&w[o + 76]) & 0xFF);
    song->shapes.push_back(s);
  }
  for (size_t o = at[4]; o + 16 <= at[5]; o += 16) {
    const int kind = be16(&w[o]), rate = be16(&w[o + 2]);
    const int64_t from = be32(&w[o + 4]), count = be32(&w[o + 8]);
    const size_t numbers = at[5] + size_t(be16(&w[o + 12])) * 46;
    auto pcm = std::make_shared<std::vector<int16_t>>();
    song->sounds.push_back(pcm), song->rates.push_back(rate);
    if (!count || count > (1 << 24) || rate < 1000 || rate > 48000) continue;
    const int64_t first = kind == 0 ? from / 2 : kind == 1 ? from * 2 : from, bytes = kind == 0 ? (count + 13) / 14 * 8 : kind == 1 ? count * 2 : count;
    if (kind > 2 || first < 0 || first >= parts.samples->size() || (kind == 0 && numbers + 40 > w.size())) return nullptr;
    std::vector<uint8_t> raw(size_t(std::min(bytes, parts.samples->size() - first)));
    if (!parts.samples->read(first, raw.data(), raw.size())) return nullptr;
    pcm->reserve(size_t(count));
    if (kind == 1) for (size_t i = 0; i + 1 < raw.size(); i += 2) pcm->push_back(int16_t(be16(&raw[i])));
    else if (kind == 2) for (const uint8_t b : raw) pcm->push_back(int16_t(int8_t(b) * 256));
    else {
      int c[8][2], old = s16at(&w[numbers + 36]), older = s16at(&w[numbers + 38]);
      for (size_t i = 0; i < 16; ++i) c[i / 2][i % 2] = s16at(&w[numbers + i * 2]);
      for (size_t p = 0; p + 1 < raw.size(); p += 8) {
        const int scale = raw[p] & 15, which = raw[p] >> 4 & 7;
        for (size_t i = 0; i < 14 && int64_t(pcm->size()) < count && p + 1 + i / 2 < raw.size(); ++i) {
          const int nibble = raw[p + 1 + i / 2] >> (i & 1 ? 0 : 4) & 15;
          const int64_t v = ((int64_t(nibble >= 8 ? nibble - 16 : nibble) << scale) << 11) + 1024 + int64_t(c[which][0]) * old + int64_t(c[which][1]) * older;
          older = old, old = int(std::clamp<int64_t>(v >> 11, -32768, 32767));
          pcm->push_back(int16_t(old));
        }
      }
    }
  }
  const std::vector<uint8_t>& m = parts.notes;
  std::vector<std::pair<int64_t, double>> tempo;
  double beat = 480;
  if (std::memcmp(m.data(), "MThd", 4) == 0) {
    beat = be16(&m[12]);
    if (beat < 24 || beat > 0x7FFF) return nullptr;
    for (size_t o = 8 + size_t(be32(&m[4])); o + 8 <= m.size() && std::memcmp(&m[o], "MTrk", 4) == 0;) {
      const size_t size = be32(&m[o + 4]);
      if (!readTrack(m, o + 8, std::min(m.size(), o + 8 + size), beat, *song, tempo)) return nullptr;
      o += 8 + size;
    }
  } else if (!readTrack(m, 0, m.size(), beat, *song, tempo)) return nullptr;
  std::stable_sort(song->events.begin(), song->events.end(), [](const SynSong::Event& a, const SynSong::Event& b) { return a.tick < b.tick; });
  std::stable_sort(tempo.begin(), tempo.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  if (tempo.empty() || tempo.front().first > 0) tempo.insert(tempo.begin(), {0, tempo.empty() ? 0.5 / beat : tempo.front().second});
  song->tempo = std::move(tempo);
  // Where it goes round: between the game's own marks, controllers 102 and 103 (Capcom), 25 and 26 (Game Freak).
  int notes = 0;
  for (const SynSong::Event& e : song->events) {
    if ((e.status & 0xF0) == 0x90 && e.b) ++notes;
    if ((e.status & 0xF0) != 0xB0) continue;
    if ((e.a == 102 || e.a == 25) && song->loopFrom < 0) song->loopFrom = e.tick;
    if (e.a == 103 || e.a == 26) song->loopTo = e.tick;
  }
  if (song->loopFrom < 0 || song->loopTo <= song->loopFrom) song->loopFrom = song->loopTo = -1;
  return notes ? song : nullptr;
}

// A bank: 32 bytes of a mark, then a list of parts (kind, size, 0, place from the bank's beginning): 1 = how many songs, where the wave table, the songs' own
// numbers and the notes are; 2 = the recordings. The notes: how many songs, where each begins; the events of one track alone.
std::vector<SynParts> synBanks(const std::shared_ptr<Source>& file, const std::vector<uint8_t>& list) {
  std::vector<SynParts> out;
  int64_t last = -1;
  for (size_t i = 0; file && i + 4 <= list.size(); i += 4) {
    const int64_t bank = be32(&list[i]);
    if (bank <= last) break;
    last = bank;
    uint8_t h[0x80];
    if (!file->read(bank, h, sizeof h) || be32(h) != be32(h + 4)) break;
    int64_t at = 0, size = 0, sound = 0, long_ = 0;
    for (size_t k = 0x20; k + 16 <= sizeof h; k += 16) {
      if (be32(h + k) == 1) size = be32(h + k + 4), at = bank + be32(h + k + 12);
      if (be32(h + k) == 2) long_ = be32(h + k + 4), sound = bank + be32(h + k + 12);
    }
    if (size < 0x100 || size > (1 << 20) || long_ < 64) continue;
    std::vector<uint8_t> d(static_cast<size_t>(size));
    if (!file->read(at, d.data(), d.size())) continue;
    const size_t many = be32(d.data()), table = be32(&d[4]), after = be32(&d[8]), notes = be32(&d[12]);
    if (!many || many > 64 || table >= after || after >= notes || notes + 4 + many * 4 > d.size()) continue;
    for (size_t k = 0; k < many; ++k) {
      const size_t from = notes + be32(&d[notes + 4 + k * 4]);
      if (from + 16 > d.size()) break;
      SynParts one;
      one.name = "Song " + std::to_string(out.size() + 1);
      one.table.assign(d.begin() + ptrdiff_t(table), d.begin() + ptrdiff_t(after)), one.notes.assign(d.begin() + ptrdiff_t(from), d.end());
      one.samples = slice(file, sound, std::min(long_, file->size() - sound));
      out.push_back(std::move(one));
    }
  }
  return out;
}

struct SynPlayer::State {
  static constexpr int kStep = 160;  // the library works every five thousandths of a second
  struct Channel { int program = 0, volume = 100, expression = 127, pan = 64, wheel = 0, pedal = 0, range = 2, parameter = 0x3FFF; double bend = 0; };
  struct Voice {
    bool alive = false, off = false, held = false;
    int channel = 0, key = 0, velocity = 0, group = 0, phase = 0;  // 0 rising, 1 falling, 2 staying, 3 let go
    const SynSong::Region* region = nullptr;
    const SynSong::Shape* shape = nullptr;
    const std::vector<int16_t>* data = nullptr;
    double at = 0, speed = 0, rate = 0, rise = 0, riseStep = 1, quiet = 0, fall = 0, age = 0, turn = 0;
    double left = 0, right = 0, leftStep = 0, rightStep = 0;
    bool fresh = true;
  };
  std::shared_ptr<SynSong> song;
  std::array<Channel, 16> channels;
  std::vector<Voice> voices;
  size_t next = 0;
  double time = 0, shift = 0;  // seconds: played, and what the rounds so far have added
  double loopFromTime = 0, loopToTime = -1;
  int64_t produced = 0, stopAt = -1, fadeFrom = -1, fadeSamples = 0;
  int clock = 0;
  bool finished = false;

  void reset() {
    channels = {};
    voices.clear(), voices.reserve(128);
    next = 0, time = shift = 0, produced = 0, clock = 0, finished = false;
  }
  static double quieter(int v) { return v <= 0 ? 960 : 400 * std::log10(127.0 / v); }  // tenths of a decibel: the square of it

  void letGo(Voice& v) { v.off = true, v.phase = 3; }
  void start(int channel, int key, int velocity) {
    const Channel& c = channels[size_t(channel)];
    const auto& list = channel == 9 && !song->drums.empty() ? song->drums : song->tunes;
    if (size_t(c.program) >= list.size()) return;
    const size_t which = list[size_t(c.program)][size_t(key)];
    if (which >= song->regions.size()) return;
    const SynSong::Region& r = song->regions[which];
    if (r.shape >= song->shapes.size() || r.sample >= song->sounds.size() || song->sounds[r.sample]->empty()) return;
    if (r.group) for (Voice& v : voices) if (v.alive && v.channel == channel && v.group == r.group) v.alive = false;
    Voice* free = nullptr;
    for (Voice& v : voices) if (!v.alive) { free = &v; break; }
    if (!free) {
      if (voices.size() < 128) voices.emplace_back(), free = &voices.back();
      else free = &*std::max_element(voices.begin(), voices.end(), [](const Voice& a, const Voice& b) { return a.age < b.age; });
    }
    Voice& v = *free;
    v = {};
    v.alive = true, v.channel = channel, v.key = key, v.velocity = velocity, v.group = r.group, v.region = &r, v.shape = &song->shapes[r.shape], v.data = song->sounds[r.sample].get();
    v.rate = song->rates[r.sample];
    const double attack = v.shape->attack <= kNever ? 0 : std::exp2((v.shape->attack + (v.shape->attackByVelocity <= kNever ? 0 : v.shape->attackByVelocity * velocity / 128)) / 1200);
    if (attack > 0.005) v.riseStep = 0.005 / attack;
    else v.rise = 1, v.phase = 1;
    const double decay = v.shape->decay <= kNever ? 0 : std::exp2((v.shape->decay + (v.shape->decayByKey <= kNever ? 0 : v.shape->decayByKey * key / 128)) / 1200);
    v.fall = decay > 0.005 ? 960 * 0.005 / decay : 960;
  }

  void play(const SynSong::Event& e) {
    static const char* solo = std::getenv("SYNSOLO");
    const int channel = e.status & 15;
    Channel& c = channels[size_t(channel)];
    switch (e.status & 0xF0) {
      case 0x80: case 0x90:
        if ((e.status & 0xF0) == 0x90 && e.b) { if (!solo || std::atoi(solo) == channel) start(channel, e.a, e.b); break; }
        for (Voice& v : voices) if (v.alive && !v.off && !v.held && v.channel == channel && v.key == e.a) { if (c.pedal >= 64) v.held = true; else letGo(v); break; }
        break;
      case 0xB0:
        switch (e.a) {
          case 1: c.wheel = e.b; break;
          case 6: if (c.parameter == 0) c.range = e.b; break;
          case 7: c.volume = e.b; break;
          case 10: c.pan = e.b; break;
          case 11: c.expression = e.b; break;
          case 64: c.pedal = e.b; if (e.b < 64) for (Voice& v : voices) if (v.alive && v.held && v.channel == channel) v.held = false, letGo(v); break;
          case 100: c.parameter = (c.parameter & 0x3F80) | e.b; break;
          case 101: c.parameter = (c.parameter & 0x7F) | e.b << 7; break;
          case 120: for (Voice& v : voices) if (v.channel == channel) v.alive = false; break;
          case 123: for (Voice& v : voices) if (v.alive && v.channel == channel && !v.off) letGo(v); break;
          default: break;
        }
        break;
      case 0xC0: c.program = e.a; break;
      case 0xE0: c.bend = ((e.b << 7 | e.a) - 8192) / 8192.0; break;
      default: break;
    }
  }

  void advance() {
    const bool loops = loopToTime > 0 && (stopAt < 0 || fadeFrom >= 0);
    for (int guard = 0; guard < 100000; ++guard) {
      const double local = time - shift;
      if (next < song->events.size() && (!loops || song->events[next].tick < song->loopTo) && song->secondsAt(song->events[next].tick) <= local) { play(song->events[next++]); continue; }
      if (loops && local >= loopToTime) {
        shift += loopToTime - loopFromTime;
        next = size_t(std::lower_bound(song->events.begin(), song->events.end(), song->loopFrom, [](const SynSong::Event& e, int64_t tick) { return e.tick < tick; }) - song->events.begin());
        continue;
      }
      break;
    }
    bool any = loops || next < song->events.size();
    for (Voice& v : voices) if (v.alive) any = true, shapeVoice(v);
    time += double(kStep) / kRate;
    if (!any) finished = true;
  }

  void shapeVoice(Voice& v) {
    const Channel& c = channels[size_t(v.channel)];
    const SynSong::Shape& s = *v.shape;
    if (v.phase == 0) { v.rise += v.riseStep; if (v.rise >= 1) v.rise = 1, v.phase = 1; }
    else if (v.phase == 1) { v.quiet += v.fall; if (v.quiet >= -s.sustain) v.quiet = -s.sustain, v.phase = 2; }
    else if (v.phase == 3) { v.quiet -= std::min(-0.01, s.release); }
    if (v.quiet >= 960) { v.alive = false; return; }
    double cents = (v.key - v.region->key) * 100.0 + v.region->fine + c.bend * c.range * 100;
    const double depth = s.lfoPitch + s.lfoWheel * c.wheel / 128.0;
    if (depth > 0 && s.lfoSpeed > 0) v.turn += s.lfoSpeed * 2 * 0.005, cents += depth * std::sin(v.turn * 2 * 3.14159265358979);
    v.age += 0.005;
    v.speed = v.rate / kRate * std::exp2(cents / 1200);
    const double loud = v.rise * std::pow(10.0, -(v.quiet + v.region->quieter * -1 + quieter(v.velocity) + quieter(c.volume) + quieter(c.expression)) / 200);
    const double pan = std::clamp((c.pan + (s.pan ? s.pan : 64) - 64) / 127.0, 0.0, 1.0);
    const double left = loud * std::cos(pan * 1.5707963), right = loud * std::sin(pan * 1.5707963);
    if (v.fresh && v.rise >= 1) v.left = left, v.right = right;
    v.fresh = false;
    v.leftStep = (left - v.left) / kStep, v.rightStep = (right - v.right) / kStep;
  }

  void mix(double& left, double& right) {
    for (Voice& v : voices) {
      if (!v.alive || v.fresh) continue;
      const std::vector<int16_t>& d = *v.data;
      const int64_t size = int64_t(d.size()), i = int64_t(v.at), from = v.region->loopFrom, round = v.region->loopLength, end = from + round;
      auto get = [&](int64_t k) -> double {
        if (round && k >= end) k = from + (k - end) % round;
        return k >= 0 && k < size ? d[size_t(k)] : 0;
      };
      const double f = v.at - double(i), a = get(i - 1), b = get(i), e = get(i + 1), g = get(i + 2);
      const double x = b + 0.5 * f * (e - a + f * (2 * a - 5 * b + 4 * e - g + f * (3 * (b - e) + g - a)));
      v.left += v.leftStep, v.right += v.rightStep;
      left += x * v.left, right += x * v.right;
      v.at += v.speed;
      if (round) { if (v.at >= double(end)) v.at = double(from) + std::fmod(v.at - double(end), double(round)); }
      else if (v.at >= double(size)) v.alive = false;
    }
  }
};

SynPlayer::SynPlayer(std::shared_ptr<SynSong> song, int loops, double fadeSeconds) : state_(std::make_unique<State>()) {
  State& s = *state_;
  s.song = std::move(song);
  if (!s.song) return;
  s.reset();
  if (s.song->loopTo > 0) s.loopFromTime = s.song->secondsAt(s.song->loopFrom), s.loopToTime = s.song->secondsAt(s.song->loopTo);
  if (loops <= 0) return;
  int64_t length = 0, from = 0, to = 0;
  measure(length, from, to);
  if (to > from && from >= 0) s.fadeSamples = int64_t(fadeSeconds * kRate), s.fadeFrom = to + (to - from) * (loops - 1), s.stopAt = s.fadeFrom + s.fadeSamples;
  else s.stopAt = length > 0 ? length : -1;
}
SynPlayer::~SynPlayer() = default;
bool SynPlayer::ok() const { return state_->song != nullptr; }
int64_t SynPlayer::position() const { return state_->produced; }

void SynPlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const {
  const State& s = *state_;
  length = loopStart = loopEnd = -1;
  if (!s.song) return;
  if (s.song->loopTo > 0) loopStart = int64_t(s.loopFromTime * kRate), length = loopEnd = int64_t(s.loopToTime * kRate);
  else length = int64_t(s.song->secondsAt(s.song->end) * kRate) + 2 * kRate;
}

void SynPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.song) return;
  if (sample < s.produced) s.reset();
  std::vector<int16_t> scratch(4096 * 2);
  while (s.produced < sample) if (render(scratch.data(), int(std::min<int64_t>(4096, sample - s.produced))) <= 0) break;
}

int SynPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.song) return 0;
  int written = 0;
  while (written < frames) {
    if ((s.stopAt >= 0 && s.produced >= s.stopAt) || (s.finished && s.stopAt < 0)) break;
    if (s.clock <= 0) s.advance(), s.clock += State::kStep;
    s.clock -= 1;
    double left = 0, right = 0;
    s.mix(left, right);
    double gain = 0.55;
    if (s.fadeFrom >= 0 && s.produced > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced - s.fadeFrom) / double(s.fadeSamples));
    stereo[written * 2] = int16_t(std::clamp(left * gain, -32768.0, 32767.0));
    stereo[written * 2 + 1] = int16_t(std::clamp(right * gain, -32768.0, 32767.0));
    ++s.produced, ++written;
  }
  return written;
}

} // namespace gamemusic
