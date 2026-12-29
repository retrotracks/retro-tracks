// FastTracker 2's songs: instruments of up to 16 samples with envelopes for volume and place, patterns of any number of
// rows, a volume column of its own. Periods are either even steps of a 64th of a semitone or the Amiga's.
#include "xm.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace gamemusic {
namespace {

int le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct Cell { uint8_t note = 0, instrument = 0, volume = 0, effect = 0, value = 0; };
struct Sample {
  std::vector<float> data;
  int64_t loopStart = 0, loopEnd = 0;  // none when equal
  int volume = 64, fine = 0, pan = 128, relative = 0;
};
struct Envelope {
  std::vector<std::pair<int, int>> points;
  int sustain = -1, loopStart = -1, loopEnd = -1;  // points
  bool on = false;
  double at(int tick) const {
    if (points.empty()) return 64;
    if (tick <= points.front().first) return points.front().second;
    for (size_t i = 1; i < points.size(); ++i) if (tick <= points[i].first) {
      const auto &a = points[i - 1], &b = points[i];
      return b.first > a.first ? a.second + double(b.second - a.second) * (tick - a.first) / (b.first - a.first) : b.second;
    }
    return points.back().second;
  }
  void step(int& tick, bool held) const {
    if (points.empty()) return;
    if (held && sustain >= 0 && size_t(sustain) < points.size() && tick == points[size_t(sustain)].first) return;
    if (tick < points.back().first) ++tick;
    if (loopStart >= 0 && loopEnd >= loopStart && size_t(loopEnd) < points.size() && tick >= points[size_t(loopEnd)].first
        && !(loopEnd == sustain && !held)) tick = points[size_t(loopStart)].first;
  }
};
struct Instrument {
  std::vector<Sample> samples;
  uint8_t keys[96] = {};
  Envelope volume, place;
  int shape = 0, sweep = 0, depth = 0, rate = 0, fade = 0;
};
struct Pattern { int rows = 64; std::vector<Cell> cells; };

} // namespace

struct XmSong {
  int channels = 0, restart = 0, speed = 6, tempo = 125;
  bool even = true;
  std::vector<int> order;
  std::vector<Pattern> patterns;
  std::vector<Instrument> instruments;  // from 1
};

