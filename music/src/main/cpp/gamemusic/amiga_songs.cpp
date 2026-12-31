#include "amiga_songs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace gamemusic {

std::vector<uint8_t> amigaJoined(const char* kind, const std::vector<uint8_t>& song, const std::vector<uint8_t>& samples) {
  std::vector<uint8_t> b(20);
  std::memcpy(b.data(), "AMIGASNG", 8);
  std::memcpy(b.data() + 8, kind, 4);
  const auto put = [&](size_t at, size_t n) { for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(n >> (24 - i * 8)); };
  put(12, song.size()), put(16, samples.size());
  b.insert(b.end(), song.begin(), song.end());
  b.insert(b.end(), samples.begin(), samples.end());
  return b;
}

size_t amigaSongSize(const uint8_t* b, size_t size) {
  if (size < 20 || std::memcmp(b, "AMIGASNG", 8) != 0) return 0;
  const auto four = [&](size_t at) { return size_t(b[at]) << 24 | size_t(b[at + 1]) << 16 | size_t(b[at + 2]) << 8 | b[at + 3]; };
  const size_t whole = 20 + four(12) + four(16);
  return whole <= size ? whole : 0;
}

std::unique_ptr<AmigaTune> amigaTune(const uint8_t* b, size_t size) {
  if (!amigaSongSize(b, size)) return nullptr;
  const size_t n = size_t(b[12]) << 24 | size_t(b[13]) << 16 | size_t(b[14]) << 8 | b[15], m = size_t(b[16]) << 24 | size_t(b[17]) << 16 | size_t(b[18]) << 8 | b[19];
  if (std::memcmp(b + 8, "TFMX", 4) == 0) return tfmxTune(b + 20, n, b + 20 + n, m);
  if (std::memcmp(b + 8, "RJP1", 4) == 0) return rjpTune(b + 20, n, b + 20 + n, m);
  if (std::memcmp(b + 8, "MXTX", 4) == 0) return maxtraxTune(b + 20, n, m ? b + 20 + n : b + 20, m ? m : n);
  return nullptr;
}

// --- The chip ------------------------------------------------------------------------------------------------------------------

void AmigaPlayer::mix(int16_t* out, int frames) {
  std::vector<float> sum(out ? size_t(frames) * 2 : 0);
  const auto& memory = tune_->memory;
  for (AmigaVoice& v : tune_->voices) {
    if (!v.on || v.period < 50) continue;
    const double step = 3546894.6 / v.period / kRate;
    const float loud = float(std::clamp(v.volume, 0, 64)) / 64.0f * 0.36f, left = loud * std::sqrt(1 - v.pan), right = loud * std::sqrt(v.pan);
    for (int i = 0; i < frames; ++i) {
      if (v.at >= double(v.nowLength)) {
        v.at -= double(v.nowLength), v.nowFrom = v.from, v.nowLength = v.length, ++v.rounds;
        if (v.nowLength < 1) { v.at = 0, v.nowLength = 1; }
        if (v.at >= double(v.nowLength)) v.at = std::fmod(v.at, double(v.nowLength));
      }
      if (out) {
        const int64_t k = int64_t(v.at), p = v.nowFrom + k, q = k + 1 < v.nowLength ? p + 1 : v.from;
        const auto value = [&](int64_t x) { return x >= 0 && x < int64_t(memory.size()) ? float(memory[size_t(x)]) / 128.0f : 0.0f; };
        const float a = value(p), s = a + (value(q) - a) * float(v.at - double(k));
        sum[size_t(i) * 2] += s * left, sum[size_t(i) * 2 + 1] += s * right;
      }
      v.at += step;
    }
  }
  if (out) for (size_t i = 0; i < sum.size(); ++i) out[i] = int16_t(std::clamp(sum[i] * 32767.0f, -32768.0f, 32767.0f));
}

void AmigaPlayer::run(int16_t* out, int64_t frames) {
  while (frames > 0) {
    while (left_ < 1) {
      if (tune_->ended) for (AmigaVoice& v : tune_->voices) v.on = false;
      else tune_->tick();
      left_ += kRate / std::clamp(tune_->hertz, 10.0, 1000.0);
    }
    const int n = int(std::min<int64_t>({frames, int64_t(left_), 4096}));
    mix(out, n);
    if (out) out += n * 2;
    left_ -= n, frames -= n;
  }
}

// How long: played without sound until a place in the song comes a second time.
AmigaPlayer::Length AmigaPlayer::measure(AmigaTune& tune, int song) {
  Length l;
  tune.start(song);
  std::map<uint64_t, double> seen;
  double at = 0, quiet = 0;
  while (!tune.ended && at < 15 * 60) {
    tune.placed = false;
    tune.tick();
    if (tune.placed) {
      const auto [place, first] = seen.emplace(tune.place, at);
      if (!first) { l.loop = place->second; break; }
      quiet = at;
    }
    const double step = 1 / std::clamp(tune.hertz, 10.0, 1000.0);
    // (Its voices are not together again after four minutes: the longest one counts.)
    if (at > 240 && tune.roundTo > tune.roundFrom && tune.roundFrom >= 0 && at >= double(tune.roundTo) * step) {
      const double whole = double(tune.roundTo - tune.roundFrom) * step;
      l.loop = double(tune.roundFrom) * step, at = l.loop + whole;
      while (at < 90) at += whole;
      break;
    }
    for (AmigaVoice& v : tune.voices) {
      if (!v.on || v.period < 50) continue;
      v.at += 3546894.6 / v.period * step;
      if (v.at >= double(v.nowLength)) {
        v.nowFrom = v.from, v.nowLength = std::max<int64_t>(1, v.length), ++v.rounds;
        v.at = std::fmod(v.at, double(v.nowLength));
      }
    }
    at += step;
    // (A part that never ends: its voices go round in themselves.)
    if (at - quiet > 6 * 60) { at = quiet + 180; break; }
  }
  l.seconds = at, l.notes = tune.notes;
  return l;
}

// --- TFMX ----------------------------------------------------------------------------------------------------------------------

