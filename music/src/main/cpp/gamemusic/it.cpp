// Impulse Tracker's songs as the DS games play them: instruments with three envelopes, notes that go on sounding under the next one, slides in even steps
// of a 64th of a semitone. Where the games' own player differs from the PC's (arpeggio's order, tempo slides, what a held note does when the next one comes), it is theirs.
#include "it_song.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace gamemusic {
namespace {

enum Effect { kSpeed = 1, kJump, kBreak, kSlide, kDown, kUp, kGlide, kVibrato, kTremor, kArpeggio, kVibratoSlide, kGlideSlide, kChannelVolume, kChannelSlide, kOffset, kPanSlide, kRetrigger, kTremolo,
              kSpecial, kTempo, kFineVibrato, kGlobal, kGlobalSlide, kPan, kPanbrello };
constexpr int kGlides[10] = {0, 1, 4, 8, 16, 32, 64, 96, 128, 255};

int wave(int shape, int at) {  // -64 to 64
  at &= 255;
  switch (shape & 3) {
    case 0: return int(std::lround(std::sin(at * 3.14159265358979 / 128) * 64));
    case 1: return 64 - at / 2;
    case 2: return at < 128 ? 64 : 0;
    default: return ((at * 1103515245u + 12345u) >> 16 & 127) - 64;
  }
}

} // namespace

struct ItPlayer::State {
  struct Voice {
    const ItSample* sample = nullptr;  // null: free
    const ItInstrument* instrument = nullptr;
    int channel = -1, key = 0, number = 0, note = 0;  // the channel's note as written, the sample's number, the note it is played at
    double at = 0, pitch = 0, step = 0;               // pitch: from note 60, in 768ths of an octave
    int volume = 0, pan = 32, next = 0;
    bool released = false, fading = false, ending = false;
    int fade = 1024, swing = 0, swingDepth = 0;
    int ticks[3] = {}, points[3] = {};
    float left = 0, right = 0, toLeft = 0, toRight = 0;
  };
  struct Channel {
    ItCell cell;
    int note = 255, instrument = 0, volume = 0, whole = 64, pan = 32;
    int voice = -1;
    int slide = 0, bend = 0, glide = 0, wholeSlide = 0, offset = 0, panSlide = 0, retrigger = 0, tremor = 0, special = 0, tempo = 0, globalSlide = 0;
    int vibratoSpeed = 0, vibratoDepth = 0, vibratoAt = 0, vibratoShape = 0, tremoloSpeed = 0, tremoloDepth = 0, tremoloAt = 0, tremoloShape = 0, swaySpeed = 0, swayDepth = 0, swayAt = 0, swayShape = 0;
    int count = 0, late = 0, louder = 0, softer = 0, bendBy = 0;
    double target = 0;
    bool on = false;  // the effect goes on within the row
    int loopRow = 0, loops = 0;
    bool still = false;
  };

  std::shared_ptr<const ItSong> m;
  std::vector<Voice> voices = std::vector<Voice>(96);
  std::vector<Channel> ch;
  int order = 0, row = 0, tick = 0, speed = 6, tempo = 125, global = 128, delay = 0;
  int nextOrder = -1, nextRow = -1, loopTo = -1;
  bool delayed = false, ok = false, silent = false;
  double left = 0, next = 0;
  int64_t produced = 0, length = 0, loopStart = -1, stopAt = -1, fadeFrom = -1, fade = 0;

  void start() {
    ch.assign(size_t(m->channels), {});
    for (size_t i = 0; i < ch.size(); ++i) ch[i].whole = std::min<int>(m->volume[i], 64), ch[i].pan = std::min<int>(m->pan[i] & 127, 64), ch[i].still = m->pan[i] & 128;
    for (Voice& v : voices) v = {};
    order = place(0), row = tick = 0, speed = m->speed, tempo = m->tempo, global = m->global, delay = 0, delayed = false;
    nextOrder = nextRow = loopTo = -1, left = next = 0, produced = 0;
  }
  // The next place in the order that names a pattern.
  int place(int at) const {
    for (int tries = 0; tries < 2; ++tries, at = 0) {
      while (size_t(at) < m->order.size() && m->order[size_t(at)] == 254) ++at;
      if (size_t(at) < m->order.size() && m->order[size_t(at)] != 255) return at;
    }
    return 0;
  }
  const ItPattern* pattern() const {
    const size_t p = size_t(order) < m->order.size() ? m->order[size_t(order)] : 255;
    return p < m->patterns.size() && !m->patterns[p].cells.empty() ? &m->patterns[p] : nullptr;
  }
  bool looping() const { return std::any_of(ch.begin(), ch.end(), [](const Channel& c) { return c.loops > 0; }); }