std::shared_ptr<XmSong> xmSong(const uint8_t* b, size_t size) {
  if (size < 336 || std::memcmp(b, "Extended Module: ", 17) || le16(b + 58) != 0x104) return nullptr;
  const size_t head = le32(b + 60);
  auto m = std::make_shared<XmSong>();
  const int length = le16(b + 64), patterns = le16(b + 70), instruments = le16(b + 72);
  m->restart = le16(b + 66), m->channels = le16(b + 68), m->even = le16(b + 74) & 1;
  m->speed = std::clamp(le16(b + 76), 1, 31), m->tempo = std::clamp(le16(b + 78), 32, 255);
  if (length < 1 || length > 256 || m->channels < 1 || m->channels > 64 || patterns > 256 || instruments > 256 || head < 20 + size_t(length) || head > 4096) return nullptr;
  for (int i = 0; i < length; ++i) m->order.push_back(b[80 + i]);
  size_t p = 60 + head;
  for (int i = 0; i < patterns; ++i) {
    if (p + 9 > size) return nullptr;
    Pattern t;
    t.rows = le16(b + p + 5);
    const size_t packed = size_t(le16(b + p + 7)), from = p + le32(b + p);
    if (t.rows < 1 || t.rows > 256 || from < p + 9 || from + packed > size) return nullptr;
    t.cells.resize(size_t(t.rows) * size_t(m->channels));
    size_t q = from;
    const size_t end = from + packed;
    for (size_t k = 0; k < t.cells.size() && q < end; ++k) {
      Cell& c = t.cells[k];
      uint8_t* const fields[5] = {&c.note, &c.instrument, &c.volume, &c.effect, &c.value};
      const int has = b[q] & 0x80 ? b[q++] : 0x1F;
      for (int f = 0; f < 5; ++f) if ((has >> f & 1) && q < end) *fields[f] = b[q++];
    }
    m->patterns.push_back(std::move(t));
    p = end;
  }
  m->instruments.emplace_back();
  for (int i = 0; i < instruments; ++i) {
    if (p + 29 > size) return nullptr;
    const size_t whole = le32(b + p);
    const int samples = le16(b + p + 27);
    if (whole < 29 || p + whole > size || samples > 16) return nullptr;
    Instrument n;
    size_t q = p + whole, each = 40;
    if (samples) {
      if (whole < 241) return nullptr;
      const uint8_t* h = b + p;
      each = le32(h + 29);
      if (each < 40 || each > 256 || q + each * size_t(samples) > size) return nullptr;
      std::memcpy(n.keys, h + 33, 96);
      const std::pair<Envelope*, int> both[2] = {{&n.volume, 0}, {&n.place, 1}};
      for (const auto& [e, k] : both) {
        for (int j = 0; j < std::min<int>(h[225 + k], 12); ++j) e->points.emplace_back(le16(h + 129 + k * 48 + j * 4), std::min(64, le16(h + 131 + k * 48 + j * 4)));
        const int kind = h[233 + k];
        e->on = (kind & 1) && !e->points.empty();
        if (kind & 2) e->sustain = h[227 + k * 3];
        if (kind & 4) e->loopStart = h[228 + k * 3], e->loopEnd = h[229 + k * 3];
      }
      n.shape = h[235], n.sweep = h[236], n.depth = h[237], n.rate = h[238], n.fade = le16(h + 239);
    }
    size_t data = q + each * size_t(samples);
    for (int k = 0; k < samples; ++k) {
      const uint8_t* h = b + q + each * size_t(k);
      const size_t bytes = le32(h);
      Sample s;
      s.volume = std::min<int>(h[12], 64), s.fine = int8_t(h[13]), s.pan = h[15], s.relative = int8_t(h[16]);
      const bool wide = h[14] & 16;
      // (The last one may end a little short.)
      const size_t there = data < size ? std::min(bytes, size - data) : 0;
      if (there < bytes && !(i == instruments - 1 && there * 10 >= bytes * 9)) return nullptr;
      int last = 0;
      if (wide) for (size_t j = 0; j + 1 < there; j += 2) last = int16_t(last + le16(b + data + j)), s.data.push_back(float(last) / 32768);
      else for (size_t j = 0; j < there; ++j) last = int8_t(last + b[data + j]), s.data.push_back(float(last) / 128);
      const int64_t unit = wide ? 2 : 1, from = le32(h + 4) / unit, to = std::min<int64_t>(from + le32(h + 8) / unit, int64_t(s.data.size()));
      if ((h[14] & 3) && to > from + 1) {
        s.loopStart = from, s.loopEnd = to;
        s.data.resize(size_t(to));
        // (There and back again: the way back written out behind it.)
        if ((h[14] & 3) == 2) {
          for (int64_t j = to - 1; j >= from; --j) s.data.push_back(s.data[size_t(j)]);
          s.loopEnd = int64_t(s.data.size());
        }
      }
      n.samples.push_back(std::move(s));
      data += bytes;
    }
    m->instruments.push_back(std::move(n));
    p = data;
  }
  return m;
}