namespace {

class Tfmx : public AmigaTune {
public:
  Tfmx(const uint8_t* b, size_t size, const uint8_t* samples, size_t sampleSize) : b_(b, b + size) {
    memory.assign(reinterpret_cast<const int8_t*>(samples), reinterpret_cast<const int8_t*>(samples) + sampleSize);
    // (The first four bytes are the silence that voices rest on.)
    for (size_t i = 0; i < 4 && i < memory.size(); ++i) memory[i] = 0;
    steps_ = four(0x1D0) ? four(0x1D0) : 0x800, patterns_ = four(0x1D4) ? four(0x1D4) : 0x400, macros_ = four(0x1D8) ? four(0x1D8) : 0x600;
    std::set<std::vector<int>> known;
    for (int i = 0; i < 32; ++i) {
      const int from = int(two(0x100 + size_t(i) * 2)), to = int(two(0x140 + size_t(i) * 2)), speed = int(two(0x180 + size_t(i) * 2));
      if (from > to || to > 0x1FF || steps_ + size_t(to + 1) * 16 > b_.size() || (i && !from && !to)) continue;
      if (known.insert({from, to, speed}).second) songs_.push_back({from, to, speed});
    }
  }
  int songs() const override { return int(songs_.size()); }

  void start(int song) override {
    voices.assign(8, {});
    for (size_t i = 0; i < 8; ++i) voices[i].pan = (i & 3) == 0 || (i & 3) == 3 ? 0.3f : 0.7f;
    v_.assign(8, {}), t_.assign(8, {});
    ended = false, placed = false, notes = 0, many_ = false, silent_ = 0;
    master_ = 64, fadeTo_ = 64, fadeStep_ = fadeTime_ = fadeEvery_ = 0, rounds_ = -1, count_ = 0;
    if (song < 0 || size_t(song) >= songs_.size()) { ended = true; return; }
    from_ = songs_[size_t(song)].from, to_ = songs_[size_t(song)].to, at_ = from_;
    const int speed = songs_[size_t(song)].speed;
    hertz = 709379.0 / 14318, speed_ = speed;
    if (speed >= 16) hertz = 709379.0 * speed / 1790456.0, speed_ = 0;
    take();
  }

  void tick() override {
    for (size_t i = 0; i < v_.size(); ++i) voice(i);
    if (ended) return;
    // (All tracks stopped and nothing to be heard any more: over.)
    const bool going = std::any_of(t_.begin(), t_.end(), [](const Track& t) { return t.number < 0x90 && t.at; });
    bool heard = false;
    for (size_t i = 0; i < voices.size(); ++i) heard = heard || (voices[i].on && voices[i].volume > 0 && voices[i].nowLength > 4);
    silent_ = going || heard ? 0 : silent_ + 1;
    if (silent_ > 25) { ended = true; return; }
    if (count_-- > 0) return;
    count_ = speed_;
    for (int tries = 0, i = 0; i < 8 && tries < 64 && !ended; ++i) if (track(t_[size_t(i)])) i = -1, ++tries;
  }

private:
  struct Song { int from, to, speed; };
  struct Track { int number = 0xFF, move = 0, wait = 0, loop = 0xFFFF, step = 0, backStep = 0; size_t at = 0, back = 0; };
  struct Voice {
    size_t macro = 0, backMacro = 0;
    int step = 0, backStep = 0, wait = 0, loop = 0xFFFF, dma = -1, lastRounds = 0;
    bool runs = false, key = false, late = false, still = false;
    int note = 0, before = 0, loud = 0, fine = 0, volume = 0;
    int64_t from = 0, length = 0;
    double period = 0, wanted = 0;
    int addTime = 0, addEvery = 0, add = 0;
    int shakeTime = 0, shakeEvery = 0, shakeWide = 0, shakeAt = 0;
    int slideTime = 0, slideEvery = 0, slideRate = 0;
    double slideFrom = 0;
    int fadeTime = 0, fadeEvery = 0, fadeRate = 0, fadeTo = 0;
  };

  uint32_t two(size_t at) const { return at + 2 <= b_.size() ? uint32_t(b_[at]) << 8 | b_[at + 1] : 0; }
  uint32_t four(size_t at) const { return two(at) << 16 | two(at + 2); }
  static double periodOf(int note, int fine) {
    // (The notes begin at F sharp; from the 48th on the last octave comes again.)
    static const int periods[64] = {0x6AE, 0x64E, 0x5F4, 0x59E, 0x54D, 0x501, 0x4B9, 0x475, 0x435, 0x3F9, 0x3C0, 0x38C, 0x358, 0x32A, 0x2FC, 0x2D0, 0x2A8, 0x282, 0x25E, 0x23B, 0x21B, 0x1FD, 0x1E0, 0x1C6,
                                    0x1AC, 0x194, 0x17D, 0x168, 0x154, 0x141, 0x12F, 0x11E, 0x10E, 0x0FE, 0x0F0, 0x0E3, 0x0D6, 0x0CA, 0x0BF, 0x0B4, 0x0AA, 0x0A0, 0x097, 0x08F, 0x087, 0x07F, 0x078, 0x071,
                                    0x0D6, 0x0CA, 0x0BF, 0x0B4, 0x0AA, 0x0A0, 0x097, 0x08F, 0x087, 0x07F, 0x078, 0x071, 0x0D6, 0x0CA, 0x0BF, 0x0B4};
    return periods[note & 63] * (256.0 + fine) / 256.0;
  }

  // The next line of the order: which patterns the tracks go on with, or a command.
  void take() {
    for (int tries = 0; tries < 200; ++tries) {
      const size_t line = steps_ + size_t(at_) * 16;
      if (line + 16 > b_.size()) { ended = true; return; }
      if (two(line) == 0xEFFE) {
        const int a = int(two(line + 4)), c = int(two(line + 6));
        switch (two(line + 2)) {
          case 0: ended = true; return;
          case 1:
            if (rounds_ == 0) { rounds_ = -1, ++at_; break; }
            at_ = a;
            // (No number, or one below nought: for ever.)
            if (!c || c & 0x8000) break;
            if (rounds_ < 0) rounds_ = c;
            --rounds_;
            break;
          case 2:
            speed_ = a;
            if (!(c & 0xF200) && (c & 0x1FF) > 15) hertz = 709379.0 * (c & 0x1FF) / 1790456.0;
            ++at_;
            break;
          case 3: many_ = !(c & 0x8000), ++at_; break;
          case 4: fade(a & 0xFF, c & 0xFF), ++at_; break;
          default: ++at_; break;
        }
        continue;
      }
      placed = true, place = uint64_t(uint32_t(rounds_ + 1)) << 20 | uint64_t(at_);
      for (size_t i = 0; i < 8; ++i) {
        Track& t = t_[i];
        const int n = b_[line + i * 2];
        t.move = int8_t(b_[line + i * 2 + 1]);
        if (n == 0x80) continue;
        t.number = n;
        if (n < 0x80) t.at = four(patterns_ + size_t(n) * 4), t.step = 0, t.wait = 0, t.loop = 0xFFFF;
      }
      return;
    }
    ended = true;
  }

