// The Super Nintendo, silently (see snes.h). Written from the published descriptions of the console's two processors.
#include "snes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gamemusic {

namespace {

constexpr uint64_t kNever = ~uint64_t(0);
constexpr double kSoundClock = 21477272.0 / 1024000.0;  // clocks of the console while the sound chip does one of its own

// --- The sound chip's processor --------------------------------------------------------------------------------------

constexpr uint8_t kSoundCycles[256] = {
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 12, 5,
    3, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,
    3, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9, 2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 5, 5, 2, 2, 6, 3,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3, 2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3};

struct SoundState {
  uint8_t ram[65536];
  uint8_t dsp[128];
  uint8_t in[4], out[4];        // what the console wrote, what the chip answers
  uint8_t a, x, y, sp;
  uint16_t pc;
  bool n, v, p, h, z, c, i;
  uint8_t dspAt, control;
  uint8_t target[3], count[3];
  uint32_t step[3];             // how many of the chip's clocks into the next tick
  uint64_t timed[3];
  uint64_t cycle;
  uint16_t loader;              // where in the loader it is, 0 = not in it
  uint16_t loadTo;
  uint8_t loadAt;
  bool seen;
  bool stopped;
  bool exact;                   // the loader keeps the real one's time (see SnesMachine::power)
  uint8_t keyed;                // voices that are sounding
  uint64_t keyedAt[8];
  uint64_t bentAt[8];           // when the voice was last told how its loudness goes on
  uint32_t lasts[8];            // how many samples it has; 0 = it goes round
};

class Sound {
public:
  SoundState s;
  std::vector<SnesNote>* notes = nullptr;
  uint32_t* begun = nullptr;

  void power(bool exact) {
    std::memset(&s, 0, sizeof s);
    s.sp = 0xEF, s.control = 0x80, s.loader = 1, s.exact = exact;
    if (!exact) s.out[0] = 0xAA, s.out[1] = 0xBB;  // (Battle Commander takes it at its word, and starts too early)
    s.dsp[0x6C] = 0xE0, s.dsp[0x7C] = 0xFF;
  }

  void run(uint64_t until) {  // in its own clocks
    until_ = until;
    while (s.cycle < until) {
      if (s.stopped) { s.cycle = until; return; }
      if (s.loader && s.exact) { if (!loadExactly()) return; continue; }
      if (s.loader) { load(); continue; }
      // (What an instruction does to the world outside, it does at its end: one that has no time left waits.)
      if (s.cycle + kSoundCycles[s.ram[s.pc]] > until) return;
      step();
    }
  }

private:
  // The same with the real loader's time between looking and answering (its 64 bytes, counted out): games whose own side takes
  // a byte's arrival for granted, or that go back into it behind the part that clears the memory, need that.
  bool wait(int cycles) {
    if (s.cycle + uint64_t(cycles) > until_) return false;
    s.cycle += uint64_t(cycles);
    return true;
  }
  bool loadExactly() {
    switch (s.loader) {
      case 1:  // memory is cleared, from EF down to 1
        if (!wait(2394)) return false;
        std::memset(s.ram + 1, 0, 0xEF), s.x = s.a = 0, s.sp = 0xEF, s.loader = 2;
        return true;
      case 2: if (!wait(5)) return false; s.out[0] = 0xAA, s.loader = 3; return true;
      case 3: if (!wait(5)) return false; s.out[1] = 0xBB, s.loader = 4; return true;
      case 4: if (!wait(4)) return false; s.loader = s.in[0] == 0xCC ? 6 : 5; return true;
      case 5: if (!wait(5)) return false; s.loader = 4; return true;
      case 6: if (!wait(1 + 2 + 4 + 3)) return false; s.loadTo = s.in[2], s.loader = 7; return true;  // where to
      case 7: if (!wait(2)) return false; s.loadTo = uint16_t(s.loadTo | s.in[3] << 8), s.loader = 8; return true;
      case 8: if (!wait(5 + 3)) return false; s.ram[0] = uint8_t(s.loadTo), s.ram[1] = uint8_t(s.loadTo >> 8), s.a = s.in[0], s.loader = 9; return true;
      case 9: if (!wait(2)) return false; s.y = s.in[1], s.loader = 10; return true;
      case 10: if (!wait(4)) return false; s.out[0] = s.a, s.a = s.x = s.y, s.loader = 11; return true;
      case 11:  // on with bytes, or off to the program
        if (s.x) { if (!wait(2 + 2 + 4)) return false; s.loader = 12; return true; }
        if (!wait(2 + 2 + 2 + 6)) return false;
        s.loader = 0, s.pc = uint16_t(s.ram[0] | s.ram[1] << 8), s.z = true, s.n = false;
        return true;
      case 12: if (!wait(3)) return false; s.y = s.in[0], s.loader = s.y ? 13 : 14; return true;  // the first one is numbered 0
      case 13: if (!wait(4)) return false; s.loader = 12; return true;
      case 14: if (!wait(2 + 3)) return false; s.loadAt = uint8_t(s.y - s.in[0]), s.loader = s.loadAt ? 18 : 15; return true;
      case 15: if (!wait(2 + 3)) return false; s.a = s.in[1], s.loader = 16; return true;
      case 16: if (!wait(4)) return false; s.out[0] = s.y, s.loader = 17; return true;
      case 17:
        if (!wait(7)) return false;
        s.ram[uint16_t((s.ram[0] | s.ram[1] << 8) + s.y)] = s.a;
        s.cycle += 2 + 4 - 2;  // (the next look takes its own two)
        if (!++s.y) ++s.ram[1], s.cycle += 6;
        s.loader = 14;
        return true;
      case 18:  // another number: not here yet, or already past
        if (!(s.loadAt & 0x80)) { if (!wait(4 + 4 - 2)) return false; s.loader = 14; return true; }
        if (!wait(4 + 2 + 3)) return false;
        s.loadAt = uint8_t(s.y - s.in[0]);
        if (!wait(2)) s.cycle += 2;
        s.loader = s.loadAt & 0x80 ? 6 : 14;
        return true;
      default: s.loader = 1; return true;
    }
  }

  // The loader every console has in its sound chip: the game's bytes come in one by one.
  void load() {
    s.cycle += 8;
    // (The two bytes of one write come one after the other: what it waited for is seen first, the rest is read then.)
    const bool sees = s.loader == 2 ? s.in[0] == 0xCC : s.loader == 3 ? s.in[0] == 0 : s.loader == 4 && (s.in[0] == s.loadAt || int8_t(uint8_t(s.loadAt - s.in[0])) < 0);
    if (s.loader > 1 && !s.seen) { s.seen = sees; return; }
    s.seen = false;
    switch (s.loader) {
      case 1:  // "ready", once it has cleared its memory: until then a game sees what was answered last
        s.cycle += 2400;
        std::memset(s.ram, 0, 0xF0);
        s.out[0] = 0xAA, s.out[1] = 0xBB, s.loader = 2;
        break;
      case 2:
        if (s.in[0] == 0xCC) begin();
        break;
      case 3:  // the first byte is numbered 0
        if (s.in[0] == 0) s.loader = 4, s.loadAt = 0;
        break;
      default: {
        const uint8_t said = s.in[0];
        if (said == s.loadAt) {
          s.ram[uint16_t(s.loadTo + s.loadAt)] = s.in[1];
          s.out[0] = s.loadAt;
          if (!++s.loadAt) s.loadTo = uint16_t(s.loadTo + 0x100);
        } else if (int8_t(uint8_t(s.loadAt - said)) < 0) {
          begin();
        }
      }
    }
  }
  void begin() {
    s.loadTo = uint16_t(s.in[2] | s.in[3] << 8);
    s.out[0] = s.in[0];
    s.ram[0] = s.in[2], s.ram[1] = s.in[3];
    if (s.in[1]) { s.loader = 3; return; }
    s.loader = 0, s.pc = s.loadTo, s.a = s.x = s.y = 0, s.sp = 0xEF, s.p = false, s.z = true, s.n = false;
  }

  uint8_t timer(int t) {
    tick(t);
    const uint8_t v = s.count[t] & 15;
    s.count[t] = 0;
    return v;
  }
  void tick(int t) {
    if (!(s.control >> t & 1)) { s.timed[t] = s.cycle; return; }
    const uint64_t period = uint64_t(s.target[t] ? s.target[t] : 256) * (t == 2 ? 16 : 128);
    const uint64_t past = s.cycle - s.timed[t], n = past / period;
    s.count[t] = uint8_t(s.count[t] + n), s.timed[t] += n * period;
  }

public:
  std::vector<uint8_t>* touched = nullptr;

private:
  // It mostly waits for the next tick: rounds of a loop in which nothing changes are left out, as many as fit.
  struct Idle { uint64_t cycle = 0, changes = 0; uint32_t registers = 0; uint16_t pc = 0; };
  Idle idle_[3];
  uint64_t changes_ = 0, until_ = 0;
  void idle(int t) {
    Idle& i = idle_[t];
    const uint32_t registers = uint32_t(s.a) << 24 | uint32_t(s.x) << 16 | uint32_t(s.y) << 8 | s.sp;
    if (i.pc == s.pc && i.changes == changes_ && i.registers == registers && s.cycle > i.cycle) {
      const uint64_t round = s.cycle - i.cycle;
      uint64_t next = until_;
      for (int k = 0; k < 3; ++k) {
        if (!(s.control >> k & 1)) continue;
        const uint64_t tick = s.timed[k] + uint64_t(s.target[k] ? s.target[k] : 256) * (k == 2 ? 16 : 128);
        if (tick > s.cycle) next = std::min(next, tick);
      }
      if (next > s.cycle + round) s.cycle += (next - s.cycle - 1) / round * round;
    }
    i = {s.cycle, changes_, registers, s.pc};
  }

  uint8_t get(uint16_t a) {
    if (a >= 0xF0 && a < 0x100) {
      switch (a) {
        case 0xF2: return s.dspAt;
        case 0xF3: ++changes_; return dsp();
        case 0xF4: case 0xF5: case 0xF6: case 0xF7: return s.in[a - 0xF4];
        case 0xF8: case 0xF9: return s.ram[a];
        case 0xFD: case 0xFE: case 0xFF: {
          const uint8_t v = timer(a - 0xFD);
          if (!v) idle(a - 0xFD);
          return v;
        }
        default: return 0;
      }
    }
    if (touched) (*touched)[a] = 1;
    return s.ram[a];
  }
  uint8_t dsp() const {
    const uint8_t r = s.dspAt & 0x7F;
    const int voice = r >> 4;
    if ((r & 15) == 8) return level(voice);
    if ((r & 15) == 9) return level(voice) ? uint8_t(s.cycle >> 5) : 0;
    if (r == 0x7C) {  // which have reached the end of their sample
      uint8_t v = 0;
      for (int i = 0; i < 8; ++i) v |= uint8_t(int(!(s.keyed >> i & 1) || ended(i)) << i);
      return v;
    }
    return s.dsp[r];
  }
  // (Nothing is heard here, but programs wait until a voice has faded.)
  bool ended(int i) const {
    if (!s.lasts[i]) return false;
    const uint8_t* d = s.dsp + i * 16;
    const double pitch = ((d[2] | d[3] << 8) & 0x3FFF) / 4096.0;
    return double(s.cycle - s.keyedAt[i]) / 32 * pitch > s.lasts[i];
  }
  uint8_t level(int i) const {
    static const uint16_t steps[32] = {0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80, 64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};
    if (!(s.keyed >> i & 1) || ended(i)) return 0;
    const uint8_t* d = s.dsp + i * 16;
    const double t = double(s.cycle - s.bentAt[i]) / 32;  // samples since then
    const bool shaped = d[5] & 0x80;
    if (!shaped && !(d[7] & 0x80)) return d[7] & 0x7F;
    if (!shaped && (d[7] & 0x40)) return 0x7F;  // it grows
    const int rate = shaped ? d[6] & 31 : d[7] & 31;
    if (!rate) return 0x7F;
    const double n = t / steps[rate];
    if (!shaped && !(d[7] & 0x20)) return uint8_t(std::max(0.0, 127 - n * 2));
    return uint8_t(127 * std::exp(-n / 256));
  }
  void put(uint16_t a, uint8_t v) {
    s.ram[a] = v, ++changes_;
    if (a < 0xF0 || a >= 0x100) return;
    switch (a) {
      case 0xF1:
        for (int t = 0; t < 3; ++t) {
          if (!(s.control >> t & 1) && (v >> t & 1)) s.count[t] = 0, s.timed[t] = s.cycle;
          else tick(t);
        }
        if (v & 0x10) s.in[0] = s.in[1] = 0;
        if (v & 0x20) s.in[2] = s.in[3] = 0;
        s.control = v;
        break;
      case 0xF2: s.dspAt = v; break;
      case 0xF3: if (!(s.dspAt & 0x80)) dsp(s.dspAt, v); break;
      case 0xF4: case 0xF5: case 0xF6: case 0xF7: s.out[a - 0xF4] = v; break;
      case 0xFA: case 0xFB: case 0xFC: tick(a - 0xFA), s.target[a - 0xFA] = v; break;
      default: break;
    }
  }
  void dsp(uint8_t r, uint8_t v) {
    if ((r & 15) >= 5 && (r & 15) <= 7 && s.dsp[r] != v) s.bentAt[r >> 4] = s.cycle;
    s.dsp[r] = v;
    if (r == 0x5C) s.keyed &= uint8_t(~v);
    if (r == 0x6C && (v & 0x80)) s.keyed = 0;
    if (r == 0x7C) s.dsp[r] = 0;
    if (r != 0x4C || !v) return;
    for (int i = 0; i < 8; ++i) {
      if (!(v >> i & 1)) continue;
      const uint8_t* d = s.dsp + i * 16;
      const int pitch = (d[2] | d[3] << 8) & 0x3FFF;
      s.keyed |= uint8_t(1 << i), s.keyedAt[i] = s.bentAt[i] = s.cycle;
      if (begun) *begun |= 1u << i;
      uint16_t block = uint16_t(s.dsp[0x5D] << 8 | 0) + uint16_t(d[4] * 4);
      block = uint16_t(s.ram[block] | s.ram[uint16_t(block + 1)] << 8), s.lasts[i] = 0;
      for (uint32_t k = 1; k < 7000; ++k, block = uint16_t(block + 9)) {
        if (!(s.ram[block] & 1)) continue;
        if (!(s.ram[block] & 2)) s.lasts[i] = k * 16;
        break;
      }
      const int semitone = pitch ? int(std::lround(12 * std::log2(pitch / 4096.0))) + 64 : 0;
      const uint8_t loud = uint8_t(std::min(127, std::max(std::abs(int(int8_t(d[0]))), std::abs(int(int8_t(d[1]))))));
      if (notes) notes->push_back({uint64_t(double(s.cycle) * kSoundClock), uint8_t(i), uint8_t(std::clamp(semitone, 0, 127)), d[4], loud});
    }
  }