namespace {

class Player final : public TrackerPlayer {
public:
  Player(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds) : m_(std::move(song)) {
    if (!m_) return;
    // Played once without sound, until a row comes a second time.
    start();
    double time = 0;
    std::map<std::pair<int, int>, double> seen;
    while (!ended_ && time < double(kXmRate) * 60 * 30) {
      if (!tick_ && !delayed_ && !looping()) {
        const auto [it, fresh] = seen.emplace(std::make_pair(order_, row_), time);
        if (!fresh) { loopStart_ = int64_t(it->second); break; }
      }
      beat();
      time += next_;
    }
    length_ = int64_t(time);
    start();
    ok_ = length_ > 0;
    if (loopStart_ < 0) stopAt_ = length_ + kXmRate;
    else if (loops > 0) fadeFrom_ = loopStart_ + (length_ - loopStart_) * loops, fade_ = int64_t(fadeSeconds * kXmRate), stopAt_ = fadeFrom_ + fade_;
  }
  bool ok() const override { return ok_; }
  int64_t position() const override { return produced_; }
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const override {
    length = loopStart_ >= 0 ? length_ : length_ + kXmRate;
    loopStart = loopStart_, loopEnd = loopStart_ >= 0 ? length_ : -1;
  }
  int render(int16_t* stereo, int frames) override {
    if (!ok_) return 0;
    const double loud = 13000 / std::sqrt(std::max(4, m_->channels) / 6.0);
    int written = 0;
    while (written < frames && (stopAt_ < 0 || produced_ < stopAt_)) {
      float mix[256 * 2] = {};
      const int64_t before = produced_;
      const int n = step(std::min(frames - written, 256), mix);
      for (int i = 0; i < n; ++i) {
        double gain = loud;
        if (fadeFrom_ >= 0 && fade_ > 0 && before + i > fadeFrom_) gain *= std::max(0.0, 1.0 - double(before + i - fadeFrom_) / double(fade_));
        for (int c = 0; c < 2; ++c) stereo[(written + i) * 2 + c] = int16_t(std::clamp(mix[i * 2 + c] * gain, -32768.0, 32767.0));
      }
      written += n;
    }
    return written;
  }
  void seek(int64_t sample) override {
    if (!ok_) return;
    if (stopAt_ >= 0) sample = std::min(sample, stopAt_);
    if (sample < produced_) start();
    while (produced_ < sample) step(int(std::min<int64_t>(sample - produced_, 1 << 16)), nullptr);
  }

private:
  struct Channel {
    const Instrument* instrument = nullptr;
    const Sample* sample = nullptr;
    Cell cell;
    double at = 0, pitch = 0;
    double period = 0, target = 0, shown = 0;
    int note = 0, fine = 0;
    int volume = 0, heard = 0, pan = 128;
    bool on = false, held = false;
    int volumeAt = 0, placeAt = 0, fade = 32768, sway = 0, swept = 0;
    int slide = 0, up = 0, down = 0, porta = 0, vibratoSpeed = 0, vibratoDepth = 0, vibratoAt = 0, vibratoShape = 0;
    int tremoloSpeed = 0, tremoloDepth = 0, tremoloAt = 0, tremoloShape = 0, offset = 0, panSlide = 0, globalSlide = 0, retrigger = 0, count = 0;
    int fineUp = 0, fineDown = 0, fineLouder = 0, fineSofter = 0, tremor = 0, tremorAt = 0;
    int loopRow = 0, loopCount = 0;
    float left = 0, right = 0;
  };

  void start() {
    ch_.assign(size_t(m_->channels), {});
    order_ = row_ = tick_ = 0, speed_ = m_->speed, tempo_ = m_->tempo, global_ = 64, delay_ = 0, delayed_ = false;
    nextOrder_ = nextRow_ = loopTo_ = -1, ended_ = false, left_ = next_ = 0, produced_ = 0;
  }
  bool looping() const { return std::any_of(ch_.begin(), ch_.end(), [](const Channel& c) { return c.loopCount > 0; }); }
  const Pattern* pattern() const {
    const int p = m_->order[size_t(order_)];
    return size_t(p) < m_->patterns.size() ? &m_->patterns[size_t(p)] : nullptr;
  }

  // note: 0 = C of octave 0, whose neighbor 48 plays a sample at 8363 values a second.
  double periodOf(int note, int fine) const {
    return m_->even ? 7680.0 - note * 64 - fine / 2.0 : 1712.0 * std::pow(2.0, -(note - 48 + fine / 128.0) / 12);
  }
  double hertz(double period) const {
    if (m_->even) return 8363.0 * std::pow(2.0, (4608.0 - period) / 768);
    return period <= 0 ? 0 : 8363.0 * 1712 / period;
  }
  static double wave(int shape, int at) {  // -1 to 1
    at &= 255;
    switch (shape & 3) {
      case 0: return std::sin(at * 3.14159265358979 / 128);
      case 1: return at < 128 ? at / 128.0 : at / 128.0 - 2;
      default: return at < 128 ? 1 : -1;
    }
  }

  void fresh(Channel& c) {
    c.volumeAt = c.placeAt = 0, c.fade = 32768, c.held = true, c.swept = 0, c.sway = 0;
    if (c.vibratoShape < 4) c.vibratoAt = 0;
    if (c.tremoloShape < 4) c.tremoloAt = 0;
    c.count = 0, c.tremorAt = 0;
  }

  void rowStarts() {
    const Pattern* p = pattern();
    if (!p) return;
    for (size_t i = 0; i < ch_.size(); ++i) {
      Channel& c = ch_[i];
      c.cell = p->cells[size_t(row_) * ch_.size() + i];
      if (c.cell.effect == 14 && c.cell.value >> 4 == 13 && (c.cell.value & 15)) { c.shown = c.period, c.heard = c.volume; continue; }  // later
      begin(c);
      effect(c);
      c.shown = c.period, c.heard = c.volume;
    }
  }