  // -- notes
  Voice* of(Channel& c) {
    Voice* v = c.voice >= 0 ? &voices[size_t(c.voice)] : nullptr;
    return v && v->sample && v->channel == int(&c - ch.data()) ? v : nullptr;
  }
  void drop(Voice& v) {
    if (v.channel >= 0 && ch[size_t(v.channel)].voice == int(&v - voices.data())) ch[size_t(v.channel)].voice = -1;
    v.ending = true, v.toLeft = v.toRight = 0;
  }
  // What becomes of a note: 0 cut, 1 goes on, 2 let go, 3 fades.
  void act(Voice& v, int how, bool keeps = false) {
    if (!how) { drop(v); return; }
    if (!keeps && v.channel >= 0 && ch[size_t(v.channel)].voice == int(&v - voices.data())) ch[size_t(v.channel)].voice = -1;
    v.released = true;
    if (how == 3 || (how == 2 && (!v.instrument->volume.on || v.instrument->volume.loops))) v.fading = true;
    // (Out of the round it was held in.)
    const ItSample& s = *v.sample;
    if (s.holdEnd > s.holdStart && s.loopEnd <= s.loopStart && v.at >= double(s.data.size())) drop(v);
  }
  const ItInstrument* instrumentOf(const Channel& c) const { return c.instrument > 0 && size_t(c.instrument) <= m->instruments.size() ? &m->instruments[size_t(c.instrument - 1)] : nullptr; }
  const ItSample* sampleOf(const ItInstrument& n, int note) const {
    const int k = note < 120 ? n.samples[note] : 0;
    return k > 0 && size_t(k) <= m->samples.size() && !m->samples[size_t(k - 1)].data.empty() ? &m->samples[size_t(k - 1)] : nullptr;
  }
  static double pitchOf(int note) { return (note - 60) * 64.0; }

  void begin(Channel& c, int index, const ItInstrument& n) {
    const ItSample* s = sampleOf(n, c.note);
    if (Voice* v = of(c)) act(*v, s ? v->next : 0);
    if (n.check) for (Voice& v : voices) if (v.sample && !v.ending && v.channel == index) {
      if (n.check == 1 ? v.note == n.notes[c.note] : n.check == 2 ? v.number == n.samples[c.note] : v.instrument == &n) act(v, n.action);
    }
    if (!s) return;
    // A free voice; else the softest of those let go.
    int free = -1;
    for (size_t i = 0; i < voices.size() && free < 0; ++i) if (!voices[i].sample) free = int(i);
    if (free < 0) {
      float least = 1e9f;
      for (size_t i = 0; i < voices.size(); ++i) if (const float l = voices[i].toLeft + voices[i].toRight; (voices[i].released || voices[i].ending) && l < least) least = l, free = int(i);
      if (free < 0) return;
    }
    Voice& v = voices[size_t(free)];
    if (v.sample) gone(v);  // (taken from a note that still sounds: its channel is told)
    v = {};
    v.sample = s, v.instrument = &n, v.channel = index, v.key = c.note, v.number = n.samples[c.note], v.note = std::min<int>(n.notes[c.note], 119);
    v.pitch = pitchOf(v.note), v.volume = c.volume, v.pan = c.pan, v.next = n.next;
    v.left = v.right = -1;  // (from its first value on as loud as it is to be)
    c.voice = free;
  }