  uint8_t fetch() { return s.ram[s.pc++]; }  // (a program never runs out of the registers)
  uint16_t word() { const uint8_t low = fetch(); return uint16_t(low | fetch() << 8); }
  uint16_t page(uint8_t d) const { return uint16_t((s.p ? 0x100 : 0) | d); }
  uint16_t pair(uint8_t d) { return uint16_t(get(page(d)) | get(page(uint8_t(d + 1))) << 8); }
  void push(uint8_t v) { s.ram[0x100 | s.sp--] = v, ++changes_; }
  uint8_t pop() { return s.ram[0x100 | ++s.sp]; }
  uint8_t nz(uint8_t v) { s.n = v & 0x80, s.z = !v; return v; }
  uint8_t flags() const { return uint8_t(s.n << 7 | s.v << 6 | s.p << 5 | s.h << 3 | s.i << 2 | s.z << 1 | int(s.c)); }
  void flags(uint8_t v) { s.n = v & 0x80, s.v = v & 0x40, s.p = v & 0x20, s.h = v & 8, s.i = v & 4, s.z = v & 2, s.c = v & 1; }
  void branch(bool yes) {
    const int8_t by = int8_t(fetch());
    if (yes) s.pc = uint16_t(s.pc + by), s.cycle += 2;
  }
  uint8_t add(uint8_t a, uint8_t b) {
    const int r = a + b + s.c;
    s.h = ((a & 15) + (b & 15) + s.c) > 15, s.v = (~(a ^ b) & (a ^ r) & 0x80) != 0, s.c = r > 255;
    return nz(uint8_t(r));
  }
  void compare(uint8_t a, uint8_t b) { s.c = a >= b, nz(uint8_t(a - b)); }
  // The eight that work alike: or, and, exclusive or, compare, add, subtract.
  uint8_t alu(int what, uint8_t a, uint8_t b) {
    switch (what) {
      case 0: return nz(a | b);
      case 1: return nz(a & b);
      case 2: return nz(a ^ b);
      case 3: compare(a, b); return a;
      case 4: return add(a, b);
      default: return add(a, uint8_t(~b));
    }
  }
  uint8_t shift(int what, uint8_t v) {
    const bool c = s.c;
    switch (what) {
      case 0: s.c = v & 0x80; return nz(uint8_t(v << 1));
      case 1: s.c = v & 0x80; return nz(uint8_t(v << 1 | c));
      case 2: s.c = v & 1; return nz(v >> 1);
      default: s.c = v & 1; return nz(uint8_t(v >> 1 | c << 7));
    }
  }

  void step() {
    if (s.pc >= 0xFFC0 && (s.control & 0x80)) {  // back into the loader
      s.loader = s.exact && s.pc >= 0xFFC9 ? 2 : 1;
      return;
    }
    const uint8_t op = fetch();
    s.cycle += kSoundCycles[op];
    const int low = op & 15, high = op >> 4;
    if (low == 0 && (op & 0x10)) {
      const bool on = op & 0x20;
      switch (op >> 6) {
        case 0: branch(s.n == on); return;
        case 1: branch(s.v == on); return;
        case 2: branch(s.c == on); return;
        default: branch(s.z == on); return;
      }
    }
    if (low == 1) {  // a call through the table at the very top
      const uint16_t at = uint16_t(0xFFDE - high * 2);
      push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc));
      s.pc = uint16_t(s.ram[at] | s.ram[at + 1] << 8);
      return;
    }
    if (low == 2) {
      const uint16_t a = page(fetch());
      const uint8_t bit = uint8_t(1 << (op >> 5));
      put(a, (op & 0x10) ? uint8_t(get(a) & ~bit) : uint8_t(get(a) | bit));
      return;
    }
    if (low == 3) {
      const uint8_t v = get(page(fetch()));
      branch(((v >> (op >> 5)) & 1) == ((op & 0x10) ? 0 : 1));
      return;
    }
    if (low >= 4 && low <= 9 && high < 12 && !(op == 0xAF)) {
      const int what = op >> 5;
      const bool second = op & 0x10;
      uint16_t a = 0;
      switch (low) {
        case 4: a = page(uint8_t(fetch() + (second ? s.x : 0))); break;
        case 5: a = uint16_t(word() + (second ? s.x : 0)); break;
        case 6: a = second ? uint16_t(word() + s.y) : page(s.x); break;
        case 7: a = second ? uint16_t(pair(fetch()) + s.y) : pair(uint8_t(fetch() + s.x)); break;
        case 8: {
          const uint8_t v = fetch();
          if (!second) { s.a = alu(what, s.a, v); return; }
          const uint16_t to = page(fetch());
          const uint8_t r = alu(what, get(to), v);
          if (what != 3) put(to, r);
          return;
        }
        default: {  // memory with memory
          uint8_t v;
          uint16_t to;
          if (second) v = get(page(s.y)), to = page(s.x);
          else v = get(page(fetch())), to = page(fetch());
          const uint8_t r = alu(what, get(to), v);
          if (what != 3) put(to, r);
          return;
        }
      }
      s.a = alu(what, s.a, get(a));
      return;
    }
    if ((low == 11 || low == 12) && high < 8) {  // shifts
      const int what = op >> 5;
      if (op == uint8_t(what << 5 | 0x1C)) { s.a = shift(what, s.a); return; }
      const uint16_t a = low == 12 ? word() : page(uint8_t(fetch() + ((op & 0x10) ? s.x : 0)));
      put(a, shift(what, get(a)));
      return;
    }
    switch (op) {
      case 0x00: break;
      case 0x0F:
        push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(flags());
        s.i = false, s.pc = uint16_t(s.ram[0xFFDE] | s.ram[0xFFDF] << 8);
        break;
      case 0x20: s.p = false; break;
      case 0x40: s.p = true; break;
      case 0x60: s.c = false; break;
      case 0x80: s.c = true; break;
      case 0xED: s.c = !s.c; break;
      case 0xE0: s.v = s.h = false; break;
      case 0xA0: s.i = true; break;
      case 0xC0: s.i = false; break;
      case 0x0A: case 0x2A: case 0x4A: case 0x6A: case 0x8A: case 0xAA: case 0xCA: case 0xEA: {  // single bits
        const uint16_t w = word(), a = w & 0x1FFF;
        const int b = w >> 13;
        const uint8_t v = get(a);
        const bool bit = v >> b & 1;
        switch (op >> 5) {
          case 0: s.c = s.c || bit; break;
          case 1: s.c = s.c || !bit; break;
          case 2: s.c = s.c && bit; break;
          case 3: s.c = s.c && !bit; break;
          case 4: s.c = s.c != bit; break;
          case 5: s.c = bit; break;
          case 6: put(a, uint8_t((v & ~(1 << b)) | int(s.c) << b)); break;
          default: put(a, uint8_t(v ^ (1 << b))); break;
        }
        break;
      }
      case 0x0D: push(flags()); break;
      case 0x2D: push(s.a); break;
      case 0x4D: push(s.x); break;
      case 0x6D: push(s.y); break;
      case 0x8E: flags(pop()); break;
      case 0xAE: s.a = pop(); break;
      case 0xCE: s.x = pop(); break;
      case 0xEE: s.y = pop(); break;
      case 0x0E: case 0x4E: {
        const uint16_t a = word();
        const uint8_t v = get(a);
        nz(uint8_t(s.a - v)), put(a, op == 0x0E ? uint8_t(v | s.a) : uint8_t(v & ~s.a));
        break;
      }
      case 0x1A: case 0x3A: {
        const uint8_t d = fetch();
        const uint16_t v = uint16_t(pair(d) + (op == 0x3A ? 1 : -1));
        put(page(d), uint8_t(v)), put(page(uint8_t(d + 1)), uint8_t(v >> 8));
        s.n = v & 0x8000, s.z = !v;
        break;
      }
      case 0x5A: {
        const uint16_t v = pair(fetch()), w = uint16_t(s.y << 8 | s.a);
        s.c = w >= v, s.n = uint16_t(w - v) & 0x8000, s.z = w == v;
        break;
      }
      case 0x7A: case 0x9A: {
        const uint16_t v = pair(fetch());
        s.c = op == 0x9A;
        s.a = add(s.a, op == 0x7A ? uint8_t(v) : uint8_t(~v));
        s.y = add(s.y, op == 0x7A ? uint8_t(v >> 8) : uint8_t(~v >> 8));
        s.z = !s.a && !s.y;
        break;
      }
      case 0xBA: {
        const uint16_t v = pair(fetch());
        s.a = uint8_t(v), s.y = uint8_t(v >> 8), s.n = v & 0x8000, s.z = !v;
        break;
      }
      case 0xDA: {
        const uint8_t d = fetch();
        put(page(d), s.a), put(page(uint8_t(d + 1)), s.y);
        break;
      }
      case 0x1D: nz(--s.x); break;
      case 0x3D: nz(++s.x); break;
      case 0xDC: nz(--s.y); break;
      case 0xFC: nz(++s.y); break;
      case 0x9C: nz(--s.a); break;
      case 0xBC: nz(++s.a); break;
      case 0x8B: case 0x9B: case 0xAB: case 0xBB: case 0x8C: case 0xAC: {
        const uint16_t a = low == 12 ? word() : page(uint8_t(fetch() + ((op & 0x10) ? s.x : 0)));
        put(a, nz(uint8_t(get(a) + ((op & 0x20) ? 1 : -1))));
        break;
      }
      case 0x1E: compare(s.x, get(word())); break;
      case 0x3E: compare(s.x, get(page(fetch()))); break;
      case 0xC8: compare(s.x, fetch()); break;
      case 0x5E: compare(s.y, get(word())); break;
      case 0x7E: compare(s.y, get(page(fetch()))); break;
      case 0xAD: compare(s.y, fetch()); break;
      case 0x1F: {
        const uint16_t a = uint16_t(word() + s.x);
        // (Where the loader lies is written at the very top: back into it.)
        s.pc = a == 0xFFFE && (s.control & 0x80) ? 0xFFC0 : uint16_t(get(a) | get(uint16_t(a + 1)) << 8);
        break;
      }
      case 0x5F: s.pc = word(); break;
      case 0x2F: s.pc = uint16_t(s.pc + 1 + int8_t(s.ram[s.pc])); break;
      case 0x2E: { const uint8_t v = get(page(fetch())); branch(v != s.a); break; }
      case 0xDE: { const uint8_t v = get(page(uint8_t(fetch() + s.x))); branch(v != s.a); break; }
      case 0x6E: {
        const uint16_t a = page(fetch());
        const uint8_t v = uint8_t(get(a) - 1);
        put(a, v), branch(v != 0);
        break;
      }
      case 0xFE: --s.y, branch(s.y != 0); break;
      case 0x3F: { const uint16_t a = word(); push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), s.pc = a; break; }
      case 0x4F: { const uint8_t a = fetch(); push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), s.pc = uint16_t(0xFF00 | a); break; }
      case 0x6F: { const uint8_t l = pop(); s.pc = uint16_t(l | pop() << 8); break; }
      case 0x7F: { flags(pop()); const uint8_t l = pop(); s.pc = uint16_t(l | pop() << 8); break; }
      case 0x5D: s.x = nz(s.a); break;
      case 0x7D: s.a = nz(s.x); break;
      case 0xDD: s.a = nz(s.y); break;
      case 0xFD: s.y = nz(s.a); break;
      case 0x9D: s.x = nz(s.sp); break;
      case 0xBD: s.sp = s.x; break;
      case 0x8D: s.y = nz(fetch()); break;
      case 0xCD: s.x = nz(fetch()); break;
      case 0xE8: s.a = nz(fetch()); break;
      case 0x8F: { const uint8_t v = fetch(); put(page(fetch()), v); break; }
      case 0xFA: { const uint8_t v = get(page(fetch())); put(page(fetch()), v); break; }
      case 0x9E: {
        const uint16_t w = uint16_t(s.y << 8 | s.a);
        s.v = s.y >= s.x, s.h = (s.y & 15) >= (s.x & 15);
        if (s.y < (s.x << 1)) s.a = uint8_t(w / std::max<int>(1, s.x)), s.y = uint8_t(w % std::max<int>(1, s.x));
        else s.a = uint8_t(255 - (w - (s.x << 9)) / (256 - s.x)), s.y = uint8_t(s.x + (w - (s.x << 9)) % (256 - s.x));
        nz(s.a);
        break;
      }
      case 0xCF: { const uint16_t w = uint16_t(s.y * s.a); s.a = uint8_t(w), s.y = nz(uint8_t(w >> 8)); break; }
      case 0x9F: s.a = nz(uint8_t(s.a << 4 | s.a >> 4)); break;
      case 0xBE:
        if (!s.c || s.a > 0x99) s.a = uint8_t(s.a - 0x60), s.c = false;
        if (!s.h || (s.a & 15) > 9) s.a = uint8_t(s.a - 6);
        nz(s.a);
        break;
      case 0xDF:
        if (s.c || s.a > 0x99) s.a = uint8_t(s.a + 0x60), s.c = true;
        if (s.h || (s.a & 15) > 9) s.a = uint8_t(s.a + 6);
        nz(s.a);
        break;
      case 0xAF: put(page(s.x++), s.a); break;
      case 0xBF: s.a = nz(get(page(s.x++))); break;
      case 0xC4: put(page(fetch()), s.a); break;
      case 0xC5: put(word(), s.a); break;
      case 0xC6: put(page(s.x), s.a); break;
      case 0xC7: put(pair(uint8_t(fetch() + s.x)), s.a); break;
      case 0xC9: put(word(), s.x); break;
      case 0xCB: put(page(fetch()), s.y); break;
      case 0xCC: put(word(), s.y); break;
      case 0xD4: put(page(uint8_t(fetch() + s.x)), s.a); break;
      case 0xD5: put(uint16_t(word() + s.x), s.a); break;
      case 0xD6: put(uint16_t(word() + s.y), s.a); break;
      case 0xD7: put(uint16_t(pair(fetch()) + s.y), s.a); break;
      case 0xD8: put(page(fetch()), s.x); break;
      case 0xD9: put(page(uint8_t(fetch() + s.y)), s.x); break;
      case 0xDB: put(page(uint8_t(fetch() + s.x)), s.y); break;
      case 0xE4: s.a = nz(get(page(fetch()))); break;
      case 0xE5: s.a = nz(get(word())); break;
      case 0xE6: s.a = nz(get(page(s.x))); break;
      case 0xE7: s.a = nz(get(pair(uint8_t(fetch() + s.x)))); break;
      case 0xE9: s.x = nz(get(word())); break;
      case 0xEB: s.y = nz(get(page(fetch()))); break;
      case 0xEC: s.y = nz(get(word())); break;
      case 0xF4: s.a = nz(get(page(uint8_t(fetch() + s.x)))); break;
      case 0xF5: s.a = nz(get(uint16_t(word() + s.x))); break;
      case 0xF6: s.a = nz(get(uint16_t(word() + s.y))); break;
      case 0xF7: s.a = nz(get(uint16_t(pair(fetch()) + s.y))); break;
      case 0xF8: s.x = nz(get(page(fetch()))); break;
      case 0xF9: s.x = nz(get(page(uint8_t(fetch() + s.y)))); break;
      case 0xFB: s.y = nz(get(page(uint8_t(fetch() + s.x)))); break;
      default: s.stopped = true; break;  // sleep, stop
    }
  }
};