  void fade(int every, int to) {
    fadeTo_ = to, fadeTime_ = fadeEvery_ = std::max(every, 1);
    if (!every || master_ == to) { master_ = to, fadeStep_ = 0; return; }
    fadeStep_ = master_ > to ? -1 : 1;
  }

  // A track goes on until it has to wait; true: its pattern is over, and all begin the next line.
  bool track(Track& t) {
    if (t.number == 0xFE) { t.number = 0xFF; Voice& v = v_[size_t(t.move & 7)]; v.runs = false, voices[size_t(t.move & 7)].on = false; return false; }
    if (t.number >= 0x90 || !t.at) return false;
    if (t.wait-- > 0) return false;
    t.wait = 0;
    for (int tries = 0; tries < 1000; ++tries) {
      const size_t p = t.at + size_t(t.step++) * 4;
      if (p + 4 > b_.size()) { t.number = 0xFF; return false; }
      const int a = b_[p], x = b_[p + 1], y = b_[p + 2], z = b_[p + 3], w = y << 8 | z;
      if (a < 0xF0) {
        const bool waits = (a & 0xC0) == 0x80;
        note(((a + t.move) & 0x3F) | (a >= 0xC0 ? 0xC0 : 0), x, y, waits ? 0 : z);
        if (waits) { t.wait = z; return false; }
        continue;
      }
      switch (a) {
        case 0xF0:
          t.number = 0xFF;
          at_ = at_ == to_ ? from_ : at_ + 1;
          take();
          return true;
        case 0xF1:
          if (t.loop == 0) { t.loop = 0xFFFF; break; }
          if (t.loop == 0xFFFF) t.loop = x;
          if (!x) { if (++t.backStep > 1 << 20) return false; t.loop = 0xFFFF, t.step = w; break; }
          --t.loop, t.step = w;
          break;
        case 0xF8: t.back = t.at, t.backStep = t.step; [[fallthrough]];
        case 0xF2: t.at = four(patterns_ + size_t(x) * 4), t.step = w; break;
        case 0xF3: t.wait = x; return false;
        case 0xF4: case 0xFE: t.number = 0xFF; return false;
        case 0xF5: case 0xF6: case 0xF7: case 0xFC: note(a, x, y, z); break;
        case 0xF9: t.at = t.back, t.step = t.backStep; break;
        case 0xFA: fade(x, z); break;
        case 0xFB: { Track& o = t_[size_t(y & 7)]; o.number = x, o.at = four(patterns_ + size_t(x) * 4), o.move = int8_t(z), o.step = o.wait = 0, o.loop = 0xFFFF; break; }
        default: break;
      }
    }
    return false;
  }

  void note(int a, int x, int y, int z) {
    Voice& v = v_[size_t(y & (many_ ? 7 : 3))];
    if (a < 0xC0) {
      v.fine = int8_t(z), v.loud = y >> 4, v.before = v.note, v.note = a & 0x3F;
      v.macro = four(macros_ + size_t(x) * 4), v.step = 0, v.wait = 0, v.loop = 0xFFFF, v.dma = -1;
      v.runs = v.macro != 0, v.key = true, v.late = false, v.still = false;
      ++notes;
    } else if (a < 0xF0) {
      v.slideEvery = x, v.slideTime = 1;
      if (!v.slideRate) v.slideFrom = v.wanted;
      v.slideRate = z, v.wanted = periodOf(v.note = a & 0x3F, 0);
    } else if (a == 0xF7) {
      v.fadeRate = x, v.fadeEvery = v.fadeTime = (y >> 4) + 1, v.fadeTo = z;
    } else if (a == 0xF6) {
      v.shakeEvery = x & 0xFE, v.shakeTime = v.shakeEvery >> 1, v.shakeWide = int8_t(z), v.shakeAt = 0;
    } else if (a == 0xF5) {
      v.key = false;
    }
  }

  void voice(size_t i) {
    Voice& v = v_[i];
    AmigaVoice& out = voices[i];
    if (v.dma >= 0 && out.rounds != v.lastRounds) {
      v.dma -= out.rounds - v.lastRounds, v.lastRounds = out.rounds;
      if (v.dma < 0) v.runs = true, v.wait = 0;
    }
    if (v.runs && v.wait-- <= 0) v.wait = 0, macro(v, out);
    effects(v);
    out.period = v.period;
    out.volume = std::clamp(v.volume, 0, 64) * master_ / 64;
    out.from = v.from, out.length = std::max<int64_t>(v.length, 1) * 2;
  }