  void play(Channel& c, int index, const ItCell& q) {
    const bool glides = q.effect == kGlide || (q.volume >= 193 && q.volume <= 202);
    if (q.instrument) c.instrument = q.instrument;
    if (q.note != 255) c.note = q.note;
    const ItInstrument* n = instrumentOf(c);
    if (q.note == 126) { if (Voice* v = of(c)) drop(*v); }
    else if (q.note == 127) { if (Voice* v = of(c)) act(*v, 2, true); }
    else if ((q.note != 255 || q.instrument) && n) {
      if (const int k = c.note < 120 ? n->samples[c.note] : 0; k > 0 && size_t(k) <= m->samples.size()) c.volume = m->samples[size_t(k - 1)].volume;
      if (c.note < 120 && n->pan >= 0) c.pan = n->pan;
      if (q.note < 120 && !glides) begin(c, index, *n);
      else if (Voice* v = of(c)) v->volume = c.volume, v->pan = c.pan;
    }
    if (const int v = q.volume; v != 255) {
      if (v <= 64) c.volume = v;
      else if (v <= 74) c.volume = std::min(64, c.volume + v - 65);
      else if (v <= 84) c.volume = std::max(0, c.volume - (v - 75));
      else if (v <= 94) c.louder = v - 85;
      else if (v <= 104) c.softer = v - 95;
      else if (v <= 114) { if (v > 105) c.bend = (v - 105) * 4; c.bendBy = -1; }
      else if (v <= 124) { if (v > 115) c.bend = (v - 115) * 4; c.bendBy = 1; }
      else if (v >= 128 && v <= 192) c.pan = v - 128;
      else if (v >= 193 && v <= 202) { if (v > 193) c.glide = kGlides[v - 193]; aim(c); }
      else if (v >= 203 && v <= 212 && v > 203) c.vibratoDepth = (v - 203) * 4;
      if (Voice* w = of(c)) w->volume = c.volume, w->pan = c.pan;
    }
    effect(c, q);
  }
  void aim(Channel& c) {
    if (const ItInstrument* n = instrumentOf(c); n && c.note < 120) c.target = pitchOf(std::min<int>(n->notes[c.note], 119));
  }

  // -- effects
  static int memory(int& kept, int v) { if (v) kept = v; return kept; }
  // The slides' first beat (the fine ones). True: goes on in the beats to come.
  static bool first(int& what, int v, int most) {
    const int x = v >> 4, y = v & 15;
    int by = 0;
    bool on = false;
    if (!y || !x) on = true, by = x == 15 ? 15 : y == 15 ? -15 : 0;
    else if (y == 15) by = x;
    else if (x == 15) by = -y;
    what = std::clamp(what + by, 0, most);
    return on;
  }
  static void on(int& what, int v, int most) {
    if (!(v >> 4)) what = std::max(0, what - v);
    else if (!(v & 15)) what = std::min(most, what + (v >> 4));
  }
  void bent(Channel& c, double by) {
    if (Voice* v = of(c)) v->pitch = std::clamp(v->pitch + by, -7680.0, 7680.0);
  }
  void effect(Channel& c, const ItCell& q) {
    const int v = q.value;
    c.on = false;
    switch (q.effect) {
      case kSpeed: if (v) speed = v; break;
      case kJump: nextOrder = v, nextRow = 0; break;
      case kBreak: nextRow = v; break;
      case kSlide: case kVibratoSlide: case kGlideSlide:
        if (const int k = memory(c.slide, v)) {
          c.on = first(c.volume, k, 64);
          if (Voice* w = of(c)) w->volume = c.volume;
        }
        break;
      case kDown: case kUp: {
        const int k = memory(c.bend, v), way = q.effect == kUp ? 1 : -1;
        if (k >> 4 == 15) bent(c, way * (k & 15) * 4);
        else if (k >> 4 == 14) bent(c, way * (k & 15));
        else c.on = k > 0;
        break;
      }
      case kGlide: memory(c.glide, v), aim(c), c.on = true; break;
      case kVibrato: if (v & 15) c.vibratoDepth = (v & 15) * 4; if (v >> 4) c.vibratoSpeed = (v >> 4) * 4; c.on = true; break;
      case kFineVibrato: if (v & 15) c.vibratoDepth = (v & 15) * 4; if (v >> 4) c.vibratoSpeed = v >> 4; c.on = true; break;
      case kTremor: memory(c.tremor, v), c.count = 0, c.on = true; break;
      case kArpeggio: c.count = 0, c.on = true; break;
      case kChannelVolume: c.whole = std::min(v, 64); break;
      case kChannelSlide: if (const int k = memory(c.wholeSlide, v)) c.on = first(c.whole, k, 64); break;
      case kOffset:
        memory(c.offset, v);
        if (Voice* w = of(c); w && q.note < 120) {
          const ItSample& s = *w->sample;
          w->at += c.offset * 256.0;
          const bool rounds = s.loopEnd > s.loopStart;
          const double end = rounds ? double(s.loopEnd) : double(s.data.size());
          if (w->at >= end) {
            if (rounds) w->at = double(s.loopStart) + std::fmod(w->at - double(s.loopStart), double(s.loopEnd - s.loopStart));
            else w->sample = nullptr, c.voice = -1;
          }
        }
        break;
      case kPanSlide:
        if (const int k = memory(c.panSlide, v)) {
          c.on = first(c.pan, k, 64);
          if (Voice* w = of(c)) w->pan = c.pan;
        }
        break;
      case kRetrigger: if (memory(c.retrigger, v)) c.count = c.retrigger & 15, c.on = true; break;
      case kTremolo: if (v & 15) c.tremoloDepth = v & 15; if (v >> 4) c.tremoloSpeed = v >> 4; c.on = true; break;
      case kSpecial: special(c, memory(c.special, v)); break;
      case kTempo: if (const int k = memory(c.tempo, v); k >= 32) tempo = k; else c.on = true; break;
      case kGlobal: global = std::min(v, 128); break;
      case kGlobalSlide: if (const int k = memory(c.globalSlide, v)) c.on = first(global, k, 128); break;
      case kPan: c.pan = v * 65793 >> 18; if (Voice* w = of(c)) w->pan = c.pan; break;
      case kPanbrello: if (v & 15) c.swayDepth = v & 15; if (v >> 4) c.swaySpeed = v >> 4; c.on = true; break;
      default: break;
    }
  }
  void special(Channel& c, int v) {
    const int y = v & 15;
    switch (v >> 4) {
      case 3: c.vibratoShape = y & 3; break;
      case 4: c.tremoloShape = y & 3; break;
      case 5: c.swayShape = y & 3; break;
      case 7:
        if (y < 3) { for (Voice& w : voices) if (w.sample && !w.ending && w.channel == int(&c - ch.data()) && int(&w - voices.data()) != c.voice) act(w, y == 0 ? 0 : y + 1); }
        else if (y < 7) { if (Voice* w = of(c)) w->next = y - 3; }
        break;
      case 8: c.pan = (y * 64 + 7) / 15; if (Voice* w = of(c)) w->pan = c.pan; break;
      case 11:
        if (!y) c.loopRow = row;
        else if (!c.loops) c.loops = y, loopTo = c.loopRow;
        else if (--c.loops) loopTo = c.loopRow;
        break;
      case 12: c.count = std::max(y, 1), c.on = true; break;
      case 14: if (!delayed) delay = y; break;
      default: break;
    }
  }

