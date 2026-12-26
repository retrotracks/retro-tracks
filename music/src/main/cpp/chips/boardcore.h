// What the sound processors of arcade boards have in common (board.cpp: Neo Geo; arcade.cpp: the others): the processor
// with its orders, the timers of Yamaha's chips, and how notes are told from what is written.
// Writes as they are kept: chip << 12 | half << 8 | register, chip = 1 and up; 0x8000 on top: how the chip stands at the
// beginning. 0xE00, 0xF00 | voice: a note, its height in two bytes (128 a semitone; 0x8000 on: a sample).
#pragma once

#include "board.h"

#include "z80.h"

#include <algorithm>
#include <cmath>

namespace gamemusic {
namespace {

using namespace z80;

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}

struct Part {
  const uint8_t* at = nullptr;
  size_t size = 0;
};

// Which bytes of the samples a song uses, for its file.
struct Used {
  std::vector<std::pair<uint32_t, uint32_t>> from;
  void add(uint32_t a, uint32_t b) {
    if (b > a && std::find(from.begin(), from.end(), std::pair(a, b)) == from.end()) from.emplace_back(a, b);
  }
  // As VGM data blocks of this type.
  void blocks(std::vector<uint8_t>& out, uint8_t type, const Part& rom, bool second = false) {
    std::sort(from.begin(), from.end());
    std::vector<std::pair<uint32_t, uint32_t>> whole;
    for (auto [a, b] : from) {
      b = uint32_t(std::min<size_t>(b, rom.size));
      if (a >= b) continue;
      if (!whole.empty() && a <= whole.back().second + 256) whole.back().second = std::max(whole.back().second, b);
      else whole.emplace_back(a, b);
    }
    if (whole.empty()) return;
    const uint32_t total = whole.back().second;
    for (const auto& [a, b] : whole) {
      out.insert(out.end(), {0x67, 0x66, type});
      put32(out, (b - a + 8) | (second ? 0x80000000u : 0)), put32(out, total), put32(out, a);
      out.insert(out.end(), rom.at + a, rom.at + b);
    }
  }
};

// --- Chips ---

int semitones(double hertz) { return hertz > 8 ? std::clamp(int(std::lround((69 + 12 * std::log2(hertz / 440)) * 128)), 0, 0x7FFF) : 0; }

// Yamaha's timers, as all its chips of the kind have them: A counts in one sample, B in sixteen.
struct Timers {
  double end[2];
  uint8_t flags, control, high, low, b;
  void set(uint64_t now, uint8_t v, double sample) {
    for (int i = 0; i < 2; ++i) if (((v >> i) & 1) && !((control >> i) & 1)) end[i] = double(now) + period(i, sample);
    if (v & 0x10) flags &= uint8_t(~1);
    if (v & 0x20) flags &= uint8_t(~2);
    control = v;
  }
  double period(int i, double sample) const { return i ? (256 - b) * 16 * sample : (1024 - (high << 2 | (low & 3))) * sample; }
  void pass(uint64_t now, double sample) {
    for (int i = 0; i < 2; ++i) {
      if (!((control >> i) & 1) || double(now) < end[i]) continue;
      while (end[i] <= double(now)) end[i] += period(i, sample);
      if ((control >> (2 + i)) & 1) flags |= uint8_t(1 << i);
    }
  }
};

// Square waves (AY-3-8910 and those inside Yamaha's OPN chips): a note begins when a voice gets louder all at once, or
// when its pitch leaps while it sounds.
struct Squares {
  uint8_t was[3];     // the volumes at the last look
  uint16_t pitch[3];  // of the note last told
  uint64_t dirty;     // when something was written last; 0 = nothing new
  template <class E> void look(uint64_t now, uint64_t settle, const uint8_t* r, double clock, int voice, E emit) {
    if (!dirty || now < dirty + settle) return;
    dirty = 0;
    for (int c = 0; c < 3; ++c) {
      const int period = r[2 * c] | (r[2 * c + 1] & 15) << 8, volume = (r[8 + c] & 16) ? 15 : r[8 + c] & 15;
      const bool tone = !((r[7] >> c) & 1), noise = !((r[7] >> (3 + c)) & 1);
      const int now_ = !tone && !noise ? 0 : volume;
      if (now_) {
        const int p = tone ? semitones(clock / 16 / std::max(1, period)) : 0x8000 | 0x700 | c;
        const bool louder = now_ >= was[c] + 3 || (!was[c] && now_), leap = std::abs(p - pitch[c]) > 90;
        if (louder || leap) emit(voice + c, uint16_t(p)), pitch[c] = uint16_t(p);
      }
      was[c] = uint8_t(now_);
    }
  }
};

// Some games' songs are recordings: one sample of half a minute or more. So that such a one is not taken for a single note,
// it is told again every second, each time as another, and once more where it ends.
struct Long {
  uint64_t next, end;
  uint32_t what;
  void begin(uint64_t now, uint64_t until, uint32_t from, double second) {
    next = end = 0;
    if (double(until - now) > 6 * second) next = now + uint64_t(second), end = until, what = from * 131 + 7;
  }
  template <class E> void look(uint64_t now, double second, E emit) {
    if (!next || now < next) return;
    emit(uint16_t(0x8000 | (what++ & 0x7FFF)));
    next = next >= end ? 0 : std::min(end, next + uint64_t(second));
  }
};

// --- A board with a Z80 ---

struct Core {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;
  uint64_t clock, line0;
  uint8_t latch, reply;
  bool waiting, nmiOn, nmi;  // an order not read yet; may it interrupt; it does so at the next moment
  uint8_t bank[4];
  bool after;                // a second order waits: when it goes, and which
  uint8_t afterWhat;
  uint64_t afterAt;
  uint8_t said;              // orders given since it was switched on
  uint32_t idle;             // how often it ran where no program is
  // (arcade.cpp:)
  uint8_t syt[6], page;      // Taito's go-between: four halves of numbers, what is full, which is meant; a wide number's upper half
  bool sytOn, called;        // may it interrupt; the board's own clock has
  double tick[2];            // when that is next
  uint64_t given;            // when the last order came
  uint8_t state, held;       // what has interrupted and is not dealt with yet; a number laid down
  uint64_t armed;            // when the sample chip's next beat interrupts; 0 = it does not
};

template <class Board, class Chips> class Z80Board : public ChipMachine {
public:
  static constexpr uint16_t kZ80Rest = 0xFFFF;  // (never: the program goes on by itself)
  static constexpr uint64_t kZ80Line = 72;

  explicit Z80Board(std::shared_ptr<const std::vector<uint8_t>> image, double clock) : image_(std::move(image)), clock_(clock) {
    for (size_t i = 0; i < 8; ++i) {
      const uint32_t at = le32(image_->data() + 8 + 8 * i), size = le32(image_->data() + 12 + 8 * i);
      part_[i] = {image_->data() + at, size};
    }
  }

  // --- For the search ---
  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    std::memset(static_cast<void*>(&chips), 0, sizeof chips);
    std::memset(ram, 0, sizeof ram);
    s.sp = 0xFFFF, s.a = s.f = 0xFF;
    me().begin();
    writes_.clear();
  }
  void run(uint64_t until, Watch* watch) override { z80::run(me(), s, until, watch); }
  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return clock_; }
  double clocksAFrame() const override { return clock_ / 60; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + sizeof chips + sizeof ram);
    std::memcpy(state.data(), &s, sizeof s), std::memcpy(state.data() + sizeof s, &chips, sizeof chips), std::memcpy(state.data() + sizeof s + sizeof chips, ram, sizeof ram);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s + sizeof chips + sizeof ram)
      std::memcpy(static_cast<void*>(&s), state.data(), sizeof s), std::memcpy(static_cast<void*>(&chips), state.data() + sizeof s, sizeof chips), std::memcpy(ram, state.data() + sizeof s + sizeof chips, sizeof ram);
    writes_.clear();
  }
  void rest() override {}
  bool resting() const override { return true; }
  void still(bool) override {}
  bool call(uint32_t, const uint8_t*, uint64_t, uint64_t) override { return false; }
  void poke(uint16_t, uint8_t) override {}
  uint8_t peek(uint16_t) const override { return 0; }
  int registers() const override { return 0; }
  std::vector<int> handed(uint32_t, int) const override { return {}; }
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  void opening(uint32_t place) override { opening_ = int(place & 0xFF); }
  uint8_t cartridge(uint32_t where) const override { return where < part_[0].size ? part_[0].at[where] : 0; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  bool chip(const ChipWrite& w) const override { return w.where >= 0xE00; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if ((w.where & 0xFF00) == 0xE00) r[0] = w.value;
    if ((w.where & 0xFF00) != 0xF00) return 0;
    return uint32_t((w.where & 0xFF) + 1) << 16 | uint32_t(r[0]) << 8 | w.value;
  }
  bool silent(const uint8_t*) const override { return false; }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    return note & 0x8000 ? -1 : double(note & 0x7FFF) / 128;
  }

  // --- For the processor ---
  bool interrupt() { return me().line(); }
  bool z80Still() const { return false; }
  void push(uint16_t v) {
    me().put(uint16_t(s.sp - 1), uint8_t(v >> 8)), me().put(uint16_t(s.sp - 2), uint8_t(v));
    s.sp = uint16_t(s.sp - 2);
  }
  void lines() {
    while (s.clock >= s.line0 + kZ80Line) s.line0 += kZ80Line;
    me().pass();
    if (s.nmi) {
      s.nmi = false, s.halt = false, s.iff1 = false;
      push(s.pc);
      s.pc = 0x66, s.clock += 11;
    }
    // (A program that has run into nothing.)
    if (s.pc < 0xFF00 && me().get(s.pc) == 0xFF && me().get(0x38) == 0xFF) s.lost = ++s.idle > 2000;
  }
  uint32_t functionAt(uint16_t a) const { return a; }
  bool ramHere(uint16_t a) const { return me().placeOf(a) == ~0u; }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return me().placeOf(a); }
  bool soundAt(uint16_t, uint8_t) const { return false; }
  bool soundPort(uint8_t) const { return false; }
  uint64_t timeOf(uint64_t c) const { return c; }
  void registersTo(uint8_t*) const {}
  uint64_t mapperNow() const { return 0; }

  Core s;
  Chips chips;
  uint8_t ram[0x4000];