  void macro(Voice& v, AmigaVoice& out) {
    // (After "off" the old sound stays for a step: only then may the new one begin.)
    const auto waits = [&] { if (v.late) { v.late = false; return false; } return true; };
    for (int tries = 0; tries < 400; ++tries) {
      const size_t p = v.macro + size_t(v.step++) * 4;
      if (p + 4 > b_.size()) { v.runs = false; return; }
      const int a = b_[p], x = b_[p + 1], y = b_[p + 2], z = b_[p + 3], w = y << 8 | z;
      switch (a) {
        case 0x00: v.fadeEvery = v.shakeEvery = v.slideRate = v.addTime = 0; [[fallthrough]];
        case 0x13: out.on = false; if (x) v.late = true; break;
        case 0x01:
          out.from = v.from, out.length = std::max<int64_t>(v.length, 1) * 2;
          if (!out.on) out.begin();
          break;
        case 0x02: v.addTime = 0, v.from = int64_t(x) << 16 | w; break;
        case 0x03: v.length = w; break;
        case 0x04:
          if (x & 1) { if (v.still) break; v.still = true; return; }
          v.wait = w;
          if (waits()) return;
          break;
        case 0x1A: v.dma = w, v.lastRounds = out.rounds, v.runs = false; return;
        case 0x10: if (!v.key) break; [[fallthrough]];
        case 0x05:
          if (v.loop == 0) { v.loop = 0xFFFF; break; }
          if (!x) { v.loop = 0xFFFF, v.step = w; break; }
          if (v.loop == 0xFFFF) v.loop = x;
          --v.loop, v.step = w;
          break;
        case 0x14:
          if (!v.key || v.loop == 0) { v.loop = 0xFFFF; break; }
          if (z) { if (v.loop == 0xFFFF) v.loop = z; --v.loop; }
          --v.step;
          return;
        case 0x15: v.backMacro = v.macro, v.backStep = v.step; [[fallthrough]];
        case 0x06: v.macro = four(macros_ + size_t(x) * 4), v.step = w, v.loop = 0xFFFF; break;
        case 0x16: v.macro = v.backMacro, v.step = v.backStep; break;
        case 0x07: v.runs = false; return;
        case 0x08: case 0x09: case 0x1F:
          v.wanted = periodOf((a == 0x09 ? 0 : a == 0x08 ? v.note : v.before) + int8_t(x), v.fine + int8_t(z));
          if (!v.slideRate) v.period = v.wanted;
          if (waits()) return;
          break;
        case 0x17:
          v.wanted = w;
          if (!v.slideRate) v.period = w;
          break;
        case 0x0A: v.fadeEvery = v.shakeEvery = v.slideRate = v.addTime = 0; break;
        case 0x0B:
          v.slideEvery = x, v.slideTime = 1;
          if (!v.slideRate) v.slideFrom = v.wanted;
          v.slideRate = int16_t(w);
          break;
        case 0x0C:
          v.shakeEvery = x, v.shakeTime = x >> 1, v.shakeWide = int8_t(z);
          if (!v.slideRate) v.period = v.wanted, v.shakeAt = 0;
          break;
        case 0x0D: case 0x1E: if (y != 0xFE) v.volume = std::clamp(v.loud * 3 + z, 0, 64); break;
        case 0x0E: if (y != 0xFE) v.volume = std::min(z, 64); break;
        case 0x0F: v.fadeRate = x, v.fadeEvery = v.fadeTime = std::max(y, 1), v.fadeTo = z; break;
        case 0x11: v.addTime = v.addEvery = x, v.add = int16_t(w), v.from += v.add; break;
        case 0x12: v.length = uint16_t(v.length + int16_t(w)); break;
        case 0x18: v.from += w & 0xFFFE, v.length = uint16_t(v.length - (w >> 1)); break;
        case 0x19: v.addTime = 0, v.from = 0, v.length = 1; break;
        case 0x1C: if (v.note > x) v.step = w; break;
        case 0x1D: if (v.volume > x) v.step = w; break;
        case 0x21: note(v.note, x, y | v.loud << 4, z); break;
        default: break;
      }
    }
  }

  void effects(Voice& v) {
    if (v.addTime) {
      v.from += v.add;
      if (!--v.addTime) v.add = -v.add, v.addTime = v.addEvery;
    }
    if (v.shakeEvery) {
      v.shakeAt += v.shakeWide;
      if (!v.slideRate) v.period = v.wanted * (0x800 + v.shakeAt) / 0x800;
      if (--v.shakeTime <= 0) v.shakeTime = v.shakeEvery, v.shakeWide = -v.shakeWide;
    }
    if (v.slideRate && --v.slideTime <= 0) {
      v.slideTime = v.slideEvery;
      bool there = v.slideFrom == v.wanted;
      if (v.slideFrom > v.wanted) v.slideFrom = v.slideFrom * (256 - v.slideRate) / 256, there = v.slideFrom <= v.wanted;
      else if (v.slideFrom < v.wanted) v.slideFrom = v.slideFrom * (256 + v.slideRate) / 256, there = v.slideFrom >= v.wanted;
      if (there) v.slideRate = 0, v.slideFrom = v.wanted;
      v.period = v.slideFrom;
    }
    if (v.fadeEvery && v.fadeTime-- <= 0) {
      v.fadeTime = v.fadeEvery;
      if (v.volume > v.fadeTo) v.volume = std::max(v.fadeTo, v.volume - v.fadeRate);
      else v.volume = std::min(v.fadeTo, v.volume + v.fadeRate);
      if (v.volume == v.fadeTo) v.fadeEvery = 0;
    }
    if (&v == &v_[0] && fadeStep_ && --fadeTime_ <= 0) {
      fadeTime_ = fadeEvery_, master_ = std::clamp(master_ + fadeStep_, 0, 64);
      if (master_ == fadeTo_) fadeStep_ = 0;
    }
  }

  std::vector<uint8_t> b_;
  size_t steps_ = 0, patterns_ = 0, macros_ = 0;
  std::vector<Song> songs_;
  std::vector<Voice> v_;
  std::vector<Track> t_;
  int silent_ = 0, from_ = 0, to_ = 0, at_ = 0, speed_ = 0, count_ = 0, rounds_ = -1, master_ = 64, fadeTo_ = 64, fadeStep_ = 0, fadeTime_ = 0, fadeEvery_ = 0;
  bool many_ = false;
};

} // namespace

// --- MaxTrax (Dune II, SimAnt, The Legend of Kyrandia) ----------------------------------------------------------------------------