  void glided(Channel& c) {
    if (Voice* v = of(c); v && c.note < 120) {
      if (v->pitch > c.target) v->pitch = std::max(c.target, v->pitch - c.glide * 4);
      else if (v->pitch < c.target) v->pitch = std::min(c.target, v->pitch + c.glide * 4);
    }
  }
  void between(Channel& c, int index) {
    if (c.late && tick == c.late) { c.late = 0; play(c, index, c.cell); return; }
    if (c.late) return;
    if (c.louder) c.volume = std::min(64, c.volume + c.louder);
    if (c.softer) c.volume = std::max(0, c.volume - c.softer);
    if (c.bendBy) bent(c, c.bendBy * c.bend * 4);
    if (c.cell.volume > 192 && c.cell.volume <= 202) glided(c);
    if (c.cell.volume > 202 && c.cell.volume <= 212) c.vibratoAt += c.vibratoSpeed;
    if (c.louder || c.softer) if (Voice* v = of(c)) v->volume = c.volume;
    if (!c.on) {
      // (A slide on its first beat only, but the vibrato or the glide beside it goes on.)
      if (c.cell.effect == kVibratoSlide) c.vibratoAt += c.vibratoSpeed;
      if (c.cell.effect == kGlideSlide) glided(c);
      return;
    }
    Voice* v = of(c);
    switch (c.cell.effect) {
      case kVibratoSlide: case kGlideSlide: case kSlide:
        if (c.cell.effect == kVibratoSlide) c.vibratoAt += c.vibratoSpeed;
        if (c.cell.effect == kGlideSlide) glided(c);
        on(c.volume, c.slide, 64);
        if (v) v->volume = c.volume;
        break;
      case kDown: bent(c, -c.bend * 4); break;
      case kUp: bent(c, c.bend * 4); break;
      case kGlide: glided(c); break;
      case kVibrato: case kFineVibrato: c.vibratoAt += c.vibratoSpeed; break;
      case kTremor: ++c.count; break;
      case kArpeggio:
        if (v) v->pitch = pitchOf(v->note + (c.count == 0 ? c.cell.value & 15 : c.count == 1 ? c.cell.value >> 4 : 0));
        c.count = (c.count + 1) % 3;
        break;
      case kChannelSlide: on(c.whole, c.wholeSlide, 64); break;
      case kPanSlide: on(c.pan, c.panSlide, 64); if (v) v->pan = c.pan; break;
      case kRetrigger:
        if (--c.count <= 0) {
          c.count = c.retrigger & 15;
          static constexpr int kAdd[16] = {0, -1, -2, -4, -8, -16, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0};
          const int how = c.retrigger >> 4;
          c.volume = std::clamp(how == 6 ? c.volume * 2 / 3 : how == 7 ? c.volume / 2 : how == 14 ? c.volume * 3 / 2 : how == 15 ? c.volume * 2 : c.volume + kAdd[how], 0, 64);
          if (v) v->at = 0, v->volume = c.volume;
        }
        break;
      case kTremolo: c.tremoloAt += c.tremoloSpeed * 4; break;
      case kSpecial: if (c.special >> 4 == 12 && --c.count <= 0) { if (v) drop(*v); c.on = false; } break;
      case kTempo: tempo = std::clamp(c.tempo < 16 ? tempo + c.tempo : tempo - (c.tempo - 16), 32, 255); break;
      case kGlobalSlide: on(global, c.globalSlide, 128); break;
      case kPanbrello: c.swayAt += c.swaySpeed; break;
      default: break;
    }
  }
  void rowStarts() {
    const ItPattern* p = pattern();
    if (!p) return;
    for (size_t i = 0; i < ch.size(); ++i) {
      Channel& c = ch[i];
      c.cell = p->cells[size_t(row) * ch.size() + i];
      c.on = false, c.late = c.louder = c.softer = c.bendBy = 0;
      if (c.cell.effect == kSpecial) {
        const int v = c.cell.value ? c.cell.value : c.special;
        if (v >> 4 == 13 && (v & 15)) { c.special = v, c.late = v & 15; continue; }  // later
      }
      play(c, int(i), c.cell);
    }
  }