// --- The console ------------------------------------------------------------------------------------------------------

struct Channel { uint8_t control, to, r[10]; };

// The second processor that some cartridges bring (the SA-1 of Super Mario RPG and the later Kirby games): the same kind
// as the console's, three times as fast, with a small memory of its own, a share of the cartridge's and a calculator.
struct Second {
  uint16_t a, x, y, sp, d, pc;
  uint8_t pb, db;
  bool n, v, m, w, dec, i, z, c, e, waiting;
  bool on, nmi;
  uint64_t clock;
  uint8_t reg[0x60];                 // $2200-$225F as they were written
  uint8_t toGame, toSelf;            // who wants whose attention: the flags of $2300 and $2301
  uint64_t result;                   // $2306
  bool over;
  uint32_t bitsAt;                   // $2259
  uint8_t bit;
};

// The drawing processor of the Super FX cartridges (snes_fx.inc).
struct Drawer {
  uint16_t r[16];
  bool z, c, s, v, on, one, two, with, calls;  // calls: it wants the console's attention
  bool jumped, quick;
  uint8_t ahead, from, to, codeBank, romBank, ramBank, colour, how, set;
  uint16_t cacheAt, ramAt;
  uint32_t cached;
  uint8_t cache[512];
  uint64_t clock;
};

struct CoreState {
  uint8_t ram[0x20000];
  uint8_t sram[0x8000];
  uint8_t video[0x10000];
  uint16_t a, x, y, sp, d, pc;
  uint8_t pb, db;
  bool n, v, m, w, dec, i, z, c, e;  // m, w: eight bits in A, in X and Y
  bool lost, waiting, nmi, irq, vblank, nmiFlag, held;
  uint64_t clock, lineAt, event;
  int line;
  uint32_t frame, blanks, blankAt;
  uint8_t enable;                    // $4200
  bool fast;                         // $420D
  uint16_t htime, vtime;
  uint8_t mulA, rdiv;
  uint16_t dividend, quotient, product;
  uint32_t ramAt;                    // $2181
  uint16_t videoAt, videoLatch;
  uint8_t videoStep, paletteAt, oamAt;
  uint8_t mode7Last;
  int16_t mode7A;
  int8_t mode7B;
  uint16_t pad, shift;
  uint8_t strobe, open;
  uint16_t latchH, latchV;
  bool latchHalfH, latchHalfV;
  Channel dma[8];
  uint8_t told[4];
  uint64_t toldAt;
  uint32_t row;                      // writes to the sound chip without a pause
  uint8_t sa1[0x800];                // the other processor's small memory
  Second two;
  Drawer fx;
  bool rested;                       // (Super FX, exact) the memory has been refreshed in this line
  bool exact;                        // see SnesMachine::power
  // Copying at the end of every line of the picture (exact only): who does, who still has something, who has it in this line.
  uint8_t lined, lineLives, lineMoves;
  bool lineDone, tall;
  bool copied;                       // (exact) a copy just ended: one more instruction comes before any interrupt (Popful Mail)
  uint8_t banks[4];                  // which parts of a large cartridge stand where ($4804, S-DD1)
};

} // namespace

struct SnesMachine::Inside {
  std::shared_ptr<const std::vector<uint8_t>> file;
  const uint8_t* rom = nullptr;
  uint32_t size = 0, ramSize = 0;
  enum class Map { Low, High, ExHigh, Sa1, Sdd1 } map = Map::Low;
  bool slot = false;  // Derby Stallion 96, Sound Novel Tsukuru
  std::vector<uint8_t> big;          // the memory both processors share
  bool good = false, europe = false, dsp1 = false, fx = false;
  CoreState s;
  Sound sound;
  SnesMachine* out = nullptr;

  struct Page { const uint8_t* read = nullptr; uint8_t* write = nullptr; uint8_t speed = 8; uint16_t mask = 0x1FFF; };
  std::array<Page, 2048> pages, pages2;  // the second: as the other processor sees them
  Page* seen = pages.data();
  bool inTwo = false;

  // The calls that are open, for the watching.
  struct Frame { uint32_t function; uint16_t sp; uint64_t time; uint16_t a, x, y; int call; bool interrupt; };
  std::vector<Frame> stack;
  // Looking into one call.
  bool following = false, returns = false;  // returns: the running ends when the call does
  uint16_t followSp = 0;
  size_t followMost = 0;
  std::vector<uint8_t> touched;  // 1 = read first, 2 = written first

  uint32_t head() const { return map == Map::High ? 0xFFC0 : map == Map::ExHigh ? 0x40FFC0 : 0x7FC0; }

  uint32_t romAt(uint32_t at) const {
    // (A size that is no power of two: its last part is there again and again.)
    uint32_t base = 0, mask = 0x800000, left = size;
    if (!left) return 0;
    while (at >= left) {
      while (!(at & mask)) mask >>= 1;
      at -= mask;
      if (left > mask) left -= mask, base += mask;
      mask >>= 1;
    }
    return base + at;
  }

  bool open(std::shared_ptr<const std::vector<uint8_t>> data) {
    file = std::move(data);
    if (!file || file->size() < 0x8000) return false;
    const size_t skip = snesCopier(file->size());
    rom = file->data() + skip, size = uint32_t(std::min<size_t>(file->size() - skip, 0x800000));
    const int64_t found = snesHeader(rom, size);
    if (found < 0) return false;
    map = found == 0x40FFC0 ? Map::ExHigh : found == 0xFFC0 ? Map::High : Map::Low;
    const uint8_t* h = rom + head();
    if ((h[0x15] & 0x2F) == 0x23 && map == Map::Low) map = Map::Sa1;
    const uint8_t kind = h[0x16];
    ramSize = h[0x18] && h[0x18] <= 8 ? 1024u << h[0x18] : (kind & 15) >= 2 ? 0x8000 : 0;
    europe = h[0x19] >= 2 && h[0x19] <= 12;
    dsp1 = kind >= 3 && kind <= 5 && map != Map::Sa1;
    fx = kind >= 0x13 && kind <= 0x1A;
    // (How much memory it has stands in front of the newer descriptions; the first Star Fox has none and 32 KB.)
    if (fx) ramSize = h[0x1A] == 0x33 && h[-3] >= 5 && h[-3] <= 7 ? 1024u << h[-3] : 0x8000, big.assign(ramSize, 0xFF);
    if (map == Map::Low && (kind == 0x43 || kind == 0x45)) map = Map::Sdd1;
    slot = map == Map::Low && size == 0x300000 && head() == 0x7FC0 && h[-14] == 'Z' && h[-11] == 'J';
    if (map == Map::Sa1) big.assign(std::max<uint32_t>(0x2000, h[0x18] && h[0x18] <= 8 ? 1024u << h[0x18] : 0), 0xFF);
    good = true;
    reset();
    return true;
  }

  // The memory that keeps the saved games: a small one is there again and again (games look whether it is, to find copies).
  void battery(Page& g, uint32_t at) {
    if (!ramSize) return;
    const uint32_t have = std::min<uint32_t>(ramSize, sizeof s.sram);
    g.write = s.sram + (have > 0x2000 ? at & (have - 1) & ~0x1FFFu : 0), g.read = g.write;
    g.mask = uint16_t(std::min<uint32_t>(have, 0x2000) - 1);
  }

  // What the cartridge's own registers hold at the start.
  void reset() {
    for (int i = 0; i < 4; ++i) s.banks[i] = uint8_t(i), s.two.reg[0x20 + i] = uint8_t(i);
    s.two.reg[0] = 0x20, s.two.reg[0x28] = 0x0F;
    s.fx.ahead = 1;  // (nothing to do, as the first instruction fetched)
    if (!big.empty()) std::fill(big.begin(), big.end(), 0xFF);
    lay();
  }

  uint8_t* share(uint32_t at) { return big.data() + (at & uint32_t(big.size() - 1)); }
  // The part of the cartridge that stands in these banks for both processors.
  uint32_t sa1Rom(int bank, uint32_t at) const {
    const uint8_t* at4 = s.two.reg + 0x20;
    if (bank >= 0xC0) return uint32_t(at4[bank >> 4 & 3] & 7) << 20 | uint32_t(bank & 15) << 16 | at;
    const int area = (bank & 0x80 ? 2 : 0) | (bank >> 5 & 1);
    return uint32_t(at4[area] & 0x80 ? at4[area] & 7 : area) << 20 | uint32_t(bank & 0x1F) << 15 | (at & 0x7FFF);
  }

  void layTwo() {
    for (int bank = 0; bank < 256; ++bank) for (int p = 0; p < 8; ++p) {
      Page& g = pages2[size_t(bank * 8 + p)];
      g = Page(), g.speed = 2;
      const uint32_t at = uint32_t(p) << 13;
      const bool system = (bank & 0x40) == 0;
      if (system && p == 0) g.write = s.sa1, g.read = g.write, g.mask = 0x7FF;
      else if (system && p == 3) {
        if (!(s.two.reg[0x25] & 0x80)) g.write = share(uint32_t(s.two.reg[0x25] & 0x1F) << 13), g.read = g.write, g.speed = 4;
      } else if ((bank & 0xF0) == 0x40) g.write = share(uint32_t(bank & 15) << 16 | at), g.read = g.write, g.speed = 4;
      else if (bank >= 0xC0 || (system && p >= 4)) g.read = rom + romAt(sa1Rom(bank, at));
    }
  }

  void lay() {
    if (map == Map::Sa1) layTwo();
    for (int bank = 0; bank < 256; ++bank) {
      for (int p = 0; p < 8; ++p) {
        Page& g = pages[size_t(bank * 8 + p)];
        g = Page();
        const uint32_t at = uint32_t(p) << 13;
        const bool system = (bank & 0x40) == 0;
        if (bank == 0x7E || bank == 0x7F) {
          g.write = s.ram + ((bank & 1) << 16 | at), g.read = g.write;
          continue;
        }
        if (system && p == 0) { g.write = s.ram, g.read = g.write; continue; }
        if (system && p < 3) { g.speed = 6; continue; }
        uint32_t where = ~0u;
        switch (map) {
          case Map::Low:
            if (fx && (bank & 0x7E) == 0x70) { g.write = share(uint32_t(bank & 1) << 16 | at), g.read = g.write; continue; }
            if (fx && !system) { if ((bank & 0x7F) < 0x60) where = uint32_t(bank & 0x1F) << 16 | at; break; }
            // (Three megabytes and a slot for a second cartridge: the last one stands at 80, the second at 20 and at A0.)
            if (slot && system && p >= 4) where = (bank & 0x20 ? 0x100000u : bank & 0x80 ? 0x200000u : 0u) | uint32_t(bank & 0x1F) << 15 | (at & 0x7FFF);
            else if (p >= 4) where = uint32_t(bank & 0x7F) << 15 | (at & 0x7FFF);
            else if ((bank & 0x7F) >= 0x70) { battery(g, at & 0x7FFF); continue; }
            else if (!system) where = uint32_t(bank & 0x7F) << 15 | (at & 0x7FFF);
            else if (fx && p == 3) { g.write = share(0), g.read = g.write; continue; }
            break;
          case Map::High: case Map::ExHigh: {
            const uint32_t over = map == Map::ExHigh && bank < 0x80 ? 0x400000 : 0;
            if (!system || p >= 4) where = (uint32_t(bank & 0x3F) << 16 | at) + over;
            else if ((bank & 0x3F) >= 0x20 && p == 3) { battery(g, uint32_t(bank & 0x1F) << 13); continue; }
            break;
          }
          case Map::Sa1:
            if (bank >= 0xC0 || (system && p >= 4)) where = sa1Rom(bank, at);
            else if ((bank & 0xF0) == 0x40) { g.write = share(uint32_t(bank & 15) << 16 | at), g.read = g.write; continue; }
            else if (system && p == 3) { g.write = share(uint32_t(s.two.reg[0x24] & 0x1F) << 13), g.read = g.write; continue; }
            break;
          case Map::Sdd1:
            if (bank >= 0xC0) where = uint32_t(s.banks[bank >> 4 & 3] & 15) << 20 | uint32_t(bank & 15) << 16 | at;
            else if (p >= 4) where = uint32_t(bank & 0x7F) << 15 | (at & 0x7FFF);
            else if ((bank & 0x7F) >= 0x70) { battery(g, at & 0x7FFF); continue; }
            break;
        }
        if (where == ~0u) continue;
        g.read = rom + romAt(where);
      }
    }
    speeds();
  }
  // The upper half of the cartridge answers faster when the game says so.
  void speeds() {
    for (size_t i = 1024; i < 2048; ++i) {
      Page& g = pages[i];
      if (g.read && !g.write) g.speed = s.fast ? 6 : 8;
    }
  }