  void begin(Channel& c) {
    const Cell& q = c.cell;
    const bool gliding = q.effect == 3 || q.effect == 5 || q.volume >> 4 == 15;
    const Instrument* n = q.instrument && q.instrument < m_->instruments.size() ? &m_->instruments[q.instrument] : nullptr;
    if (q.instrument) {
      if (!gliding || !c.sample) c.instrument = n;
    }
    if (q.note >= 1 && q.note <= 96 && c.instrument && !c.instrument->samples.empty()) {
      const size_t which = c.instrument->keys[q.note - 1];
      const Sample* s = which < c.instrument->samples.size() ? &c.instrument->samples[which] : nullptr;
      if (gliding && c.sample && c.on) {
        c.target = periodOf(std::clamp(q.note - 1 + c.sample->relative, 0, 118), c.sample->fine);
      } else {
        c.sample = s;
        c.on = s && !s->data.empty();
        if (s) {
          c.fine = q.effect == 14 && q.value >> 4 == 5 ? ((q.value & 15) - 8) * 16 : s->fine;
          c.note = std::clamp(q.note - 1 + s->relative, 0, 118);
          c.period = c.target = periodOf(c.note, c.fine);
          c.at = 0;
        }
      }
    } else if (q.note >= 1 && q.note <= 96) {
      c.on = false;
    }
    if (q.instrument && c.sample && c.instrument && q.note != 97) {
      c.volume = c.sample->volume, c.pan = c.sample->pan;
      fresh(c);
    }
    if (q.note == 97) keyOff(c);
    const int v = q.volume, y = v & 15;
    if (v >= 0x10 && v <= 0x50) c.volume = v - 0x10;
    else switch (v >> 4) {
      case 8: c.volume = std::max(0, c.volume - y); break;
      case 9: c.volume = std::min(64, c.volume + y); break;
      case 10: if (y) c.vibratoSpeed = y; break;
      case 11: if (y) c.vibratoDepth = y; break;
      case 12: c.pan = y * 17; break;
      case 15: if (y) c.porta = y * 16; break;
    }
  }
  void keyOff(Channel& c) {
    c.held = false;
    if (!c.instrument || !c.instrument->volume.on) c.volume = 0;
  }

  void effect(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15;
    switch (c.cell.effect) {
      case 1: if (v) c.up = v; break;
      case 2: if (v) c.down = v; break;
      case 3: if (v) c.porta = v; break;
      case 4: if (x) c.vibratoSpeed = x; if (y) c.vibratoDepth = y; break;
      case 5: case 6: case 10: if (v) c.slide = v; break;
      case 7: if (x) c.tremoloSpeed = x; if (y) c.tremoloDepth = y; break;
      case 8: c.pan = v; break;
      case 9:
        if (v) c.offset = v;
        if (c.cell.note && c.cell.note < 97 && c.sample) {
          c.at = c.offset * 256.0;
          if (c.at >= double(c.sample->data.size())) c.on = false;
        }
        break;
      case 11: nextOrder_ = v; if (nextRow_ < 0) nextRow_ = 0; break;
      case 12: c.volume = std::min(64, v); break;
      case 13: if (nextOrder_ < 0) nextOrder_ = order_ + 1; nextRow_ = x * 10 + y; break;
      case 14:
        switch (x) {
          case 1: if (y) c.fineUp = y; c.period -= c.fineUp * 4; break;
          case 2: if (y) c.fineDown = y; c.period += c.fineDown * 4; break;
          case 4: c.vibratoShape = y; break;
          case 6:
            if (!y) c.loopRow = row_;
            else if (!c.loopCount) c.loopCount = y, loopTo_ = c.loopRow;
            else if (--c.loopCount) loopTo_ = c.loopRow;
            break;
          case 7: c.tremoloShape = y; break;
          case 8: c.pan = y * 17; break;
          case 10: if (y) c.fineLouder = y; c.volume = std::min(64, c.volume + c.fineLouder); break;
          case 11: if (y) c.fineSofter = y; c.volume = std::max(0, c.volume - c.fineSofter); break;
          case 12: if (!y) c.volume = 0; break;
          case 14: if (!delayed_) delay_ = y; break;
        }
        break;
      case 15: if (v >= 32) tempo_ = v; else if (v) speed_ = v; break;
      case 16: global_ = std::min(64, v); break;
      case 17: if (v) c.globalSlide = v; break;
      case 20: if (!v) keyOff(c); break;
      case 21: c.volumeAt = v; break;
      case 25: if (v) c.panSlide = v; break;
      case 27: if (v) c.retrigger = v; break;
      case 29: if (v) c.tremor = v; break;
      case 33: if (x == 1) c.period -= y; else if (x == 2) c.period += y; break;
    }
  }

