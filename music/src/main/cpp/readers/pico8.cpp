// PICO-8 carts. How the console turns a pattern into sound (its eight waves, effects, filters and what follows what) is as
// zepto8 worked it out from the console's own recordings (Sam Hocevar, WTFPL) and FAKE-08 carried on (MIT).
#include "pico8.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>

namespace gamemusic {

namespace {

constexpr size_t kMusic = 0x3100, kSounds = 0x3200, kCode = 0x4300, kWhole = 0x8000;
constexpr int kRate = 22050, kTick = 183;  // samples of one step of an effect's speed
constexpr double kFade = 8;

class Bytes : public Source {
public:
  explicit Bytes(std::vector<uint8_t> b) : bytes_(std::move(b)) {}
  int64_t size() const override { return int64_t(bytes_.size()); }
  bool read(int64_t offset, void* to, size_t length) override {
    if (!liesIn(offset, length, size())) return false;
    std::memcpy(to, bytes_.data() + offset, length);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

// --- The cart ----------------------------------------------------------------------------------------------------------

// The 160 x 205 picture's lowest two bits of every colour; empty when it is no cart.
std::vector<uint8_t> fromPicture(const std::vector<uint8_t>& png) {
  constexpr size_t kWide = 160, kHigh = 205, kRow = kWide * 4 + 1;
  std::vector<uint8_t> packed;
  bool right = false;
  for (size_t at = 8; at + 12 <= png.size();) {
    const size_t length = be32(&png[at]);
    if (length > png.size() - at - 12) break;
    const uint8_t* body = &png[at + 8];
    if (!std::memcmp(&png[at + 4], "IHDR", 4)) {
      right = length >= 13 && be32(body) == kWide && be32(body + 4) == kHigh && body[8] == 8 && body[9] == 6 && body[12] == 0;
      if (!right) return {};
    } else if (!std::memcmp(&png[at + 4], "IDAT", 4)) {
      packed.insert(packed.end(), body, body + length);
    }
    at += length + 12;
  }
  std::vector<uint8_t> rows(kRow * kHigh);
  uLongf size = uLongf(rows.size());
  if (!right || packed.empty() || uncompress(rows.data(), &size, packed.data(), uLong(packed.size())) != Z_OK || size != rows.size()) return {};
  for (size_t y = 0; y < kHigh; ++y) {
    uint8_t* row = &rows[y * kRow + 1];
    const uint8_t* above = y ? row - kRow : nullptr;
    const int filter = row[-1];
    for (size_t x = 0; x < kWide * 4; ++x) {
      const int a = x >= 4 ? row[x - 4] : 0, b = above ? above[x] : 0, c = above && x >= 4 ? above[x - 4] : 0;
      int guess = 0;
      if (filter == 1) guess = a;
      else if (filter == 2) guess = b;
      else if (filter == 3) guess = (a + b) / 2;
      else if (filter == 4) {
        const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
        guess = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      } else if (filter) return {};
      row[x] = uint8_t(row[x] + guess);
    }
  }
  std::vector<uint8_t> cart(kWhole);
  for (size_t i = 0; i < kWhole; ++i) {
    const uint8_t* p = &rows[i / kWide * kRow + 1 + i % kWide * 4];
    cart[i] = uint8_t((p[3] & 3) << 6 | (p[0] & 3) << 4 | (p[1] & 3) << 2 | (p[2] & 3));
  }
  return cart;
}

// The program as text: as it is, or packed in the old way or the new one.
std::string programOf(const uint8_t* p, size_t size) {
  std::string out;
  if (size < 8) return out;
  if (!std::memcmp(p, "\0pxa", 4)) {
    const size_t whole = be16(p + 4);
    size_t bit = 64;
    auto take = [&](int n) {
      unsigned v = 0;
      for (int i = 0; i < n; ++i, ++bit) if (bit / 8 < size) v |= unsigned(p[bit / 8] >> (bit & 7) & 1) << i;
      return v;
    };
    std::array<uint8_t, 256> order;
    for (int i = 0; i < 256; ++i) order[size_t(i)] = uint8_t(i);
    while (out.size() < whole && bit / 8 < size) {
      if (take(1)) {
        int ones = 0;
        while (ones < 5 && take(1)) ++ones;
        const size_t at = take(4 + ones) + (((1u << ones) - 1) << 4);
        if (at > 255) break;
        const uint8_t c = order[at];
        std::copy_backward(order.begin(), order.begin() + std::ptrdiff_t(at), order.begin() + std::ptrdiff_t(at) + 1);
        order[0] = c;
        out += char(c);
        continue;
      }
      const int wide = take(1) ? take(1) ? 5 : 10 : 15;
      const size_t back = take(wide) + 1;
      if (wide == 10 && back == 1) {
        for (unsigned c = take(8); c && bit / 8 < size; c = take(8)) out += char(c);
        continue;
      }
      size_t length = 3;
      for (unsigned part = 7; part == 7 && bit / 8 < size;) part = take(3), length += part;
      if (back > out.size()) break;
      for (size_t i = 0; i < length; ++i) out += out[out.size() - back];
    }
    return out;
  }
  if (!std::memcmp(p, ":c:\0", 4)) {
    static const char kSigns[] = "\n 0123456789abcdefghijklmnopqrstuvwxyz!#%(){}[]<>+=/*:;.,~_";
    const size_t whole = be16(p + 4);
    for (size_t at = 8; at < size && out.size() < whole;) {
      const uint8_t b = p[at++];
      if (!b) {
        if (at < size) out += char(p[at++]);
      } else if (b < 0x3C) {
        out += kSigns[b - 1];
      } else if (at < size) {
        const uint8_t d = p[at++];
        const size_t back = size_t(b - 0x3C) * 16 + (d & 15), length = size_t(d >> 4) + 2;
        if (!back || back > out.size()) break;
        for (size_t i = 0; i < length; ++i) out += out[out.size() - back];
      }
    }
    return out;
  }
  return std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), size));
}

int hexOf(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// The text kind: "__sfx__" and "__music__" hold what the memory holds, in other words.
std::vector<uint8_t> fromText(const std::string& text) {
  std::vector<uint8_t> cart(kCode);
  std::memset(&cart[kMusic], 0x40, 256);
  std::string part, program;
  size_t row = 0;
  for (size_t from = 0; from < text.size();) {
    size_t to = text.find('\n', from);
    if (to == std::string::npos) to = text.size();
    std::string line = text.substr(from, to - from);
    from = to + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.size() > 4 && line.compare(0, 2, "__") == 0 && line.compare(line.size() - 2, 2, "__") == 0 && line.find(' ') == std::string::npos) {
      part = line, row = 0;
      continue;
    }
    auto digit = [&](size_t i) { return i < line.size() ? std::max(0, hexOf(line[i])) : 0; };
    auto two = [&](size_t i) { return uint8_t(digit(i) << 4 | digit(i + 1)); };
    if (part == "__lua__") {
      program += line + "\n";
    } else if (part == "__sfx__" && line.size() >= 168 && row < 64) {
      uint8_t* s = &cart[kSounds + 68 * row++];
      for (size_t n = 0; n < 32; ++n) {
        const size_t i = 8 + 5 * n;
        const int wave = digit(i + 2);
        s[2 * n] = uint8_t((two(i) & 63) | (wave & 3) << 6);
        s[2 * n + 1] = uint8_t((wave >> 2 & 1) | (digit(i + 3) & 7) << 1 | (digit(i + 4) & 7) << 4 | (wave >> 3) << 7);
      }
      for (size_t k = 0; k < 4; ++k) s[64 + k] = two(2 * k);
    } else if (part == "__music__" && line.size() >= 11 && row < 64) {
      const int flags = two(0);
      uint8_t* m = &cart[kMusic + 4 * row++];
      for (size_t k = 0; k < 4; ++k) m[k] = uint8_t((two(3 + 2 * k) & 0x7F) | (flags >> k & 1) << 7);
    }
  }
  cart.insert(cart.end(), program.begin(), program.end());
  return cart;
}

// --- What a song is ----------------------------------------------------------------------------------------------------

struct Cart {
  std::vector<uint8_t> memory;  // up to kCode
  const uint8_t* pattern(int n) const { return &memory[kMusic + 4 * size_t(n)]; }
  const uint8_t* sound(int n) const { return &memory[kSounds + 68 * size_t(n)]; }
  bool begins(int n) const { return pattern(n)[0] & 0x80; }
  bool turns(int n) const { return pattern(n)[1] & 0x80; }
  bool stops(int n) const { return pattern(n)[2] & 0x80; }
  bool empty(int n) const { return (pattern(n)[0] & pattern(n)[1] & pattern(n)[2] & pattern(n)[3] & 0x40) != 0; }
  bool audible(int n) const {
    for (int c = 0; c < 4; ++c) {
      const int s = pattern(n)[c] & 0x7F;
      if (s < 64) for (int i = 0; i < 32; ++i) if (sound(s)[2 * i + 1] & 0x0E) return true;
    }
    return false;
  }
  // In steps of kTick samples: the first effect that does not go round says it; if all do, the slowest.
  int length(int n) const {
    int around = 0;
    for (int c = 0; c < 4; ++c) {
      const int which = pattern(n)[c];
      if (which & 0x40) continue;
      const uint8_t* s = sound(which & 63);
      const int speed = std::max<int>(1, s[65]), from = s[66] & 0x7F, to = s[67];
      if (to > from) around = std::max(around, 32 * speed);
      else return (to == 0 && from > 0 ? std::min(32, from) : 32) * speed;
    }
    return std::max(1, around);
  }
  int next(int n) const {
    if (stops(n)) return -1;
    if (turns(n)) {
      int to = n;
      while (to > 0 && !begins(to)) --to;
      return to;
    }
    return n + 1 < 64 && !empty(n + 1) ? n + 1 : -1;
  }
};

bool cartOf(Source& source, Cart& cart) {
  cart.memory.resize(kCode);
  return source.size() >= int64_t(kCode) && source.read(0, cart.memory.data(), kCode);
}

std::string programIn(Source& source) {
  std::string text(size_t(std::clamp<int64_t>(source.size() - int64_t(kCode), 0, 1 << 20)), '\0');
  if (!text.empty() && !source.read(int64_t(kCode), text.data(), text.size())) text.clear();
  return text;
}

// The patterns in the order they sound, each once, and the place in it where it goes round to (-1: it ends).
std::vector<int> walk(const Cart& cart, int from, int& round) {
  std::vector<int> all;
  round = -1;
  for (int n = from; n >= 0 && !cart.empty(n);) {
    const auto was = std::find(all.begin(), all.end(), n);
    if (was != all.end()) {
      round = int(was - all.begin());
      break;
    }
    all.push_back(n);
    n = cart.next(n);
  }
  return all;
}

// --- The sound ---------------------------------------------------------------------------------------------------------

struct Shelf {  // a filter that takes some of the heights away (the Audio EQ Cookbook's high shelf)
  float c1, c2, c3, c4, c5, in1 = 0, in2 = 0, out1 = 0, out2 = 0;
  Shelf(float hertz, float decibels) {
    const float w = 6.283185307f * hertz / kRate, a = std::pow(10.f, decibels / 40), alpha = std::sin(w) / 2 * std::sqrt(2.f), q = 2 * std::sqrt(a) * alpha, cosine = std::cos(w);
    const float a0 = (a + 1) - (a - 1) * cosine + q;
    c1 = a * ((a + 1) + (a - 1) * cosine + q) / a0, c2 = -2 * a * ((a - 1) + (a + 1) * cosine) / a0, c3 = a * ((a + 1) + (a - 1) * cosine - q) / a0;
    c4 = 2 * ((a - 1) - (a + 1) * cosine) / a0, c5 = ((a + 1) - (a - 1) * cosine - q) / a0;
  }
  float run(float in) {
    const float out = c1 * in + c2 * in1 + c3 * in2 - c4 * out1 - c5 * out2;
    in2 = in1, in1 = in, out2 = out1, out1 = out;
    return out;
  }
};

float hertz(float key) { return 440.f * std::exp2((key - 33.f) / 12.f); }
float between(float a, float b, float t) { return a + (b - a) * t; }

struct Voice {  // what a channel sounds like at one moment
  float phi = 0, volume = 0, frequency = 0, lastAdvance = 0, lastSample = 0;
  int wave = 0, key = 0, filters = 0;
  int drawn = -1;  // one of the cart's own waves
  bool custom = false;
};

struct Playing {  // an effect on its way
  int sound = -1;
  double offset = 0, time = 0;
  int lastKey = 24;
  float lastVolume = 0;
};

class PicoPlayer : public PackPlayer {
public:
  PicoPlayer(Cart cart, int pattern, bool forever) : cart_(std::move(cart)), forever_(forever) {
    order_ = walk(cart_, pattern, round_);
    int64_t at = 0;
    for (const int n : order_) starts_.push_back(at), at += int64_t(cart_.length(n)) * kTick;
    end_ = at;
    if (order_.empty()) return;
    length_ = round_ < 0 ? end_ : end_ + (end_ - starts_[size_t(round_)]) + int64_t(kFade * kRate);
    begin(0);
  }
  bool ok() const { return !order_.empty(); }
  int rate() const override { return kRate; }
  int64_t position() const override { return at_; }
  int64_t length() const override { return forever_ && round_ >= 0 ? -1 : length_; }
  void seek(int64_t sample) override {
    sample = std::max<int64_t>(0, sample);
    if (!forever_ || round_ < 0) sample = std::min(sample, length_);
    // Where that lies in the song's one time through.
    int64_t in = sample;
    if (in >= end_) {
      if (round_ < 0) in = end_;
      else in = starts_[size_t(round_)] + (in - end_) % (end_ - starts_[size_t(round_)]);
    }
    size_t which = size_t(std::upper_bound(starts_.begin(), starts_.end(), in) - starts_.begin()) - 1;
    for (Channel& c : channels_) c = Channel();
    begin(which);
    for (int64_t left = in - starts_[which]; left > 0; --left) tick();
    at_ = sample;
  }
  int render(int16_t* stereo, int frames) override {
    int done = 0;
    for (; done < frames; ++done, ++at_) {
      if (!(forever_ && round_ >= 0) && at_ >= length_) break;
      float v = tick();
      if (!forever_ && round_ >= 0 && at_ > length_ - int64_t(kFade * kRate)) v *= float(double(length_ - at_) / (kFade * kRate));
      stereo[2 * done] = stereo[2 * done + 1] = int16_t(std::clamp(v, -1.f, 1.f) * 32767);
    }
    return done;
  }

private:
  struct Channel {
    Playing main, custom;
    Voice last, fading;
    float fade = 0;
    int lastWave = 255, lastKey = 255;
    std::array<float, 366> echo2{};
    std::array<float, 732> echo4{};
    size_t echo = 0;
    Shelf damp1{2400, -6}, damp2{1000, -12};
  };
  Cart cart_;
  bool forever_;
  int round_ = -1;
  std::vector<int> order_;
  std::vector<int64_t> starts_;
  int64_t end_ = 0, length_ = 0, at_ = 0, left_ = 0;  // left_: of the pattern that sounds
  size_t which_ = 0;
  bool over_ = false;
  std::array<Channel, 4> channels_;
  uint32_t chance_ = 1;

