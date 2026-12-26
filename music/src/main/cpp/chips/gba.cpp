// A Game Boy Advance that is only listened to (see gba.h). Written for this from the public descriptions of the console;
// nothing is drawn, and the time things take is near enough, not exact.
#include "gba.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace gamemusic {

namespace {

constexpr uint64_t kNever = ~uint64_t(0);

struct Timer { uint16_t reload, control, count; uint64_t since, over; };
struct Transfer { uint32_t from, to, src, dst; uint16_t units, control; uint32_t left; };
struct Fifo { int8_t queue[32]; uint8_t head, count; int8_t now; };

// The four voices of the older Game Boy.
struct Voice { uint32_t phase; uint16_t length, sweep; uint8_t level, envelope, sweepStep; bool on; uint32_t noise; };

struct State {
  uint64_t clock, lineAt, heardTo;
  uint32_t r[16];             // (15: the next instruction)
  uint32_t spsr, banked[6][3];  // user, fast, irq, supervisor, abort, undefined: 13, 14, saved status
  uint32_t fast[5], slow[5];  // 8-12 of the fast interrupt and of everyone else
  uint8_t mode;
  bool n, z, c, v, thumb, noIrq, halted, lost, hblank, standing;
  uint16_t line, waitMask, ie, iflag, waits, keys;
  bool ime, flashId, flashBank128;
  uint8_t flashStep, flashCommand, flashBank;
  uint32_t serialAt;
  uint32_t seen;              // what a program outside sees of the console's own program: what was read of it last
  int irqDepth, sequencer;
  uint32_t frame, tick, tickGiven[4], tickStack, tickFrame;
  uint64_t step512;
  Timer timer[4];
  Transfer dma[4];
  Fifo fifo[2];
  Voice voice[4];
  uint8_t io[0x400];
  uint8_t ewram[0x40000], iwram[0x8000], vram[0x18000], pal[0x400], oam[0x400], save[0x20000];
};

inline uint32_t ror(uint32_t v, int n) { n &= 31; return n ? v >> n | v << (32 - n) : v; }
template <class T> inline T load(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> inline void store(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }

int bankOf(uint8_t mode) { switch (mode & 31) { case 0x11: return 1; case 0x12: return 2; case 0x13: return 3; case 0x17: return 4; case 0x1B: return 5; default: return 0; } }

} // namespace

struct GbaMachine::Inside {
  GbaMachine* out = nullptr;
  std::shared_ptr<const std::vector<uint8_t>> file;
  const uint8_t* rom = nullptr;
  uint32_t size = 0;
  bool good = false;
  uint8_t* used = nullptr;  // marks for the pages of the cartridge that are read
  int saving = 0;  // 1 static memory, 2 flash 64K, 3 flash 128K, 4 eeprom
  std::unique_ptr<State> state = std::make_unique<State>();
  State& s = *state;
  uint8_t bios[0x400] = {};

  // Where instructions come from just now.
  const uint8_t* code = nullptr;
  uint32_t codeMask = 0, codeLast = 0;  // codeLast: the last place of the cartridge a whole instruction can lie at
  int codeCost = 1;
  uint64_t brk = 0, event = 0;
  int cost16[16] = {}, cost32[16] = {}, seq16[16] = {}, seq32[16] = {};

  // Waiting, for `run` and `finish`.
  bool stop = false, awaiting = false;
  uint64_t stopAtCall = kNever;
  uint32_t awaited = 0, awaitedSp = 0, entered = 0;
  bool loose = false;  // something in here changed since the last jump back (see idle)
  uint32_t idleAt = 0, idlePrint = 0;

  struct Frame { uint32_t ret, sp, function; int call; bool interrupt; };
  std::vector<Frame> stack;
  std::unordered_map<uint32_t, uint32_t> called;
  uint32_t mostCalls = 64;
  std::vector<uint8_t> source;   // by 64 bytes: the sound was taken from here
  std::unordered_map<int, uint32_t> fills;
  bool following = false;
  size_t followMost = 0;
  std::vector<uint8_t> touched;

  // --- Memory ---

  void waitsChanged() {
    static const int first[4] = {4, 3, 2, 8};
    const uint16_t w = s.waits;
    const bool ahead = w & 0x4000;
    for (int i = 0; i < 16; ++i) cost16[i] = cost32[i] = seq16[i] = seq32[i] = 1;
    cost16[2] = seq16[2] = 3, cost32[2] = seq32[2] = 6;
    cost32[5] = seq32[5] = cost32[6] = seq32[6] = 2;
    for (int i = 0; i < 3; ++i) {
      const int n = first[w >> (i == 0 ? 2 : i == 1 ? 5 : 8) & 3], q = i == 0 ? (w & 0x10 ? 1 : 2) : i == 1 ? (w & 0x80 ? 1 : 4) : (w & 0x400 ? 1 : 8);
      for (int k = 8 + i * 2; k < 10 + i * 2; ++k) {
        cost16[k] = n + 1, cost32[k] = n + q + 2;
        seq16[k] = ahead ? std::max(1, q) : q + 1, seq32[k] = ahead ? 2 * q : 2 * (q + 1);
      }
    }
    cost16[14] = cost16[15] = cost32[14] = cost32[15] = first[w & 3] + 1;
    place(s.r[15]);
  }

  void place(uint32_t pc) {
    const uint32_t region = pc >> 24;
    switch (region) {
      case 0: code = bios, codeMask = 0x3FF; break;
      case 2: code = s.ewram, codeMask = 0x3FFFF; break;
      case 3: code = s.iwram, codeMask = 0x7FFF; break;
      case 6: code = s.vram, codeMask = 0x1FFFF; break;
      case 8: case 9: case 10: case 11: case 12: case 13: code = rom, codeMask = 0x1FFFFFF; break;
      default: ranOut(); return;
    }
    codeLast = region >= 8 && size >= 4 ? size - 4 : region == 6 ? 0x17FFC : ~0u;
    if (region >= 8 && (pc & 0x1FFFFFF) + 4 > size) ranOut();
    if (region == 0 && pc >= 0x300) s.lost = true, brk = 0;
    codeCost = s.thumb ? seq16[region & 15] : seq32[region & 15];
  }

  static uint32_t vramAt(uint32_t a) { a &= 0x1FFFF; return a >= 0x18000 ? a - 0x8000 : a; }

  template <class T> T romRead(uint32_t a) {
    a &= 0x1FFFFFF;
    if (used) used[a >> 8] = 1;
    if (a + sizeof(T) <= size) return load<T>(rom + a);
    return T(a >> 1 & 0xFFFF);
  }

  void touch(uint32_t a, int n, bool written) {
    const uint32_t region = a >> 24;
    if (region != 2 && region != 3) return;
    const uint32_t at = region == 2 ? a & 0x3FFFF : 0x40000 + (a & 0x7FFF);
    if (!touched[at] && !written && out->read.size() < followMost) out->read.push_back(a);
    for (int i = 0; i < n && at + i < touched.size(); ++i) if (!touched[at + i]) touched[at + i] = written ? 2 : 1;
  }

  template <class T> T get(uint32_t a) {
    const uint32_t region = a >> 24;
    if (following) touch(a, sizeof(T), false);
    s.clock += uint64_t(sizeof(T) == 4 ? cost32[region & 15] : cost16[region & 15]);
    switch (region) {
      case 0: if (a < 0x4000) return T((s.irqDepth ? 0xE55EC002u : s.seen) >> (a & 3 & ~(sizeof(T) - 1)) * 8); return T(0);
      case 2: return load<T>(s.ewram + (a & 0x3FFFF & ~(sizeof(T) - 1)));
      case 3: return load<T>(s.iwram + (a & 0x7FFF & ~(sizeof(T) - 1)));
      case 4: return ioRead<T>(a & ~uint32_t(sizeof(T) - 1));
      case 5: return load<T>(s.pal + (a & 0x3FF & ~(sizeof(T) - 1)));
      case 6: return load<T>(s.vram + vramAt(a & ~uint32_t(sizeof(T) - 1)));
      case 7: return load<T>(s.oam + (a & 0x3FF & ~(sizeof(T) - 1)));
      case 8: case 9: case 10: case 11: case 12: return romRead<T>(a & ~uint32_t(sizeof(T) - 1));
      case 13: if (saving == 4 && (size <= 0x1000000 || (a & 0xFFFF00) == 0xFFFF00)) return T(1); return romRead<T>(a & ~uint32_t(sizeof(T) - 1));
      case 14: case 15: { const uint32_t v = saved(a); return T(v * 0x01010101u); }
      default: return T(0);
    }
  }

  template <class T> void put(uint32_t a, T v) {
    const uint32_t region = a >> 24;
    loose = true;
    if (following) touch(a, sizeof(T), true);
    s.clock += uint64_t(sizeof(T) == 4 ? cost32[region & 15] : cost16[region & 15]);
    switch (region) {
      case 2: if (out->watchSound) fill(a); store<T>(s.ewram + (a & 0x3FFFF & ~(sizeof(T) - 1)), v); return;
      case 3: if (out->watchSound) fill(a); store<T>(s.iwram + (a & 0x7FFF & ~(sizeof(T) - 1)), v); return;
      case 4: ioWrite<T>(a & ~uint32_t(sizeof(T) - 1), v); return;
      case 5: if (sizeof(T) == 1) store<uint16_t>(s.pal + (a & 0x3FE), uint16_t(v * 0x101)); else store<T>(s.pal + (a & 0x3FF & ~(sizeof(T) - 1)), v); return;
      case 6: if (sizeof(T) == 1) store<uint16_t>(s.vram + vramAt(a & ~1u), uint16_t(v * 0x101)); else store<T>(s.vram + vramAt(a & ~uint32_t(sizeof(T) - 1)), v); return;
      case 7: if (sizeof(T) > 1) store<T>(s.oam + (a & 0x3FF & ~(sizeof(T) - 1)), v); return;
      case 14: case 15: saveWrite(a, uint8_t(v >> 8 * (a & (sizeof(T) - 1)))); return;
      default: return;
    }
  }

  uint8_t saved(uint32_t a) {
    a &= 0xFFFF;
    if (saving == 2 || saving == 3) {
      if (s.flashId && a < 2) return saving == 3 ? (a ? 0x09 : 0xC2) : (a ? 0x1B : 0x32);
      return s.save[a + (s.flashBank ? 0x10000 : 0)];
    }
    return s.save[a & 0x7FFF];
  }
  void saveWrite(uint32_t a, uint8_t v) {
    a &= 0xFFFF;
    if (saving != 2 && saving != 3) { s.save[a & 0x7FFF] = v; return; }
    const uint32_t bank = s.flashBank ? 0x10000 : 0;
    if (s.flashCommand == 0xA0) { s.save[a + bank] = v, s.flashCommand = 0, s.flashStep = 0; return; }
    if (s.flashCommand == 0xB0 && a == 0) { s.flashBank = v & 1, s.flashCommand = 0, s.flashStep = 0; return; }
    if (s.flashStep == 0 && a == 0x5555 && v == 0xAA) { s.flashStep = 1; return; }
    if (s.flashStep == 1 && a == 0x2AAA && v == 0x55) { s.flashStep = 2; return; }
    if (s.flashStep == 2) {
      s.flashStep = 0;
      if (s.flashCommand == 0x80) {
        if (v == 0x10) std::memset(s.save, 0xFF, sizeof s.save);
        else if (v == 0x30) std::memset(s.save + bank + (a & 0xF000), 0xFF, 0x1000);
        s.flashCommand = 0;
        return;
      }
      if (v == 0x90) s.flashId = true;
      else if (v == 0xF0) s.flashId = false;
      s.flashCommand = v == 0x80 || v == 0xA0 || v == 0xB0 ? v : 0;
      return;
    }
    if (v == 0xF0) s.flashId = false, s.flashStep = 0, s.flashCommand = 0;
  }