  static int slid(int now, int by, int most) { return by >> 4 ? std::min(most, now + (by >> 4)) : std::max(0, now - (by & 15)); }
  void glide(Channel& c) {
    if (c.period < c.target) c.period = std::min(c.target, c.period + c.porta * 4);
    else if (c.period > c.target) c.period = std::max(c.target, c.period - c.porta * 4);
  }

  void between(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15, w = c.cell.volume & 15;
    double shift = 0;
    int heard = -1;
    switch (c.cell.volume >> 4) {
      case 6: c.volume = std::max(0, c.volume - w); break;
      case 7: c.volume = std::min(64, c.volume + w); break;
      case 11: c.vibratoAt += c.vibratoSpeed * 4; shift = wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 8; break;
      case 13: c.pan = std::max(0, c.pan - w); break;
      case 14: c.pan = std::min(255, c.pan + w); break;
      case 15: glide(c); break;
    }
    switch (c.cell.effect) {
      case 0: if (v) { const int by = tick_ % 3 == 1 ? x : tick_ % 3 == 2 ? y : 0; shift = periodOf(c.note + by, c.fine) - periodOf(c.note, c.fine); } break;
      case 1: c.period = std::max(1.0, c.period - c.up * 4); break;
      case 2: c.period = std::min(m_->even ? 7680.0 : 32000.0, c.period + c.down * 4); break;
      case 3: glide(c); break;
      case 5: glide(c); c.volume = slid(c.volume, c.slide, 64); break;
      case 6: c.volume = slid(c.volume, c.slide, 64); [[fallthrough]];
      case 4: c.vibratoAt += c.vibratoSpeed * 4; shift = wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 8; break;
      case 7: c.tremoloAt += c.tremoloSpeed * 4; heard = std::clamp(c.volume + int(wave(c.tremoloShape, c.tremoloAt) * c.tremoloDepth * 4), 0, 64); break;
      case 10: c.volume = slid(c.volume, c.slide, 64); break;
      case 14:
        if (x == 9 && y && tick_ % y == 0) c.at = 0, c.on = c.sample && !c.sample->data.empty();
        else if (x == 12 && tick_ == y) c.volume = 0;
        else if (x == 13 && tick_ == y) begin(c);
        break;
      case 17: global_ = slid(global_, c.globalSlide, 64); break;
      case 20: if (tick_ == v) keyOff(c); break;
      case 25: c.pan = std::clamp(c.pan + (c.panSlide >> 4) - (c.panSlide & 15), 0, 255); break;
      case 27:
        if (const int every = c.retrigger & 15; every && ++c.count >= every) {
          c.count = 0, c.at = 0, c.on = c.sample && !c.sample->data.empty();
          static constexpr int kAdd[16] = {0, -1, -2, -4, -8, -16, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0};
          const int how = c.retrigger >> 4;
          c.volume = std::clamp(how == 6 ? c.volume * 2 / 3 : how == 7 ? c.volume / 2 : how == 14 ? c.volume * 3 / 2 : how == 15 ? c.volume * 2 : c.volume + kAdd[how], 0, 64);
        }
        break;
      case 29: {
        const int on = (c.tremor >> 4) + 1, off = (c.tremor & 15) + 1;
        if (c.tremorAt++ % (on + off) >= on) heard = 0;
        break;
      }
    }
    c.shown = c.period + shift, c.heard = heard >= 0 ? heard : c.volume;
  }

  // One beat of the song: the row's start or what goes on within it. next_: how long it lasts, in values.
  void beat() {
    if (!tick_) { if (!delayed_) rowStarts(); }
    else for (Channel& c : ch_) between(c);
    for (Channel& c : ch_) {
      if (!c.sample || !c.instrument) { c.pitch = 0; continue; }
      const Instrument& n = *c.instrument;
      double sway = 0;
      if (n.depth && n.rate) {
        const double grown = n.sweep && c.swept < n.sweep ? double(c.swept++) / n.sweep : 1;
        c.sway += n.rate;
        static constexpr int kShapes[4] = {0, 2, 1, 1};
        sway = wave(kShapes[n.shape & 3], c.sway) * n.depth * grown * ((n.shape & 3) == 3 ? -1 : 1);
      }
      c.pitch = hertz(c.shown + sway) / kXmRate;
      double volume = c.heard / 64.0 * global_ / 64 * c.fade / 32768;
      if (n.volume.on) volume *= n.volume.at(c.volumeAt) / 64, n.volume.step(c.volumeAt, c.held);
      double pan = c.pan;
      if (n.place.on) pan += (n.place.at(c.placeAt) - 32) * (128 - std::abs(c.pan - 128)) / 32, n.place.step(c.placeAt, c.held);
      pan = std::clamp(pan / 255, 0.0, 1.0);
      if (!c.held) c.fade = std::max(0, c.fade - n.fade);
      wantLeft_[size_t(&c - ch_.data())] = float(volume * std::sqrt(1 - pan)), wantRight_[size_t(&c - ch_.data())] = float(volume * std::sqrt(pan));
    }
    next_ = kXmRate * 2.5 / tempo_;
    if (++tick_ >= speed_) forward();
  }