  float noise() {
    chance_ = chance_ * 1664525u + 1013904223u;
    return float(int32_t(chance_)) / 2147483648.f;
  }

  void begin(size_t which) {
    which_ = which, over_ = false;
    left_ = int64_t(cart_.length(order_[which])) * kTick;
    for (int c = 0; c < 4; ++c) {
      Channel& ch = channels_[size_t(c)];
      const int s = cart_.pattern(order_[which])[c];
      ch.main = Playing();
      ch.lastWave = ch.lastKey = 255;
      if (!(s & 0x40)) ch.main.sound = s & 63;
    }
  }

  // Moves an effect on by one sample and says what it sounds like.
  void step(Playing& p, Voice& v, float factor, bool inner) {
    if (p.sound < 0) return;
    const uint8_t* s = cart_.sound(p.sound);
    const int speed = std::max<int>(1, s[65]), from = s[66] & 0x7F, to = s[67];
    const double each = 1.0 / (double(kTick) * speed), second = double(kRate) * each;
    const double offset = p.offset;
    double next = offset + each;
    const double time = p.time + each;
    const bool around = to > from;
    if (around && next >= to) next = std::fmod(next - from, double(to - from)) + from;
    double end = 32;
    if (!around && inner) {
      // (An instrument is over after its last note; an effect of the song itself waits for its pattern.)
      int last = 0;
      for (int n = 0; n < 32; ++n) if (s[2 * n + 1] & 0x0E) last = n + 1;
      end = std::min<double>(to == 0 && from > 0 ? from : 32, last);
    }
    if (offset < 32) {
      const int note = int(offset), after = int(next);
      auto keyOf = [&](int n) { return s[2 * n] & 63; };
      auto loudOf = [&](int n) { return float(s[2 * n + 1] >> 1 & 7) / 7.f; };
      float volume = loudOf(note), f = hertz(float(keyOf(note))) * factor;
      if (volume > 0) {
        const float t = float(offset - note);
        switch (const int effect = s[2 * note + 1] >> 4 & 7; effect) {
          case 1:
            f = between(hertz(float(p.lastKey)) * factor, f, t);
            if (p.lastVolume > 0) volume = between(p.lastVolume, volume, t);
            break;
          case 2: f = between(f, f * 1.059463094f, float(std::fabs(std::fmod(7.5 * offset / second, 1.0) - 0.5) - 0.25)); break;
          case 3: f *= 1 - t; break;
          case 4: volume *= t; break;
          case 5: volume *= 1 - t; break;
          case 6: case 7: {
            const int m = (speed <= 8 ? 32 : 16) / (effect == 6 ? 4 : 8), n = int(m * 7.5 * offset / second);
            f = hertz(float(keyOf((note & ~3) | (n & 3)))) * factor;
            break;
          }
          default: break;
        }
        v.key = keyOf(note), v.frequency = f, v.volume = volume, v.filters = s[64];
        v.wave = s[2 * note] >> 6 | (s[2 * note + 1] & 1) << 2;
        v.custom = s[2 * note + 1] & 0x80;
        v.phi += f / kRate;
      }
      if (after != note) p.lastKey = keyOf(note), p.lastVolume = loudOf(note);
    }
    p.offset = next, p.time = time;
    if (!around && time >= end) p.sound = -1;
  }