  // Who writes there, when the sound is taken from there.
  void fill(uint32_t a) {
    const uint32_t at = (a >> 24) == 2 ? (a & 0x3FFFF) >> 6 : 0x1000 + ((a & 0x7FFF) >> 6);
    if (source[at] && !stack.empty()) ++fills[stack.back().call];
  }

  // --- Registers of the console ---

  uint16_t timerNow(int i) const {
    const Timer& t = s.timer[i];
    if (!(t.control & 0x80) || (i && (t.control & 4))) return t.count;
    static const int shift[4] = {0, 6, 8, 10};
    return uint16_t(t.count + ((s.clock - t.since) >> shift[t.control & 3]));
  }
  uint16_t reg(uint32_t a) {
    switch (a) {
      case 0x04: return uint16_t((load<uint16_t>(s.io + 4) & 0xFFF8) | (s.line >= 160 && s.line < 227 ? 1 : 0) | (s.hblank ? 2 : 0) | (s.line == s.io[5] ? 4 : 0));
      case 0x06: return s.line;
      case 0x84: {
        uint16_t v = uint16_t(s.io[0x84] & 0x80);
        for (int i = 0; i < 4; ++i) v |= uint16_t(s.voice[i].on) << i;
        return v;
      }
      case 0x100: case 0x104: case 0x108: case 0x10C: loose = true; return timerNow(int(a - 0x100) >> 2);
      case 0x128: return uint16_t(load<uint16_t>(s.io + a) & ~0x80u);
      case 0x130: return s.keys;
      case 0x200: return s.ie;
      case 0x202: return s.iflag;
      case 0x204: return s.waits;
      case 0x208: return s.ime;
      case 0x20A: case 0x206: return 0;
    }
    return a < 0x400 ? load<uint16_t>(s.io + a) : 0;
  }
  template <class T> T ioRead(uint32_t a) {
    if ((a & 0xFFFFFF) >= 0x400) return 0;
    a &= 0x3FF;
    if (sizeof(T) == 4) return T(reg(a) | uint32_t(reg(a + 2)) << 16);
    if (sizeof(T) == 2) return T(reg(a));
    return T(reg(a & ~1u) >> (a & 1 ? 8 : 0));
  }
  template <class T> void ioWrite(uint32_t a, T v) {
    if ((a & 0xFFFFFF) >= 0x400) return;
    a &= 0x3FF;
    if (a >= 0xA0 && a < 0xA8) {
      Fifo& f = s.fifo[a >> 2 & 1];
      for (size_t i = 0; i < sizeof(T); ++i) if (f.count < 32) f.queue[(f.head + f.count++) & 31] = int8_t(uint32_t(v) >> (8 * i));
      return;
    }
    if (sizeof(T) == 4) { set(a, uint16_t(v), 0xFFFF), set(a + 2, uint16_t(uint32_t(v) >> 16), 0xFFFF); return; }
    if (sizeof(T) == 2) { set(a, uint16_t(v), 0xFFFF); return; }
    set(a & ~1u, uint16_t(a & 1 ? uint32_t(v) << 8 : uint32_t(v)), a & 1 ? 0xFF00 : 0x00FF);
  }
  void set(uint32_t a, uint16_t v, uint16_t mask) {
    if (a >= 0x60 && a < 0xA0) { hear(); soundSet(a, v, mask); return; }
    if (a >= 0xB0 && a < 0xE0) {
      const int i = int(a - 0xB0) / 12, k = int(a - 0xB0) % 12;
      const uint16_t was = load<uint16_t>(s.io + a), now = uint16_t((was & ~mask) | (v & mask));
      store<uint16_t>(s.io + a, now);
      if (k == 10) transferSet(i, was, now);
      return;
    }
    if (a >= 0x100 && a < 0x110) {
      const int i = int(a - 0x100) >> 2;
      Timer& t = s.timer[i];
      if (!(a & 2)) { t.reload = uint16_t((t.reload & ~mask) | (v & mask)); return; }
      const uint16_t was = t.control, now = uint16_t((was & ~mask) | (v & mask));
      t.count = timerNow(i), t.since = s.clock, t.control = now;
      if (!(was & 0x80) && (now & 0x80)) t.count = t.reload;
      store<uint16_t>(s.io + a, now);
      timerPlan(i), plan();
      return;
    }
    switch (a) {
      case 0x04: store<uint16_t>(s.io + a, uint16_t((load<uint16_t>(s.io + a) & ~(mask & 0xFFF8)) | (v & mask & 0xFFF8))); return;
      case 0x128: {
        uint16_t now = uint16_t((load<uint16_t>(s.io + a) & ~mask) | (v & mask));
        // (Nobody is at the other end of the cable.)
        if (now & 0x80) { now &= uint16_t(~0x80), store<uint32_t>(s.io + 0x120, 0xFFFFFFFFu), store<uint32_t>(s.io + 0x124, 0xFFFFFFFFu); if (now & 0x4000) s.iflag |= 0x80, brk = 0; }
        store<uint16_t>(s.io + a, now);
        return;
      }
      case 0x200: s.ie = uint16_t((s.ie & ~mask) | (v & mask)), brk = 0; return;
      case 0x202: s.iflag &= uint16_t(~(v & mask)); return;
      case 0x204: s.waits = uint16_t((s.waits & ~mask) | (v & mask)), waitsChanged(); return;
      case 0x208: if (mask & 1) s.ime = v & 1, brk = 0; return;
      case 0x300: if (mask & 0xFF00) s.halted = true, brk = 0; return;
      case 0x06: case 0x130: return;
    }
    if (a < 0x400) store<uint16_t>(s.io + a, uint16_t((load<uint16_t>(s.io + a) & ~mask) | (v & mask)));
  }

  // --- Time ---

  void timerPlan(int i) {
    Timer& t = s.timer[i];
    static const int shift[4] = {0, 6, 8, 10};
    t.over = !(t.control & 0x80) || (i && (t.control & 4)) ? kNever : t.since + (uint64_t(0x10000 - t.count) << shift[t.control & 3]);
  }
  void plan() {
    event = s.lineAt;
    for (const Timer& t : s.timer) event = std::min(event, t.over);
    brk = std::min(brk, event);
  }
  void overflow(int i) {
    Timer& t = s.timer[i];
    if (t.control & 0x40) s.iflag |= uint16_t(8 << i);
    if (i < 2) {
      const uint16_t control = load<uint16_t>(s.io + 0x82);
      for (int f = 0; f < 2; ++f) if ((control >> (f ? 14 : 10) & 1) == i && (s.io[0x84] & 0x80)) {
        hear();
        Fifo& q = s.fifo[f];
        if (q.count) q.now = q.queue[q.head], q.head = (q.head + 1) & 31, --q.count;
        if (q.count <= 16) for (int d = 1; d < 3; ++d) if ((s.dma[d].control & 0xB000) == 0xB000 && s.dma[d].dst == 0x040000A0u + uint32_t(f) * 4) feed(d, f);
      }
    }
    if (i < 3 && (s.timer[i + 1].control & 0x84) == 0x84) {
      Timer& next = s.timer[i + 1];
      if (++next.count == 0) next.count = next.reload, overflow(i + 1);
    }
  }
  void feed(int d, int f) {
    Transfer& t = s.dma[d];
    Fifo& q = s.fifo[f];
    const bool still = (t.control >> 7 & 3) == 2;
    const uint64_t clock = s.clock;
    for (int w = 0; w < 4; ++w) {
      const uint32_t region = t.src >> 24;
      if (out->watchSound && (region == 2 || region == 3)) source[region == 2 ? (t.src & 0x3FFFF) >> 6 : 0x1000 + ((t.src & 0x7FFF) >> 6)] = 1;
      const uint32_t v = get<uint32_t>(t.src);
      for (int i = 0; i < 4; ++i) if (q.count < 32) q.queue[(q.head + q.count++) & 31] = int8_t(v >> (8 * i));
      if (!still) t.src += 4;
    }
    s.clock = clock + 8;
    if (t.control & 0x4000) s.iflag |= uint16_t(0x100 << d);
  }
  void transferSet(int i, uint16_t was, uint16_t now) {
    Transfer& t = s.dma[i];
    t.control = now;
    if (!(now & 0x8000) || (was & 0x8000)) return;
    const uint32_t at = 0xB0 + uint32_t(i) * 12;
    t.src = load<uint32_t>(s.io + at) & (i ? 0x0FFFFFFF : 0x07FFFFFF), t.dst = load<uint32_t>(s.io + at + 4) & (i == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
    t.units = load<uint16_t>(s.io + at + 8);
    if ((now >> 12 & 3) == 0) transfer(i);
    else if ((now >> 12 & 3) == 3 && i && i < 3) t.dst &= ~3u;
  }
  // The save chip that is spoken to bit by bit: 11 and an address asks for eight bytes, 10 and an address writes them.
  void serial(const Transfer& t, uint32_t n) {
    s.clock += n * 8;
    if ((t.dst >> 24) == 13) {
      if (n > 81 || n < 9) return;
      uint8_t bits[81];
      for (uint32_t i = 0; i < n; ++i) bits[i] = get<uint16_t>(t.src + i * 2) & 1;
      const bool asks = bits[1], wideAddress = n == 17 || n == 81;
      const uint32_t length = wideAddress ? 14 : 6;
      uint32_t at = 0;
      for (uint32_t i = 0; i < length && 2 + i < n; ++i) at = at << 1 | bits[2 + i];
      at &= wideAddress ? 0x3FF : 0x3F;
      s.serialAt = at;
      if (!asks && n >= 2 + length + 64) for (uint32_t i = 0; i < 64; ++i) {
        uint8_t& b = s.save[at * 8 + i / 8];
        b = uint8_t((b & ~(0x80 >> (i & 7))) | (bits[2 + length + i] ? 0x80 >> (i & 7) : 0));
      }
      return;
    }
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t bit = i < 4 ? 0 : i - 4;
      put<uint16_t>(t.dst + i * 2, uint16_t(i < 4 || i >= 68 ? (i >= 68) : s.save[s.serialAt * 8 + bit / 8] >> (7 - (bit & 7)) & 1));
    }
  }
  void transfer(int i) {
    Transfer& t = s.dma[i];
    uint32_t n = i == 3 ? t.units : t.units & 0x3FFF;
    if (!n) n = i == 3 ? 0x10000 : 0x4000;
    const bool wide = t.control & 0x400;
    const int step = wide ? 4 : 2, to = t.control >> 5 & 3, from = t.control >> 7 & 3;
    const uint32_t first = t.dst;
    if (wide) t.src &= ~3u, t.dst &= ~3u; else t.src &= ~1u, t.dst &= ~1u;
    const uint32_t control = t.control;
    if (saving == 4 && !wide && ((t.dst >> 24) == 13 || (t.src >> 24) == 13)) {
      serial(t, n);
      t.src += from == 2 ? 0 : n * 2, t.dst += to == 2 ? 0 : n * 2;
      n = 0;
    }
    for (; n; --n) {
      if (wide) put<uint32_t>(t.dst, get<uint32_t>(t.src)); else put<uint16_t>(t.dst, get<uint16_t>(t.src));
      t.src += from == 1 ? uint32_t(-step) : from == 2 ? 0 : uint32_t(step);
      t.dst += to == 1 ? uint32_t(-step) : to == 2 ? 0 : uint32_t(step);
    }
    if (to == 3) t.dst = first;
    if (control & 0x4000) s.iflag |= uint16_t(0x100 << i), brk = 0;
    if (!(control & 0x200) || (control >> 12 & 3) == 0) {
      t.control &= 0x7FFF;
      store<uint16_t>(s.io + 0xB0 + i * 12 + 10, t.control);
    }
  }
  void events() {
    // (Only what was due by now: a timer that runs over at every step has the sound fed at every step, which takes longer
    // than the step, and it would never be done.)
    const uint64_t now = s.clock;
    while (event <= now && !s.lost) {
      if (s.lineAt <= event) {
        const uint16_t status = load<uint16_t>(s.io + 4);
        if (!s.hblank) {
          s.hblank = true, s.lineAt += 226;
          if (status & 0x10) s.iflag |= 2;
          if (s.line < 160) for (int i = 0; i < 4; ++i) if ((s.dma[i].control & 0xB000) == 0xA000) transfer(i);
        } else {
          s.hblank = false, s.lineAt += 1006;
          if (++s.line == 228) s.line = 0, ++s.frame, keysFor();
          if (s.line == 160) {
            if (status & 8) s.iflag |= 1;
            for (int i = 0; i < 4; ++i) if ((s.dma[i].control & 0xB000) == 0x9000) transfer(i);
          }
          if (s.line == (status >> 8) && (status & 0x20)) s.iflag |= 4;
        }
      }
      for (int i = 0; i < 4; ++i) {
        Timer& t = s.timer[i];
        if (t.over > event) continue;
        t.since = t.over, t.count = t.reload;
        timerPlan(i), overflow(i);
      }
      event = s.lineAt;
      for (const Timer& t : s.timer) event = std::min(event, t.over);
    }
  }
  // Nobody sits in front of it: after a while Start and A are pressed now and then.
  void keysFor() {
    s.keys = 0x3FF;
    if (s.frame >= 1500 && !s.standing) {
      const uint32_t f = (s.frame - 1500) % 180;
      if (f < 6) s.keys &= uint16_t(~8);
      else if (f >= 90 && f < 96) s.keys &= uint16_t(~1);
      // (Where that leads nowhere: down, and to the right, as in a menu or where a name is asked for.)
      const uint32_t round = (s.frame - 1500) / 180;
      if (round >= 8 && f >= 45 && f < 51) s.keys &= uint16_t(round & 1 ? ~128 : ~16);
    }
  }
  void interrupts() {
    const uint16_t some = s.ie & s.iflag & 0x3FFF;
    if (!some) return;
    s.halted = false;
    if (!s.ime || s.noIrq) return;
    const uint32_t back = s.r[15] + 4, status = cpsr();
    switchTo(0x12);
    s.spsr = status, s.r[14] = back, s.noIrq = true, s.thumb = false;
    s.r[15] = 0x18, place(0x18);
    ++s.irqDepth;
    s.clock += 4;
    if (stack.size() > 200) stack.erase(stack.begin(), stack.begin() + 100);
    stack.push_back({back - 4, s.r[13], 0, stack.empty() ? -1 : stack.back().call, true});
  }