  void forward() {
    tick_ = 0;
    if (delay_ > 0) { --delay_, delayed_ = true; return; }
    delayed_ = false;
    const Pattern* p = pattern();
    int row = row_ + 1, order = order_;
    if (loopTo_ >= 0) row = loopTo_;
    else if (nextOrder_ >= 0) order = nextOrder_, row = std::max(0, nextRow_);
    if (!p || (loopTo_ < 0 && nextOrder_ < 0 && row >= p->rows)) ++order, row = 0;
    if (order != order_) for (Channel& c : ch_) c.loopRow = 0;
    nextOrder_ = nextRow_ = loopTo_ = -1;
    if (order >= int(m_->order.size())) order = m_->restart < int(m_->order.size()) ? m_->restart : 0;
    order_ = order, row_ = row;
    if (const Pattern* now = pattern(); !now || row_ >= now->rows) row_ = 0;
  }

  int step(int frames, float* mix) {
    if (left_ < 1) beat(), left_ += next_;
    const int n = std::max(1, std::min(frames, int(left_)));
    for (size_t k = 0; k < ch_.size(); ++k) {
      Channel& c = ch_[k];
      const float left = c.on ? wantLeft_[k] : 0, right = c.on ? wantRight_[k] : 0;
      if (!c.on || !c.sample || c.pitch <= 0) { c.left = c.right = 0; continue; }
      const Sample& s = *c.sample;
      const bool loops = s.loopEnd > s.loopStart;
      const double size = double(s.data.size()), end = loops ? double(s.loopEnd) : size, period = double(s.loopEnd - s.loopStart);
      if (!mix) {
        c.at += c.pitch * n;
        if (loops && c.at >= end) c.at = double(s.loopStart) + std::fmod(c.at - double(s.loopStart), period);
        else if (c.at >= size) c.on = false;
        c.left = left, c.right = right;
        continue;
      }
      auto value = [&](int64_t i) -> float {
        if (loops && i >= s.loopEnd) i = s.loopStart + (i - s.loopStart) % (s.loopEnd - s.loopStart);
        return i >= 0 && i < int64_t(s.data.size()) ? s.data[size_t(i)] : 0;
      };
      for (int i = 0; i < n; ++i) {
        if (c.at >= end) {
          if (!loops) { c.on = false; break; }
          c.at = double(s.loopStart) + std::fmod(c.at - double(s.loopStart), period);
        }
        const int64_t j = int64_t(c.at);
        const float t = float(c.at - double(j)), a = value(j - 1), b = value(j), d = value(j + 1), e = value(j + 2);
        const float x = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
        c.left += (left - c.left) * 0.02f, c.right += (right - c.right) * 0.02f;
        mix[i * 2] += x * c.left, mix[i * 2 + 1] += x * c.right;
        c.at += c.pitch;
      }
    }
    left_ -= n, produced_ += n;
    return n;
  }

  std::shared_ptr<const XmSong> m_;
  std::vector<Channel> ch_;
  float wantLeft_[64] = {}, wantRight_[64] = {};
  int order_ = 0, row_ = 0, tick_ = 0, speed_ = 6, tempo_ = 125, global_ = 64, delay_ = 0;
  int nextOrder_ = -1, nextRow_ = -1, loopTo_ = -1;
  bool delayed_ = false, ended_ = false, ok_ = false;
  double left_ = 0, next_ = 0;
  int64_t produced_ = 0, length_ = 0, loopStart_ = -1, stopAt_ = -1, fadeFrom_ = -1, fade_ = 0;
};

} // namespace

std::unique_ptr<TrackerPlayer> xmPlayer(std::shared_ptr<const XmSong> song, int loops, double fadeSeconds) {
  return std::make_unique<Player>(std::move(song), loops, fadeSeconds);
}

} // namespace gamemusic