  float shape(Voice& v) {
    const float t = v.phi - std::floor(v.phi);
    const bool noiz = v.filters & 2, buzz = v.filters & 4;
    if (v.drawn >= 0) {
      const auto* w = reinterpret_cast<const int8_t*>(cart_.sound(v.drawn));
      return float(w[int(t * 64) & 63]) / 256.f;
    }
    auto tilted = [&](float a) { return t < a ? 2 * t / a - 1 : 2 * (1 - t) / (1 - a) - 1; };
    switch (v.wave) {
      case 0: {
        const float plain = 1 - std::fabs(4 * t - 2);
        return (buzz ? plain * 0.75f + tilted(0.875f) * 0.25f : plain) * 0.5f;
      }
      case 1: return tilted(buzz ? 0.975f : 0.875f) * 0.5f;
      case 2: {
        const float saw = t < 0.5f ? t : t - 1;
        return 0.653f * (buzz ? saw * 0.83f - (std::fabs(std::fmod(v.phi, 2.f) - 1) < 0.5f ? 0.085f : 0) : saw);
      }
      case 3: return t < (buzz ? 0.4f : 0.5f) ? 0.25f : -0.25f;
      case 4: return t < (buzz ? 0.255f : 0.316f) ? 0.25f : -0.25f;
      case 5: {
        float o = t < 0.5f ? 3 - std::fabs(24 * t - 6) : 1 - std::fabs(16 * t - 12);
        if (buzz) {
          if (t < 0.5f) o = o * 2 + 3;
          o = t < 0.5f && o > -1.875f ? o * 0.2f - 1 : o + 0.5f;
        }
        return o / 9;
      }
      case 6: {
        const float scale = std::max(0.f, v.phi - v.lastAdvance) * 8.858923f;
        const float now = (v.lastSample + scale * noise()) / (1 + scale), low = 1 - float(v.key) / 63;
        v.lastAdvance = v.phi, v.lastSample = now;
        const float loud = now * 1.5f * (1 + low * low);
        return noiz ? loud * 2 * (t < 0.5f ? t : t - 1) : loud;
      }
      default: {
        auto wave = [&](float of) { return of - std::floor(of); };
        float p = 2 - std::fabs(8 * t - 4) + 1 - std::fabs(4 * wave(v.phi * 109.f / 110.f) - 2);
        if (buzz) p += 0.25f - std::fabs(wave(v.phi * 2 + 0.5f) - 0.5f) + 0.125f - std::fabs(0.5f * wave(v.phi * 4) - 0.25f);
        return p / 6;
      }
    }
  }

