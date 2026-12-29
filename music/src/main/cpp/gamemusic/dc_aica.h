// The Dreamcast's sound chip (AICA) as the two players for note music use it (dc_msb.cpp, dc_dtpk.cpp): its voices with
// their envelopes, filters and vibrato, and its effect processor.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "internal.h"

namespace gamemusic {
namespace aica {

using Bytes = std::vector<uint8_t>;

inline uint32_t get32(const Bytes& b, size_t at) { return at + 4 <= b.size() ? le32(&b[at]) : 0; }
inline uint32_t get16(const Bytes& b, size_t at) { return at + 2 <= b.size() ? le16(&b[at]) : 0; }
inline uint8_t get8(const Bytes& b, size_t at) { return at < b.size() ? b[at] : 0; }

// The rates of its envelopes: milliseconds from silence to full (attack) and through 96 dB (the others).
const float kAttack[64] = {
    1e9f, 1e9f, 8100, 6900, 6000, 4800, 4000, 3400, 3000, 2400, 2000, 1700, 1500, 1200, 1000, 860, 760, 600, 500, 430, 380, 300,
    250, 220, 190, 150, 130, 110, 95, 76, 63, 55, 47, 38, 31, 27, 24, 19, 15, 13, 12, 9.4f, 7.9f, 6.8f, 6.0f, 4.7f, 3.8f, 3.4f,
    3.0f, 2.4f, 2.0f, 1.8f, 1.6f, 1.3f, 1.1f, 0.93f, 0.85f, 0.65f, 0.53f, 0.44f, 0.40f, 0.35f, 0, 0};
const float kDecay[64] = {
    1e9f, 1e9f, 118200, 101300, 88600, 70900, 59100, 50700, 44300, 35500, 29600, 25300, 22200, 17700, 14800, 12700, 11100, 8900,
    7400, 6300, 5500, 4400, 3700, 3200, 2800, 2200, 1800, 1600, 1400, 1100, 920, 790, 690, 550, 460, 390, 340, 270, 230, 200, 170,
    140, 110, 98, 85, 68, 57, 49, 43, 34, 28, 25, 22, 18, 14, 12, 11, 8.5f, 7.1f, 6.1f, 5.4f, 4.3f, 3.6f, 3.1f};
const float kLfoSpeed[32] = {0.17f, 0.19f, 0.23f, 0.27f, 0.34f, 0.39f, 0.45f, 0.55f, 0.68f, 0.78f, 0.92f, 1.10f, 1.39f, 1.60f, 1.87f, 2.27f,
                             2.87f, 3.31f, 3.92f, 4.79f, 6.15f, 7.18f, 8.60f, 10.8f, 14.4f, 17.2f, 21.5f, 28.7f, 43.1f, 57.4f, 86.1f, 172.3f};
const float kLfoPitch[8] = {0, 7, 13.5f, 27, 55, 112, 230, 494};     // cents
const float kLfoLevel[8] = {0, 0.4f, 0.8f, 1.5f, 3, 6, 12, 24};      // dB

struct Tables {
  std::array<float, 1025> level;  // an envelope of 0..1023 (3/32 dB a step)
  std::array<float, 256> total;   // the total level: 3/8 dB a step
  std::array<float, 16> three;    // 3 dB a step, 15 = silence
  Tables() {
    for (size_t i = 0; i < level.size(); ++i) level[i] = i >= 1023 ? 0 : float(std::pow(10.0, -double(i) * 0.09375 / 20));
    for (size_t i = 0; i < total.size(); ++i) total[i] = i == 255 ? 0 : float(std::pow(10.0, -double(i) * 0.375 / 20));
    for (size_t i = 0; i < three.size(); ++i) three[i] = i == 15 ? 0 : float(std::pow(10.0, -double(i) * 3 / 20));
  }
};
inline const Tables& tables() {
  static const Tables t;
  return t;
}

// The effect processor (echo, reverb): 128 steps for every sample, a program the game brings along. Worked out as in
// MAME's emulation of the Saturn's (scspdsp.c, by ElSemi), with the wider words the Dreamcast's has.
class Effect {
public:
  bool load(const Bytes& program, const Bytes& mix, uint32_t memory) {
    // (A head that says where its block starts; 0x40 behind that, the chip's registers from 0x803000 on as they are.)
    const size_t from = size_t(get32(program, 0x10)) + 0x40;
    if (from > 0x400 || program.size() < from + 0xC00) return false;
    steps(&program[from], memory);
    const size_t list = get32(mix, 0x10);
    const bool told = list >= 0x14 && list + 0x20 <= mix.size();
    for (int i = 0; i < 16; ++i) {
      const int level = told ? mix[list + size_t(i) * 2] & 15 : i < 8 ? 15 : 0, pan = told ? mix[list + size_t(i) * 2 + 1] & 31 : i & 1 ? 15 : 31;
      output(i, level, pan);
    }
    clear();
    return last_ > 0;
  }
  // The chip's registers from 0x803000 on as they are.
  bool load(const uint8_t* registers, uint32_t memory) {
    steps(registers, memory);
    clear();
    return last_ > 0;
  }
  // How loud and where one of its 16 outputs is heard.
  void output(int i, int level, int pan) {
    const float send = level ? tables().three[size_t(15 - level)] : 0, less = tables().three[size_t(pan & 15)];
    out_[size_t(i)] = {pan & 16 ? send : send * less, pan & 16 ? send * less : send};
  }
  void clear() {
    memory_.assign(size_t(0x10000), 0x6000);  // (a zero, the way it writes numbers)
    temp_ = {}, inputs_ = {}, held_ = {}, in_ = {}, regs_ = {};
    count_ = 0;
  }
  void add(int input, float x) { in_[size_t(input & 15)] += x; }
  void run(float& left, float& right) {
    int32_t out[16] = {};
    int32_t* const held = held_.data();
    int32_t* const values = inputs_.data();
    int32_t* const temp = temp_.data();
    const uint32_t count = uint32_t(count_);
    for (size_t i = 0; i < 16; ++i) inputs_[32 + i] = int32_t(std::clamp(in_[i], -32768.f, 32767.f) * 16) * 16, in_[i] = 0;
    int32_t acc = 0, fraction = regs_[0], y = regs_[1], address = regs_[2];
    for (int i = 0; i < last_; ++i) {
      const Step& s = steps_[size_t(i)];
      const int n = s.number;
      if (s.iwt) values[s.iwa] = held[n & 3];
      const int32_t input = values[s.ira], before = acc;
      if (s.product) {
        const int32_t old = temp[(s.tra + count) & 127], x = s.xsel ? input : old;
        int32_t b = 0, factor = s.factor;
        if (!s.zero) {
          b = s.bsel ? acc : old;
          if (s.negb) b = -b;
        }
        if (s.ysel != 1) factor = int32_t(uint32_t(s.ysel == 0 ? fraction : s.ysel == 2 ? y >> 11 & 0x1FFF : y >> 4 & 0xFFF) << 19) >> 19;
        acc = int32_t(int64_t(x) * factor >> 12) + b;
      }
      int32_t shifted = before;
      if (s.shift == 0) shifted = std::clamp(before, -0x800000, 0x7FFFFF);
      else if (s.shift == 1) shifted = std::clamp(before * 2, -0x800000, 0x7FFFFF);
      else shifted = int32_t(uint32_t(before) << (s.shift == 2 ? 9 : 8)) >> 8;
      if (s.twt) temp[(s.twa + count) & 127] = shifted;
      if (!s.moves) continue;
      if (s.yrl) y = input;
      if (s.frcl) fraction = s.shift == 3 ? shifted & 0xFFF : shifted >> 11 & 0x1FFF;
      if ((s.mrd || s.mwt) && (n & 1)) {
        uint32_t at = s.place;
        if (!s.table) at += count;
        if (s.adreb) at += uint32_t(address & 0xFFF);
        if (s.nxadr) ++at;
        at &= s.table ? 0xFFFF : size_ - 1;
        if (s.mrd) held[(n + 2) & 3] = s.nofl ? int32_t(int16_t(memory_[at])) * 256 : unpack(memory_[at]);
        if (s.mwt) memory_[at] = s.nofl ? uint16_t(shifted >> 8) : pack(shifted);
      }
      if (s.adrl) address = s.shift == 3 ? shifted >> 12 & 0xFFF : input >> 16;
      if (s.ewt) out[s.ewa] += shifted >> 8;
    }
    --count_;
    regs_ = {fraction, y, address};
    for (size_t i = 0; i < 16; ++i) if (out[i]) left += float(out[i]) * out_[i].first, right += float(out[i]) * out_[i].second;
  }

private:
  void steps(const uint8_t* p, uint32_t memory) {
    for (int i = 0; i < 128; ++i) factors_[size_t(i)] = int16_t(le16(p + i * 4)) >> 3;
    for (int i = 0; i < 64; ++i) places_[size_t(i)] = le16(p + 0x200 + i * 4);
    last_ = 0;
    for (int i = 0; i < 128; ++i) {
      const uint32_t a = le16(p + 0x400 + i * 16), b = le16(p + 0x404 + i * 16), c = le16(p + 0x408 + i * 16), d = le16(p + 0x40C + i * 16);
      Step& s = steps_[size_t(i)];
      s = {uint8_t(a >> 9 & 127), uint8_t(a >> 1 & 127), uint8_t(b >> 7 & 63), uint8_t(b >> 1 & 31), uint8_t(b >> 13 & 3), uint8_t(c >> 8 & 15), uint8_t(c >> 4 & 3), uint8_t(d >> 9 & 63),
           bool(a & 0x100), bool(b & 0x8000), bool(b & 0x40), bool(c & 0x8000), bool(c & 0x4000), bool(c & 0x2000), bool(c & 0x1000), bool(c & 0x80), bool(c & 0x40),
           bool(c & 8), bool(c & 4), bool(c & 2), bool(c & 1), bool(d & 0x8000), bool(d & 0x100), bool(d & 0x80)};
      s.shifted = s.twt || s.frcl || s.mwt || s.ewt || (s.adrl && s.shift == 3);
      s.moves = s.mrd || s.mwt || s.ewt || s.adrl || s.frcl || s.yrl || s.ysel != 1;
      s.factor = factors_[size_t(i)], s.place = places_[s.masa];
    }
    // (Only the steps that do something, and only the products somebody takes.)
    for (int i = 0; i < 128; ++i) {
      Step& s = steps_[size_t(i)];
      s.number = uint8_t(i);
      s.product = i < 127 && (steps_[size_t(i + 1)].shifted || (steps_[size_t(i + 1)].bsel && !steps_[size_t(i + 1)].zero));
    }
    for (int i = 0; i < 128; ++i) {
      const Step& s = steps_[size_t(i)];
      if (s.product || s.shifted || s.iwt || s.mrd || s.adrl || s.yrl) steps_[size_t(last_++)] = s;
    }
    const uint32_t far = *std::max_element(places_.begin(), places_.end());
    size_ = memory >= 0x20000 || (!memory && far >= 0x8000) ? 0x10000 : memory >= 0x10000 || !memory ? 0x8000 : memory >= 0x8000 ? 0x4000 : 0x2000;
  }