  uint32_t cpsr() const { return uint32_t(s.n) << 31 | uint32_t(s.z) << 30 | uint32_t(s.c) << 29 | uint32_t(s.v) << 28 | uint32_t(s.noIrq) << 7 | uint32_t(s.thumb) << 5 | s.mode; }
  void switchTo(uint8_t mode) {
    const int was = bankOf(s.mode), now = bankOf(mode);
    s.mode = mode & 31;
    if (was == now) return;
    s.banked[was][0] = s.r[13], s.banked[was][1] = s.r[14], s.banked[was][2] = s.spsr;
    s.r[13] = s.banked[now][0], s.r[14] = s.banked[now][1], s.spsr = s.banked[now][2];
    if (was == 1) std::memcpy(s.fast, s.r + 8, 20), std::memcpy(s.r + 8, s.slow, 20);
    if (now == 1) std::memcpy(s.slow, s.r + 8, 20), std::memcpy(s.r + 8, s.fast, 20);
  }
  void statusSet(uint32_t v, uint32_t mask) {
    if (mask & 0xFF000000) s.n = v >> 31, s.z = v >> 30 & 1, s.c = v >> 29 & 1, s.v = v >> 28 & 1;
    if ((mask & 0xFF) && (s.mode & 31) != 0x10) {
      s.noIrq = v >> 7 & 1;
      const uint8_t mode = uint8_t(v & 31);
      if (mode == 0x10 || mode == 0x1F || mode == 0x11 || mode == 0x12 || mode == 0x13 || mode == 0x17 || mode == 0x1B) switchTo(mode);
      brk = 0;
    }
  }

  // --- Going somewhere else ---

  void jump(uint32_t to, uint32_t next) {
    const uint32_t at = next;  // the instruction after this one
    to &= s.thumb ? ~1u : ~3u;
    s.r[15] = to;
    place(to);
    s.clock += uint64_t(codeCost) * 2;
    if ((s.r[14] & ~1u) == at && to != at) {
      call(to);
    } else {
      for (size_t i = stack.size(), n = 0; i-- > 0 && n < 4; ++n) {
        const Frame& f = stack[i];
        if (f.interrupt) break;
        if (f.ret != to || s.r[13] < f.sp) continue;
        for (size_t k = i; k < stack.size(); ++k) if (stack[k].call >= 0 && size_t(stack[k].call) < out->calls.size() && (stack[k].function & ~1u) == (out->calls[size_t(stack[k].call)].function & ~1u)) out->calls[size_t(stack[k].call)].back = true;
        stack.resize(i);
        break;
      }
      if (awaiting && to == awaited && s.r[13] >= awaitedSp) awaiting = false, stop = true, brk = 0;
    }
  }
  void call(uint32_t to) {
    uint32_t function = to | uint32_t(s.thumb);
    if (s.thumb) {
      const uint16_t first = (to & codeMask) <= codeLast ? load<uint16_t>(code + (to & codeMask)) : uint16_t(0);
      if ((first & 0xFF87) == 0x4700) function = s.r[first >> 3 & 15];
    }
    int index = stack.empty() ? -1 : stack.back().call;
    if (out->watching) {
      uint32_t& n = called[function];
      if (++n <= mostCalls) {
        GbaCall c;
        c.function = function, c.time = s.clock, c.parent = index, c.interrupt = s.irqDepth > 0;
        std::memcpy(c.r, s.r, sizeof c.r);
        index = int(out->calls.size());
        out->calls.push_back(c);
      }
    }
    if (stack.size() > 200) stack.erase(stack.begin(), stack.begin() + 100);
    stack.push_back({s.r[14] & ~1u, s.r[13], function, index, false});
    entered = function;
    if (s.clock >= stopAtCall) stop = true, brk = 0;
  }
  // A short way back with nothing changed since the last time: it waits for something to happen.
  void idle(uint32_t at) {
    uint32_t h = at * 0x9E3779B1u;
    for (int i = 0; i < 15; ++i) h = (h ^ s.r[i]) * 0x01000193u, h ^= h >> 15;
    if (!loose && idleAt == at && idlePrint == h) s.clock = std::max(s.clock, std::min(event, brk));
    idleAt = at, idlePrint = h, loose = false;
  }

  // --- What the console brings along ---

  uint32_t regionCost(uint32_t from, uint32_t to, bool wide) const { return uint32_t(wide ? seq32[from >> 24 & 15] + seq32[to >> 24 & 15] : seq16[from >> 24 & 15] + seq16[to >> 24 & 15]); }