  float sample(Voice& v) {
    float out = shape(v);
    const int detune = v.filters / 8 % 3;
    if (detune && (v.wave != 6 || v.drawn >= 0)) {
      // A second one beside it, a little or an octave off.
      const bool drawn = v.drawn >= 0;
      const float off = !drawn && v.wave == 0 ? (detune == 1 ? 0.75f : 1.5f) : !drawn && v.wave == 5 ? (detune == 1 ? 200.f / 199 : 800.f / 199) : !drawn && v.wave == 7 ? (detune == 1 ? 0.98f : 400.f / 199) : detune == 1 ? 200.f / 199 : 400.f / 199;
      Voice second = v;
      second.phi *= off;
      if (detune == 2 && v.wave == 5) second.wave = 0;
      out += shape(second) * 0.5f;
    }
    return std::clamp(out * v.volume * 0.5f, -1.f, 1.f);
  }

  float tick() {
    if (over_) return 0;
    if (left_ == 0) {
      if (which_ + 1 < order_.size()) begin(which_ + 1);
      else if (round_ >= 0) begin(size_t(round_));
      else return over_ = true, 0.f;
    }
    --left_;
    float mix = 0;
    for (Channel& ch : channels_) {
      Voice v;
      v.phi = ch.last.phi, v.lastAdvance = ch.last.lastAdvance, v.lastSample = ch.last.lastSample;
      float value = 0;
      const double before = ch.main.offset;
      step(ch.main, v, 1, false);
      bool restart = v.wave != ch.lastWave || v.key != ch.lastKey;
      ch.lastWave = v.wave, ch.lastKey = v.key;
      if (v.volume > 0) {
        if (v.custom) {
          const int inner = v.wave;
          if (cart_.sound(inner)[66] & 0x80) {
            // (Not an effect but 64 steps of a wave the maker drew.)
            v.drawn = inner;
          } else {
            restart = restart || ch.main.offset < before || (ch.custom.sound < 0 && int(before) != int(ch.main.offset));
            if (restart) ch.custom = Playing(), ch.custom.sound = inner;
            v.phi = ch.last.phi;
            const float factor = v.frequency / hertz(24), loud = v.volume;
            v.volume = 0;
            step(ch.custom, v, factor, true);
            v.custom = false;
            v.volume *= loud;
          }
        }
        if (v.volume > 0) value = sample(v);
      }
      // A jump between two notes is smoothed over.
      if (std::fabs(v.volume - ch.last.volume) > 0.1f || std::fabs(v.frequency - ch.last.frequency) > std::min(v.frequency, ch.last.frequency) * 0.01f || v.wave != ch.last.wave || v.drawn != ch.last.drawn) {
        if (ch.fade <= 0) ch.fading = ch.last;
        ch.fade = 1;
        const float whole = std::floor(v.phi);
        v.phi -= whole, v.lastAdvance -= whole;
      }
      ch.last = v;
      const int echo = v.filters / 24 % 3, damp = v.filters / 72 % 3;
      float echo1 = echo == 1, echo2 = echo == 2, damp1 = damp == 1, damp2 = damp == 2;
      if (ch.fade > 0) {
        ch.fading.phi += ch.fading.frequency / kRate;
        value = between(value, sample(ch.fading), ch.fade);
        const int was = ch.fading.filters / 24 % 3, wet = ch.fading.filters / 72 % 3;
        echo1 = between(echo1, was == 1, ch.fade), echo2 = between(echo2, was == 2, ch.fade);
        damp1 = between(damp1, wet == 1, ch.fade), damp2 = between(damp2, wet == 2, ch.fade);
        ch.fade -= 130.f / kRate;
      }
      float &shortEcho = ch.echo2[ch.echo % ch.echo2.size()], &longEcho = ch.echo4[ch.echo % ch.echo4.size()];
      ++ch.echo;
      value += echo1 * shortEcho * 0.5f + echo2 * longEcho * 0.5f;
      shortEcho = longEcho = value;
      value = between(value, ch.damp1.run(value), damp1);
      value = between(value, ch.damp2.run(value), damp2);
      mix += value;
    }
    return mix;
  }
};

} // namespace