namespace {

struct MaxEvent { int command, parameter, wait, value; };
struct MaxPatch {
  int tune = 0, volume = 0x8000, octaves = 1;
  size_t attack = 0, sustain = 0, at = 0;      // the samples of the highest octave; each one below is twice as long
  std::vector<std::pair<int, int>> rise, fall;  // milliseconds, loudness (0x8000 is full)
};
struct MaxFile { int tempo = 100, flags = 0; std::vector<std::vector<MaxEvent>> songs; std::map<int, MaxPatch> patches; };

// (Everything has to fit to the last byte but a few.)
bool readMaxtrax(const uint8_t* b, size_t size, MaxFile& f) {
  const auto two = [&](size_t at) { return at + 2 <= size ? int(b[at]) << 8 | b[at + 1] : 0; };
  const auto four = [&](size_t at) { return size_t(two(at)) << 16 | size_t(two(at + 2)); };
  if (size < 16 || std::memcmp(b, "MXTX", 4) != 0) return false;
  f.tempo = two(4), f.flags = two(6);
  size_t at = f.flags & 0x8000 ? 8 + 256 : 8;
  const int songs = two(at);
  at += 2;
  if (songs > 256) return false;
  for (int i = 0; i < songs; ++i) {
    const size_t n = four(at);
    at += 4;
    if (at > size || n > (size - at) / 6) return false;
    std::vector<MaxEvent> events(n);
    for (MaxEvent& e : events) e = {b[at], b[at + 1], two(at + 2), two(at + 4)}, at += 6;
    f.songs.push_back(std::move(events));
  }
  const int patches = two(at);
  at += 2;
  if (at > size || patches > 256) return false;
  for (int i = 0; i < patches; ++i) {
    if (at + 20 > size) return false;
    MaxPatch p;
    p.tune = int16_t(two(at + 2)), p.volume = two(at + 4), p.octaves = two(at + 6), p.attack = four(at + 8), p.sustain = four(at + 12);
    const int number = two(at), rise = two(at + 16), fall = two(at + 18);
    at += 20;
    if (p.octaves < 1 || p.octaves > 8 || rise + fall > 512 || at + size_t(rise + fall) * 4 > size) return false;
    for (int k = 0; k < rise + fall; ++k, at += 4) (k < rise ? p.rise : p.fall).emplace_back(two(at), two(at + 2));
    p.at = at;
    if (p.attack > size || p.sustain > size) return false;
    at += (p.attack + p.sustain) * ((size_t(1) << p.octaves) - 1);
    if (at > size) return false;
    f.patches[number] = std::move(p);
  }
  return !f.songs.empty() || !f.patches.empty();
}

class Maxtrax : public AmigaTune {
public:
  Maxtrax(MaxFile file, std::map<int, MaxPatch> patches, const uint8_t* samples, size_t sampleSize) : f_(std::move(file)) {
    if (!patches.empty()) f_.patches = std::move(patches);
    // (Four bytes of silence in front.)
    memory.assign(4, 0);
    memory.insert(memory.end(), reinterpret_cast<const int8_t*>(samples), reinterpret_cast<const int8_t*>(samples) + sampleSize);
    for (size_t i = 0; i < f_.songs.size(); ++i)
      if (std::any_of(f_.songs[i].begin(), f_.songs[i].end(), [](const MaxEvent& e) { return e.command < 0x80; })) songs_.push_back(i);
  }
  int songs() const override { return int(songs_.size()); }

  void start(int song) override {
    voices.assign(4, {}), v_.assign(4, {}), c_.assign(16, {}), back_.clear();
    // (A channel that never says which samples it wants has those of its own number.)
    for (size_t i = 0; i < c_.size(); ++i) c_[i].patch = int(i);
    for (size_t i = 0; i < 4; ++i) voices[i].pan = i == 0 || i == 3 ? 0.3f : 0.7f;
    ended = song < 0 || size_t(song) >= songs_.size(), placed = false, notes = 0, silent_ = 0;
    song_ = ended ? 0 : songs_[size_t(song)], at_ = 0, now_ = 0, tempo_ = std::max(f_.tempo, 1), tempoFrom_ = tempoTo_ = tempo_, tempoLeft_ = tempoWhole_ = 0;
    due_ = ended || f_.songs[song_].empty() ? 0 : f_.songs[song_][0].wait;
  }

  void tick() override {
    const auto& events = f_.songs[song_];
    // (192 steps to a beat.)
    const double steps = tempo_ * 192 / 60 / hertz;
    now_ += steps;
    if (tempoLeft_ > 0) tempoLeft_ -= steps, tempo_ = tempoLeft_ <= 0 ? tempoTo_ : tempoTo_ + (tempoFrom_ - tempoTo_) * tempoLeft_ / tempoWhole_;
    for (int tries = 0; at_ < events.size() && due_ <= now_ && tries < 10000; ++tries) {
      const MaxEvent e = events[at_];
      const double when = due_;
      event(e, when);
      if (++at_ < events.size()) due_ += events[at_].wait;
    }
    bool heard = false;
    for (size_t i = 0; i < 4; ++i) heard = sound(v_[i], voices[i]) || heard;
    if (at_ >= events.size()) {
      silent_ += heard ? 1 : 25;
      if (silent_ > 400) ended = true;
    }
  }

private:
  struct Channel { int patch = 0, volume = 128, shake = 0, last = -1; double bend = 0, range = 24; bool held = false, mono = false; };
  struct Voice {
    int channel = -1, note = 0, loud = 128, stage = 0;   // 1 rising, 2 going on, 3 let go
    const MaxPatch* patch = nullptr;
    double until = 0, level = 0, step = 0, left = 0, age = 0;
    size_t next = 0;
    int octave = 0;
    bool over = false;
  };

  void event(const MaxEvent& e, double when) {
    if (e.command < 0x80) { note(e.command, e.parameter & 15, (e.parameter & 0xF0) >> 1, when + e.value); return; }
    Channel& c = c_[size_t(e.parameter & 15)];
    switch (e.command) {
      case 0x80:
        tempoFrom_ = tempo_, tempoTo_ = std::max(e.parameter, 1), tempoWhole_ = tempoLeft_ = e.value;
        if (!e.value) tempo_ = tempoTo_;
        break;
      case 0xC0: c.patch = e.value; break;
      case 0xE0: c.bend = ((((e.value & 0x7F00) >> 1) | (e.value & 0x7F)) - 0x2000) / 8192.0; break;
      case 0xB0: {
        const int x = e.value & 0xFF;
        switch (e.value >> 8) {
          case 0x01: c.shake = x; break;
          case 0x06: c.range = std::clamp(x, 1, 24); break;
          case 0x07: c.volume = x ? x + 1 : 0; break;
          case 0x40:
            c.held = x & 0x40;
            if (!c.held) for (Voice& v : v_) if (v.over && v.channel == e.parameter % 16 && v.stage < 3) letGo(v);
            break;
          case 0x79: c.volume = 128, c.shake = 0, c.bend = 0, c.held = false; break;
          case 0x7B: for (Voice& v : v_) if (v.stage && v.channel == e.parameter % 16) letGo(v); break;
          case 0x7E: c.mono = true; break;
          case 0x7F: c.mono = false; break;
          default: break;
        }
        break;
      }
      case 0xA0:
        // (Parts that are repeated, up to four deep.)
        // (Eight times and more: for ever. Only the player counts on.)
        if (e.value >> 8 == 2 && back_.size() < 4) {
          back_.push_back({at_, e.value & 0xFF});
          if ((e.value & 0xFF) >= 8) placed = true, place = at_;
        }
        if (e.value >> 8 == 3 && !back_.empty()) {
          if (back_.back().second-- > 0) {
            at_ = back_.back().first;
            if ((f_.songs[song_][at_].value & 0xFF) >= 8) placed = true, place = at_, ++back_.back().second;
          } else back_.pop_back();
        }
        break;
      default: break;
    }
  }