  void service(int number, uint32_t next) {
    uint32_t* r = s.r;
    s.seen = 0xE3A02004;
    const uint64_t began = s.clock;
    uint64_t cost = 40;
    switch (number) {
      case 0x00: s.r[15] = 0x08000000, s.thumb = false, place(s.r[15]); break;
      case 0x01: {
        const uint32_t f = r[0];
        if (f & 1) std::memset(s.ewram, 0, sizeof s.ewram);
        if (f & 2) std::memset(s.iwram, 0, 0x7E00);
        if (f & 4) std::memset(s.pal, 0, sizeof s.pal);
        if (f & 8) std::memset(s.vram, 0, sizeof s.vram);
        if (f & 16) std::memset(s.oam, 0, sizeof s.oam);
        if (f & 64) { hear(); for (uint32_t a = 0x60; a < 0xA0; a += 2) if (a != 0x84 && a != 0x88) soundSet(a, 0, 0xFFFF); s.fifo[0] = s.fifo[1] = Fifo(); }
        cost = 100000;
        break;
      }
      case 0x02: case 0x03: s.halted = true, brk = 0; break;
      case 0x04: case 0x05: {
        if (number == 5) r[0] = r[1] = 1;
        const uint16_t mask = uint16_t(r[1]);
        const uint16_t had = load<uint16_t>(s.iwram + 0x7FF8);
        if (r[0]) store<uint16_t>(s.iwram + 0x7FF8, uint16_t(had & ~mask));
        s.waitMask = mask, s.ime = true;
        const uint32_t status = cpsr();
        switchTo(0x13);
        s.spsr = status, s.r[14] = next, s.noIrq = false, s.thumb = false;
        s.r[15] = 0x40, place(0x40);
        brk = 0;
        break;
      }
      case 0x06: case 0x07: {
        const int32_t a = int32_t(number == 6 ? r[0] : r[1]), b = int32_t(number == 6 ? r[1] : r[0]);
        if (b == 0) { r[1] = uint32_t(a), r[0] = a < 0 ? uint32_t(-1) : 1, r[3] = 1; }
        else { const int64_t q = int64_t(a) / b, m = int64_t(a) % b; r[0] = uint32_t(q), r[1] = uint32_t(m), r[3] = uint32_t(q < 0 ? -q : q); }
        cost = 120;
        break;
      }
      case 0x08: r[0] = uint32_t(std::sqrt(double(r[0]))), cost = 200; break;
      case 0x09: {
        const int32_t a = -(int32_t(int16_t(r[0])) * int16_t(r[0]) >> 14);
        int32_t b = ((0xA9 * a) >> 14) + 0x390;
        for (const int k : {0x91C, 0xFB6, 0x16AA, 0x2081, 0x3651, 0xA2F9}) b = ((b * a) >> 14) + k;
        r[0] = uint32_t((int32_t(int16_t(r[0])) * b) >> 16), cost = 150;
        break;
      }
      case 0x0A: r[0] = uint32_t(int32_t(std::atan2(double(int16_t(r[1])), double(int16_t(r[0]))) / 3.14159265358979 * 32768)) & 0xFFFF, cost = 250; break;
      case 0x0B: {
        uint32_t from = r[0], to = r[1], n = r[2] & 0x1FFFFF;
        const bool still = r[2] >> 24 & 1, wide = r[2] >> 26 & 1;
        if (from < 0x4000 && !still) break;
        cost = uint64_t(n) * (regionCost(from, to, wide) + 8) + 60;
        if (wide) {
          from &= ~3u, to &= ~3u;
          uint32_t v = still ? get<uint32_t>(from) : 0;
          for (; n; --n, to += 4) { if (!still) v = get<uint32_t>(from), from += 4; put<uint32_t>(to, v); }
        } else {
          from &= ~1u, to &= ~1u;
          uint16_t v = still ? get<uint16_t>(from) : uint16_t(0);
          for (; n; --n, to += 2) { if (!still) v = get<uint16_t>(from), from += 2; put<uint16_t>(to, v); }
        }
        break;
      }
      case 0x0C: {
        uint32_t from = r[0] & ~3u, to = r[1] & ~3u, n = ((r[2] & 0x1FFFFF) + 7) & ~7u;
        const bool still = r[2] >> 24 & 1;
        cost = uint64_t(n) * (regionCost(from, to, true) + 2) + 80;
        uint32_t v = still ? get<uint32_t>(from) : 0;
        for (; n; --n, to += 4) { if (!still) v = get<uint32_t>(from), from += 4; put<uint32_t>(to, v); }
        break;
      }
      case 0x0D: r[0] = 0xBAAE187F; break;
      case 0x10: {
        uint32_t from = r[0], to = r[1];
        const uint32_t info = r[2];
        uint32_t n = get<uint16_t>(info);
        const int in = get<uint8_t>(info + 2), wide = get<uint8_t>(info + 3);
        const uint32_t more = get<uint32_t>(info + 4);
        if (!in || in > 8 || !wide || wide > 32) break;
        uint32_t word = 0;
        int have = 0;
        for (; n; --n) {
          const uint32_t b = get<uint8_t>(from++);
          for (int i = 0; i < 8; i += in) {
            uint32_t v = b >> i & ((1u << in) - 1);
            if (v || (more >> 31)) v += more & 0x7FFFFFFF;
            word |= v << have, have += wide;
            if (have >= 32) put<uint32_t>(to, word), to += 4, word = 0, have = 0;
          }
        }
        cost = (s.clock - began) * 4;
        break;
      }
      case 0x11: case 0x12: {
        uint32_t from = r[0], to = r[1];
        uint32_t left = get<uint32_t>(from) >> 8;
        from += 4;
        std::vector<uint8_t> all;
        all.reserve(left);
        while (all.size() < left && !s.lost) {
          const uint8_t flags = get<uint8_t>(from++);
          for (int b = 7; b >= 0 && all.size() < left; --b) {
            if (!(flags >> b & 1)) { all.push_back(get<uint8_t>(from++)); continue; }
            const int h = get<uint8_t>(from++), l = get<uint8_t>(from++);
            const size_t back = size_t((h & 15) << 8 | l) + 1;
            for (int n = (h >> 4) + 3; n && all.size() < left; --n) all.push_back(back <= all.size() ? all[all.size() - back] : 0);
          }
        }
        write(to, all);
        cost = all.size() * 16 + 100;
        break;
      }
      case 0x13: {
        uint32_t from = r[0], to = r[1];
        const uint32_t head = get<uint32_t>(from);
        const int bits = head & 15;
        uint32_t left = head >> 8;
        from += 4;
        const uint32_t tree = from + 1;
        from += uint32_t(get<uint8_t>(from) + 1) * 2;
        std::vector<uint8_t> all;
        all.reserve(left);
        int have = 0;
        uint32_t made = 0;
        uint32_t node = tree;
        uint8_t is = get<uint8_t>(node);
        // (Pieces of 4 or 8 bits; and a damaged tree may never come to an end.)
        uint64_t words = bits == 4 || bits == 8 ? uint64_t(left) * 8 + 1024 : 0;
        while (all.size() < left && !s.lost && words-- > 0) {
          const uint32_t word = get<uint32_t>(from);
          from += 4;
          if ((from >> 24) >= 14) break;
          for (int b = 31; b >= 0 && all.size() < left; --b) {
            const int right = word >> b & 1;
            const uint32_t next = (node & ~1u) + uint32_t(is & 63) * 2 + 2 + uint32_t(right);
            const bool leaf = is & (right ? 0x40 : 0x80);
            const uint8_t v = get<uint8_t>(next);
            if (!leaf) { node = next, is = v; continue; }
            made |= uint32_t(v & ((1 << bits) - 1)) << have, have += bits;
            if (have >= 8) all.push_back(uint8_t(made)), made >>= 8, have -= 8;
            node = tree, is = get<uint8_t>(tree);
          }
        }
        write(to, all);
        cost = all.size() * 60 + 100;
        break;
      }
      case 0x14: case 0x15: {
        uint32_t from = r[0], to = r[1];
        const uint32_t left = get<uint32_t>(from) >> 8;
        from += 4;
        std::vector<uint8_t> all;
        all.reserve(left);
        while (all.size() < left && (from >> 24) < 14) {
          const uint8_t f = get<uint8_t>(from++);
          if (f & 0x80) { const uint8_t v = get<uint8_t>(from++); for (int n = (f & 127) + 3; n && all.size() < left; --n) all.push_back(v); }
          else for (int n = (f & 127) + 1; n && all.size() < left; --n) all.push_back(get<uint8_t>(from++));
        }
        write(to, all);
        cost = all.size() * 12 + 100;
        break;
      }
      case 0x16: case 0x17: case 0x18: {
        uint32_t from = r[0], to = r[1];
        const uint32_t left = get<uint32_t>(from) >> 8;
        from += 4;
        std::vector<uint8_t> all(left);
        if (number == 0x18) { uint16_t v = 0; for (uint32_t i = 0; i + 1 < left; i += 2) v = uint16_t(v + get<uint16_t>(from + i)), store<uint16_t>(all.data() + i, v); }
        else { uint8_t v = 0; for (uint32_t i = 0; i < left; ++i) v = uint8_t(v + get<uint8_t>(from + i)), all[i] = v; }
        write(to, all);
        cost = all.size() * 8 + 100;
        break;
      }
      case 0x1F: r[0] = uint32_t(get<uint32_t>(r[0] + 4) / std::pow(2.0, (180 - double(r[1]) - double(r[2]) / 256) / 12)); break;
      default: break;
    }
    if (number != 4 && number != 5) s.clock = began + cost;
  }
  void write(uint32_t to, const std::vector<uint8_t>& all) {
    size_t i = 0;
    if (to & 1) { for (const uint8_t b : all) put<uint8_t>(to++, b); return; }
    for (; i + 2 <= all.size(); i += 2) put<uint16_t>(to + uint32_t(i), load<uint16_t>(all.data() + i));
    if (i < all.size()) put<uint16_t>(to + uint32_t(i), all[i]);
  }

  // The places of the console's own program where something is done in here: 0x40 waiting for an interrupt, 0x48 and 0x50
  // (for long and short instructions) what goes on when the game stands still.
  void host(uint32_t at) {
    if (at == 0x40) {
      const uint16_t flags = load<uint16_t>(s.iwram + 0x7FF8);
      if (flags & s.waitMask) {
        store<uint16_t>(s.iwram + 0x7FF8, uint16_t(flags & ~s.waitMask));
        const uint32_t to = s.r[14], status = s.spsr;
        statusSet(status, 0xFF0000FF), s.thumb = status >> 5 & 1;
        s.r[15] = to, place(to);
        s.clock += 30;
        return;
      }
      s.r[15] = at, s.halted = true, brk = 0;
      return;
    }
    if (at == 0x48 || at == 0x50) {
      s.r[15] = at;
      if (s.tick == 2 && s.tickFrame != s.frame) {  // (a number that is kept as it was)
        uint8_t* at = (s.tickGiven[0] >> 24) == 3 ? s.iwram + (s.tickGiven[0] & 0x7FFE) : s.ewram + (s.tickGiven[0] & 0x3FFFE);
        store<uint16_t>(at, uint16_t(s.tickGiven[1])), s.tickFrame = s.frame;
      }
      if (s.tick < 3 || s.tickFrame == s.frame) { s.halted = true, brk = 0; return; }
      s.tickFrame = s.frame;
      std::memcpy(s.r, s.tickGiven, 16);
      s.r[13] = s.tickStack;
      s.thumb = s.tick & 1;
      s.r[14] = s.thumb ? 0x51 : 0x48;
      s.r[15] = s.tick & ~1u, place(s.r[15]);
      return;
    }
    s.lost = true, brk = 0;
  }

  // --- The processor ---

  void add(uint32_t a, uint32_t b, uint32_t r) { s.n = r >> 31, s.z = !r, s.c = r < a, s.v = (~(a ^ b) & (a ^ r)) >> 31; }
  void sub(uint32_t a, uint32_t b, uint32_t r) { s.n = r >> 31, s.z = !r, s.c = a >= b, s.v = ((a ^ b) & (a ^ r)) >> 31; }
  uint32_t adc(uint32_t a, uint32_t b, bool set) {
    const uint64_t w = uint64_t(a) + b + s.c;
    const uint32_t r = uint32_t(w);
    if (set) s.n = r >> 31, s.z = !r, s.c = w >> 32, s.v = (~(a ^ b) & (a ^ r)) >> 31;
    return r;
  }
  uint32_t sbc(uint32_t a, uint32_t b, bool set) {
    const uint32_t r = a - b - !s.c;
    if (set) { const bool c = uint64_t(a) >= uint64_t(b) + !s.c; s.n = r >> 31, s.z = !r, s.v = ((a ^ b) & (a ^ r)) >> 31, s.c = c; }
    return r;
  }
  void nz(uint32_t r) { s.n = r >> 31, s.z = !r; }
  bool holds(int cond) const {
    switch (cond) {
      case 0: return s.z; case 1: return !s.z; case 2: return s.c; case 3: return !s.c; case 4: return s.n; case 5: return !s.n; case 6: return s.v; case 7: return !s.v;
      case 8: return s.c && !s.z; case 9: return !s.c || s.z; case 10: return s.n == s.v; case 11: return s.n != s.v; case 12: return !s.z && s.n == s.v; case 13: return s.z || s.n != s.v;
      case 14: return true; default: return false;
    }
  }
  static int mulCost(uint32_t v) { v ^= uint32_t(int32_t(v) >> 31); return v >> 8 == 0 ? 1 : v >> 16 == 0 ? 2 : v >> 24 == 0 ? 3 : 4; }
  uint32_t word(uint32_t a) { return ror(get<uint32_t>(a), int(a & 3) * 8); }
  uint32_t half(uint32_t a) { return ror(get<uint16_t>(a), int(a & 1) * 8); }

  void step() { s.thumb ? shortStep() : longStep(); }
  // The program went on past the end of the cartridge.
  void ranOut() { s.lost = true, code = bios, codeMask = 0x3FF, codeLast = ~0u, brk = 0; }