  // --- Time ---
  // Clocks a line of the picture takes. (One line of every other picture is a little shorter; a game waiting for the
  // beam at one spot would never meet it otherwise.)
  uint64_t lineEnd() const { return s.lineAt + (s.line == 240 && (s.frame & 1) && !europe ? 1360 : 1364); }
  void syncSound() { sound.run(uint64_t(double(s.clock) / kSoundClock)); }

  void plan(bool fresh = false) {  // fresh: the line has just begun
    s.event = lineEnd();
    if ((s.enable & 0x10) && (!(s.enable & 0x20) || s.line == s.vtime)) {
      const uint64_t at = s.lineAt + uint64_t(std::min<int>(s.htime, 339)) * 4 + 14;
      if (at > s.clock || fresh) s.event = std::min(s.event, std::max(at, s.clock));
    }
    if ((fx || s.exact) && !s.rested) s.event = std::min(s.event, restAt());
    if (s.lined && !s.lineDone && s.line < below()) s.event = std::min(s.event, std::max(s.lineAt + 1112, s.clock));
  }
  // The memory is refreshed in the middle of a line. Star Fox waits for the beam at one spot, and never meets it when the
  // pause is taken at the line's beginning. (For the other cartridges it stays there: the database's songs were found so.)
  // The line after the picture's last: the taller one of European games has 239 (Sensible Soccer looks for it).
  uint16_t below() const { return s.exact && s.tall ? 240 : 225; }
  uint64_t restAt() const { return s.lineAt + 538; }

  void events() {
    if ((fx || s.exact) && !s.rested && s.event == restAt() && s.clock < lineEnd()) {
      const uint64_t at = s.lineAt + uint64_t(std::min<int>(s.htime, 339)) * 4 + 14;
      s.rested = true, s.clock += 40;
      if ((s.enable & 0x10) && (!(s.enable & 0x20) || s.line == s.vtime) && at >= restAt() && at <= s.clock) s.irq = true;
      plan();
      return;
    }
    if (s.lined && !s.lineDone && s.line < below() && s.clock >= s.lineAt + 1112) {
      s.lineDone = true, lineCopies();
      if (s.clock < lineEnd()) { plan(); return; }
    }
    if (s.clock < lineEnd()) {  // in the middle of a line
      s.irq = true;
      plan();
      return;
    }
    s.lineAt = lineEnd(), ++s.line, s.lineDone = false;
    if (s.line == below()) {
      s.vblank = true, s.nmiFlag = true;
      buttons();
      if (s.enable & 0x80) s.nmi = true;
    } else if (s.line >= (europe ? 312 : 262)) {
      s.line = 0, ++s.frame, s.vblank = s.nmiFlag = false;
      if (s.exact) lineBegins();
    }
    if ((s.enable & 0x30) == 0x20 && s.line == s.vtime) s.irq = true;
    if ((fx || s.exact) && s.rested) s.rested = false;
    else s.clock += 40;  // (the memory is refreshed)
    plan(true);
    if (!(s.line & 15)) syncSound();
    if (s.two.on && (s.two.reg[0x10] & 3)) {  // its clock, as far as games use it: at a line of the picture
      if (!(s.two.reg[0x10] & 2) || s.line == (s.two.reg[0x14] | (s.two.reg[0x15] & 1) << 8)) s.two.toSelf |= 0x40;
    }
  }

  // Nobody plays: the title is left alone for a while, then start and a button are pressed now and then.
  void buttons() {
    const uint32_t f = s.frame;
    s.pad = 0;
    if (f < 1500) return;
    const uint32_t t = f % 240;
    if (t < 8) s.pad = 0x1000;                      // start
    else if (t >= 80 && t < 88) s.pad = 0x0080;     // A
    else if (t >= 160 && t < 168) s.pad = 0x8000;   // B
    else if (t >= 200 && t < 230 && (f / 240) % 3 == 2) s.pad = 0x0100;  // right
  }

  void interrupt(uint16_t vector) {
    if (!s.e) push(s.pb);
    push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(flags());
    s.i = true, s.dec = false, s.pb = 0;
    s.pc = uint16_t(rd(vector) | rd(vector + 1u) << 8);
    if (map == Map::Sa1) {  // (the cartridge may put its own places there)
      const uint8_t* r = s.two.reg;
      const bool picture = (vector & 15) == 10;
      if (r[9] & (picture ? 0x10 : 0x40)) s.pc = picture ? uint16_t(r[0x0C] | r[0x0D] << 8) : uint16_t(r[0x0E] | r[0x0F] << 8);
    }
    if (out->watching) enter(true);
  }

  // --- Watching ---
  void enter(bool interrupt) {
    while (!stack.empty() && stack.back().sp <= s.sp) stack.pop_back();
    if (stack.size() > 300) stack.erase(stack.begin(), stack.begin() + 150);
    stack.push_back({uint32_t(s.pb) << 16 | s.pc, s.sp, s.clock, s.a, s.x, s.y, -1, interrupt});
    if (!out->listRare || interrupt) return;
    SnesMachine::Rare& r = out->rare[uint32_t(s.pb) << 16 | s.pc];
    if (++r.count <= 24) r.first.push_back({uint32_t(s.pb) << 16 | s.pc, s.clock, -1, false, s.a, s.x, s.y, 0});
  }
  void leave() {
    while (!stack.empty() && stack.back().sp < s.sp) stack.pop_back();
    if (following && s.sp > followSp) following = false;
  }
  void tells() {
    for (size_t i = 0; i < stack.size(); ++i) {
      Frame& f = stack[i];
      if (f.call < 0) {
        f.call = int(out->calls.size());
        out->calls.push_back({f.function, f.time, i && !f.interrupt ? stack[i - 1].call : -1, f.interrupt, f.a, f.x, f.y, 0});
      }
      ++out->calls[size_t(f.call)].told;
    }
  }
  void touch(uint32_t a, bool write) {
    if (!followMost || touched[a]) return;
    if (!write && out->read.size() < followMost) out->read.push_back(a);
    touched[a] = 1;
  }

  // --- Memory ---
  uint8_t rd(uint32_t a) {
    const Page& g = seen[a >> 13 & 2047];
    s.clock += g.speed;
    if (g.read) {
      // (Not the program itself, where that lies in memory: Yoshi's Island.)
      if (following && g.write >= s.ram && g.write < s.ram + sizeof s.ram && a != (uint32_t(s.pb) << 16 | s.pc)) touch(uint32_t(g.write - s.ram) + (a & 0x1FFF), false);
      return s.open = g.read[a & g.mask];
    }
    return s.open = io(a);
  }
  void wr(uint32_t a, uint8_t v) {
    const Page& g = seen[a >> 13 & 2047];
    s.clock += g.speed;
    if (g.write) {
      if (following && g.write >= s.ram && g.write < s.ram + sizeof s.ram) touch(uint32_t(g.write - s.ram) + (a & 0x1FFF), true);
      g.write[a & g.mask] = v;
      return;
    }
    if (!g.read) io(a, v);
  }

  // --- The second processor ---
  bool wants() const { return (s.two.toGame & s.two.reg[1] & 0xA0) || (s.fx.calls && !(s.fx.set & 0x80)); }

  // --- The drawing processor ---
#include "snes_fx.inc"
  void change(Second& t) {
    std::swap(s.a, t.a), std::swap(s.x, t.x), std::swap(s.y, t.y), std::swap(s.sp, t.sp), std::swap(s.d, t.d), std::swap(s.pc, t.pc);
    std::swap(s.pb, t.pb), std::swap(s.db, t.db), std::swap(s.clock, t.clock), std::swap(s.waiting, t.waiting);
    std::swap(s.n, t.n), std::swap(s.v, t.v), std::swap(s.m, t.m), std::swap(s.w, t.w), std::swap(s.dec, t.dec);
    std::swap(s.i, t.i), std::swap(s.z, t.z), std::swap(s.c, t.c), std::swap(s.e, t.e);
  }
  void runTwo() {
    const uint64_t until = s.clock;
    const bool watched = out->watching, followed = following;
    out->watching = following = false;
    change(s.two);
    seen = pages2.data(), inTwo = true;
    while (s.clock < until && !s.lost && s.two.on) {
      const bool nmi = s.two.nmi, irq = s.two.toSelf & s.two.reg[0x0A] & 0xE0;
      if (nmi || (irq && (!s.i || s.waiting))) {
        s.waiting = false;
        if (nmi || !s.i) {
          s.two.nmi = false;
          if (!s.e) push(s.pb);
          push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(flags());
          s.i = true, s.dec = false, s.pb = 0;
          const uint8_t* at = s.two.reg + (nmi ? 5 : 7);
          s.pc = uint16_t(at[0] | at[1] << 8);
        }
      }
      if (s.waiting) { s.clock = until; break; }
      step();
    }
    change(s.two);
    seen = pages.data(), inTwo = false;
    out->watching = watched, following = followed;
  }

  // The shared memory as points of a picture, one to a byte.
  uint8_t points(uint32_t at, int v = -1) {
    const bool two = s.two.reg[0x3F] & 0x80;
    uint8_t& b = *share(at >> (two ? 2 : 1));
    const int by = two ? int(at & 3) * 2 : int(at & 1) * 4, mask = two ? 3 : 15;
    if (v >= 0) b = uint8_t((b & ~(mask << by)) | (v & mask) << by);
    return uint8_t(b >> by & mask);
  }
  uint8_t plainly(uint32_t a) const {  // without taking time
    const Page& g = pages2[a >> 13 & 2047];
    return g.read ? g.read[a & g.mask] : 0;
  }

  void copyTwo() {
    const uint8_t* r = s.two.reg;
    const uint32_t from = r[0x32] | r[0x33] << 8 | uint32_t(r[0x34]) << 16, to = r[0x35] | r[0x36] << 8 | uint32_t(r[0x37]) << 16;
    const uint32_t count = r[0x38] | r[0x39] << 8;
    for (uint32_t i = 0; i < count; ++i) {
      const int kind = r[0x30] & 3;
      const uint8_t v = kind == 0 ? plainly((from + i) & 0xFFFFFF) : kind == 1 ? *share(from + i) : s.sa1[(from + i) & 0x7FF];
      if (r[0x30] & 4) *share(to + i) = v; else s.sa1[(to + i) & 0x7FF] = v;
    }
    s.two.toSelf |= 0x20;
  }

  // $2200-$225F from either side.
  void tellTwo(uint8_t at, uint8_t v) {
    Second& t = s.two;
    const uint8_t was = t.reg[at];
    t.reg[at] = v;
    switch (at) {
      case 0x00:
        if (v & 0x80) t.toSelf |= 0x80;
        if (v & 0x10) { t.toSelf |= 0x10; if (t.reg[0x0A] & 0x10) t.nmi = true; }
        if ((was & 0x20) && !(v & 0x20)) {
          t.a = t.x = t.y = t.d = 0, t.sp = 0x1FF, t.pb = t.db = 0;
          t.n = t.v = t.dec = t.z = t.c = t.waiting = false, t.m = t.w = t.i = t.e = true;
          t.pc = uint16_t(t.reg[3] | t.reg[4] << 8), t.clock = inTwo ? t.clock : s.clock;
        } else if ((was & 0x60) && !(v & 0x60) && !inTwo) t.clock = s.clock;
        t.on = !(v & 0x60);
        break;
      case 0x02: t.toGame &= uint8_t(~(v & 0xA0)); break;
      case 0x09: if (v & 0x80) t.toGame |= 0x80; break;
      case 0x0A: if ((v & 0x10) && !(was & 0x10) && (t.toSelf & 0x10)) t.nmi = true; break;
      case 0x0B: t.toSelf &= uint8_t(~(v & 0xF0)); break;
      case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: if (was != v) lay(); break;
      case 0x31: if (v & 0x80) t.toGame &= uint8_t(~0x20); break;
      case 0x36:
        if ((t.reg[0x30] & 0xA0) == 0x80 && !(t.reg[0x30] & 4)) copyTwo();
        else if ((t.reg[0x30] & 0xB0) == 0xB0) t.toGame |= 0x20;  // (the picture's data made ready: nobody looks)
        break;
      case 0x37: if ((t.reg[0x30] & 0xA0) == 0x80 && (t.reg[0x30] & 4)) copyTwo(); break;
      case 0x50: if (v & 2) t.result = 0; break;
      case 0x54: {
        const int16_t a = int16_t(t.reg[0x51] | t.reg[0x52] << 8), b = int16_t(t.reg[0x53] | t.reg[0x54] << 8);
        if (t.reg[0x50] & 2) {
          t.result += uint64_t(int64_t(a) * b), t.over = t.result >> 40, t.result &= 0xFFFFFFFFFFull;
        } else if (t.reg[0x50] & 1) {
          const int by = uint16_t(b);
          const int rest = by ? ((a % by) + by) % by : 0;
          t.result = by ? uint32_t(rest) << 16 | uint16_t((a - rest) / by) : 0;
          t.reg[0x51] = t.reg[0x52] = 0;
        } else t.result = uint32_t(int32_t(a) * b);
        t.reg[0x53] = t.reg[0x54] = 0;
        break;
      }
      case 0x58: if (!(v & 0x80)) moreBits(v & 15); break;
      case 0x5B: t.bitsAt = t.reg[0x59] | t.reg[0x5A] << 8 | uint32_t(v) << 16, t.bit = 0; break;
      default: break;
    }
  }
  void moreBits(int n) {
    const int to = s.two.bit + (n ? n : 16);
    s.two.bitsAt += uint32_t(to >> 3), s.two.bit = uint8_t(to & 7);
  }