  void note(int number, int channel, int loud, double until) {
    Channel& c = c_[size_t(channel)];
    const auto patch = f_.patches.find(c.patch);
    if (patch == f_.patches.end() || !(patch->second.attack + patch->second.sustain)) return;
    // Which voice: the channel's own if it plays alone, a silent one, one let go, or the oldest.
    int best = -1;
    double worth = -1;
    for (int i = 0; i < 4; ++i) {
      const Voice& v = v_[size_t(i)];
      double w = !v.stage ? 3000 : v.stage == 3 ? 2000 - v.level * 500 : std::min(v.age, 999.0);
      if (v.stage && v.channel == channel && (c.mono || v.note == number)) w = 5000;
      if (c.last == i) w += !v.stage ? 1 : 0;
      if (w > worth) worth = w, best = i;
    }
    Voice& v = v_[size_t(best)];
    v = Voice{};
    c.last = best;
    v.channel = channel, v.note = number, v.patch = &patch->second, v.until = until, v.loud = f_.flags & 2 ? loud + 1 : 128, v.stage = 1;
    double p = tone(v);
    while (p >= 508.7 && v.octave + 1 < v.patch->octaves) p /= 2, ++v.octave;
    AmigaVoice& out = voices[size_t(best)];
    const int64_t from = 4 + int64_t(v.patch->at + (v.patch->attack + v.patch->sustain) * ((size_t(1) << v.octave) - 1));
    const int64_t attack = int64_t(v.patch->attack << v.octave), sustain = int64_t(v.patch->sustain << v.octave);
    out.from = attack ? from : from, out.length = attack ? attack : sustain;
    out.begin();
    if (sustain) out.from = from + attack, out.length = sustain;
    else out.from = 0, out.length = 2;
    if (v.patch->rise.empty()) v.level = v.patch->volume / 32768.0, v.stage = 2;
    ++notes;
  }

  // (Note 45 with the shortest samples is a period of 1,017.4.)
  double tone(const Voice& v) const {
    const Channel& c = c_[size_t(v.channel)];
    double semitones = v.note - 45 + v.patch->tune / 24.0 + c.bend * c.range;
    if (c.shake) semitones += std::sin(v.age * 2 * 3.14159265 * 5) * c.shake / 128.0 * 0.5;
    return 1017.43 * std::exp2(-semitones / 12);
  }

  static void letGo(Voice& v) { v.stage = 3, v.next = 0, v.left = 0, v.step = 0; }

  bool sound(Voice& v, AmigaVoice& out) {
    if (!v.stage) { out.volume = 0, out.on = false; return false; }
    if (v.stage < 3 && now_ >= v.until && !v.over) { v.over = true; if (!c_[size_t(v.channel)].held) letGo(v); }
    const auto& way = v.stage == 3 ? v.patch->fall : v.patch->rise;
    if (v.stage != 2) {
      double ms = 1000 / hertz;
      while (ms > 0 && v.stage != 2 && v.stage) {
        if (v.left <= 0) {
          if (v.next >= way.size()) { if (v.stage == 1) { v.stage = 2; break; } v.stage = 0; break; }
          const auto [time, goal] = way[v.next++];
          v.left = time, v.step = time > 0 ? (goal / 32768.0 - v.level) / time : 0;
          if (time <= 0) { v.level = goal / 32768.0; continue; }
        }
        const double part = std::min(ms, v.left);
        v.level += v.step * part, v.left -= part, ms -= part;
      }
      // (Silent after the last step of letting go.)
      if (!v.stage) { out.on = false, out.volume = 0; return false; }
    }
    v.age += 1 / hertz;
    out.period = std::max(tone(v) / double(1 << v.octave), 113.0);
    out.volume = std::clamp(int(64 * std::clamp(v.level, 0.0, 1.0) * v.loud / 128 * c_[size_t(v.channel)].volume / 128 + 0.5), 0, 64);
    return out.nowLength > 4;
  }

  MaxFile f_;
  std::vector<size_t> songs_;
  std::vector<Voice> v_;
  std::vector<Channel> c_;
  std::vector<std::pair<size_t, int>> back_;
  size_t song_ = 0, at_ = 0;
  double now_ = 0, due_ = 0, tempo_ = 100, tempoFrom_ = 100, tempoTo_ = 100, tempoLeft_ = 0, tempoWhole_ = 0;
  int silent_ = 0;
};

} // namespace

bool maxtraxParts(const uint8_t* b, size_t size, MaxtraxParts& parts) {
  MaxFile f;
  if (!readMaxtrax(b, size, f)) return false;
  parts.songs = int(f.songs.size());
  for (const auto& [number, patch] : f.patches) parts.has.push_back(number);
  std::set<int> wants;
  for (const auto& song : f.songs) for (const MaxEvent& e : song) if (e.command == 0xC0) wants.insert(e.value);
  parts.wants.assign(wants.begin(), wants.end());
  return true;
}

std::unique_ptr<AmigaTune> maxtraxTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize) {
  MaxFile f, s;
  if (!readMaxtrax(song, size, f) || !readMaxtrax(samples, sampleSize, s) || s.patches.empty()) return nullptr;
  auto tune = std::make_unique<Maxtrax>(std::move(f), std::move(s.patches), samples, sampleSize);
  return tune->songs() ? std::move(tune) : nullptr;
}