  void shortStep() {
    uint32_t* r = s.r;
    const uint32_t at = r[15];
    if ((at & codeMask) > codeLast) { ranOut(); return; }
    if (used && at >> 27) used[(at & codeMask) >> 8] = used[((at & codeMask) + 3) >> 8] = 1;
    const uint32_t op = load<uint16_t>(code + (at & codeMask));
    r[15] = at + 2;
    s.clock += uint64_t(codeCost);
    switch (op >> 11) {
      case 0: case 1: case 2: {
        const int n = op >> 6 & 31, d = op & 7;
        const uint32_t v = r[op >> 3 & 7];
        uint32_t x;
        if (op >> 11 == 0) { if (n) s.c = v >> (32 - n) & 1; x = v << n; }
        else if (op >> 11 == 1) { s.c = n ? v >> (n - 1) & 1 : v >> 31; x = n ? v >> n : 0; }
        else { s.c = n ? v >> (n - 1) & 1 : v >> 31; x = uint32_t(int32_t(v) >> (n ? n : 31)); }
        nz(r[d] = x);
        return;
      }
      case 3: {
        const uint32_t a = r[op >> 3 & 7], b = op & 0x400 ? op >> 6 & 7 : r[op >> 6 & 7], x = op & 0x200 ? a - b : a + b;
        op & 0x200 ? sub(a, b, x) : add(a, b, x);
        r[op & 7] = x;
        return;
      }
      case 4: nz(r[op >> 8 & 7] = op & 255); return;
      case 5: { const uint32_t a = r[op >> 8 & 7], b = op & 255; sub(a, b, a - b); return; }
      case 6: { uint32_t& d = r[op >> 8 & 7]; const uint32_t a = d, b = op & 255; d = a + b, add(a, b, d); return; }
      case 7: { uint32_t& d = r[op >> 8 & 7]; const uint32_t a = d, b = op & 255; d = a - b, sub(a, b, d); return; }
      case 8: {
        if (!(op & 0x400)) { alu(op); return; }
        const int d = (op & 7) | (op >> 4 & 8), m = op >> 3 & 15;
        const uint32_t v = m == 15 ? at + 4 : r[m];
        switch (op >> 8 & 3) {
          case 0: if (d == 15) jump(at + 4 + v, at + 2); else r[d] += v; return;
          case 1: { const uint32_t a = d == 15 ? at + 4 : r[d]; sub(a, v, a - v); return; }
          case 2: if (d == 15) jump(v, at + 2); else r[d] = v; return;
          default: {
            s.thumb = v & 1;
            jump(v, at + 2);
            return;
          }
        }
      }
      case 9: r[op >> 8 & 7] = get<uint32_t>(((at + 4) & ~3u) + (op & 255) * 4), ++s.clock; return;
      case 10: case 11: {
        const uint32_t a = r[op >> 3 & 7] + r[op >> 6 & 7];
        uint32_t& d = r[op & 7];
        switch (op >> 9 & 7) {
          case 0: put<uint32_t>(a, d); return;
          case 1: put<uint16_t>(a, uint16_t(d)); return;
          case 2: put<uint8_t>(a, uint8_t(d)); return;
          case 3: d = uint32_t(int32_t(int8_t(get<uint8_t>(a)))), ++s.clock; return;
          case 4: d = word(a), ++s.clock; return;
          case 5: d = half(a), ++s.clock; return;
          case 6: d = get<uint8_t>(a), ++s.clock; return;
          default: d = a & 1 ? uint32_t(int32_t(int8_t(get<uint8_t>(a)))) : uint32_t(int32_t(int16_t(get<uint16_t>(a)))), ++s.clock; return;
        }
      }
      case 12: put<uint32_t>(r[op >> 3 & 7] + (op >> 6 & 31) * 4, r[op & 7]); return;
      case 13: r[op & 7] = word(r[op >> 3 & 7] + (op >> 6 & 31) * 4), ++s.clock; return;
      case 14: put<uint8_t>(r[op >> 3 & 7] + (op >> 6 & 31), uint8_t(r[op & 7])); return;
      case 15: r[op & 7] = get<uint8_t>(r[op >> 3 & 7] + (op >> 6 & 31)), ++s.clock; return;
      case 16: put<uint16_t>(r[op >> 3 & 7] + (op >> 6 & 31) * 2, uint16_t(r[op & 7])); return;
      case 17: r[op & 7] = half(r[op >> 3 & 7] + (op >> 6 & 31) * 2), ++s.clock; return;
      case 18: put<uint32_t>(r[13] + (op & 255) * 4, r[op >> 8 & 7]); return;
      case 19: r[op >> 8 & 7] = word(r[13] + (op & 255) * 4), ++s.clock; return;
      case 20: r[op >> 8 & 7] = ((at + 4) & ~3u) + (op & 255) * 4; return;
      case 21: r[op >> 8 & 7] = r[13] + (op & 255) * 4; return;
      case 22: case 23: {
        if ((op & 0xFF00) == 0xB000) { r[13] += op & 0x80 ? uint32_t(0) - (op & 127) * 4 : (op & 127) * 4; return; }
        if ((op & 0xF600) == 0xB400) {
          const int n = __builtin_popcount(op & 0x1FF);
          if (!(op & 0x800)) {
            uint32_t a = r[13] -= uint32_t(n) * 4;
            for (int i = 0; i < 8; ++i) if (op >> i & 1) put<uint32_t>(a, r[i]), a += 4;
            if (op & 0x100) put<uint32_t>(a, r[14]);
            return;
          }
          uint32_t a = r[13];
          for (int i = 0; i < 8; ++i) if (op >> i & 1) r[i] = get<uint32_t>(a), a += 4;
          ++s.clock;
          if (op & 0x100) {
            const uint32_t to = get<uint32_t>(a);
            r[13] = a + 4;
            jump(to, at + 2);
            return;
          }
          r[13] = a;
          return;
        }
        s.lost = true, brk = 0;
        return;
      }
      case 24: {
        uint32_t a = r[op >> 8 & 7];
        for (int i = 0; i < 8; ++i) if (op >> i & 1) put<uint32_t>(a, r[i]), a += 4;
        r[op >> 8 & 7] = a;
        return;
      }
      case 25: {
        const int b = op >> 8 & 7;
        uint32_t a = r[b];
        for (int i = 0; i < 8; ++i) if (op >> i & 1) r[i] = get<uint32_t>(a), a += 4;
        if (!(op >> b & 1)) r[b] = a;
        ++s.clock;
        return;
      }
      case 26: case 27: {
        const int cond = op >> 8 & 15;
        if (cond == 15) { if (at < 0x400) host(at); else service(op & 255, at + 2); return; }
        if (!holds(cond)) return;
        const uint32_t to = at + 4 + uint32_t(int32_t(int8_t(op)) * 2);
        r[15] = to, s.clock += uint64_t(codeCost) * 2;
        if (to <= at && at - to < 24) idle(at);
        if (cond == 14) s.lost = true, brk = 0;
        return;
      }
      case 28: {
        const uint32_t to = at + 4 + uint32_t(int32_t(op << 21) >> 20);
        r[15] = to, s.clock += uint64_t(codeCost) * 2;
        if (to <= at && at - to < 24) idle(at);
        return;
      }
      case 30: r[14] = at + 4 + uint32_t(int32_t(op << 21) >> 9); return;
      case 31: {
        const uint32_t to = r[14] + (op & 0x7FF) * 2;
        r[14] = (at + 2) | 1;
        jump(to, at + 2);
        return;
      }
      default: s.lost = true, brk = 0; return;
    }
  }
  void alu(uint32_t op) {
    uint32_t& d = s.r[op & 7];
    const uint32_t m = s.r[op >> 3 & 7];
    switch (op >> 6 & 15) {
      case 0: nz(d &= m); return;
      case 1: nz(d ^= m); return;
      case 2: { const int n = m & 255; if (n) s.c = n <= 32 ? n == 32 ? d & 1 : d >> (32 - n) & 1 : 0, d = n < 32 ? d << n : 0; nz(d), ++s.clock; return; }
      case 3: { const int n = m & 255; if (n) s.c = n <= 32 ? d >> (n - 1) & 1 : 0, d = n < 32 ? d >> n : 0; nz(d), ++s.clock; return; }
      case 4: { const int n = std::min<int>(m & 255, 32); if (n) s.c = uint32_t(int32_t(d) >> std::min(n - 1, 31)) & 1, d = uint32_t(int32_t(d) >> std::min(n, 31)); nz(d), ++s.clock; return; }
      case 5: d = adc(d, m, true); return;
      case 6: d = sbc(d, m, true); return;
      case 7: { const int n = m & 255; if (n) d = ror(d, n), s.c = d >> 31; nz(d), ++s.clock; return; }
      case 8: nz(d & m); return;
      case 9: d = uint32_t(0) - m, sub(0, m, d); return;
      case 10: sub(d, m, d - m); return;
      case 11: add(d, m, d + m); return;
      case 12: nz(d |= m); return;
      case 13: s.clock += uint64_t(mulCost(d)), nz(d *= m); return;
      case 14: nz(d &= ~m); return;
      default: nz(d = ~m); return;
    }
  }

  uint32_t shifted(uint32_t op, uint32_t at, bool& carry) {
    uint32_t v = s.r[op & 15];
    int n;
    if (op & 16) {
      if ((op & 15) == 15) v = at + 12;
      n = s.r[op >> 8 & 15] & 255, ++s.clock;
      if (!n) return v;
      switch (op >> 5 & 3) {
        case 0: carry = n <= 32 ? n == 32 ? v & 1 : v >> (32 - n) & 1 : 0; return n < 32 ? v << n : 0;
        case 1: carry = n <= 32 ? v >> (n - 1) & 1 : 0; return n < 32 ? v >> n : 0;
        case 2: n = std::min(n, 32), carry = uint32_t(int32_t(v) >> std::min(n - 1, 31)) & 1; return uint32_t(int32_t(v) >> std::min(n, 31));
        default: v = ror(v, n), carry = v >> 31; return v;
      }
    }
    if ((op & 15) == 15) v = at + 8;
    n = op >> 7 & 31;
    switch (op >> 5 & 3) {
      case 0: if (n) carry = v >> (32 - n) & 1; return v << n;
      case 1: carry = n ? v >> (n - 1) & 1 : v >> 31; return n ? v >> n : 0;
      case 2: carry = n ? v >> (n - 1) & 1 : v >> 31; return uint32_t(int32_t(v) >> (n ? n : 31));
      default: if (n) { v = ror(v, n), carry = v >> 31; return v; } { const bool c = v & 1; v = v >> 1 | uint32_t(s.c) << 31, carry = c; return v; }
    }
  }