  uint8_t ioTwo(uint32_t a) {
    const uint16_t r = uint16_t(a);
    const uint32_t bank = a >> 16 & 0xFF;
    Second& t = s.two;
    if ((bank & 0xF0) == 0x60) return points(a & 0xFFFFF);
    if (bank & 0x40) return s.open;
    if (r >= 0x3000 && r < 0x3800) return s.sa1[r & 0x7FF];
    if (r >= 0x6000 && r < 0x8000) return points(uint32_t(t.reg[0x25] & 0x7F) << 13 | (r & 0x1FFF));
    switch (r) {
      case 0x2301: return uint8_t((t.toSelf & 0xF0) | (t.reg[0] & 15));
      case 0x2302: return uint8_t((s.clock - s.lineAt) / 4);
      case 0x2303: return 0;
      case 0x2304: return uint8_t(s.line);
      case 0x2305: return uint8_t(s.line >> 8);
      case 0x2306: case 0x2307: case 0x2308: case 0x2309: case 0x230A: return uint8_t(t.result >> (r - 0x2306) * 8);
      case 0x230B: return uint8_t(t.over << 7);
      case 0x230C: case 0x230D: {
        const uint32_t v = uint32_t(plainly(t.bitsAt) | plainly(t.bitsAt + 1) << 8 | plainly(t.bitsAt + 2) << 16) >> t.bit;
        if (r == 0x230C) return uint8_t(v);
        if (t.reg[0x58] & 0x80) moreBits(t.reg[0x58] & 15);
        return uint8_t(v >> 8);
      }
      default: return s.open;
    }
  }
  void ioTwo(uint32_t a, uint8_t v) {
    const uint16_t r = uint16_t(a);
    const uint32_t bank = a >> 16 & 0xFF;
    if ((bank & 0xF0) == 0x60) points(a & 0xFFFFF, v);
    else if (bank & 0x40) return;
    else if (r >= 0x3000 && r < 0x3800) s.sa1[r & 0x7FF] = v;
    else if (r >= 0x6000 && r < 0x8000) points(uint32_t(s.two.reg[0x25] & 0x7F) << 13 | (r & 0x1FFF), v);
    else if (r >= 0x2209 && r < 0x2260 && r != 0x2220 && r != 0x2221 && r != 0x2222 && r != 0x2223 && r != 0x2224) tellTwo(uint8_t(r), v);
  }

  uint8_t io(uint32_t a) {
    if (inTwo) return ioTwo(a);
    const uint16_t r = uint16_t(a);
    if ((a >> 16 & 0x7F) >= 0x40) return dsp1 ? 0x80 : s.open;
    if (r >= 0x2140 && r < 0x2180) { syncSound(); return sound.s.out[r & 3]; }
    if (r >= 0x4300 && r < 0x4380) {
      const Channel& c = s.dma[r >> 4 & 7];
      const int i = r & 15;
      return i == 0 ? c.control : i == 1 ? c.to : i < 12 ? c.r[i - 2] : s.open;
    }
    switch (r) {
      case 0x2134: return uint8_t(int(s.mode7A) * s.mode7B);
      case 0x2135: return uint8_t((int(s.mode7A) * s.mode7B) >> 8);
      case 0x2136: return uint8_t((int(s.mode7A) * s.mode7B) >> 16);
      case 0x2137: latch(); return s.open;
      case 0x2139: case 0x213A: {
        const uint8_t v = r == 0x2139 ? uint8_t(s.videoLatch) : uint8_t(s.videoLatch >> 8);
        if (bool(s.videoStep & 0x80) == (r == 0x213A)) {
          const uint32_t at = uint32_t(s.videoAt & 0x7FFF) * 2;
          s.videoLatch = uint16_t(s.video[at] | s.video[at + 1] << 8), stepVideo();
        }
        return v;
      }
      case 0x213C: s.latchHalfH = !s.latchHalfH; return s.latchHalfH ? uint8_t(s.latchH) : uint8_t(s.latchH >> 8);
      case 0x213D: s.latchHalfV = !s.latchHalfV; return s.latchHalfV ? uint8_t(s.latchV) : uint8_t(s.latchV >> 8);
      case 0x213E: return 1;
      case 0x213F: s.latchHalfH = s.latchHalfV = false; return uint8_t(0x40 | (europe ? 0x10 : 0) | (s.frame & 1) << 7 | 3);
      case 0x2180: { const uint8_t v = s.ram[s.ramAt & 0x1FFFF]; s.ramAt = (s.ramAt + 1) & 0x1FFFF; return v; }
      case 0x4016: {
        if (s.strobe & 1) return s.pad >> 15 & 1;
        const uint8_t v = s.shift >> 15 & 1;
        s.shift = uint16_t(s.shift << 1 | 1);
        return v;
      }
      case 0x4017: return 0x1C;
      case 0x4210: { if (s.clock >= s.event) events(); const uint8_t v = uint8_t(s.nmiFlag << 7 | 2); s.nmiFlag = false; return v; }
      case 0x4211: { if (s.clock >= s.event) events(); const uint8_t v = uint8_t(s.irq << 7); s.irq = false; return v; }
      case 0x4212: {
        const uint64_t in = s.clock - s.lineAt;
        return uint8_t(s.vblank << 7 | (in < 4 || in >= 1096 ? 0x40 : 0) | ((s.enable & 1) && s.line >= below() && s.line < below() + 3 ? 1 : 0));
      }
      case 0x4213: return 0xFF;
      case 0x4214: return uint8_t(s.quotient);
      case 0x4215: return uint8_t(s.quotient >> 8);
      case 0x4216: return uint8_t(s.product);
      case 0x4217: return uint8_t(s.product >> 8);
      case 0x4218: return uint8_t(s.pad);
      case 0x4219: return uint8_t(s.pad >> 8);
      case 0x421A: case 0x421B: case 0x421C: case 0x421D: case 0x421E: case 0x421F: return 0;
      default: break;
    }
    if (map == Map::Sa1 && r >= 0x3000 && r < 0x3800) return s.sa1[r & 0x7FF];
    if (map == Map::Sa1 && r == 0x2300) return uint8_t((s.two.toGame & 0xA0) | (s.two.reg[9] & 0x5F));
    if (map == Map::Sdd1 && r >= 0x4804 && r < 0x4808) return s.banks[r & 3];
    if (fx && r >= 0x3000 && r < 0x3300) return fxIo(r);
    if (dsp1 && r >= 0x6000) return 0x80;
    return s.open;
  }

  void latch() {
    s.latchH = uint16_t((s.clock - s.lineAt) / 4), s.latchV = uint16_t(s.line);
  }
  void stepVideo() {
    static const uint8_t steps[4] = {1, 32, 128, 128};
    s.videoAt = uint16_t(s.videoAt + steps[s.videoStep & 3]);
  }

  void io(uint32_t a, uint8_t v) {
    if (inTwo) { ioTwo(a, v); return; }
    const uint16_t r = uint16_t(a);
    if ((a >> 16 & 0x7F) >= 0x40) return;
    if (r >= 0x2140 && r < 0x2180) {
      syncSound();
      const int port = r & 3;
      if (out->insteadOf == (SnesMachine::kSaid | uint32_t(port) << 8 | v)) v = out->instead;
      if (out->listenPorts) {
        if (out->ports.size() < 4000) out->ports.push_back(uint32_t(port) << 8 | v);
        ++out->wrote;
        out->said = (out->said ^ uint64_t(port << 8 | v)) * 0x9E3779B97F4A7C15ull, out->said ^= out->said >> 29;
      }
      if (s.clock - s.toldAt > 30000) s.row = 0;
      if (++s.row == 600) out->burst = s.clock;
      s.toldAt = s.clock;
      if (out->watching && s.told[port] != v) tells();
      s.told[port] = sound.s.in[port] = v;
      return;
    }
    if (r >= 0x4300 && r < 0x4380) {
      Channel& c = s.dma[r >> 4 & 7];
      const int i = r & 15;
      if (i == 0) c.control = v;
      else if (i == 1) c.to = v;
      else if (i < 12) c.r[i - 2] = v;
      return;
    }
    switch (r) {
      case 0x2115: s.videoStep = v; break;
      case 0x2116: s.videoAt = uint16_t((s.videoAt & 0xFF00) | v); preVideo(); break;
      case 0x2117: s.videoAt = uint16_t((s.videoAt & 0xFF) | v << 8); preVideo(); break;
      case 0x2118: case 0x2119:
        s.video[uint32_t(s.videoAt & 0x7FFF) * 2 + (r & 1)] = v;
        if (bool(s.videoStep & 0x80) == (r == 0x2119)) stepVideo();
        break;
      case 0x211B: s.mode7A = int16_t(v << 8 | s.mode7Last), s.mode7Last = v; break;
      case 0x211C: s.mode7B = int8_t(v), s.mode7Last = v; break;
      case 0x2180: s.ram[s.ramAt & 0x1FFFF] = v, s.ramAt = (s.ramAt + 1) & 0x1FFFF; break;
      case 0x2181: s.ramAt = (s.ramAt & 0x1FF00) | v; break;
      case 0x2182: s.ramAt = (s.ramAt & 0x100FF) | uint32_t(v) << 8; break;
      case 0x2183: s.ramAt = (s.ramAt & 0xFFFF) | uint32_t(v & 1) << 16; break;
      case 0x4016:
        if ((s.strobe & 1) && !(v & 1)) s.shift = s.pad;
        s.strobe = v;
        break;
      case 0x4200:
        if ((v & 0x80) && !(s.enable & 0x80) && s.nmiFlag) s.nmi = s.held = true;
        s.enable = v;
        if (!(v & 0x30)) s.irq = false;
        plan();
        break;
      case 0x4201: if (!(v & 0x80)) latch(); break;
      case 0x4202: s.mulA = v; break;
      case 0x4203: s.product = uint16_t(s.mulA * v), s.quotient = v; break;
      case 0x4204: s.dividend = uint16_t((s.dividend & 0xFF00) | v); break;
      case 0x4205: s.dividend = uint16_t((s.dividend & 0xFF) | v << 8); break;
      case 0x4206:
        s.quotient = v ? uint16_t(s.dividend / v) : 0xFFFF, s.product = v ? uint16_t(s.dividend % v) : s.dividend;
        break;
      case 0x4207: s.htime = uint16_t((s.htime & 0x100) | v); plan(); break;
      case 0x4208: s.htime = uint16_t((s.htime & 0xFF) | (v & 1) << 8); plan(); break;
      case 0x4209: s.vtime = uint16_t((s.vtime & 0x100) | v); plan(); break;
      case 0x420A: s.vtime = uint16_t((s.vtime & 0xFF) | (v & 1) << 8); plan(); break;
      case 0x420D: if (s.fast != bool(v & 1)) s.fast = v & 1, speeds(); break;
      case 0x2133: s.tall = v & 4; break;
      case 0x420C: if (s.exact) s.lined = v, plan(); break;
      case 0x420B: for (int c = 0; c < 8; ++c) if (v >> c & 1) transfer(s.dma[c]); s.copied = s.exact; break;
      default:
        if (fx && r >= 0x3000 && r < 0x3300) fxIo(r, v);
        else if (map == Map::Sa1 && r >= 0x3000 && r < 0x3800) s.sa1[r & 0x7FF] = v;
        else if (map == Map::Sa1 && r >= 0x2200 && r < 0x2260 && (r < 0x2209 || r == 0x220C || r == 0x220D || r == 0x220E || r == 0x220F || r >= 0x2220)) tellTwo(uint8_t(r), v);
        else if (map == Map::Sdd1 && r >= 0x4804 && r < 0x4808) s.banks[r & 3] = v, lay();
        break;
    }
  }
  void preVideo() {
    const uint32_t at = uint32_t(s.videoAt & 0x7FFF) * 2;
    s.videoLatch = uint16_t(s.video[at] | s.video[at + 1] << 8);
  }