// --- Richard Joseph's (Sensible Software, The Bitmap Brothers) -------------------------------------------------------------------

namespace {

class Rjp : public AmigaTune {
public:
  Rjp(const uint8_t* b, size_t size, const uint8_t* samples, size_t sampleSize) {
    memory.assign(reinterpret_cast<const int8_t*>(samples), reinterpret_cast<const int8_t*>(samples) + sampleSize);
    if (sampleSize >= 4 && std::memcmp(samples, "RJP1", 4) == 0) base_ = 4;
    // Seven parts, each with its size in front: instruments, envelopes, songs, where the orders and the patterns are, orders, patterns.
    size_t at = 8;
    for (auto& part : part_) {
      if (at + 4 > size) return;
      const size_t n = size_t(b[at]) << 24 | size_t(b[at + 1]) << 16 | size_t(b[at + 2]) << 8 | b[at + 3];
      if (n > size - at - 4) return;
      part.assign(b + at + 4, b + at + 4 + n), at += 4 + n;
    }
    std::set<uint32_t> known;
    for (size_t i = 0; i + 4 <= part_[kSongs].size(); i += 4) {
      const uint32_t four = big(part_[kSongs], i);
      if (four && known.insert(four).second) songs_.push_back(four);
    }
  }
  int songs() const override { return int(songs_.size()); }

  void start(int song) override {
    voices.assign(4, {}), v_.assign(4, {});
    for (size_t i = 0; i < 4; ++i) voices[i].pan = i == 0 || i == 3 ? 0.3f : 0.7f;
    ended = song < 0 || size_t(song) >= songs_.size(), placed = false, notes = 0, silent_ = 0, steps_ = 0, roundFrom = roundTo = -1;
    if (ended) return;
    for (size_t i = 0; i < 4; ++i) {
      const uint32_t n = songs_[size_t(song)] >> (24 - i * 8) & 0xFF;
      if (n && size_t(n) * 4 + 4 <= part_[kOrderPlaces].size()) v_[i].order = big(part_[kOrderPlaces], n * 4), v_[i].runs = true;
    }
  }

  void tick() override {
    bool began = false, going = false;
    ++steps_;
    for (size_t i = 0; i < 4; ++i) {
      if (v_[i].runs && --v_[i].wait <= 0) began = commands(v_[i], voices[i]) || began;
      going = going || v_[i].runs;
    }
    for (size_t i = 0; i < 4; ++i) sound(v_[i], voices[i]);
    if (!going) {
      bool heard = false;
      for (const AmigaVoice& v : voices) heard = heard || (v.on && v.volume > 0 && v.nowLength > 4);
      silent_ += heard ? 1 : 50;
      if (silent_ > 250) ended = true;
    } else if (began) {
      if (roundFrom < 0) {
        const Voice* longest = nullptr;
        bool known = true;
        for (const Voice& v : v_) if (v.runs) {
          known = known && v.roundTo >= 0;
          if (!longest || v.roundTo - v.roundFrom > longest->roundTo - longest->roundFrom) longest = &v;
        }
        if (known && longest) roundFrom = longest->roundFrom, roundTo = longest->roundTo;
      }
      placed = true, place = 14695981039346656037ull;
      for (const Voice& v : v_) for (const uint64_t x : {uint64_t(v.runs ? v.order : 0), uint64_t(v.runs ? v.at : 0), uint64_t(v.runs ? v.wait : 0), uint64_t(v.speed)}) place = (place ^ x) * 1099511628211ull;
    }
  }

private:
  enum { kInstruments, kEnvelopes, kSongs, kOrderPlaces, kPatternPlaces, kOrders, kPatterns };
  struct Wave { int64_t from = 0, start = 0, end = 0, at = 0; bool on = false; };
  struct Voice {
    bool runs = false;
    size_t order = 0, at = 0;              // the next byte of the order and of the pattern
    int wait = 1, speed = 6, length = 1;
    size_t instrument = 0, envelope = 0;
    int loud = 64, volume = 0;
    int stage = 0, goal = 0, change = 0, left = 0, whole = 0;   // the envelope: 1 rising, 2 falling, 3 let go
    double period = 0;
    int slides = 0; double slid = 0, slide = 0;
    Wave shake, tremble;
    std::map<size_t, int64_t> been;        // where in the order it was, and when
    int64_t roundFrom = -1, roundTo = -1;
  };
  static uint32_t big(const std::vector<uint8_t>& b, size_t at) { return at + 4 <= b.size() ? uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3] : 0; }
  static int two(const std::vector<uint8_t>& b, size_t at) { return at + 2 <= b.size() ? b[at] << 8 | b[at + 1] : 0; }
  int envelope(const Voice& v, size_t i) const { const auto& e = part_[kEnvelopes]; return v.envelope + i < e.size() ? e[v.envelope + i] : 0; }

  // The order's next pattern; false: it is over.
  bool next(Voice& v) {
    const auto& o = part_[kOrders];
    for (int tries = 0; tries < 64; ++tries) {
      if (v.order >= o.size()) return false;
      if (const int n = o[v.order++]) {
        if (v.roundTo < 0) if (const auto [was, first] = v.been.emplace(v.order, steps_); !first) v.roundFrom = was->second, v.roundTo = steps_;
        v.at = big(part_[kPatternPlaces], size_t(n) * 4);
        return size_t(n) * 4 + 4 <= part_[kPatternPlaces].size() && v.at < part_[kPatterns].size();
      }
      const int back = v.order < o.size() ? o[v.order] : 0;
      if (!back) return false;
      if (back & 0x80) {
        // (As often as it says: the count is kept in the place itself.)
        if (v.order + 1 >= o.size() || !o[v.order + 1]) return false;
        v.order += 2;
      } else if (size_t(back) <= v.order) v.order -= size_t(back);
      else return false;
    }
    return false;
  }