  struct Step {
    uint8_t tra, twa, ira, iwa, ysel, ewa, shift, masa;
    bool twt, xsel, iwt, table, mwt, mrd, ewt, adrl, frcl, yrl, negb, zero, bsel, nofl, adreb, nxadr;
    bool shifted = false, moves = false, product = false;  // it uses the last product; it does more than sums; its product is used
    uint8_t number = 0;
    int32_t factor = 0;
    uint32_t place = 0;
  };
  static uint16_t pack(int32_t v) {
    const uint32_t sign = uint32_t(v) >> 23 & 1;
    uint32_t t = (uint32_t(v) ^ uint32_t(v) << 1) & 0xFFFFFF;
    int e = 0;
    for (; e < 12 && !(t & 0x800000); ++e) t <<= 1;
    const uint32_t m = e < 12 ? uint32_t(v) << e & 0x3FFFFF : uint32_t(v) << 11;
    return uint16_t((m >> 11 & 0x7FF) | sign << 15 | uint32_t(e) << 11);
  }
  static int32_t unpack(uint16_t v) {
    const uint32_t sign = v >> 15 & 1;
    int e = v >> 11 & 15;
    uint32_t m = uint32_t(v & 0x7FF) << 11;
    if (e > 11) e = 11, m |= sign << 22;
    else m |= (sign ^ 1) << 22;
    return int32_t((m | sign << 23) << 8) >> 8 >> e;
  }