  void longStep() {
    uint32_t* r = s.r;
    const uint32_t at = r[15];
    if ((at & codeMask) > codeLast) { ranOut(); return; }
    if (used && at >> 27) used[(at & codeMask) >> 8] = used[((at & codeMask) + 3) >> 8] = 1;
    const uint32_t op = load<uint32_t>(code + (at & codeMask));
    r[15] = at + 4;
    s.clock += uint64_t(codeCost);
    if (op >> 28 != 14 && !holds(op >> 28)) return;
    const int rd = op >> 12 & 15, rn = op >> 16 & 15;
    auto reg = [&](int i) { return i == 15 ? at + 8 : r[i]; };
    switch (op >> 25 & 7) {
      case 0: {
        if ((op & 0x0FFFFFF0) == 0x012FFF10) { const uint32_t to = reg(op & 15); s.thumb = to & 1; jump(to, at + 4); return; }
        if ((op & 0x90) == 0x90) {
          if ((op & 0x60) == 0) {
            if ((op & 0x0FC00000) == 0) {
              const uint32_t v = r[op & 15] * r[op >> 8 & 15] + (op & 0x200000 ? r[rd] : 0);
              s.clock += uint64_t(mulCost(r[op >> 8 & 15]));
              r[rn] = v;
              if (op & 0x100000) nz(v);
              return;
            }
            if ((op & 0x0F800000) == 0x00800000) {
              uint64_t v = op & 0x400000 ? uint64_t(int64_t(int32_t(r[op & 15])) * int32_t(r[op >> 8 & 15])) : uint64_t(r[op & 15]) * r[op >> 8 & 15];
              if (op & 0x200000) v += uint64_t(r[rn]) << 32 | r[rd];
              s.clock += uint64_t(mulCost(r[op >> 8 & 15])) + 1;
              r[rd] = uint32_t(v), r[rn] = uint32_t(v >> 32);
              if (op & 0x100000) s.n = v >> 63, s.z = !v;
              return;
            }
            if ((op & 0x0FB00000) == 0x01000000) {
              const uint32_t a = r[rn], v = r[op & 15];
              if (op & 0x400000) { const uint32_t was = get<uint8_t>(a); put<uint8_t>(a, uint8_t(v)), r[rd] = was; }
              else { const uint32_t was = word(a); put<uint32_t>(a, v), r[rd] = was; }
              return;
            }
            s.lost = true, brk = 0;
            return;
          }
          // Halves and signed bytes.
          const uint32_t off = op & 0x400000 ? (op >> 4 & 0xF0) | (op & 15) : r[op & 15], base = reg(rn);
          const bool up = op & 0x800000, pre = op & 0x1000000, back = !pre || (op & 0x200000);
          const uint32_t moved = up ? base + off : base - off, a = pre ? moved : base;
          if (op & 0x100000) {
            uint32_t v;
            switch (op >> 5 & 3) {
              case 1: v = half(a); break;
              case 2: v = uint32_t(int32_t(int8_t(get<uint8_t>(a)))); break;
              default: v = a & 1 ? uint32_t(int32_t(int8_t(get<uint8_t>(a)))) : uint32_t(int32_t(int16_t(get<uint16_t>(a)))); break;
            }
            ++s.clock;
            if (back) r[rn] = moved;
            if (rd == 15) jump(v, at + 4); else r[rd] = v;
          } else {
            put<uint16_t>(a, uint16_t(rd == 15 ? at + 12 : r[rd]));
            if (back) r[rn] = moved;
          }
          return;
        }
        if ((op & 0x0FBF0FFF) == 0x010F0000) { r[rd] = op & 0x400000 ? s.spsr : cpsr(); return; }
        if ((op & 0x0FB0FFF0) == 0x0120F000) { moveStatus(op, r[op & 15]); return; }
        compute(op, at, false);
        return;
      }
      case 1:
        if ((op & 0x0FB0F000) == 0x0320F000) { moveStatus(op, ror(op & 255, (op >> 8 & 15) * 2)); return; }
        compute(op, at, true);
        return;
      case 2: case 3: {
        if ((op & 0x2000010) == 0x2000010) { if (at < 0x400) host(at); else s.lost = true, brk = 0; return; }
        bool carry = s.c;
        const uint32_t off = op & 0x2000000 ? shifted(op & ~16u, at, carry) : op & 0xFFF, base = reg(rn);
        const bool up = op & 0x800000, pre = op & 0x1000000, back = !pre || (op & 0x200000);
        const uint32_t moved = up ? base + off : base - off, a = pre ? moved : base;
        if (op & 0x100000) {
          const uint32_t v = op & 0x400000 ? get<uint8_t>(a) : word(a);
          ++s.clock;
          if (back) r[rn] = moved;
          if (rd == 15) jump(v, at + 4); else r[rd] = v;
        } else {
          const uint32_t v = rd == 15 ? at + 12 : r[rd];
          if (op & 0x400000) put<uint8_t>(a, uint8_t(v)); else put<uint32_t>(a, v);
          if (back) r[rn] = moved;
        }
        return;
      }
      case 4: {
        uint32_t list = op & 0xFFFF;
        const int n = list ? __builtin_popcount(list) : 16;
        const bool up = op & 0x800000, pre = op & 0x1000000, user = op & 0x400000, back = op & 0x200000, loads = op & 0x100000;
        const uint32_t base = r[rn], end = up ? base + uint32_t(n) * 4 : base - uint32_t(n) * 4;
        uint32_t a = up ? (pre ? base + 4 : base) : (pre ? end : end + 4);
        if (!list) list = 0x8000;
        // (The user's own registers, seen from within an interrupt.)
        const uint8_t mode = s.mode;
        const bool others = user && !(loads && (list & 0x8000)) && bankOf(mode);
        const uint32_t status = s.spsr;
        if (others) switchTo(0x1F);
        if (loads) {
          if (back && !others) r[rn] = end;
          uint32_t to = 0;
          for (int i = 0; i < 16; ++i) if (list >> i & 1) { const uint32_t v = get<uint32_t>(a); a += 4; if (i == 15) to = v; else r[i] = v; }
          ++s.clock;
          if (others) { switchTo(mode); if (back) r[rn] = end; }
          if (list & 0x8000) {
            if (user) { statusSet(status, 0xFF0000FF), s.thumb = status >> 5 & 1; leave(to); return; }
            jump(to, at + 4);
          }
        } else {
          bool first = true;
          for (int i = 0; i < 16; ++i) if (list >> i & 1) {
            put<uint32_t>(a, i == 15 ? at + 12 : i == rn && !first && back ? end : r[i]), a += 4;
            first = false;
          }
          if (others) switchTo(mode);
          if (back) r[rn] = end;
        }
        return;
      }
      case 5: {
        const uint32_t to = at + 8 + uint32_t(int32_t(op << 8) >> 6);
        if (op & 0x1000000) { r[14] = at + 4; jump(to, at + 4); return; }
        r[15] = to, s.clock += uint64_t(codeCost) * 2;
        if ((to ^ at) >> 24) place(to);
        if (to <= at && at - to < 40) idle(at);
        return;
      }
      case 7: if (op & 0x1000000) { service(op >> 16 & 255, at + 4); return; }
      [[fallthrough]];
      default: s.lost = true, brk = 0; return;
    }
  }
  void moveStatus(uint32_t op, uint32_t v) {
    uint32_t mask = 0;
    for (int i = 0; i < 4; ++i) if (op >> (16 + i) & 1) mask |= 0xFFu << (8 * i);
    if (op & 0x400000) s.spsr = (s.spsr & ~mask) | (v & mask);
    else statusSet(v, mask);
  }
  // Back from an interrupt (or a service).
  void leave(uint32_t to) {
    to &= s.thumb ? ~1u : ~3u;
    s.r[15] = to, place(to), s.clock += uint64_t(codeCost) * 2, brk = 0;
  }
  void compute(uint32_t op, uint32_t at, bool immediate) {
    uint32_t* r = s.r;
    bool carry = s.c;
    uint32_t b;
    if (immediate) { const int n = (op >> 8 & 15) * 2; b = ror(op & 255, n); if (n) carry = b >> 31; }
    else b = shifted(op, at, carry);
    const int rd = op >> 12 & 15, rn = op >> 16 & 15;
    const uint32_t a = rn == 15 ? at + (!immediate && (op & 16) ? 12 : 8) : r[rn];
    const bool set = op & 0x100000;
    uint32_t v = 0;
    bool logic = false, keep = true;
    switch (op >> 21 & 15) {
      case 0: v = a & b, logic = true; break;
      case 1: v = a ^ b, logic = true; break;
      case 2: v = a - b; if (set) sub(a, b, v); break;
      case 3: v = b - a; if (set) sub(b, a, v); break;
      case 4: v = a + b; if (set) add(a, b, v); break;
      case 5: v = adc(a, b, set); break;
      case 6: v = sbc(a, b, set); break;
      case 7: v = sbc(b, a, set); break;
      case 8: v = a & b, logic = true, keep = false; break;
      case 9: v = a ^ b, logic = true, keep = false; break;
      case 10: sub(a, b, a - b), keep = false; break;
      case 11: add(a, b, a + b), keep = false; break;
      case 12: v = a | b, logic = true; break;
      case 13: v = b, logic = true; break;
      case 14: v = a & ~b, logic = true; break;
      default: v = ~b, logic = true; break;
    }
    if (logic && set) nz(v), s.c = carry;
    if (!keep) return;
    if (rd != 15) { r[rd] = v; return; }
    if (set) {
      const uint32_t status = s.spsr;
      const bool interrupt = at == 0x2C;
      statusSet(status, 0xFF0000FF), s.thumb = status >> 5 & 1;
      leave(v);
      if (interrupt) {
        s.seen = 0xE25EF004;
        s.irqDepth = std::max(0, s.irqDepth - 1);
        while (!stack.empty()) { const bool it = stack.back().interrupt; stack.pop_back(); if (it) break; }
      }
      return;
    }
    jump(v, at + 4);
  }

  // --- Sound ---

  void soundSet(uint32_t a, uint16_t v, uint16_t mask) {
    const uint16_t was = load<uint16_t>(s.io + a);
    uint16_t now = uint16_t((was & ~mask) | (v & mask));
    if (a >= 0x90) {  // (the wave's two halves: the one not playing is written)
      const uint32_t at = a + (s.io[0x70] & 0x40 ? 0 : 0x10);
      store<uint16_t>(wave() + (at - 0x90), uint16_t((load<uint16_t>(wave() + (at - 0x90)) & ~mask) | (v & mask)));
      return;
    }
    if (a == 0x82) {
      if (mask & 0xFF00) { if (v & 0x0800) s.fifo[0].count = 0, s.fifo[0].head = 0; if (v & 0x8000) s.fifo[1].count = 0, s.fifo[1].head = 0; }
      now &= 0x770F;
    }
    store<uint16_t>(s.io + a, now);
    auto start = [&](int i) {
      Voice& c = s.voice[i];
      const uint16_t tone = i == 0 ? load<uint16_t>(s.io + 0x62) : i == 1 ? load<uint16_t>(s.io + 0x68) : i == 3 ? load<uint16_t>(s.io + 0x78) : 0;
      c.on = i == 2 ? (s.io[0x70] & 0x80) != 0 : (tone >> 11) != 0;
      c.length = i == 2 ? uint16_t(256 - s.io[0x72]) : uint16_t(64 - (tone & 63));
      c.level = uint8_t(tone >> 12), c.envelope = uint8_t(tone >> 8 & 7), c.phase = 0, c.noise = 0x7FFF;
      if (i == 0) c.sweep = load<uint16_t>(s.io + 0x64) & 0x7FF, c.sweepStep = uint8_t(s.io[0x60] >> 4 & 7);
    };
    switch (a) {
      case 0x62: if (!(now >> 11)) s.voice[0].on = false; break;
      case 0x68: if (!(now >> 11)) s.voice[1].on = false; break;
      case 0x78: if (!(now >> 11)) s.voice[3].on = false; break;
      case 0x70: if (!(now & 0x80)) s.voice[2].on = false; break;
      case 0x64: if (v & mask & 0x8000) start(0); break;
      case 0x6C: if (v & mask & 0x8000) start(1); break;
      case 0x74: if (v & mask & 0x8000) start(2); break;
      case 0x7C: if (v & mask & 0x8000) start(3); break;
      case 0x84: if (!(now & 0x80)) for (Voice& c : s.voice) c.on = false; break;
    }
  }
  uint8_t* wave() { return s.io + 0x3C0; }  // (an unused corner holds both halves)