std::unique_ptr<Container> openPico(const std::shared_ptr<Source>& image) {
  uint8_t head[24];
  if (!image || image->size() < 200 || image->size() > (4 << 20) || !image->read(0, head, sizeof head)) return nullptr;
  const bool picture = !std::memcmp(head, "\x89PNG\r\n\x1A\n", 8) && be32(head + 16) == 160 && be32(head + 20) == 205;
  if (!picture && std::memcmp(head, "pico-8 cartridge", 16) != 0) return nullptr;
  std::vector<uint8_t> all(size_t(image->size()));
  if (!image->read(0, all.data(), all.size())) return nullptr;
  std::vector<uint8_t> cart = picture ? fromPicture(all) : fromText(std::string(all.begin(), all.end()));
  if (cart.size() < kCode) return nullptr;
  if (picture) {
    const std::string program = programOf(&cart[kCode], cart.size() - kCode);
    cart.resize(kCode);
    cart.insert(cart.end(), program.begin(), program.end());
  }
  const auto size = int64_t(cart.size());
  return std::make_unique<ListedContainer>("PICO-8", std::make_shared<Bytes>(std::move(cart)), std::vector<Entry>{{"rom.p8", 0, size}});
}

std::string picoAuthor(Source& source) {
  const std::string text = programIn(source).substr(0, 400);
  size_t from = 0;
  for (int line = 0; line < 4 && from < text.size(); ++line) {
    size_t to = text.find('\n', from);
    if (to == std::string::npos) to = text.size();
    std::string one = text.substr(from, to - from);
    from = to + 1;
    if (one.compare(0, 2, "--") != 0) continue;
    one.erase(0, 2);
    while (!one.empty() && (one[0] == ' ' || one[0] == '-')) one.erase(0, 1);
    const std::string low = lowerCase(one);
    if (low.compare(0, 3, "by ") != 0 && low.compare(0, 3, "by:") != 0) continue;
    one = one.substr(3);
    while (!one.empty() && one[0] == ' ') one.erase(0, 1);
    // (Only what every screen can write: the console's own small letters are signs above 127.)
    if (one.size() < 2 || one.size() > 60 || std::any_of(one.begin(), one.end(), [](char c) { return c < 32 || c == 127; })) return {};
    while (one.back() == ' ') one.pop_back();
    return one;
  }
  return {};
}