  std::array<Step, 128> steps_{};
  std::array<int32_t, 128> factors_{}, temp_{};
  std::array<uint32_t, 64> places_{};
  std::array<int32_t, 64> inputs_{};  // 32 of its own, the 16 from the voices, nothing
  std::array<int32_t, 4> held_{};     // on the way from the memory
  std::array<int32_t, 3> regs_{};
  std::array<float, 16> in_{};
  std::array<std::pair<float, float>, 16> out_{};
  std::vector<uint16_t> memory_;
  uint32_t size_ = 0x8000;
  int last_ = 0, count_ = 0;
};

struct Voice {
  bool on = false, held = false, released = false;
  int channel = 0, key = 0, velocity = 0, up = 2, down = 2;
  int64_t gate = 0, born = 0;
  int delay = 0;              // steps of 4 ms until it sounds
  const Bytes* bank = nullptr;
  size_t split = 0;

  size_t start = 0;
  int format = 0, loopFrom = 0, end = 0;
  bool loop = false;
  double at = 0, step = 1;
  int whole = -1;             // the last sample taken out
  int now = 0, before = 0;    // the two it lies between
  int adpcm = 0, stride = 127, loopAdpcm = 0, loopStride = 127;
  bool marked = false;        // (where the loop starts, the decoder's state is kept)