  // -- the voices, once a beat
  // Where an envelope stands. ended: it has come to its last point.
  static double level(const ItEnvelope& e, int tick, int point) {
    const auto& a = e.points[size_t(point)];
    if (size_t(point) + 1 >= e.points.size() || tick <= a.first) return a.second;
    const auto& b = e.points[size_t(point) + 1];
    return b.first > a.first ? a.second + double(b.second - a.second) * (tick - a.first) / (b.first - a.first) : b.second;
  }
  static bool advance(const ItEnvelope& e, int& tick, int& point, bool released) {
    const bool held = !released && e.holds, round = held || e.loops;
    const int from = held ? e.holdStart : e.loopStart, to = held ? e.holdEnd : e.loopEnd;
    if (round && !from && !to) { point = 0, tick = e.points[0].first; return false; }
    if (size_t(point) + 1 >= e.points.size() && !round) return true;
    ++tick;
    if (size_t(point) + 1 < e.points.size() && tick < e.points[size_t(point) + 1].first) return false;
    ++point;
    if (round) {
      if (point >= to) point = from, tick = e.points[size_t(from)].first;
      return false;
    }
    if (size_t(point) + 1 < e.points.size()) return false;
    point = int(e.points.size()) - 1, tick = e.points.back().first;
    return true;
  }
  void sound(Voice& v) {
    const ItInstrument& n = *v.instrument;
    const ItSample& s = *v.sample;
    const Channel& c = ch[size_t(v.channel)];
    const bool own = c.voice == int(&v - voices.data());
    double bend = 0;
    if (own) {
      const int e = c.cell.effect;
      if (tick && !c.late && (e == kVibrato || e == kFineVibrato || e == kVibratoSlide || (c.cell.volume > 202 && c.cell.volume <= 212))) bend += double(wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth) / 64;
    }
    if (s.vibratoDepth && s.vibratoSpeed) {
      v.swing += s.vibratoSpeed, v.swingDepth = std::min(v.swingDepth + s.vibratoRate, s.vibratoDepth << 8);
      bend += double(wave(s.vibratoShape, v.swing) * (v.swingDepth >> 8)) / 64;
    }
    if (n.pitch.on) bend += level(n.pitch, v.ticks[2], v.points[2]) * 32;
    double loud = v.volume;
    if (own && c.cell.effect == kTremolo && c.on) loud = std::clamp(loud + wave(c.tremoloShape, c.tremoloAt) * c.tremoloDepth / 32.0, 0.0, 64.0);
    if (own && c.cell.effect == kTremor && c.on) {
      const int up = std::max(1, c.tremor >> 4), down = std::max(1, c.tremor & 15);
      if (c.count % (up + down) >= up) loud = 0;
    }
    double amount = loud / 64 * c.whole / 64 * s.global / 64 * n.global / 128 * global / 128 * v.fade / 1024;
    if (n.volume.on) amount *= std::clamp(level(n.volume, v.ticks[0], v.points[0]) / 64, 0.0, 1.0);
    double pan = v.pan + (v.key - n.middle) * n.sway / 8.0;
    if (n.place.on) pan += level(n.place, v.ticks[1], v.points[1]) * (v.pan < 32 ? v.pan : 64 - v.pan) / 32;
    if (own && c.cell.effect == kPanbrello && c.on) pan += wave(c.swayShape, c.swayAt) * c.swayDepth / 32.0;
    pan = std::clamp(pan, 0.0, 64.0) / 64;
    v.step = s.rate * std::exp2(std::clamp(v.pitch + bend, -7680.0, 7680.0) / 768) / kRate;
    v.toLeft = float(amount * (1 - pan)), v.toRight = float(amount * pan);
    // On to the next beat.
    if (n.volume.on && advance(n.volume, v.ticks[0], v.points[0], v.released)) {
      if (n.volume.points.back().second == 0) { v.ending = true; if (own) ch[size_t(v.channel)].voice = -1; }
      else v.fading = true;
    }
    if (n.place.on) advance(n.place, v.ticks[1], v.points[1], v.released);
    if (n.pitch.on) advance(n.pitch, v.ticks[2], v.points[2], v.released);
    if (v.fading && n.fade) {
      v.fade -= n.fade;
      if (v.fade <= 0) { v.fade = 0; drop(v); }
    }
  }