  // Copies that go on by themselves, one unit at each line of the picture, by a list of how many lines and what. Some games
  // stream their sound that way (Clay Fighter 2).
  uint8_t listed(Channel& c) {
    const uint32_t at = uint32_t(c.r[2]) << 16 | c.r[7] << 8 | c.r[6];
    const Page& g = pages[at >> 13];
    if (!++c.r[6]) ++c.r[7];
    s.clock += 8;
    return g.read ? g.read[at & g.mask] : 0;
  }
  void nextEntry(Channel& c, int i) {
    c.r[8] = listed(c);
    if (c.control & 0x40) c.r[3] = listed(c), c.r[4] = listed(c);
    if (!c.r[8]) s.lineLives &= uint8_t(~(1 << i));
    s.lineMoves |= uint8_t(1 << i);
  }
  void lineBegins() {
    s.lineLives = 0xFF, s.lineMoves = 0;
    if (!s.lined) return;
    s.clock += 18;
    for (int i = 0; i < 8; ++i) {
      if (!(s.lined >> i & 1)) continue;
      Channel& c = s.dma[i];
      c.r[6] = c.r[0], c.r[7] = c.r[1];
      nextEntry(c, i);
    }
  }
  void lineCopies() {
    static const uint8_t offsets[8][4] = {{0}, {0, 1}, {0, 0}, {0, 0, 1, 1}, {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0}, {0, 0, 1, 1}};
    static const uint8_t many[8] = {1, 2, 2, 4, 4, 4, 2, 4};
    if (!(s.lined & s.lineLives)) return;
    s.clock += 18;
    for (int i = 0; i < 8; ++i) {
      if (!(s.lined & s.lineLives & 1 << i)) continue;
      Channel& c = s.dma[i];
      s.clock += 8;
      if (s.lineMoves >> i & 1) for (int k = 0; k < many[c.control & 7]; ++k) {
        const int by = c.control & 0x40 ? 3 : 6;  // (its data stand elsewhere, or in the list itself)
        const uint32_t from = uint32_t(c.r[by == 3 ? 5 : 2]) << 16 | c.r[by + 1] << 8 | c.r[by], to = 0x2100u | uint8_t(c.to + offsets[c.control & 7][k]);
        if (!++c.r[by]) ++c.r[by + 1];
        const uint64_t clock = s.clock;
        const Page& g = pages[from >> 13];
        if (c.control & 0x80) { const uint8_t v = io(to); if (g.write) g.write[from & g.mask] = v; }
        else if ((to >= 0x2140 && to < 0x2184)) io(to, g.read ? g.read[from & g.mask] : uint8_t(0));
        s.clock = clock + 8;
      }
      --c.r[8];
      if (c.r[8] & 0x80) s.lineMoves |= uint8_t(1 << i); else s.lineMoves &= uint8_t(~(1 << i));
      if (!(c.r[8] & 0x7F)) nextEntry(c, i);
    }
  }