  int stage = 0;              // attack, decay 1, decay 2, release
  float quiet = 1023;         // 0 (loud) .. 1023
  float rates[4] = {};        // of the stages, a sample
  int decayLevel = 0;

  float left = 0, right = 0, total = 0, wet = 0;
  int input = 0;
  bool filtered = false;
  int cut[5] = {}, resonance = 0, cutStage = 0;
  float cutNow = 0, cutRates[4] = {};
  float last1 = 0, last2 = 0;

  double lfo = 0, lfoStep = 0;
  int pitchWave = 0, levelWave = 0;
  float pitchDepth = 0, levelDepth = 0;
  uint32_t noise = 1;

  // One sample onwards in the stored sound.
  void advance() {
    if (!on) return;
    before = now;
    int next = whole + 1;
    if (next >= end) {
      if (!loop || end <= loopFrom) {
        on = false, now = 0;
        return;
      }
      next = loopFrom;
      if (format == 2) adpcm = loopAdpcm, stride = loopStride;
    }
    whole = next;
    if (format == 0) now = int16_t(get16(*bank, start + size_t(next) * 2));
    else if (format == 1) now = int8_t(get8(*bank, start + size_t(next))) * 256;
    else {
      if (next == loopFrom && !marked) marked = true, loopAdpcm = adpcm, loopStride = stride;
      static const int kNext[8] = {230, 230, 230, 230, 307, 409, 512, 614};
      const int n = get8(*bank, start + size_t(next >> 1)) >> (next & 1 ? 4 : 0) & 15;
      const int d = std::min(stride * ((n & 7) * 2 + 1) >> 3, 0x7FFF);
      adpcm = std::clamp(adpcm + (n & 8 ? -d : d), -32768, 32767);
      stride = std::clamp(stride * kNext[n & 7] >> 8, 127, 24576);
      now = adpcm;
    }
  }
  float wave(int shape) {
    const float p = float(lfo);
    switch (shape) {
      case 0: return p * 2 - 1;
      case 1: return p < 0.5f ? 1.f : -1.f;
      case 2: return p < 0.25f ? p * 4 : p < 0.75f ? 2 - p * 4 : p * 4 - 4;
      default: return float(int(noise & 255) - 128) / 128;
    }
  }