  // One beat of the song: the row's start or what goes on within it. next: how long it lasts, in values.
  void beat() {
    if (!tick) { if (!delayed) rowStarts(); }
    else for (size_t i = 0; i < ch.size(); ++i) between(ch[i], int(i));
    for (Voice& v : voices) if (v.sample && !v.ending) sound(v);
    next = kRate * 2.5 / tempo;
    if (++tick >= speed) forward();
  }
  void forward() {
    tick = 0;
    if (delay > 0) { --delay, delayed = true; return; }
    delayed = false;
    const ItPattern* p = pattern();
    int to = row + 1, at = order;
    if (loopTo >= 0) to = loopTo;
    else if (nextOrder >= 0) at = nextOrder, to = std::max(0, nextRow);
    else if (nextRow >= 0) at = order + 1, to = nextRow;
    else if (!p || to >= p->rows) at = order + 1, to = 0;
    if (at != order) for (Channel& c : ch) c.loopRow = 0;
    nextOrder = nextRow = loopTo = -1;
    order = at == order ? at : place(at), row = to;
    if (const ItPattern* now = pattern(); !now || row >= now->rows) row = 0;
  }

  int step(int frames, float* mix) {
    if (left < 1) beat(), left += next;
    const int n = std::max(1, std::min(frames, int(left)));
    for (Voice& v : voices) if (v.sample) voice(v, n, mix);
    left -= n, produced += n;
    return n;
  }
  void voice(Voice& v, int n, float* mix) {
    const ItSample& s = *v.sample;
    const bool held = !v.released && s.holdEnd > s.holdStart, rounds = held || s.loopEnd > s.loopStart;
    const int64_t from = held ? s.holdStart : s.loopStart, to = held ? s.holdEnd : s.loopEnd;
    const double end = rounds ? double(to) : double(s.data.size());
    if (v.left < 0) v.left = v.toLeft, v.right = v.toRight;
    if (!mix) {
      v.at += v.step * n;
      if (rounds && v.at >= end) v.at = double(from) + std::fmod(v.at - double(from), double(to - from));
      v.left = v.toLeft, v.right = v.toRight;
      if (v.at >= end || v.ending) gone(v);
      return;
    }
    const int64_t size = int64_t(s.data.size());
    auto value = [&](int64_t i) -> float {
      if (rounds && i >= to) i = from + (i - from) % (to - from);
      return i >= 0 && i < size ? s.data[size_t(i)] : 0;
    };
    for (int i = 0; i < n; ++i) {
      if (v.at >= end) {
        if (!rounds) { gone(v); return; }
        v.at = double(from) + std::fmod(v.at - double(from), double(to - from));
      }
      const int64_t j = int64_t(v.at);
      const float t = float(v.at - double(j)), a = value(j - 1), b = value(j), d = value(j + 1), e = value(j + 2);
      const float x = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
      v.left += (v.toLeft - v.left) * 0.03f, v.right += (v.toRight - v.right) * 0.03f;
      mix[i * 2] += x * v.left, mix[i * 2 + 1] += x * v.right;
      v.at += v.step;
    }
    if (v.ending && v.left + v.right < 0.0005f) gone(v);
  }
  void gone(Voice& v) {
    if (v.channel >= 0 && ch[size_t(v.channel)].voice == int(&v - voices.data())) ch[size_t(v.channel)].voice = -1;
    v.sample = nullptr;
  }
};