  void transfer(Channel& c) {
    static const uint8_t offsets[8][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1}, {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1}};
    uint16_t at = uint16_t(c.r[0] | c.r[1] << 8);
    const uint32_t bank = uint32_t(c.r[2]) << 16;
    int left = c.r[3] | c.r[4] << 8;
    if (!left) left = 65536;
    const int by = c.control & 8 ? 0 : c.control & 16 ? -1 : 1;
    for (int i = 0; i < left; ++i) {
      const uint32_t b = 0x2100u | uint8_t(c.to + offsets[c.control & 7][i & 3]);
      const uint32_t from = bank | at;
      const uint64_t clock = s.clock;
      if (c.control & 0x80) {
        const uint8_t v = io(b);
        const Page& g = pages[from >> 13];
        if (g.write) g.write[from & g.mask] = v;
      } else {
        const Page& g = pages[from >> 13];
        const uint8_t v = g.read ? g.read[from & g.mask] : io(from);
        io(b, v);
      }
      s.clock = clock + 8;
      at = uint16_t(at + by);
      // (A long one goes on over several lines.)
      if (s.clock >= s.event) events();
    }
    c.r[0] = uint8_t(at), c.r[1] = uint8_t(at >> 8), c.r[3] = c.r[4] = 0;
  }

  // --- The processor ---
  void push(uint8_t v) {
    wr(s.sp, v);
    s.sp = s.e ? uint16_t(0x100 | uint8_t(s.sp - 1)) : uint16_t(s.sp - 1);
  }
  uint8_t pop() {
    s.sp = s.e ? uint16_t(0x100 | uint8_t(s.sp + 1)) : uint16_t(s.sp + 1);
    return rd(s.sp);
  }
  void push16(uint16_t v) { push(uint8_t(v >> 8)), push(uint8_t(v)); }
  uint16_t pop16() { const uint8_t l = pop(); return uint16_t(l | pop() << 8); }
  uint8_t flags() const { return uint8_t(s.n << 7 | s.v << 6 | (s.m || s.e) << 5 | (s.w || s.e) << 4 | s.dec << 3 | s.i << 2 | s.z << 1 | int(s.c)); }
  void flags(uint8_t v) {
    s.n = v & 0x80, s.v = v & 0x40, s.dec = v & 8, s.i = v & 4, s.z = v & 2, s.c = v & 1;
    s.m = s.e || (v & 0x20), s.w = s.e || (v & 0x10);
    if (s.w) s.x &= 0xFF, s.y &= 0xFF;
  }
  uint8_t fetch() { const uint8_t v = rd(uint32_t(s.pb) << 16 | s.pc); ++s.pc; return v; }
  uint16_t word() { const uint8_t l = fetch(); return uint16_t(l | fetch() << 8); }
  uint32_t lang() { const uint16_t l = word(); return l | uint32_t(fetch()) << 16; }
  uint16_t rd16(uint32_t a) { const uint8_t l = rd(a); return uint16_t(l | rd((a + 1) & 0xFFFFFF) << 8); }
  uint16_t zero16(uint16_t a) { const uint8_t l = rd(a); return uint16_t(l | rd(uint16_t(a + 1)) << 8); }  // in the first bank
  void wr16(uint32_t a, uint16_t v) { wr(a, uint8_t(v)), wr((a + 1) & 0xFFFFFF, uint8_t(v >> 8)); }
  uint32_t data(uint32_t a) const { return ((uint32_t(s.db) << 16) + a) & 0xFFFFFF; }
  uint16_t direct(int by = 0) { const uint8_t o = fetch(); if (s.d & 0xFF) s.clock += 6; return uint16_t(s.d + o + by); }

  // The place an instruction of the big groups means.
  uint32_t place(int how) {
    switch (how) {
      case 0x01: s.clock += 6; return data(zero16(direct(s.x)));
      case 0x03: s.clock += 6; return uint16_t(fetch() + s.sp);
      case 0x05: return direct();
      case 0x07: { const uint16_t p = direct(); const uint16_t l = zero16(p); return l | uint32_t(rd(uint16_t(p + 2))) << 16; }
      case 0x0D: return data(word());
      case 0x0F: return lang();
      case 0x11: s.clock += 6; return data(uint32_t(zero16(direct())) + s.y);
      case 0x12: return data(zero16(direct()));
      case 0x13: s.clock += 12; return data(uint32_t(zero16(uint16_t(fetch() + s.sp))) + s.y);
      case 0x15: s.clock += 6; return direct(s.x);
      case 0x17: { const uint16_t p = direct(); const uint16_t l = zero16(p); return ((l | uint32_t(rd(uint16_t(p + 2))) << 16) + s.y) & 0xFFFFFF; }
      case 0x19: s.clock += 6; return data(uint32_t(word()) + s.y);
      case 0x1D: s.clock += 6; return data(uint32_t(word()) + s.x);
      default: return (lang() + s.x) & 0xFFFFFF;  // 0x1F
    }
  }
  bool inDirect(int how) const { return how == 0x05 || how == 0x15 || how == 0x03; }

  uint16_t nz(uint16_t v, bool small) {
    if (small) s.n = v & 0x80, s.z = !(v & 0xFF);
    else s.n = v & 0x8000, s.z = !v;
    return v;
  }
  void setA(uint16_t v) { s.a = s.m ? uint16_t((s.a & 0xFF00) | (v & 0xFF)) : v; nz(v, s.m); }
  uint16_t load(uint32_t a, bool small, bool direct) {
    if (small) return rd(a);
    const uint8_t l = rd(a);
    return uint16_t(l | rd(direct ? uint16_t(a + 1) : (a + 1) & 0xFFFFFF) << 8);
  }
  void store(uint32_t a, uint16_t v, bool small, bool direct) {
    wr(a, uint8_t(v));
    if (!small) wr(direct ? uint16_t(a + 1) : (a + 1) & 0xFFFFFF, uint8_t(v >> 8));
  }
  void add(uint16_t v) {
    if (s.m) {
      const int a = s.a & 0xFF;
      v &= 0xFF;
      int r;
      if (s.dec) {
        int l = (a & 15) + (v & 15) + s.c;
        if (l > 9) l += 6;
        r = (a & 0xF0) + (v & 0xF0) + (l > 15 ? 16 : 0) + (l & 15);
        s.v = (~(a ^ v) & (a ^ r) & 0x80) != 0;
        if (r > 0x9F) r += 0x60;
      } else {
        r = a + v + s.c;
        s.v = (~(a ^ v) & (a ^ r) & 0x80) != 0;
      }
      s.c = r > 0xFF, setA(uint16_t(r & 0xFF));
    } else {
      const int a = s.a;
      int r;
      if (s.dec) {
        r = 0;
        int carry = s.c;
        for (int k = 0; k < 16; k += 4) {
          int n = (a >> k & 15) + (v >> k & 15) + carry;
          if (k == 12) s.v = (~(a ^ v) & (a ^ (r | n << 12)) & 0x8000) != 0;
          if (n > 9) n += 6;
          carry = n > 15, r |= (n & 15) << k;
        }
        s.c = carry;
      } else {
        r = a + v + s.c;
        s.v = (~(a ^ v) & (a ^ r) & 0x8000) != 0, s.c = r > 0xFFFF;
      }
      setA(uint16_t(r));
    }
  }
  void subtract(uint16_t v) {
    if (!s.dec) { add(uint16_t(~v)); return; }
    const int digits = s.m ? 8 : 16;
    int r = 0, carry = s.c;
    const int a = s.m ? s.a & 0xFF : s.a;
    const int w = s.m ? v & 0xFF : v;
    const int plain = a - w - (1 - carry);
    for (int k = 0; k < digits; k += 4) {
      int n = (a >> k & 15) - (w >> k & 15) - (1 - carry);
      carry = n >= 0;
      if (n < 0) n += 10;
      r |= (n & 15) << k;
    }
    s.v = ((a ^ w) & (a ^ plain) & (s.m ? 0x80 : 0x8000)) != 0, s.c = carry;
    setA(uint16_t(r));
  }
  void compare(uint16_t a, uint16_t v, bool small) {
    if (small) a &= 0xFF, v &= 0xFF;
    s.c = a >= v, nz(uint16_t(a - v), small);
  }
  uint16_t shift(int what, uint16_t v, bool small) {
    const uint16_t top = small ? 0x80 : 0x8000;
    const bool c = s.c;
    if (small) v &= 0xFF;
    switch (what) {
      case 0: s.c = v & top, v = uint16_t(v << 1); break;
      case 1: s.c = v & top, v = uint16_t(v << 1 | c); break;
      case 2: s.c = v & 1, v >>= 1; break;
      default: s.c = v & 1, v = uint16_t(v >> 1 | (c ? top : 0)); break;
    }
    if (small) v &= 0xFF;
    return nz(v, small);
  }
  void change(uint32_t a, bool direct, int what) {  // 0-3 shifts, 4 one less, 5 one more
    uint16_t v = load(a, s.m, direct);
    s.clock += 6;
    v = what < 4 ? shift(what, v, s.m) : nz(uint16_t(v + (what == 5 ? 1 : -1)), s.m);
    store(a, v, s.m, direct);
  }
  void branch(bool yes) {
    const int8_t by = int8_t(fetch());
    if (yes) s.pc = uint16_t(s.pc + by), s.clock += 6;
  }

  void run(uint64_t until) {
    while (s.clock < until && !s.lost && !(returns && !following)) {
      if (s.clock >= s.event) events();
      if (s.two.on && s.clock > s.two.clock + (s.exact ? 0 : 160)) runTwo();  // (Kirby's Dream Land 3 needs them close together)
      if (s.fx.on && s.clock > s.fx.clock + 400) runFx();
      if (s.copied) {
        s.copied = false;
        step();
        continue;
      }
      if (s.nmi && s.held) {  // (switched on while the picture is done already: one more instruction comes first)
        s.held = false;
        step();
        continue;
      }
      if (s.nmi) {
        s.nmi = false, s.waiting = false;
        interrupt(s.e ? 0xFFFA : 0xFFEA);
        continue;
      }
      if ((s.irq || wants()) && (!s.i || s.waiting)) {
        s.waiting = false;
        if (!s.i) { interrupt(s.e ? 0xFFFE : 0xFFEE); continue; }
      }
      if (s.waiting) {
        s.clock = std::max(s.clock + 6, std::min(until, s.event));
        continue;
      }
      step();
    }
  }

  void step() {
    // (Some run a few instructions out of the registers for copying, which answer fastest.)
    if (!seen[(uint32_t(s.pb) << 16 | s.pc) >> 13].read && map != Map::Sa1 && (s.pc & 0xFF80) != 0x4300) { s.lost = true; return; }
    const uint8_t op = fetch();
    const int how = op & 0x1F;
    if ((op & 1) && how != 0x0B && how != 0x1B) {
      // The eight that take A and every kind of place.
      const int what = op >> 5;
      if (how == 0x09) {
        if (what == 4) {  // BIT with a number: only tells whether it is nothing
          const uint16_t v = s.m ? fetch() : word();
          s.z = !(v & s.a & (s.m ? 0xFF : 0xFFFF));
          return;
        }
        math(what, s.m ? fetch() : word());
        return;
      }
      const uint32_t a = place(how);
      const bool near = inDirect(how);
      if (what == 4) store(a, s.a, s.m, near);
      else math(what, load(a, s.m, near));
      return;
    }
    if (how == 0x12) {
      const uint32_t a = place(how);
      if (op >> 5 == 4) store(a, s.a, s.m, false);
      else math(op >> 5, load(a, s.m, false));
      return;
    }
    if (how == 0x10) {
      const bool on = op & 0x20;
      switch (op >> 6) {
        case 0: branch(s.n == on); return;
        case 1: branch(s.v == on); return;
        case 2: branch(s.c == on); return;
        default: branch(s.z == on); return;
      }
    }
    switch (op) {
      case 0x00: case 0x02: {
        ++s.pc;
        // (One after the other without end: that is empty memory, no program. Some games use a single one as a call.)
        if (!op) {
          const uint32_t at = uint32_t(s.pb) << 16 | s.pc;
          s.blanks = at == s.blankAt + 2 ? s.blanks + 1 : 0, s.blankAt = at;
          if (s.blanks > 200) { s.lost = true; break; }
        }
        if (!s.e) push(s.pb);
        push16(s.pc), push(flags());
        s.i = true, s.dec = false, s.pb = 0;
        const uint16_t vector = s.e ? (op ? 0xFFF4 : 0xFFFE) : (op ? 0xFFE4 : 0xFFE6);
        s.pc = zero16(vector);
        if (out->watching) enter(true);
        break;
      }
      case 0x06: case 0x26: case 0x46: case 0x66: change(direct(), true, op >> 5); break;
      case 0x16: case 0x36: case 0x56: case 0x76: s.clock += 6, change(direct(s.x), true, op >> 5); break;
      case 0x0E: case 0x2E: case 0x4E: case 0x6E: change(data(word()), false, op >> 5); break;
      case 0x1E: case 0x3E: case 0x5E: case 0x7E: s.clock += 6, change(data(uint32_t(word()) + s.x), false, op >> 5); break;
      case 0x0A: case 0x2A: case 0x4A: case 0x6A: {
        s.clock += 6;
        const uint16_t v = shift(op >> 5, s.a, s.m);
        s.a = s.m ? uint16_t((s.a & 0xFF00) | v) : v;
        break;
      }
      case 0xC6: case 0xE6: change(direct(), true, op == 0xE6 ? 5 : 4); break;
      case 0xD6: case 0xF6: s.clock += 6, change(direct(s.x), true, op == 0xF6 ? 5 : 4); break;
      case 0xCE: case 0xEE: change(data(word()), false, op == 0xEE ? 5 : 4); break;
      case 0xDE: case 0xFE: s.clock += 6, change(data(uint32_t(word()) + s.x), false, op == 0xFE ? 5 : 4); break;
      case 0x1A: s.clock += 6, setA(uint16_t(s.a + 1)); break;
      case 0x3A: s.clock += 6, setA(uint16_t(s.a - 1)); break;
      case 0x04: case 0x14: case 0x0C: case 0x1C: {
        const bool near = !(op & 8);
        const uint32_t a = near ? direct() : data(word());
        const uint16_t v = load(a, s.m, near);
        s.clock += 6, s.z = !(v & s.a & (s.m ? 0xFF : 0xFFFF));
        store(a, op & 0x10 ? uint16_t(v & ~s.a) : uint16_t(v | s.a), s.m, near);
        break;
      }
      case 0x24: case 0x34: case 0x2C: case 0x3C: {
        const bool near = !(op & 8);
        const uint32_t a = op == 0x24 ? direct() : op == 0x34 ? direct(s.x) : op == 0x2C ? data(word()) : data(uint32_t(word()) + s.x);
        const uint16_t v = load(a, s.m, near);
        s.z = !(v & s.a & (s.m ? 0xFF : 0xFFFF)), s.n = v & (s.m ? 0x80 : 0x8000), s.v = v & (s.m ? 0x40 : 0x4000);
        break;
      }
      case 0x64: store(direct(), 0, s.m, true); break;
      case 0x74: s.clock += 6, store(direct(s.x), 0, s.m, true); break;
      case 0x9C: store(data(word()), 0, s.m, false); break;
      case 0x9E: s.clock += 6, store(data(uint32_t(word()) + s.x), 0, s.m, false); break;
      case 0x84: store(direct(), s.y, s.w, true); break;
      case 0x94: s.clock += 6, store(direct(s.x), s.y, s.w, true); break;
      case 0x8C: store(data(word()), s.y, s.w, false); break;
      case 0x86: store(direct(), s.x, s.w, true); break;
      case 0x96: s.clock += 6, store(direct(s.y), s.x, s.w, true); break;
      case 0x8E: store(data(word()), s.x, s.w, false); break;
      case 0xA0: s.y = nz(s.w ? fetch() : word(), s.w); break;
      case 0xA4: s.y = nz(load(direct(), s.w, true), s.w); break;
      case 0xB4: s.clock += 6, s.y = nz(load(direct(s.x), s.w, true), s.w); break;
      case 0xAC: s.y = nz(load(data(word()), s.w, false), s.w); break;
      case 0xBC: s.clock += 6, s.y = nz(load(data(uint32_t(word()) + s.x), s.w, false), s.w); break;
      case 0xA2: s.x = nz(s.w ? fetch() : word(), s.w); break;
      case 0xA6: s.x = nz(load(direct(), s.w, true), s.w); break;
      case 0xB6: s.clock += 6, s.x = nz(load(direct(s.y), s.w, true), s.w); break;
      case 0xAE: s.x = nz(load(data(word()), s.w, false), s.w); break;
      case 0xBE: s.clock += 6, s.x = nz(load(data(uint32_t(word()) + s.y), s.w, false), s.w); break;
      case 0xC0: compare(s.y, s.w ? fetch() : word(), s.w); break;
      case 0xC4: compare(s.y, load(direct(), s.w, true), s.w); break;
      case 0xCC: compare(s.y, load(data(word()), s.w, false), s.w); break;
      case 0xE0: compare(s.x, s.w ? fetch() : word(), s.w); break;
      case 0xE4: compare(s.x, load(direct(), s.w, true), s.w); break;
      case 0xEC: compare(s.x, load(data(word()), s.w, false), s.w); break;
      case 0xC8: s.clock += 6, s.y = nz(uint16_t((s.y + 1) & (s.w ? 0xFF : 0xFFFF)), s.w); break;
      case 0x88: s.clock += 6, s.y = nz(uint16_t((s.y - 1) & (s.w ? 0xFF : 0xFFFF)), s.w); break;
      case 0xE8: s.clock += 6, s.x = nz(uint16_t((s.x + 1) & (s.w ? 0xFF : 0xFFFF)), s.w); break;
      case 0xCA: s.clock += 6, s.x = nz(uint16_t((s.x - 1) & (s.w ? 0xFF : 0xFFFF)), s.w); break;
      case 0x8A: s.clock += 6, setA(s.x); break;
      case 0x98: s.clock += 6, setA(s.y); break;
      case 0xAA: s.clock += 6, s.x = nz(s.w ? s.a & 0xFF : s.a, s.w); break;
      case 0xA8: s.clock += 6, s.y = nz(s.w ? s.a & 0xFF : s.a, s.w); break;
      case 0x9B: s.clock += 6, s.y = nz(s.x, s.w); break;
      case 0xBB: s.clock += 6, s.x = nz(s.y, s.w); break;
      case 0xBA: s.clock += 6, s.x = nz(s.w ? s.sp & 0xFF : s.sp, s.w); break;
      case 0x9A: s.clock += 6, s.sp = s.e ? uint16_t(0x100 | (s.x & 0xFF)) : s.x; break;
      case 0x1B: s.clock += 6, s.sp = s.e ? uint16_t(0x100 | (s.a & 0xFF)) : s.a; break;
      case 0x3B: s.clock += 6, s.a = nz(s.sp, false); break;
      case 0x5B: s.clock += 6, s.d = nz(s.a, false); break;
      case 0x7B: s.clock += 6, s.a = nz(s.d, false); break;
      case 0xEB: s.clock += 12, s.a = uint16_t(s.a << 8 | s.a >> 8), nz(s.a, true); break;
      case 0xFB: {
        const bool c = s.c;
        s.c = s.e, s.e = c;
        if (s.e) s.m = s.w = true, s.x &= 0xFF, s.y &= 0xFF, s.sp = uint16_t(0x100 | (s.sp & 0xFF));
        break;
      }
      case 0x18: s.clock += 6, s.c = false; break;
      case 0x38: s.clock += 6, s.c = true; break;
      case 0x58: s.clock += 6, s.i = false; break;
      case 0x78: s.clock += 6, s.i = true; break;
      case 0xB8: s.clock += 6, s.v = false; break;
      case 0xD8: s.clock += 6, s.dec = false; break;
      case 0xF8: s.clock += 6, s.dec = true; break;
      case 0xC2: s.clock += 6, flags(uint8_t(flags() & ~fetch())); break;
      case 0xE2: s.clock += 6, flags(uint8_t(flags() | fetch())); break;
      case 0xEA: s.clock += 6; break;
      case 0x42: fetch(); break;
      case 0x08: s.clock += 6, push(flags()); break;
      case 0x28: s.clock += 12, flags(pop()); break;
      case 0x48: s.clock += 6; if (s.m) push(uint8_t(s.a)); else push16(s.a); break;
      case 0xDA: s.clock += 6; if (s.w) push(uint8_t(s.x)); else push16(s.x); break;
      case 0x5A: s.clock += 6; if (s.w) push(uint8_t(s.y)); else push16(s.y); break;
      case 0x68: s.clock += 12, setA(s.m ? pop() : pop16()); break;
      case 0xFA: s.clock += 12, s.x = nz(s.w ? pop() : pop16(), s.w); break;
      case 0x7A: s.clock += 12, s.y = nz(s.w ? pop() : pop16(), s.w); break;
      case 0x8B: s.clock += 6, push(s.db); break;
      case 0xAB: s.clock += 12, s.db = uint8_t(nz(pop(), true)); break;
      case 0x4B: s.clock += 6, push(s.pb); break;
      case 0x0B: s.clock += 6, push16(s.d); break;
      case 0x2B: s.clock += 12, s.d = nz(pop16(), false); break;
      case 0xF4: push16(word()); break;
      case 0xD4: push16(zero16(direct())); break;
      case 0x62: { const uint16_t by = word(); s.clock += 6, push16(uint16_t(s.pc + by)); break; }
      case 0x80: branch(true); break;
      case 0x82: { const uint16_t by = word(); s.pc = uint16_t(s.pc + by); break; }
      case 0x4C: s.pc = word(); break;
      case 0x5C: { const uint32_t a = lang(); s.pc = uint16_t(a), s.pb = uint8_t(a >> 16); break; }
      case 0x6C: s.pc = zero16(word()); break;
      case 0xDC: { const uint16_t p = word(); const uint16_t l = zero16(p); s.pb = rd(uint16_t(p + 2)), s.pc = l; break; }
      case 0x7C: { const uint16_t p = uint16_t(word() + s.x); s.clock += 6, s.pc = bank16(p); break; }
      case 0x20: { const uint16_t a = word(); s.clock += 6, push16(uint16_t(s.pc - 1)), s.pc = a; if (out->watching) enter(false); break; }
      case 0xFC: { const uint16_t p = uint16_t(word() + s.x); s.clock += 6, push16(uint16_t(s.pc - 1)), s.pc = bank16(p); if (out->watching) enter(false); break; }
      case 0x22: {
        const uint32_t a = lang();
        s.clock += 6, push(s.pb), push16(uint16_t(s.pc - 1));
        s.pc = uint16_t(a), s.pb = uint8_t(a >> 16);
        if (out->watching) enter(false);
        break;
      }
      case 0x60: s.clock += 18, s.pc = uint16_t(pop16() + 1); if (out->watching || following) leave(); break;
      case 0x6B: s.clock += 12, s.pc = uint16_t(pop16() + 1), s.pb = pop(); if (out->watching || following) leave(); break;
      case 0x40:
        s.clock += 12, flags(pop()), s.pc = pop16();
        if (!s.e) s.pb = pop();
        if (out->watching || following) leave();
        break;
      case 0x44: case 0x54: {
        const uint8_t to = fetch(), from = fetch();
        s.db = to, s.clock += 12;
        wr(uint32_t(to) << 16 | s.y, rd(uint32_t(from) << 16 | s.x));
        const int by = op == 0x54 ? 1 : -1;
        s.x = uint16_t((s.x + by) & (s.w ? 0xFF : 0xFFFF)), s.y = uint16_t((s.y + by) & (s.w ? 0xFF : 0xFFFF));
        if (s.a--) s.pc = uint16_t(s.pc - 3);
        break;
      }
      case 0xCB: s.waiting = true; break;
      default: s.lost = true; break;  // 0xDB: stopped for good
    }
  }
  uint16_t bank16(uint16_t p) {
    const uint32_t b = uint32_t(s.pb) << 16;
    const uint8_t l = rd(b | p);
    return uint16_t(l | rd(b | uint16_t(p + 1)) << 8);
  }
  void math(int what, uint16_t v) {
    switch (what) {
      case 0: setA(uint16_t(s.a | v)); break;
      case 1: setA(uint16_t(s.a & v)); break;
      case 2: setA(uint16_t(s.a ^ v)); break;
      case 3: add(v); break;
      case 5: setA(v); break;
      case 6: compare(s.a, v, s.m); break;
      default: subtract(v); break;
    }
  }
};

int64_t snesHeader(const uint8_t* rom, size_t size, int* sure) {
  auto worth = [&](uint32_t at, int kind) {
    if (at + 0x40 > size) return -100;
    const uint8_t* h = rom + at;
    int n = 0;
    const int check = h[0x1C] | h[0x1D] << 8, sum = h[0x1E] | h[0x1F] << 8, reset = h[0x3C] | h[0x3D] << 8;
    if (check + sum == 0xFFFF && sum) n += 8;
    if ((h[0x15] & 0x2F) == (kind == 0 ? 0x20 : kind == 1 ? 0x21 : 0x25)) n += 4;
    if (kind == 0 && ((h[0x15] & 0x2F) == 0x23 || (h[0x15] & 0x2F) == 0x22)) n += 4;
    if (reset < 0x8000) return -100;
    const uint32_t first = (at & ~0x7FFFu) | (reset & 0x7FFF);
    const uint8_t op = first < size ? rom[first] : 0;
    if (op == 0x78 || op == 0x18 || op == 0x38 || op == 0x9C || op == 0x4C || op == 0x5C || op == 0xC2 || op == 0xE2) n += 6;
    if (op == 0 || op == 0xFF || op == 0xCC || op == 2 || op == 0xDB) n -= 8;
    // (Japanese titles are often written in the half-width kana of JIS X 0201.)
    for (int i = 0; i < 21; ++i) n += (h[i] >= 0x20 && h[i] < 0x7F) || (h[i] >= 0xA1 && h[i] <= 0xDF) ? 0 : h[i] ? -1 : 0;
    if (h[0x17] >= 7 && h[0x17] <= 13) ++n;
    return n;
  };
  const int low = worth(0x7FC0, 0), high = worth(0xFFC0, 1), ex = worth(0x40FFC0, 2);
  if (sure) *sure = std::max({low, high, ex});
  if (std::max({low, high, ex}) < 0) return -1;
  return ex > low && ex > high ? 0x40FFC0 : high > low ? 0xFFC0 : 0x7FC0;
}