protected:
  Board& me() { return static_cast<Board&>(*this); }
  const Board& me() const { return static_cast<const Board&>(*this); }
  void wrote(uint16_t where, uint8_t value) { writes_.push_back({s.clock, where, value}); }
  void tell(int voice, uint16_t pitch) { wrote(0xE00, uint8_t(pitch >> 8)), wrote(uint16_t(0xF00 | voice), uint8_t(pitch)); }
  uint8_t program(size_t at) const { return part_[0].size ? part_[0].at[at % part_[0].size] : 0xFF; }

  std::shared_ptr<const std::vector<uint8_t>> image_;
  Part part_[8];
  double clock_;
  int opening_ = 0;
  std::vector<ChipWrite> writes_;
};

// --- Yamaha's YM2610: four FM voices, three squares, six samples at one speed and one at any ---

struct Ym2610 {
  uint8_t r[2][256];
  uint8_t half[2];     // the higher byte of a pitch, kept until the lower one comes
  uint8_t keys[6];
  Timers timers;
  Squares squares;
  uint8_t ended, mask;  // samples that have come to their end (a program may wait for it)
  uint64_t until[7];    // when; 0 = not playing
  Long recording[7];
};

// `Clock`: of the chip, `Per`: clocks of the processor in one of its samples (144 of the chip's own).
template <class Host> class OpnB {
public:
  static void write(Host& h, Ym2610& y, int port, uint8_t reg, uint8_t v, double clock, double sample, uint16_t code) {
    const uint64_t now = h.s.clock;
    y.r[port][reg] = v;
    h.logged(uint16_t(code | port << 8 | reg), v);
    if (port == 0 && reg < 0x10) {
      y.squares.dirty = now + 1;
    } else if (port == 0 && reg == 0x10) {
      if (v & 1) y.until[6] = y.recording[6].next = 0;
      if (v & 0x80) {
        const uint32_t from = uint32_t(y.r[0][0x12] | y.r[0][0x13] << 8) << 8, to = (uint32_t(y.r[0][0x14] | y.r[0][0x15] << 8) + 1) << 8;
        const uint32_t delta = std::max(1, y.r[0][0x19] | y.r[0][0x1A] << 8);
        const double hertz = clock / 144 * delta / 65536;
        y.until[6] = to > from && !(v & 0x10) ? now + uint64_t(double(to - from) * 2 / hertz * h.clocksASecond()) + 1 : 0;
        y.ended &= 0x7F;
        y.recording[6].begin(now, std::max(now, y.until[6]), from >> 8, h.clocksASecond());
        // (One sample at many speeds is a tune, many samples at one are none.)
        h.noted(7, uint16_t(0x8000 | ((from >> 8) * 7 + (delta >> 6)) % 0x7FFF));
      }
    } else if (port == 0 && reg == 0x1C) {
      y.ended &= uint8_t(~v), y.mask = v;
    } else if (port == 0 && reg == 0x24) {
      y.timers.high = v;
    } else if (port == 0 && reg == 0x25) {
      y.timers.low = v;
    } else if (port == 0 && reg == 0x26) {
      y.timers.b = v;
    } else if (port == 0 && reg == 0x27) {
      y.timers.set(now, v, sample);
    } else if (port == 0 && reg == 0x28) {
      const int c = v & 7;
      if ((c & 3) == 3) return;
      const int ch = (c & 4 ? 3 : 0) + (c & 3);
      const uint8_t on = uint8_t(v >> 4), was = y.keys[ch];
      y.keys[ch] = on;
      if (!on || was) return;
      const uint8_t* bank = y.r[c >> 2];
      const int high = bank[0xA4 + (c & 3)], fnum = (high & 7) << 8 | bank[0xA0 + (c & 3)], block = (high >> 3) & 7;
      if (fnum) h.noted(ch == 0 ? 2 : ch - 1 - (ch > 3), uint16_t(semitones(fnum * std::ldexp(1.0, block - 1) * (clock / 144) / (1 << 20))));
    } else if (port == 1 && reg == 0) {
      for (int i = 0; i < 6; ++i) {
        if (!((v >> i) & 1)) continue;
        if (v & 0x80) {
          y.until[i] = y.recording[i].next = 0;
          continue;
        }
        const uint32_t from = uint32_t(y.r[1][0x10 + i] | y.r[1][0x18 + i] << 8) << 8, to = (uint32_t(y.r[1][0x20 + i] | y.r[1][0x28 + i] << 8) + 1) << 8;
        y.until[i] = to > from ? now + uint64_t(double(to - from) * 2 * 432 / clock * h.clocksASecond()) + 1 : 0;
        y.ended &= uint8_t(~(1 << i));
        y.recording[i].begin(now, std::max(now, y.until[i]), from >> 8, h.clocksASecond());
        h.noted(7, uint16_t(0x8000 | ((from >> 8) & 0x7FFF)));
      }
    }
  }
  static void pass(Host& h, Ym2610& y, double clock, double sample) {
    y.timers.pass(h.s.clock, sample);
    for (int i = 0; i < 7; ++i) if (y.until[i] && h.s.clock >= y.until[i]) y.until[i] = 0, y.ended |= uint8_t(i == 6 ? 0x80 : 1 << i) & uint8_t(~y.mask);
    for (Long& l : y.recording) l.look(h.s.clock, h.clocksASecond(), [&](uint16_t p) { h.noted(7, p); });
    y.squares.look(h.s.clock, uint64_t(h.clocksASecond() * 0.0006), y.r[0], clock / 4, 4, [&](int voice, uint16_t p) { h.noted(voice, p); });
  }
  static void standing(const Ym2610& y, uint16_t code, std::vector<ChipWrite>& out) {
    auto say = [&](int port, int reg, uint8_t v) { out.push_back({0, uint16_t(0x8000 | code | port << 8 | reg), v}); };
    for (const uint8_t c : {0, 1, 2, 4, 5, 6}) say(0, 0x28, c);
    say(1, 0, 0xBF), say(0, 0x10, 1), say(0, 0x10, 0);
    say(0, 0x22, y.r[0][0x22]), say(0, 0x27, y.r[0][0x27] & 0xC0);
    for (int reg = 0; reg < 0x0E; ++reg) say(0, reg, y.r[0][reg]);
    for (int reg = 0x11; reg < 0x1C; ++reg) if (reg != 0x16 && reg != 0x17 && reg != 0x18) say(0, reg, y.r[0][reg]);
    say(1, 1, y.r[1][1]);
    for (int reg = 8; reg < 0x2E; ++reg) if ((reg & 7) < 6) say(1, reg, y.r[1][reg]);
    for (int port = 0; port < 2; ++port) {
      for (int reg = 0x30; reg < 0xA0; ++reg) if ((reg & 3) != 3) say(port, reg, y.r[port][reg]);
      for (int c = 0; c < 3; ++c) say(port, 0xA4 + c, y.r[port][0xA4 + c]), say(port, 0xA0 + c, y.r[port][0xA0 + c]);
      if (!port) for (int c = 0; c < 3; ++c) say(0, 0xAC + c, y.r[0][0xAC + c]), say(0, 0xA8 + c, y.r[0][0xA8 + c]);
      for (int reg = 0xB0; reg < 0xB7; ++reg) if ((reg & 3) != 3) say(port, reg, y.r[port][reg]);
    }
  }
  // What the samples used are, from all that is written.
  static void uses(const std::vector<ChipWrite>& writes, uint16_t code, uint8_t (&r)[2][256], Used& a, Used& b) {
    for (const ChipWrite& w : writes) {
      if ((w.where & 0x7000) != code) continue;
      const int port = (w.where >> 8) & 1, reg = w.where & 0xFF;
      r[port][reg] = w.value;
      if (port == 1 && reg == 0 && !(w.value & 0x80)) for (int i = 0; i < 6; ++i) if ((w.value >> i) & 1) a.add(uint32_t(r[1][0x10 + i] | r[1][0x18 + i] << 8) << 8, (uint32_t(r[1][0x20 + i] | r[1][0x28 + i] << 8) + 1) << 8);
      if (port == 0 && reg == 0x10 && (w.value & 0x80)) b.add(uint32_t(r[0][0x12] | r[0][0x13] << 8) << 8, (uint32_t(r[0][0x14] | r[0][0x15] << 8) + 1) << 8);
    }
  }
};

} // namespace
} // namespace gamemusic