  // The envelopes and the vibrato from the chip's registers; what the player adds to the envelope's rates.
  void shape(uint32_t one, uint32_t two, uint32_t f1, uint32_t f2, uint32_t l, int attack = 0, int decay = 0, int release = 0) {
    // Envelope: with key rate scaling, high notes run through it faster.
    const int scale = int(two >> 10 & 15);
    const double octaves = std::log2(step);
    const int octave = int(std::floor(octaves)), half = octaves - octave >= 0.585 ? 1 : 0;  // (its pitch number's highest bit)
    const int add = scale == 15 ? 0 : octave + 2 * scale + half;
    auto rate = [&](const float* table, int r) {
      const float ms = r ? table[std::clamp(add + 2 * r, 0, 63)] : 1e9f;
      return ms <= 0 ? 1023.f : 1023.f / (ms * 44.1f);
    };
    auto plus = [](uint32_t r, int more) { return std::clamp(int(r & 31) + more, 0, 31); };
    rates[0] = rate(kAttack, plus(one, attack)), rates[1] = rate(kDecay, plus(one >> 6, decay)), rates[2] = rate(kDecay, plus(one >> 11, decay));
    rates[3] = rate(kDecay, plus(two, release));
    decayLevel = int(two >> 5 & 31) * 32;
    // (The attack nears full level ever more slowly.)
    if (rates[0] >= 1023) quiet = 0, stage = 1;
    else rates[0] = std::exp(-6.93f * rates[0] / 1023);
    // The filter, with an envelope of its own.
    cutNow = float(cut[0]);
    const int cutRate[4] = {int(f1 >> 8 & 31), int(f1 & 31), int(f2 >> 8 & 31), int(f2 & 31)};
    for (int i = 0; i < 4; ++i) cutRates[i] = 8 * rate(kDecay, cutRate[i]);
    lfoStep = kLfoSpeed[l >> 10 & 31] / 44100, pitchWave = int(l >> 8 & 3), levelWave = int(l >> 3 & 3);
  }

  // Adds its next samples to the sum and to what goes to the effect processor (16 inputs).
  void run(float* out, float* wet, int frames) {
    const bool wave = pitchDepth > 0 || levelDepth > 0;
    if (wave) filtered ? sound<true, true>(out, wet, frames) : sound<true, false>(out, wet, frames);
    else filtered ? sound<false, true>(out, wet, frames) : sound<false, false>(out, wet, frames);
  }
  template <bool Wave, bool Filtered>
  void sound(float* out, float* wet, int frames) {
    const Tables& t = tables();
    Voice& v = *this;
    for (int i = 0; i < frames && v.on; ++i) {
      float gain = v.total;
      double step = v.step;
      if constexpr (Wave) {
        v.lfo += v.lfoStep;
        if (v.lfo >= 1) v.lfo -= 1, v.noise = v.noise * 1103515245 + 12345;
        if (v.pitchDepth > 0) step *= std::exp2(double(v.wave(v.pitchWave) * v.pitchDepth));
        if (v.levelDepth > 0) gain *= std::pow(10.f, -(v.wave(v.levelWave) + 1) / 2 * v.levelDepth / 20);
      }
      float x = float(v.before) + float(v.now - v.before) * float(v.at);
      v.at += step;
      while (v.at >= 1 && v.on) v.at -= 1, v.advance();
      switch (v.stage) {
        case 0:
          v.quiet *= v.rates[0];
          if (v.quiet < 1) v.quiet = 0, v.stage = 1;
          break;
        case 1:
          v.quiet += v.rates[1];
          if (v.quiet >= float(v.decayLevel)) v.stage = 2;
          break;
        default:
          v.quiet += v.rates[v.stage];
          break;
      }
      if (v.quiet >= 1023) {
        v.quiet = 1023;
        if (v.stage) v.on = false;
      }
      gain *= t.level[size_t(v.quiet)];
      if constexpr (Filtered) {
        if (v.cutStage < 4) {
          const float to = float(v.cut[v.cutStage + 1]), by = v.cutRates[v.cutStage];
          if (v.cutNow < to) v.cutNow = std::min(to, v.cutNow + by);
          else v.cutNow = std::max(to, v.cutNow - by);
          if (v.cutNow == to && v.cutStage < 2) ++v.cutStage;
        }
        const int f = int(v.cutNow);
        const float a = float((((f & 0xFF) | 0x100) << 4) >> (f >> 8 ^ 0x1F)) / 8192.f, q = float(0x0E00 + v.resonance * 0x80) / 8192.f;
        x = std::clamp(a * x + (1 - a + q) * v.last1 - q * v.last2, -32768.f, 32767.f);
        v.last2 = v.last1, v.last1 = x;
      }
      x *= gain;
      out[i * 2] += x * v.left, out[i * 2 + 1] += x * v.right;
      if (wet) wet[i * 16 + v.input] += x * v.wet;
    }
  }
};

} // namespace aica
} // namespace gamemusic