  // The steps of lengths, sweeps and envelopes: 512 in a second.
  void sequence() {
    const int n = s.sequencer = (s.sequencer + 1) & 7;
    if (!(n & 1)) {
      static const uint32_t control[4] = {0x64, 0x6C, 0x74, 0x7C};
      for (int i = 0; i < 4; ++i) {
        Voice& c = s.voice[i];
        if (c.on && (load<uint16_t>(s.io + control[i]) & 0x4000) && c.length && --c.length == 0) c.on = false;
      }
    }
    if (n == 2 || n == 6) {
      Voice& c = s.voice[0];
      const int every = s.io[0x60] >> 4 & 7, shift = s.io[0x60] & 7;
      if (c.on && every && c.sweepStep && --c.sweepStep == 0) {
        c.sweepStep = uint8_t(every);
        const int by = c.sweep >> shift, to = s.io[0x60] & 8 ? c.sweep - by : c.sweep + by;
        if (to > 2047) c.on = false;
        else if (shift && to >= 0) c.sweep = uint16_t(to), store<uint16_t>(s.io + 0x64, uint16_t((load<uint16_t>(s.io + 0x64) & ~0x7FF) | to));
      }
    }
    if (n == 7) {
      static const uint32_t tone[4] = {0x62, 0x68, 0, 0x78};
      for (const int i : {0, 1, 3}) {
        Voice& c = s.voice[i];
        const uint16_t t = load<uint16_t>(s.io + tone[i]);
        if (!c.on || !(t >> 8 & 7) || !c.envelope || --c.envelope) continue;
        c.envelope = uint8_t(t >> 8 & 7);
        if (t & 0x800) { if (c.level < 15) ++c.level; } else if (c.level) --c.level;
      }
    }
  }
  int voiceNow(int i) {
    Voice& c = s.voice[i];
    if (!c.on) return 0;
    if (i < 2) {
      static const uint8_t duty[4] = {1, 3, 15, 0xFC & 0xFF};
      const uint16_t f = load<uint16_t>(s.io + (i ? 0x6C : 0x64)) & 0x7FF;
      // (An eighth of a turn lasts (2048 - f) * 16 clocks; a sample is the average over its 512.)
      const uint32_t eighth = uint32_t(2048 - f) * 16;
      const uint8_t shape = duty[load<uint16_t>(s.io + (i ? 0x68 : 0x62)) >> 6 & 3];
      int sum = 0;
      for (int k = 0; k < 8; ++k) c.phase = (c.phase + 64) % (eighth * 8), sum += shape >> (c.phase / eighth) & 1;
      return (sum * 2 - 8) * c.level / 4;
    }
    if (i == 2) {
      const uint16_t f = load<uint16_t>(s.io + 0x74) & 0x7FF, volume = load<uint16_t>(s.io + 0x72);
      const uint32_t step = uint32_t(2048 - f) * 8;
      const bool both = s.io[0x70] & 0x20, second = s.io[0x70] & 0x40;
      const uint32_t n = both ? 64 : 32;
      int sum = 0;
      for (int k = 0; k < 4; ++k) {
        c.phase = (c.phase + 128) % (step * n);
        const uint32_t at = (c.phase / step + (second ? 32 : 0)) & 63;
        const int v = wave()[at >> 1] >> (at & 1 ? 0 : 4) & 15;
        sum += v * 2 - 15;
      }
      const int loud = volume & 0x8000 ? 3 : (volume >> 13 & 3) == 0 ? 0 : 4 >> ((volume >> 13 & 3) - 1);
      return sum * loud / 8;
    }
    const uint16_t control = load<uint16_t>(s.io + 0x7C);
    const int shift = control >> 4 & 15, ratio = control & 7;
    const uint32_t step = (ratio ? uint32_t(ratio) * 64 : 32) << shift;  // clocks
    int sum = 0, n = 0;
    c.phase += 512;
    do {
      if (c.phase >= step) {
        c.phase -= step;
        const uint32_t bit = (c.noise ^ c.noise >> 1) & 1;
        c.noise = c.noise >> 1 | bit << 14;
        if (control & 8) c.noise = (c.noise & ~0x40u) | bit << 6;
      }
      sum += c.noise & 1 ? -1 : 1, ++n;
    } while (c.phase >= step && n < 64);
    return sum * 2 * c.level / n;
  }
  // Everything up to now is heard.
  void hear() {
    while (s.step512 <= s.clock) {
      mixTo(s.step512), sequence(), s.step512 += 32768;
    }
    mixTo(s.clock);
  }
  void mixTo(uint64_t until) {
    if (!out->listen) { s.heardTo = until & ~uint64_t(511); return; }
    const uint16_t low = load<uint16_t>(s.io + 0x80), high = load<uint16_t>(s.io + 0x82);
    const bool on = s.io[0x84] & 0x80;
    while (s.heardTo + 512 <= until) {
      s.heardTo += 512;
      int left = 0, right = 0;
      if (on) {
        static const int part[4] = {1, 2, 4, 4};
        for (int i = 0; i < 4; ++i) {
          if (!s.voice[i].on) continue;
          const int v = voiceNow(i) * part[high & 3];
          if (low >> (12 + i) & 1) left += v * ((low >> 4 & 7) + 1) / 8;
          if (low >> (8 + i) & 1) right += v * ((low & 7) + 1) / 8;
        }
        const int a = s.fifo[0].now * (high & 4 ? 4 : 2), b = s.fifo[1].now * (high & 8 ? 4 : 2);
        if (high & 0x200) left += a;
        if (high & 0x100) right += a;
        if (high & 0x2000) left += b;
        if (high & 0x1000) right += b;
      }
      out->out.push_back(int16_t(std::clamp(left, -512, 511) * 60)), out->out.push_back(int16_t(std::clamp(right, -512, 511) * 60));
    }
  }

  // --- Running ---

  void go(uint64_t until) {
    stop = false;
    event = s.lineAt;
    for (const Timer& t : s.timer) event = std::min(event, t.over);
    place(s.r[15]);
    while (!stop && s.clock < until && !s.lost) {
      brk = std::min(event, until);
      if (s.halted) s.clock = std::max(s.clock, brk);
      else while (s.clock < brk) step();
      if (stop) break;
      events();
      interrupts();
    }
    hear();
  }