SnesMachine::SnesMachine(std::shared_ptr<const std::vector<uint8_t>> rom) : in_(std::make_unique<Inside>()) {
  in_->out = this, in_->sound.notes = &notes, in_->sound.begun = &begun;
  std::memset(&in_->s, 0, sizeof in_->s);
  in_->touched.resize(0x20000);
  if (in_->open(std::move(rom))) power();
}
SnesMachine::~SnesMachine() = default;

bool SnesMachine::ok() const { return in_->good; }

std::string SnesMachine::title() const {
  std::string t;
  if (!in_->good) return t;
  const uint8_t* h = in_->rom + in_->head();
  for (int i = 0; i < 21; ++i) t += h[i] >= 0x20 && h[i] < 0x7F ? char(h[i]) : ' ';
  while (!t.empty() && t.back() == ' ') t.pop_back();
  return t;
}

void SnesMachine::power(uint16_t start) {
  const uint8_t fill = uint8_t(start);
  const bool exact = start >> 8 & 1;
  CoreState& s = in_->s;
  std::memset(&s, 0, sizeof s);
  std::memset(s.ram, fill, sizeof s.ram);
  std::memset(s.sram, 0xFF, sizeof s.sram);
  s.e = s.m = s.w = s.i = true, s.sp = 0x1FF;
  in_->sound.power(exact), s.exact = exact;
  in_->reset();
  in_->plan(), in_->speeds();
  s.pc = in_->zero16(0xFFFC);
  in_->stack.clear(), in_->following = false;
  notes.clear(), ports.clear(), burst = 0, insteadOf = 0;
}

void SnesMachine::run(uint64_t until) {
  in_->run(until);
  in_->syncSound();
}
void SnesMachine::hush(uint8_t lines) {
  for (int i = 0; i < 4; ++i) if (lines >> i & 1) in_->sound.s.in[i] = 0;
}

void SnesMachine::runSound(uint64_t until) {
  in_->s.clock = std::max(in_->s.clock, until);
  in_->syncSound();
}
void SnesMachine::touch(std::vector<uint8_t>* map) {
  if (map) map->assign(0x10000, 0);
  in_->sound.touched = map;
}
uint8_t SnesMachine::soundMemory(uint16_t at) const { return in_->sound.s.ram[at]; }
uint64_t SnesMachine::clock() const { return in_->s.clock; }
bool SnesMachine::lost() const { return in_->s.lost; }
uint32_t SnesMachine::place() const { return uint32_t(in_->s.pb) << 16 | in_->s.pc; }

std::vector<uint8_t> SnesMachine::code(uint32_t at, int bytes) const {
  std::vector<uint8_t> out;
  for (int i = 0; i < bytes; ++i) {
    const uint32_t a = (at & 0xFF0000) | uint16_t(at + uint32_t(i));
    const Inside::Page& g = in_->pages[a >> 13];
    out.push_back(g.read ? g.read[a & 0x1FFF] : 0);
  }
  return out;
}

std::string SnesMachine::where() const {
  const CoreState& s = in_->s;
  const SoundState& t = in_->sound.s;
  char b[700];
  int n = std::snprintf(b, sizeof b, "pc %02x:%04x i%d w%d en%02x frame %u line %d blanks %u | sound pc %04x loader %d stop %d in %02x %02x %02x %02x out %02x %02x %02x %02x |", s.pb, s.pc, s.i, s.waiting, s.enable, s.frame, s.line, s.blanks, t.pc, t.loader, t.stopped, t.in[0], t.in[1], t.in[2], t.in[3], t.out[0], t.out[1], t.out[2], t.out[3]);
  for (int i = -8; i < 12; ++i) {
    const Inside::Page& g = in_->pages[(uint32_t(s.pb) << 16 | uint16_t(s.pc + i)) >> 13];
    n += std::snprintf(b + n, sizeof b - size_t(n), "%s%02x", i ? " " : " >", g.read ? g.read[(s.pc + i) & 0x1FFF] : 0);
  }
  n += std::snprintf(b + n, sizeof b - size_t(n), " | sound %02x %02x %02x %02x %02x %02x", t.ram[uint16_t(t.pc - 2)], t.ram[uint16_t(t.pc - 1)], t.ram[t.pc], t.ram[uint16_t(t.pc + 1)], t.ram[uint16_t(t.pc + 2)], t.ram[uint16_t(t.pc + 3)]);
  if (in_->map == Inside::Map::Sa1) {
    const Second& w = s.two;
    n += std::snprintf(b + n, sizeof b - size_t(n), " | second %s pc %02x:%04x i%d w%d cfr %02x sfr %02x cie %02x ctl %02x maps %02x %02x %02x %02x %02x %02x dma %02x big %zx |", w.on ? "on" : "off", w.pb, w.pc, w.i, w.waiting, w.toSelf, w.toGame, w.reg[0x0A], w.reg[0], w.reg[0x20], w.reg[0x21], w.reg[0x22], w.reg[0x23], w.reg[0x24], w.reg[0x25], w.reg[0x30], in_->big.size());
    for (int i = -4; i < 8; ++i) n += std::snprintf(b + n, sizeof b - size_t(n), "%s%02x", i ? " " : " >", in_->plainly(uint32_t(w.pb) << 16 | uint16_t(w.pc + i)));
  }
  return b;
}

void SnesMachine::keep(std::vector<uint8_t>& state) const {
  state.resize(sizeof(CoreState) + sizeof(SoundState) + in_->big.size());
  std::copy(in_->big.begin(), in_->big.end(), state.begin() + sizeof(CoreState) + sizeof(SoundState));
  std::memcpy(state.data(), &in_->s, sizeof(CoreState));
  std::memcpy(state.data() + sizeof(CoreState), &in_->sound.s, sizeof(SoundState));
}
void SnesMachine::back(const std::vector<uint8_t>& state) {
  std::memcpy(&in_->s, state.data(), sizeof(CoreState));
  std::memcpy(&in_->sound.s, state.data() + sizeof(CoreState), sizeof(SoundState));
  in_->stack.clear(), in_->following = false, insteadOf = 0;
  if (!in_->big.empty()) std::copy_n(state.begin() + sizeof(CoreState) + sizeof(SoundState), in_->big.size(), in_->big.begin());
  if (!in_->big.empty() || in_->map == Inside::Map::Sdd1) in_->lay();
  in_->speeds();
}

void SnesMachine::backSound(const std::vector<uint8_t>& state) {
  SoundState& t = in_->sound.s;
  std::memcpy(&t, state.data() + sizeof(CoreState), sizeof(SoundState));
  // (It goes on from the console's time.)
  const uint64_t now = uint64_t(double(in_->s.clock) / kSoundClock), was = t.cycle;
  auto shift = [&](uint64_t& v) { v = now > was || v + now >= was ? v + now - was : 0; };
  for (uint64_t& v : t.timed) shift(v);
  for (uint64_t& v : t.keyedAt) shift(v);
  for (uint64_t& v : t.bentAt) shift(v);
  t.cycle = now;
  std::memcpy(in_->s.told, t.in, 4);
}
void SnesMachine::backRegisters(const std::vector<uint8_t>& state) {
  auto was = std::make_unique<CoreState>();
  std::memcpy(was.get(), state.data(), sizeof(CoreState));
  CoreState& s = in_->s;
  s.a = was->a, s.x = was->x, s.y = was->y, s.sp = was->sp, s.d = was->d, s.pc = was->pc, s.pb = was->pb, s.db = was->db;
  s.n = was->n, s.v = was->v, s.m = was->m, s.w = was->w, s.dec = was->dec, s.i = was->i, s.z = was->z, s.c = was->c, s.e = was->e, s.waiting = false;
  for (uint32_t a = s.sp; a < s.sp + 24u && a < 0x2000; ++a) s.ram[a] = was->ram[a];
}

bool SnesMachine::finish(uint64_t most) {
  if (!in_->following) in_->following = true, in_->followSp = in_->s.sp, in_->followMost = 0;
  in_->returns = true;
  in_->run(in_->s.clock + most);
  in_->returns = false;
  const bool back = !in_->following;
  in_->following = false, insteadOf = 0;
  in_->syncSound();
  return back && !in_->s.lost;
}

void SnesMachine::follow(size_t most) {
  std::fill(in_->touched.begin(), in_->touched.end(), uint8_t(0));
  read.clear();
  in_->following = true, in_->followSp = in_->s.sp, in_->followMost = most;
  // (What it keeps on the stack for itself is nobody's message.)
  for (uint32_t a = in_->s.sp > 0x200 ? in_->s.sp - 0x200u : 0; a <= in_->s.sp && a < 0x2000; ++a) in_->touched[a] = 1;
}
bool SnesMachine::followed() const { return !in_->following; }

uint8_t SnesMachine::argument(uint32_t which) const {
  const CoreState& s = in_->s;
  if (which >= kOther) return 0;
  if (which >= kSaid) return uint8_t(which);
  return which == 0 ? uint8_t(s.a) : which == 1 ? uint8_t(s.x) : which == 2 ? uint8_t(s.y) : s.ram[(which - 8) & 0x1FFFF];
}
void SnesMachine::argument(uint32_t which, uint8_t value) {
  CoreState& s = in_->s;
  if (which >= kOther) {
    s.pb = uint8_t(which >> 16), s.pc = uint16_t(which);
    const uint32_t port = which >> 25 & 7;
    if (port) in_->syncSound(), in_->sound.s.in[port - 1 & 3] = s.told[port - 1 & 3] = value;
  }
  else if (which >= kSaid) insteadOf = which, instead = value;
  else if (which == 0) s.a = uint16_t((s.a & 0xFF00) | value);
  else if (which == 1) s.x = uint16_t((s.x & 0xFF00) | value);
  else if (which == 2) s.y = uint16_t((s.y & 0xFF00) | value);
  else s.ram[(which - 8) & 0x1FFFF] = value;
}

void SnesMachine::argumentHigh(uint32_t which, uint8_t value) {
  CoreState& s = in_->s;
  if (which == 0) s.a = uint16_t(s.a & 255 | value << 8);
  else if (which == 1) s.x = uint16_t(s.x & 255 | value << 8);
  else if (which == 2) s.y = uint16_t(s.y & 255 | value << 8);
  else if (which < kSaid) s.ram[(which - 7) & 0x1FFFF] = value;
}

std::vector<uint32_t> SnesMachine::near(uint32_t function, int distance) const {
  std::vector<uint32_t> found;
  const uint32_t bank = function >> 16;
  auto add = [&](uint32_t to) {
    if (to != (function & 0xFFFF) && std::abs(int(to) - int(function & 0xFFFF)) <= distance && std::find(found.begin(), found.end(), bank << 16 | to) == found.end()) found.push_back(bank << 16 | to);
  };
  auto at = [&](uint32_t a) {
    const Inside::Page& g = in_->pages[size_t(bank << 3 | (a & 0xFFFF) >> 13)];
    return g.read && !g.write ? g.read[a & g.mask] : 0;
  };
  for (uint32_t a = 0; a < 0xFFFE; ++a) if (at(a) == 0x20) add(at(a + 1) | uint32_t(at(a + 2)) << 8);
  for (uint32_t i = 0; i + 4 <= in_->size; ++i) if (in_->rom[i] == 0x22 && (in_->rom[i + 3] & 0x7F) == (bank & 0x7F)) add(in_->rom[i + 1] | uint32_t(in_->rom[i + 2]) << 8);
  return found;
}

std::vector<uint8_t> SnesMachine::spc(double seconds, double fade, const std::string& song, const std::string& game) const {
  const SoundState& s = in_->sound.s;
  std::vector<uint8_t> out(0x10200);
  std::memcpy(out.data(), "SNES-SPC700 Sound File Data v0.30", 33);
  out[0x21] = out[0x22] = 26, out[0x23] = 26, out[0x24] = 30;
  out[0x25] = uint8_t(s.pc), out[0x26] = uint8_t(s.pc >> 8), out[0x27] = s.a, out[0x28] = s.x, out[0x29] = s.y;
  out[0x2A] = uint8_t(s.n << 7 | s.v << 6 | s.p << 5 | s.h << 3 | s.i << 2 | s.z << 1 | int(s.c)), out[0x2B] = s.sp;
  auto text = [&](size_t at, size_t most, const std::string& t) { std::memcpy(out.data() + at, t.data(), std::min(most, t.size())); };
  text(0x2E, 32, song), text(0x4E, 32, game);
  char number[16];
  if (seconds > 0) std::snprintf(number, sizeof number, "%03d", std::min(999, int(std::ceil(seconds)))), text(0xA9, 3, number);
  std::snprintf(number, sizeof number, "%05d", std::clamp(int(fade * 1000), 0, 99999)), text(0xAC, 5, number);
  uint8_t* ram = out.data() + 0x100;
  std::memcpy(ram, s.ram, 65536);
  ram[0xF1] = s.control & 0x87, ram[0xF2] = s.dspAt, ram[0xF3] = s.dsp[s.dspAt & 0x7F];
  for (int i = 0; i < 4; ++i) ram[0xF4 + i] = s.in[i];
  for (int i = 0; i < 3; ++i) ram[0xFA + i] = s.target[i], ram[0xFD + i] = s.count[i] & 15;
  std::memcpy(out.data() + 0x10100, s.dsp, 128);
  out[0x1014C] = uint8_t(begun & s.keyed);  // (the notes of the last moment begin again; all others are the program's)
  return out;
}

} // namespace gamemusic