  // Reads on until something has to wait; true: a new pattern began.
  bool commands(Voice& v, AmigaVoice& out) {
    const auto& p = part_[kPatterns];
    bool began = false;
    const auto stop = [&] { v.runs = false; letGo(v); };
    if (!v.at && !v.instrument && !v.period) { if (!next(v)) { stop(); return true; } began = true; }
    for (int tries = 0; tries < 2000; ++tries) {
      if (v.at >= p.size()) { stop(); return began; }
      const int c = p[v.at++], x = v.at < p.size() ? p[v.at] : 0;
      if (c < 0x80) {
        // (The notes run downwards from B within each of the three octaves.)
        static const int periods[36] = {453, 480, 508, 538, 570, 604, 640, 678, 720, 762, 808, 856, 226, 240, 254, 269, 285, 302, 320, 339, 360, 381, 404, 428, 113, 120, 127, 135, 143, 151, 160, 170, 180, 190, 202, 214};
        if (c / 2 < 36 && v.instrument) note(v, out, periods[c / 2]);
        v.wait = v.speed * v.length;
        return began;
      }
      switch (c & 7) {
        case 0: if (!next(v)) { stop(); return true; } began = true; break;
        case 1: letGo(v); v.wait = v.speed * v.length; return began;
        case 2: v.speed = std::max(x, 1), ++v.at; break;
        case 3: v.length = std::max(x, 1), ++v.at; break;
        case 4: if (x) instrument(v, size_t(x) * 32); ++v.at; break;
        case 5: v.loud = x, ++v.at; break;
        case 6: v.slides = x, v.slide = double(int32_t(big(p, v.at + 1))) / 65536, v.slid = 0, v.at += 5; break;
        default: v.wait = v.speed * v.length; return began;
      }
    }
    stop();
    return began;
  }

  void instrument(Voice& v, size_t at) {
    const auto& b = part_[kInstruments];
    if (at + 32 > b.size()) return;
    v.loud = two(b, at + 14);
    if (at == v.instrument) return;
    v.instrument = at, v.envelope = size_t(two(b, at + 12));
    const auto wave = [&](size_t from, size_t start, size_t length) {
      Wave w;
      w.from = base_ + int64_t(big(b, from)), w.on = big(b, from) != 0;
      w.start = int64_t(two(b, start)) * 2, w.end = w.start + int64_t(two(b, length)) * 2, w.at = w.start;
      return w;
    };
    v.shake = wave(at + 4, at + 24, at + 26), v.tremble = wave(at + 8, at + 28, at + 30);
  }

  void note(Voice& v, AmigaVoice& out, int period) {
    const auto& b = part_[kInstruments];
    const int64_t wave = base_ + int64_t(big(b, v.instrument));
    v.period = period, v.slides = 0, v.slid = 0;
    v.shake.at = v.shake.start, v.tremble.at = v.tremble.start;
    towards(v, 1, envelope(v, 1), envelope(v, 1) - envelope(v, 0), envelope(v, 2));
    out.from = wave + two(b, v.instrument + 16) * 2, out.length = std::max(two(b, v.instrument + 18), 1) * 2;
    out.begin();
    out.from = wave + two(b, v.instrument + 20) * 2, out.length = std::max(two(b, v.instrument + 22), 1) * 2;
    ++notes;
  }
  static void towards(Voice& v, int stage, int goal, int change, int ticks) { v.stage = stage, v.goal = goal, v.change = change, v.left = v.whole = ticks; }
  void letGo(Voice& v) { if (v.stage != 3) towards(v, 3, 0, -v.volume, envelope(v, 5)); }

  void sound(Voice& v, AmigaVoice& out) {
    if (v.stage) {
      if (v.left > 0) { v.volume = std::clamp(v.goal - v.change * v.left / v.whole, 0, 64), --v.left; }
      else {
        v.volume = std::clamp(v.goal, 0, 64);
        if (v.stage == 1) towards(v, 2, envelope(v, 3), envelope(v, 3) - envelope(v, 1), envelope(v, 4));
        else v.stage = 0;
      }
    }
    const auto wave = [&](Wave& w) {
      const int64_t p = w.from + w.at;
      const int x = p >= 0 && p < int64_t(memory.size()) ? memory[size_t(p)] : 0;
      if (++w.at >= w.end) w.at = w.start;
      return x;
    };
    double volume = v.volume * v.loud / 64.0, period = v.period;
    if (v.shake.on) { double m = -wave(v.shake) * v.period / 128; period += m < 0 ? m / 2 : m; }
    if (v.tremble.on) volume += wave(v.tremble) * volume / 128;
    if (v.slides > 0) --v.slides, v.slid += v.slide;
    out.period = std::max(period + v.slid, 0.0);
    out.volume = std::clamp(int(volume + 0.5), 0, 64);
  }

  std::vector<uint8_t> part_[7];
  std::vector<uint32_t> songs_;
  std::vector<Voice> v_;
  int64_t base_ = 0, steps_ = 0;
  int silent_ = 0;
};

} // namespace

std::pair<size_t, size_t> rjpSizes(const uint8_t* b, size_t size) {
  const auto big = [&](size_t at) { return size_t(b[at]) << 24 | size_t(b[at + 1]) << 16 | size_t(b[at + 2]) << 8 | b[at + 3]; };
  if (size < 64 || std::memcmp(b, "RJP1SMOD", 8) != 0) return {0, 0};
  size_t at = 8, need = 0;
  for (int i = 0; i < 7; ++i) {
    if (at + 4 > size || big(at) > size - at - 4) return {0, 0};
    const size_t n = big(at);
    if (i == 0) for (size_t k = at + 4; k + 32 <= at + 4 + n; k += 32) need = std::max(need, big(k) + ((size_t(b[k + 16]) << 8 | b[k + 17]) + (size_t(b[k + 18]) << 8 | b[k + 19])) * 2);
    at += 4 + n;
  }
  return {at, need + 4};
}

std::unique_ptr<AmigaTune> rjpTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize) {
  if (size < 64 || std::memcmp(song, "RJP1SMOD", 8) != 0 || sampleSize < 16) return nullptr;
  auto tune = std::make_unique<Rjp>(song, size, samples, sampleSize);
  return tune->songs() ? std::move(tune) : nullptr;
}

std::unique_ptr<AmigaTune> tfmxTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize) {
  if (size < 0x200 || std::memcmp(song, "TFMX", 4) != 0 || sampleSize < 16) return nullptr;
  auto tune = std::make_unique<Tfmx>(song, size, samples, sampleSize);
  return tune->songs() ? std::move(tune) : nullptr;
}

} // namespace gamemusic