  bool open(std::shared_ptr<const std::vector<uint8_t>> data) {
    file = std::move(data);
    if (!file || !gbaCartridge(file->data(), file->size())) return false;
    rom = file->data(), size = uint32_t(std::min<size_t>(file->size(), 32 << 20));
    const std::pair<const char*, int> kinds[] = {{"FLASH1M_V", 3}, {"FLASH512_V", 2}, {"FLASH_V", 2}, {"EEPROM_V", 4}, {"SRAM_V", 1}, {"SRAM_F_V", 1}};
    for (uint32_t i = 0; i + 12 < size && !saving; i += 4) {
      if (rom[i] != 'F' && rom[i] != 'E' && rom[i] != 'S') continue;
      for (const auto& [name, kind] : kinds) if (!std::memcmp(rom + i, name, std::strlen(name))) saving = kind;
    }
    // Serving an interrupt: the registers are put away, the game's own function is called, and back.
    static const uint32_t serve[6] = {0xE92D500F, 0xE3A00301, 0xE28FE000, 0xE510F004, 0xE8BD500F, 0xE25EF004};
    std::memcpy(bios + 0x18, serve, sizeof serve);
    store<uint32_t>(bios + 0x40, 0xE7F000F0), store<uint32_t>(bios + 0x48, 0xE7F000F0), store<uint16_t>(bios + 0x50, 0xDFFF);
    return good = true;
  }
};

bool gbaCartridge(const uint8_t* head, size_t size) {
  if (size < 0x4000 || head[0xB2] != 0x96 || head[3] != 0xEA) return false;
  return head[4] == 0x24 && head[5] == 0xFF && head[6] == 0xAE && head[7] == 0x51;  // (the picture every cartridge carries)
}

GbaMachine::GbaMachine(std::shared_ptr<const std::vector<uint8_t>> rom) : in_(std::make_unique<Inside>()) {
  in_->out = this;
  in_->source.resize(0x1200), in_->touched.resize(0x48000);
  if (in_->open(std::move(rom))) power();
}
GbaMachine::~GbaMachine() = default;
void GbaMachine::used(uint8_t* pages) {
  in_->used = pages;
  if (!pages) return;
  // Its head, and the word that says how it saves.
  pages[0] = 1;
  for (uint32_t i = 0; in_->good && i + 12 < in_->size; i += 4) {
    for (const char* name : {"FLASH1M_V", "FLASH512_V", "FLASH_V", "EEPROM_V", "SRAM_V", "SRAM_F_V"}) if (in_->rom[i] == uint8_t(name[0]) && !std::memcmp(in_->rom + i, name, std::strlen(name))) pages[i >> 8] = pages[(i + 12) >> 8] = 1;
  }
}
bool GbaMachine::ok() const { return in_->good; }
std::string GbaMachine::title() const {
  std::string t;
  for (int i = 0xA0; in_->good && i < 0xAC; ++i) if (in_->rom[i] >= 0x20 && in_->rom[i] < 0x7F) t += char(in_->rom[i]);
  while (!t.empty() && t.back() == ' ') t.pop_back();
  return t;
}

void GbaMachine::power() {
  State& s = in_->s;
  std::memset(&s, 0, sizeof s);
  std::memset(s.save, 0xFF, sizeof s.save);
  s.mode = 0x1F, s.seen = 0xE129F000;
  s.banked[2][0] = 0x03007FA0, s.banked[3][0] = 0x03007FE0;
  s.r[13] = 0x03007F00, s.r[15] = 0x08000000;
  s.lineAt = 1006, s.keys = 0x3FF, s.step512 = 32768;
  s.io[0x88] = 0, s.io[0x89] = 2, s.io[0x300 & 0x3FF] = 1;
  for (Timer& t : s.timer) t.over = kNever;
  in_->waitsChanged();
  in_->stack.clear(), in_->loose = true;
}
void GbaMachine::run(uint64_t until) {
  if (watching && calls.empty()) in_->called.clear();
  in_->stopAtCall = until;
  in_->go(until + uint64_t(10 * kClocks));
  in_->stopAtCall = kNever;
  if (watchSound) filled.assign(in_->fills.begin(), in_->fills.end());
}
uint64_t GbaMachine::clock() const { return in_->s.clock; }
bool GbaMachine::lost() const { return in_->s.lost; }
std::string GbaMachine::where() const {
  const State& s = in_->s;
  char t[300];
  std::snprintf(t, sizeof t, "pc %08x %s mode %02x lr %08x sp %08x line %d halted %d ie %04x if %04x ime %d dispstat %04x r0 %08x r1 %08x r2 %08x r3 %08x irq %d soundcnt %04x %02x", s.r[15], s.thumb ? "short" : "long", s.mode, s.r[14], s.r[13], s.line, s.halted, s.ie, s.iflag, s.ime,
                load<uint16_t>(s.io + 4), s.r[0], s.r[1], s.r[2], s.r[3], s.irqDepth, load<uint16_t>(s.io + 0x82), s.io[0x84]);
  return t;
}
void GbaMachine::keep(std::vector<uint8_t>& state) const {
  state.resize(sizeof(State));
  std::memcpy(state.data(), &in_->s, sizeof(State));
}
void GbaMachine::back(const std::vector<uint8_t>& state) {
  std::memcpy(static_cast<void*>(&in_->s), state.data(), sizeof(State));
  in_->stack.clear(), in_->loose = true, in_->idleAt = 0;
  in_->fills.clear(), std::fill(in_->source.begin(), in_->source.end(), uint8_t(0));
  in_->waitsChanged();
  in_->entered = in_->s.r[15] | uint32_t(in_->s.thumb);
}
uint32_t GbaMachine::given(int which) const { return in_->s.r[which & 15]; }
void GbaMachine::given(int which, uint32_t value) { in_->s.r[which & 15] = value; }
uint32_t GbaMachine::function() const { return in_->entered; }
uint8_t GbaMachine::memory(uint32_t a) const { return a >> 24 == 2 ? in_->s.ewram[a & 0x3FFFF] : a >> 24 == 3 ? in_->s.iwram[a & 0x7FFF] : uint8_t(0); }
uint8_t GbaMachine::byte(uint32_t a) const { return a >> 25 == 4 ? (a & 0x1FFFFFF) < in_->size ? in_->rom[a & 0x1FFFFFF] : uint8_t(0) : memory(a); }
uint32_t GbaMachine::size() const { return in_->size; }
void GbaMachine::memory(uint32_t a, uint8_t v) { if (a >> 24 == 2) in_->s.ewram[a & 0x3FFFF] = v; else if (a >> 24 == 3) in_->s.iwram[a & 0x7FFF] = v; }

bool GbaMachine::finish(uint64_t most) {
  in_->awaiting = true, in_->awaited = in_->s.r[14] & ~1u, in_->awaitedSp = in_->s.r[13];
  in_->go(in_->s.clock + most);
  const bool back = !in_->awaiting;
  in_->awaiting = in_->following = false;
  return back && !in_->s.lost;
}
void GbaMachine::follow(size_t most) {
  std::fill(in_->touched.begin(), in_->touched.end(), uint8_t(0));
  read.clear();
  in_->following = true, in_->followMost = most;
}
bool GbaMachine::stand(uint32_t tick, const uint32_t* given, uint64_t most) {
  State& s = in_->s;
  const uint64_t until = s.clock + most;
  while (s.irqDepth && s.clock < until && !s.lost) in_->go(std::min(until, s.clock + 2000));
  if (s.irqDepth || s.lost) return false;
  in_->switchTo(0x1F);
  s.noIrq = false, s.ime = true, s.thumb = false, s.halted = false, s.standing = true;
  s.tick = tick, s.tickFrame = s.frame, s.tickStack = (s.r[13] - 64) & ~7u;
  if (given) std::memcpy(s.tickGiven, given, sizeof s.tickGiven);
  s.r[15] = 0x48;
  in_->stack.clear();
  return true;
}
bool GbaMachine::standing() const { return in_->s.standing; }

std::vector<uint32_t> GbaMachine::handed(uint32_t function, int which) const {
  std::vector<uint32_t> found;
  if (!(function & 1) || function >> 24 < 8 || function >> 24 > 9) return found;
  const uint8_t* rom = in_->rom;
  const uint32_t to = (function & ~1u) - 0x08000000u;
  for (uint32_t at = 0; at + 4 <= in_->size; at += 2) {
    const uint16_t a = load<uint16_t>(rom + at), b = load<uint16_t>(rom + at + 2);
    if ((a & 0xF800) != 0xF000 || (b & 0xF800) != 0xF800) continue;
    if (at + 4 + uint32_t(int32_t(uint32_t(a) << 21) >> 9) + (b & 0x7FFu) * 2 != to) continue;
    // What stands in the registers, from the few instructions before it.
    uint32_t value[8] = {};
    bool known[8] = {};
    for (uint32_t p = at > 28 ? at - 28 : 0; p < at; p += 2) {
      const uint16_t op = load<uint16_t>(rom + p);
      const int d = op >> 8 & 7;
      if (op >> 11 == 4) value[d] = op & 255, known[d] = true;
      else if (op >> 11 == 9) { const uint32_t from = ((p + 4) & ~3u) + (op & 255u) * 4; known[d] = from + 4 <= in_->size; if (known[d]) value[d] = load<uint32_t>(rom + from); }
      else if (op >> 11 == 6) value[d] += op & 255;
      else if (op >> 11 == 7) value[d] -= op & 255;
      else if (op >> 11 == 0) { known[op & 7] = known[op >> 3 & 7], value[op & 7] = value[op >> 3 & 7] << (op >> 6 & 31); }
      else if (op >> 11 == 3) { const int x = op & 7, y = op >> 3 & 7; if (op & 0x400) known[x] = known[y], value[x] = op & 0x200 ? value[y] - (op >> 6 & 7) : value[y] + (op >> 6 & 7); else known[x] = false; }
      else if (op >> 12 == 13 || op >> 11 == 28 || op >> 12 == 15 || (op & 0xFF00) == 0x4700) std::fill(known, known + 8, false);
      else if (op >> 11 == 13 || op >> 11 == 15 || op >> 11 == 17 || op >> 11 == 1 || op >> 11 == 2) known[op & 7] = false;
      else if (op >> 11 == 19 || op >> 11 == 20 || op >> 11 == 21) known[d] = false;
    }
    if (known[which & 7] && std::find(found.begin(), found.end(), value[which & 7]) == found.end()) found.push_back(value[which & 7]);
  }
  return found;
}

std::vector<uint32_t> GbaMachine::listed(uint32_t address) const {
  std::vector<uint32_t> found;
  const uint8_t* rom = in_->rom;
  auto place = [&](uint32_t v) { return v >> 25 == 4 && (v & 0x1FFFFFF) < in_->size; };
  for (uint32_t at = 0; at + 4 <= in_->size && found.size() < 400; at += 4) {
    if (load<uint32_t>(rom + at) != address) continue;
    uint32_t from = at, to = at;
    while (from >= 4 && at - from < 800 && place(load<uint32_t>(rom + from - 4))) from -= 4;
    while (to + 8 <= in_->size && to - at < 800 && place(load<uint32_t>(rom + to + 4))) to += 4;
    if (to - from < 8) continue;  // (three in a row at least)
    for (uint32_t p = from; p <= to; p += 4) { const uint32_t v = load<uint32_t>(rom + p); if (std::find(found.begin(), found.end(), v) == found.end()) found.push_back(v); }
  }
  return found;
}

std::vector<uint32_t> GbaMachine::shaped(uint32_t address) const {
  const uint8_t* rom = in_->rom;
  const uint32_t size = in_->size & ~3u;
  auto place = [&](uint32_t v) { return v >> 25 == 4 && (v & 0x1FFFFFF) < size && (v & 0x1FFFFFF) >= 0xC0; };
  const uint32_t base = address & 0x1FFFFFF;
  if (address >> 25 != 4 || base & 3 || base + 600 > size) return {};
  auto word = [&](uint32_t at) { return load<uint32_t>(rom + at); };
  // How far in its first place stands, and which of the words from there on are places.
  uint32_t head = 0;
  while (head < 128 && !(place(word(base + head * 4)) && place(word(base + head * 4 + 4)))) ++head;
  if (head >= 128) {
    for (head = 0; head < 128 && !place(word(base + head * 4));) ++head;
    if (head >= 128) return {};
  }
  uint32_t row = 0;
  std::array<bool, 10> is{};
  for (uint32_t i = 0; i < 10; ++i) is[i] = place(word(base + (head + i) * 4));
  while (row < 10 && is[row]) ++row;
  if (row < (head > 16 ? 1u : 2u)) return {};
  // (What stands in front of them, byte by byte: nothing, little, much.)
  auto kind = [](uint8_t b) { return b == 0 ? 0 : b < 0x40 ? 1 : b < 0xF0 ? 2 : 3; };
  const uint32_t same = head > 16 ? 1 : std::min<uint32_t>(row, head > 3 ? 3 : 4);  // (a long head says enough by itself)
  std::vector<std::pair<int, uint32_t>> found;
  for (uint32_t at = 0xC0; at + (head + 10) * 4 <= size; at += 4) {
    if (at == base || !place(word(at + head * 4)) || (same > 1 && !place(word(at + (head + 1) * 4)))) continue;
    if (head && place(word(at + (head - 1) * 4))) continue;
    bool fits = true;
    for (uint32_t i = 2; i < same && fits; ++i) fits = place(word(at + (head + i) * 4));
    if (row < 8 && row == same && same > 1) fits = fits && !place(word(at + (head + row) * 4));
    uint32_t before = 0;  // (a few small numbers in a row may look like one)
    for (uint32_t i = 0; i + 1 < head && fits; ++i) fits = !place(word(at + i * 4)) || (head > 16 && ++before <= 3);
    if (!fits) continue;
    int alike = 0;
    for (uint32_t i = 0; i < head * 4; ++i) alike += kind(rom[at + i]) == kind(rom[base + i]);
    if (head && alike * 100 < int(head * 4) * (head > 16 ? 80 : 60)) continue;
    if (!head) for (uint32_t i = 0; i < 10; ++i) alike += place(word(at + i * 4)) == is[i];
    found.push_back({alike, at | 0x08000000});
    if (found.size() > 20000) return {};
  }
  std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  if (found.size() > 150) found.resize(150);
  std::vector<uint32_t> places;
  for (const auto& [alike, at] : found) places.push_back(at);
  std::sort(places.begin(), places.end());
  return places;
}

std::vector<uint32_t> GbaMachine::heads() const {
  const uint8_t* rom = in_->rom;
  const uint32_t size = in_->size & ~3u;
  std::vector<uint32_t> gax, krawall;
  if (size < 0x1000) return gax;
  auto place = [&](uint32_t at) { const uint32_t v = load<uint32_t>(rom + at); return v >> 25 == 4 && (v & 0x1FFFFFF) < size && (v & 0x1FFFFFF) >= 0xC0; };
  auto half = [&](uint32_t at) { return uint32_t(load<uint16_t>(rom + at)); };
  // How many of the words before this one are no places, in a row.
  uint32_t since = 0;
  for (uint32_t at = 0xC0; at + 0x400 < size; at += 4) {
    if (!place(at)) { ++since; continue; }
    const uint32_t plain = since;
    since = 0;
    if (plain >= 3 && place(at + 4) && place(at + 8)) {
      // Voices, steps, patterns, where it goes on from, how loud; three places; how it is mixed; a place for each voice.
      const uint32_t h = at - 12, voices = half(h), steps = half(h + 2), patterns = half(h + 4);
      if (voices >= 1 && voices <= 32 && steps >= 1 && steps <= 256 && patterns >= 1 && patterns <= 1024 && half(h + 6) <= patterns && half(h + 8) <= 1024 && !half(h + 10)) {
        for (const uint32_t from : {h + 32, h + 28}) {
          uint32_t n = 0;
          while (n < voices && place(from + n * 4)) ++n;
          if (n == voices) { gax.push_back(h | 0x08000000); break; }
        }
      }
    }
    if (plain >= 91) {
      // Voices, how long its order is, which patterns in which order; how loud, how fast.
      const uint32_t h = at - 364;
      const uint8_t* b = rom + h;
      if (b[0] >= 1 && b[0] <= 32 && b[1] && b[2] < b[1] && b[0x163] >= 1 && b[0x163] <= 0x80 && b[0x164] >= 1 && b[0x164] <= 31 && b[0x165] >= 32 && b[0x166] < 2 && b[0x167] < 2) {
        int wrong = 0;
        for (int i = b[1]; i < 256; ++i) wrong += b[3 + i] != 0;
        if (wrong < 4) krawall.push_back(h | 0x08000000);
      }
    }
  }
  return gax.size() >= krawall.size() ? gax : krawall;
}

std::vector<uint32_t> GbaMachine::counted(const std::vector<uint8_t>& before, int by) const {
  std::vector<uint32_t> found;
  if (before.size() < sizeof(State)) return found;
  auto through = [&](const uint8_t* now, size_t offset, uint32_t size, uint32_t base) {
    const uint8_t* was = before.data() + offset;
    for (uint32_t at = 0; at + 2 <= size; at += 2) if (uint16_t(load<uint16_t>(now + at) - load<uint16_t>(was + at)) == uint16_t(by)) found.push_back(base + at);
  };
  through(in_->s.iwram, offsetof(State, iwram), sizeof in_->s.iwram, 0x03000000), through(in_->s.ewram, offsetof(State, ewram), sizeof in_->s.ewram, 0x02000000);
  return found;
}

std::vector<uint32_t> GbaMachine::held(const std::vector<uint32_t>& places) const {
  std::vector<uint32_t> found;
  auto through = [&](const uint8_t* memory, uint32_t size, uint32_t base) {
    for (uint32_t at = 0; at + 4 <= size; at += 4) {
      const uint32_t v = load<uint32_t>(memory + at);
      if (v >> 25 == 4 && std::binary_search(places.begin(), places.end(), v)) found.push_back(base + at);
    }
  };
  through(in_->s.ewram, sizeof in_->s.ewram, 0x02000000), through(in_->s.iwram, sizeof in_->s.iwram, 0x03000000);
  return found;
}

} // namespace gamemusic