std::vector<PicoSong> picoSongs(Source& source) {
  std::vector<PicoSong> songs;
  Cart cart;
  if (!cartOf(source, cart)) return songs;
  // Many carts keep something else there (pictures, maps): more songs than a cart has, in numbers no song has.
  int odd = 0;
  for (int n = 0; n < 64; ++n) odd += cart.pattern(n)[3] >> 7;
  if (odd > 2) return songs;
  const auto real = [&](int n) {
    for (int c = 0; c < 4; ++c) {
      const int s = cart.pattern(n)[c] & 0x7F;
      if (s < 64 && ((cart.sound(s)[66] & 0x7F) > 64 || cart.sound(s)[67] > 64)) return false;
    }
    return true;
  };
  std::set<int> starts;
  // Where the last one ended, another begins.
  bool inside = false;
  for (int n = 0; n < 64; ++n) {
    if (cart.empty(n) || (!inside && !cart.audible(n))) {
      inside = false;
      continue;
    }
    if (!inside) starts.insert(n);
    inside = !cart.turns(n) && !cart.stops(n);
  }
  // And those the program asks for: "music(12".
  const std::string program = programIn(source);
  for (size_t at = program.find("music("); at != std::string::npos; at = program.find("music(", at + 6)) {
    if (at && (std::isalnum(static_cast<unsigned char>(program[at - 1])) || program[at - 1] == '_')) continue;
    size_t i = at + 6;
    while (i < program.size() && program[i] == ' ') ++i;
    int n = 0, digits = 0;
    for (; i < program.size() && std::isdigit(static_cast<unsigned char>(program[i])) && digits < 3; ++i, ++digits) n = n * 10 + program[i] - '0';
    while (i < program.size() && program[i] == ' ') ++i;
    if (digits && n < 64 && i < program.size() && (program[i] == ')' || program[i] == ',') && !cart.empty(n)) starts.insert(n);
  }
  std::set<std::vector<uint8_t>> had;
  for (const int from : starts) {
    int round = -1;
    const std::vector<int> order = walk(cart, from, round);
    PicoSong song;
    song.pattern = from;
    std::vector<uint8_t> shape{uint8_t(round + 1)};
    std::set<int> notes;
    int64_t at = 0, again = 0;
    for (size_t i = 0; i < order.size(); ++i) {
      if (int(i) == round) again = at;
      at += int64_t(cart.length(order[i])) * kTick;
      for (int c = 0; c < 4; ++c) {
        const int s = cart.pattern(order[i])[c] & 0x7F;
        shape.push_back(uint8_t(s));
        if (s < 64) for (int k = 0; k < 32; ++k) if (cart.sound(s)[2 * k + 1] & 0x0E) notes.insert(cart.sound(s)[2 * k] & 63);
      }
    }
    if (notes.empty() || !std::all_of(order.begin(), order.end(), real) || !had.insert(shape).second) continue;
    song.seconds = double(at) / kRate, song.loop = round < 0 ? -1 : double(again) / kRate, song.notes = int(notes.size());
    songs.push_back(song);
  }
  return songs;
}

std::unique_ptr<PackPlayer> openPicoSong(const std::shared_ptr<Source>& source, int pattern, bool forever) {
  Cart cart;
  if (!source || pattern < 0 || pattern > 63 || !cartOf(*source, cart)) return nullptr;
  auto player = std::make_unique<PicoPlayer>(std::move(cart), pattern, forever);
  return player->ok() ? std::move(player) : nullptr;
}

} // namespace gamemusic