ItPlayer::ItPlayer(std::shared_ptr<const ItSong> song, int loops, double fadeSeconds) : s_(std::make_unique<State>()) {
  State& s = *s_;
  s.m = std::move(song);
  if (!s.m) return;
  // Played once without sound, until a row comes a second time.
  s.start();
  double time = 0;
  std::map<std::pair<int, int>, double> seen;
  while (time < double(kRate) * 60 * 30) {
    if (!s.tick && !s.delayed && !s.looping()) {
      const auto [it, fresh] = seen.emplace(std::make_pair(s.order, s.row), time);
      if (!fresh) { s.loopStart = int64_t(it->second); break; }
    }
    s.beat();
    time += s.next;
  }
  s.length = int64_t(time);
  // A few notes and then nothing for seconds, over and over: a jingle that plays once.
  if (s.loopStart >= 0 && s.length < kRate * 60) {
    s.start();
    int64_t last = 0;
    while (s.produced < s.length) {
      s.step(2048, nullptr);
      if (std::any_of(s.voices.begin(), s.voices.end(), [](const State::Voice& v) { return v.sample && v.toLeft + v.toRight > 0.002f; })) last = s.produced;
    }
    if (last > 0 && last < kRate * 20 && s.length - last > (s.length < kRate * 10 ? kRate * 3 / 10 : kRate * 2)) s.length = last, s.loopStart = -1;
  }
  s.start();
  s.ok = s.length > 0;
  if (s.loopStart < 0) s.stopAt = s.length + kRate;
  else if (loops > 0) s.fadeFrom = s.loopStart + (s.length - s.loopStart) * loops, s.fade = int64_t(fadeSeconds * kRate), s.stopAt = s.fadeFrom + s.fade;
}
ItPlayer::~ItPlayer() = default;
bool ItPlayer::ok() const { return s_->ok; }
int64_t ItPlayer::position() const { return s_->produced; }
void ItPlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) const {
  length = s_->loopStart >= 0 ? s_->length : s_->length + kRate;
  loopStart = s_->loopStart, loopEnd = s_->loopStart >= 0 ? s_->length : -1;
}
int ItPlayer::render(int16_t* stereo, int frames) {
  State& s = *s_;
  if (!s.ok) return 0;
  const double loud = 26000 / std::sqrt(std::max(4, s.m->channels) / 4.0);
  int written = 0;
  while (written < frames && (s.stopAt < 0 || s.produced < s.stopAt)) {
    float mix[256 * 2] = {};
    const int64_t before = s.produced;
    const int n = s.step(std::min(frames - written, 256), mix);
    for (int i = 0; i < n; ++i) {
      double gain = loud;
      if (s.fadeFrom >= 0 && s.fade > 0 && before + i > s.fadeFrom) gain *= std::max(0.0, 1.0 - double(before + i - s.fadeFrom) / double(s.fade));
      for (int c = 0; c < 2; ++c) stereo[(written + i) * 2 + c] = int16_t(std::clamp(mix[i * 2 + c] * gain, -32768.0, 32767.0));
    }
    written += n;
  }
  return written;
}
void ItPlayer::seek(int64_t sample) {
  State& s = *s_;
  if (!s.ok) return;
  if (s.stopAt >= 0) sample = std::min(sample, s.stopAt);
  if (sample < s.produced) s.start();
  while (s.produced < sample) s.step(int(std::min<int64_t>(sample - s.produced, 1 << 16)), nullptr);
}

} // namespace gamemusic
