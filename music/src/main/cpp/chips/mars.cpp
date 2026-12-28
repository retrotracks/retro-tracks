// The 32X (see mars.h).
#include "mars.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace gamemusic {

namespace {

constexpr uint32_t kSdram = 0x40000, kPicture = 0x20000;
constexpr uint64_t kSlice = 96;            // the two processors take turns after so many clocks
constexpr uint32_t kBoot = 150000;         // the console's own start-up program takes about as long
enum : uint32_t { T = 1, SatS = 2, Q = 0x100, M = 0x200 };
enum : uint8_t { iPwm = 1, iCmd = 2, iH = 4, iV = 8 };  // as the mask register has them

inline uint32_t be16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }
inline uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
inline void pb16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
inline void pb32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }

} // namespace

struct Mars::Cpu {
  uint32_t r[16], pc, pr, gbr, vbr, mach, macl, sr;
  uint64_t clock;
  uint64_t timed;             // when its own timers were last brought up to date
  uint32_t frc, frcRest, wdtRest;
  uint16_t ocr[2];
  uint8_t pend, mask;         // the adapter's interrupts
  bool sleep, lost, look, idle;
  uint8_t which;
  uint32_t loopAt, loopR[16];
  uint8_t io[0x200];          // 0xFFFFFE00 and on, as bytes
  uint8_t cache[0x1000];
};

struct Mars::S {
  uint64_t now;               // the SH-2s' clock
  uint16_t adapter, irq, bank, dreq, len;
  uint16_t src[2], dst[2], tv, standby;
  uint16_t fifo[8];
  int fifoN;
  uint8_t comm[16], hintVector[4];
  bool hen, running, blank;
  uint64_t bootAt;            // 0: not waiting for it
  // PWM.
  uint16_t pwmCtl, pwmCycle, l[3], r[3], outL, outR, saidL, saidR;
  int ln, rn, tm;
  uint64_t pwmAt;             // 0: stands still
  // Its picture.
  uint16_t video[6];
  bool front, wanted;
  uint8_t colors[0x200];
  uint64_t lineAt;
  Cpu cpu[2];
  uint8_t fb[2][kPicture];
  uint8_t sdram[kSdram];
};

Mars::Mars(std::shared_ptr<const std::vector<uint8_t>> rom, std::vector<ChipWrite>& out, bool pal) : rom_(std::move(rom)), out_(out), pal_(pal), s_(std::make_unique<S>()) { power(); }
Mars::~Mars() = default;

void Mars::power() {
  std::memset(static_cast<void*>(s_.get()), 0, sizeof(S));
  s_->hintVector[1] = 0x88, s_->hintVector[2] = 0x02;
  pb32(s_->hintVector, 0x880200 + (0x70 / 4 - 1) * 6);
  s_->saidL = s_->saidR = 0xFFFF;
  s_->cpu[1].which = 1;
}
bool Mars::on() const { return s_->adapter & 1; }
uint16_t Mars::cycle() const { return s_->pwmCycle; }
size_t Mars::stateSize() const { return sizeof(S); }
void Mars::keep(uint8_t* to) const { std::memcpy(to, static_cast<const void*>(s_.get()), sizeof(S)); }
void Mars::back(const uint8_t* from) { std::memcpy(static_cast<void*>(s_.get()), from, sizeof(S)); }
void Mars::standing(std::vector<ChipWrite>& out) const {
  const S& s = *s_;
  if (!s.pwmCycle) return;
  auto say = [&](int where, uint16_t v) { out.push_back({0, uint16_t(where | (v >> 8 & 15)), uint8_t(v)}); };
  say(0x7000, s.pwmCycle);
  if (s.outL == s.outR) say(0x6000, s.outL);
  else say(0x4000, s.outL), say(0x5000, s.outR);
}
std::string Mars::told() const {
  char text[200];
  const S& s = *s_;
  std::snprintf(text, sizeof text, "32X %s, master %08X%s sr %03X, slave %08X%s sr %03X, mailbox %08X %08X %08X %08X, pwm %d/%04X, masks %X %X", s.running ? "runs" : "waits", s.cpu[0].pc, s.cpu[0].lost ? " LOST" : "",
                s.cpu[0].sr, s.cpu[1].pc, s.cpu[1].lost ? " LOST" : "", s.cpu[1].sr, be32(s.comm), be32(s.comm + 4), be32(s.comm + 8), be32(s.comm + 12), s.pwmCycle, s.pwmCtl, s.cpu[0].mask, s.cpu[1].mask);
  return text;
}

// --- Time ------------------------------------------------------------------------------------------------------------

void Mars::boot() {
  S& s = *s_;
  const auto& rom = *rom_;
  s.bootAt = 0;
  if (rom.size() < 0x400) return;
  // What is copied from where to where (into its memory), then where each begins and has its vectors.
  const uint32_t from = be32(&rom[0x3D4]) & 0x0FFFFFFF, to = be32(&rom[0x3D8]) & 0x0FFFFFFF, size = be32(&rom[0x3DC]);
  for (uint32_t i = 0; i < size && i < kSdram && to + i < kSdram && from + i < rom.size(); ++i) s.sdram[to + i] = rom[from + i];
  for (int k = 0; k < 2; ++k) {
    Cpu& c = s.cpu[k];
    std::memset(static_cast<void*>(&c), 0, sizeof c);
    c.which = uint8_t(k), c.clock = c.timed = s.now, c.sr = 0xF0, c.look = true;
    c.pc = be32(&rom[0x3E0 + 4 * size_t(k)]), c.vbr = be32(&rom[0x3E8 + 4 * size_t(k)]), c.gbr = 0x20004000;
    c.r[15] = k ? 0x0603F800 : 0x06040000;
    c.ocr[0] = c.ocr[1] = 0xFFFF;
  }
  std::memcpy(s.comm, "M_OKS_OK", 8);
  s.comm[8] = rom[0x18E], s.comm[9] = rom[0x18F];
  s.running = true;
}

void Mars::run(uint64_t clock) { advance(clock * 3); }

void Mars::advance(uint64_t target) {
  S& s = *s_;
  while (s.now < target) {
    uint64_t next = target;
    if (s.bootAt) next = std::min(next, std::max(s.bootAt, s.now + 1));
    if (s.pwmAt) next = std::min(next, std::max(s.pwmAt, s.now + 1));
    if (s.running && asleep) {
      for (Cpu& c : s.cpu) c.clock = std::max(c.clock, next);
    } else if (s.running) {
      for (uint64_t at = s.now; at < next;) {
        const uint64_t to = std::min(next, at + kSlice);
        go(s.cpu[0], to), go(s.cpu[1], to);
        at = to;
        // (Both wait for something that only comes from outside.)
        if (s.cpu[0].idle && s.cpu[1].idle) s.cpu[0].clock = std::max(s.cpu[0].clock, next), s.cpu[1].clock = std::max(s.cpu[1].clock, next), at = next;
      }
    }
    s.now = next;
    if (s.bootAt && s.now >= s.bootAt) boot();
    if (s.pwmAt && s.now >= s.pwmAt) sample();
  }
}

void Mars::line(bool blank, bool begins) {
  S& s = *s_;
  s.lineAt = s.now, s.blank = blank;
  if (blank) s.front = s.wanted;
  auto tell = [&](uint8_t what) { for (Cpu& c : s.cpu) c.pend |= what, c.look = true, c.idle = false; };
  if (begins) tell(iV);
  // (Every so many lines, as its counter says; the ones without picture only when asked for.)
  if (!blank || s.hen) tell(iH);
}

// One step of the PWM: the next value of each side; every so many of them an interrupt, and a word for the DMA.
void Mars::sample() {
  S& s = *s_;
  const uint32_t length = (uint32_t(s.pwmCycle) - 1) & 0xFFF;
  if (!length || !(s.pwmCtl & 15)) {
    s.pwmAt = 0;
    return;
  }
  const uint64_t at = s.pwmAt / 3;
  s.pwmAt += length;
  if (s.ln) s.outL = s.l[0], s.l[0] = s.l[1], s.l[1] = s.l[2], --s.ln;
  if (s.rn) s.outR = s.r[0], s.r[0] = s.r[1], s.r[1] = s.r[2], --s.rn;
  auto say = [&](int side, uint16_t v) { if (loud) out_.push_back({at, uint16_t(0x4000 | side << 12 | (v >> 8 & 15)), uint8_t(v)}); };
  // (Which side goes where: the control register's low bits; crossed or alone is rare.)
  if (s.outL != s.saidL || s.outR != s.saidR) {
    if (s.outL == s.outR) say(2, s.outL);
    else {
      if (s.outL != s.saidL) say(0, s.outL);
      if (s.outR != s.saidR) say(1, s.outR);
    }
    s.saidL = s.outL, s.saidR = s.outR;
  }
  if (--s.tm <= 0) {
    const int every = s.pwmCtl >> 8 & 15;
    s.tm = every ? every : 16;
    for (Cpu& c : s.cpu) {
      c.pend |= iPwm, c.look = true, c.idle = false;
      if (s.pwmCtl & 0x80) {
        const uint32_t control = be32(&c.io[0x19C]), all = be32(&c.io[0x1B0]);
        if ((all & 1) && (control & 3) == 1 && !(control & 0x200)) unit(c, 1);
      }
    }
  }
}

// --- What the 68000 sees ---------------------------------------------------------------------------------------------

bool Mars::mine(uint32_t a) const { return (a < 0xA00000 && on()) || (a >= 0xA15100 && a < 0xA15400) || (a & 0xFFFFFC) == 0xA130EC; }

int64_t Mars::placeOf(uint32_t a) const {
  if (a >= 0x880000 && a < 0x900000) return a - 0x880000;
  if (a >= 0x900000 && a < 0xA00000) return int64_t(s_->bank & 3) << 20 | (a & 0xFFFFF);
  return a < 0x400000 ? int64_t(a) : -1;
}

uint16_t Mars::read16(uint32_t a, uint64_t clock) {
  S& s = *s_;
  if (a >= 0xA130EC && a < 0xA130F0) return a & 2 ? 0x5253 : 0x4D41;  // "MARS"
  if (a < 0xA00000) {
    if (a < 0x100) {
      if (a >= 0x70 && a < 0x74) return uint16_t(be16(&s.hintVector[a & 2]));
      // (The vectors all lead to the game's own list of jumps, six bytes each. Behind them a small program for writing to the
      // cartridge, which games call: it only goes back here.)
      const uint32_t to = a < 4 ? 0 : a < 0xC0 ? 0x880200 + ((a >> 2) - 1) * 6 : a < 0xFC ? 0x4E714E71 : 0x4E714E75;
      return uint16_t(a & 2 ? to : to >> 16);
    }
    if (a >= 0x840000 && a < 0x880000) {
      run(clock);
      return uint16_t(be16(&s.fb[!s.front][a & (kPicture - 2)]));
    }
    const int64_t at = placeOf(a);
    return at >= 0 ? uint16_t((*rom_)[size_t(at) % rom_->size()] << 8 | (*rom_)[size_t(at + 1) % rom_->size()]) : 0xFFFF;
  }
  run(clock);
  const uint32_t reg = a & 0x3FE;
  if (reg >= 0x200) return uint16_t(be16(&s.colors[reg & 0x1FE]));
  if (reg >= 0x180) return videoRead(reg & 0xE);
  if (reg >= 0x130) return pwmRead(reg & 0xE);
  if (reg >= 0x120) return uint16_t(be16(&s.comm[reg & 0xE]));
  switch (reg) {
    case 0x100: return uint16_t(s.adapter | 0x80);
    case 0x102: return s.irq;
    case 0x104: return s.bank;
    case 0x106: return uint16_t(s.dreq | (s.fifoN >= 8 ? 0x80 : 0));
    case 0x108: return s.src[0];
    case 0x10A: return s.src[1];
    case 0x10C: return s.dst[0];
    case 0x10E: return s.dst[1];
    case 0x110: return s.len;
    case 0x11A: return s.tv;
    default: return 0;
  }
}
uint8_t Mars::read8(uint32_t a, uint64_t clock) {
  const uint16_t v = read16(a & ~1u, clock);
  return uint8_t(a & 1 ? v : v >> 8);
}

void Mars::write16(uint32_t a, uint16_t v, uint64_t clock) {
  a &= ~1u;
  if (a >= 0xA15100 && a < 0xA15120) {
    S& s = *s_;
    run(clock);
    switch (a & 0x1E) {
      case 0x12:
        if ((s.dreq & 4) && s.fifoN < 8) s.fifo[s.fifoN++] = v;
        request();
        return;
      case 0x08: s.src[0] = v & 0xFF; return;
      case 0x0A: s.src[1] = v & 0xFFFE; return;
      case 0x0C: s.dst[0] = v & 0xFF; return;
      case 0x0E: s.dst[1] = v; return;
      case 0x10: s.len = v & 0xFFFC; return;
      default: break;
    }
  } else if (a >= 0xA15120) {
    S& s = *s_;
    run(clock);
    const uint32_t reg = a & 0x3FE;
    for (Cpu& c : s.cpu) c.idle = false;
    if (reg >= 0x200) pb16(&s.colors[reg & 0x1FE], v);
    else if (reg >= 0x180) videoWrite(reg & 0xE, v, 0xFFFF);
    else if (reg >= 0x130) pwmWrite(reg & 0xE, v, 0xFFFF);
    else pb16(&s.comm[reg & 0xE], v);
    return;
  } else if (a >= 0x840000 && a < 0x880000) {
    run(clock);
    picture(a & (2 * kPicture - 1), v, 2);
    return;
  }
  write8(a, uint8_t(v >> 8), clock), write8(a | 1, uint8_t(v), clock);
}
void Mars::write8(uint32_t a, uint8_t v, uint64_t clock) {
  S& s = *s_;
  run(clock);
  if (a < 0xA00000) {
    if (a >= 0x70 && a < 0x74) s.hintVector[a & 3] = v;
    else if (a >= 0x840000 && a < 0x880000) picture(a & (2 * kPicture - 1), v, 1);
    return;
  }
  for (Cpu& c : s.cpu) c.idle = false;
  const uint32_t reg = a & 0x3FF;
  const uint16_t wide = uint16_t(a & 1 ? v : v << 8), mask = uint16_t(a & 1 ? 0xFF : 0xFF00);
  if (reg >= 0x200) {
    s.colors[reg & 0x1FF] = v;
  } else if (reg >= 0x180) {
    videoWrite(reg & 0xE, wide, mask);
  } else if (reg >= 0x130) {
    pwmWrite(reg & 0xE, wide, mask);
  } else if (reg >= 0x120) {
    s.comm[reg & 0xF] = v;
  } else if (reg == 0x100) {
    s.adapter = uint16_t((s.adapter & 0x7FFF) | (v & 0x80) << 8);
  } else if (reg == 0x101) {
    const bool was = s.adapter & 2;
    s.adapter = uint16_t((s.adapter & 0xFF01) | (v & 3));  // (once on, it stays on)
    if (!(v & 2)) s.running = false, s.bootAt = 0;
    else if (!was || (!s.running && !s.bootAt)) s.running = false, s.bootAt = s.now + kBoot;
  } else if (reg == 0x103) {
    s.irq = v & 3;
    for (int k = 0; k < 2; ++k) {
      if (v >> k & 1) s.cpu[k].pend |= iCmd, s.cpu[k].look = true;
      else s.cpu[k].pend &= uint8_t(~iCmd);
    }
  } else if (reg == 0x105) {
    s.bank = v & 3;
  } else if (reg == 0x107) {
    s.dreq = v & 7;
    if (!(v & 4)) s.fifoN = 0;
  } else if (reg == 0x11B) {
    s.tv = v & 1;
  }
}

// --- Shared by both sides --------------------------------------------------------------------------------------------

uint16_t Mars::pwmRead(uint32_t reg) const {
  const S& s = *s_;
  auto state = [](int n) { return uint16_t(n >= 3 ? 0x8000 : n == 0 ? 0x4000 : 0); };
  switch (reg) {
    case 0x0: return s.pwmCtl;
    case 0x2: return s.pwmCycle;
    case 0x4: return state(s.ln);
    case 0x6: return state(s.rn);
    case 0x8: return uint16_t((state(s.ln) | state(s.rn)) & (s.ln || s.rn ? 0x8000 : 0xC000));
    default: return 0;
  }
}
void Mars::pwmWrite(uint32_t reg, uint16_t v, uint16_t mask) {
  S& s = *s_;
  auto put = [](uint16_t* fifo, int& n, uint16_t value) {
    if (n >= 3) fifo[0] = fifo[1], fifo[1] = fifo[2], n = 2;
    fifo[n++] = value & 0xFFF;
  };
  const bool still = !s.pwmAt;
  switch (reg) {
    case 0x0: s.pwmCtl = uint16_t((s.pwmCtl & ~mask) | (v & mask & 0x0F8F)); break;
    case 0x2:
      s.pwmCycle = uint16_t((s.pwmCycle & ~mask) | (v & mask & 0x0FFF));
      if (loud) out_.push_back({s.now / 3, uint16_t(0x7000 | (s.pwmCycle >> 8 & 15)), uint8_t(s.pwmCycle)});
      break;
    case 0x4: put(s.l, s.ln, v); return;
    case 0x6: put(s.r, s.rn, v); return;
    case 0x8: put(s.l, s.ln, v), put(s.r, s.rn, v); return;
    default: return;
  }
  if (still && (s.pwmCtl & 15) && ((uint32_t(s.pwmCycle) - 1) & 0xFFF)) {
    const int every = s.pwmCtl >> 8 & 15;
    s.tm = every ? every : 16, s.pwmAt = s.now + ((uint32_t(s.pwmCycle) - 1) & 0xFFF);
  }
}

uint16_t Mars::videoRead(uint32_t reg) {
  S& s = *s_;
  if (!reg) return uint16_t((s.video[0] & 0x7FFF) | (pal_ ? 0 : 0x8000));
  if (reg < 0xA) return s.video[reg >> 1];
  // (Where the beam is changes by itself: no loop waiting for it stands still.)
  quiet_ = false;
  const bool side = (s.running ? std::max(s.cpu[0].clock, s.now) : s.now) - s.lineAt > 1130;
  return uint16_t((s.blank ? 0x8000 : 0) | (side ? 0x4000 : 0) | (side || s.blank ? 0x2000 : 0) | (s.front ? 1 : 0));
}
void Mars::videoWrite(uint32_t reg, uint16_t v, uint16_t mask) {
  S& s = *s_;
  if (reg == 0xA) {
    if (mask & 1) {
      s.wanted = v & 1;
      if (s.blank || !(s.video[0] & 3)) s.front = s.wanted;
    }
    return;
  }
  uint16_t& at = s.video[reg >> 1];
  at = uint16_t((at & ~mask) | (v & mask));
  if (reg == 8) {
    // Fills a line, 256 words at the most, going round within them.
    uint32_t where = s.video[3];
    for (int n = (s.video[2] & 0xFF) + 1; n > 0; --n) {
      pb16(&s.fb[!s.front][where * 2 & (kPicture - 2)], s.video[4]);
      where = (where & 0xFF00) | ((where + 1) & 0xFF);
    }
    s.video[3] = uint16_t(where);
  }
}
void Mars::picture(uint32_t a, uint32_t v, int size) {
  uint8_t* fb = s_->fb[!s_->front];
  const bool over = a & kPicture;  // (there a byte of zero changes nothing; nor does one written by itself)
  for (int i = 0; i < size; ++i) {
    const uint8_t b = uint8_t(v >> (8 * (size - 1 - i)));
    if (b || (!over && size > 1)) fb[(a + uint32_t(i)) & (kPicture - 1)] = b;
  }
}

// What the 68000 sends goes to whichever processor's first DMA channel waits for it.
void Mars::request() {
  S& s = *s_;
  for (Cpu& c : s.cpu) {
    while (s.fifoN > 0) {
      const uint32_t control = be32(&c.io[0x18C]), all = be32(&c.io[0x1B0]);
      if (!(all & 1) || (control & 3) != 1 || (control & 0x200)) break;
      if (!unit(c, 0)) break;
    }
  }
}

// --- The SH-2s' bus --------------------------------------------------------------------------------------------------

uint16_t Mars::regRead(Cpu& c, uint32_t a) {
  S& s = *s_;
  const uint32_t reg = a & 0x3FE;
  if (reg >= 0x200) return uint16_t(be16(&s.colors[reg & 0x1FE]));
  if (reg >= 0x100) return videoRead(reg & 0xE);
  if (reg >= 0x30) return reg < 0x40 ? pwmRead(reg & 0xE) : 0;
  if (reg >= 0x20) return uint16_t(be16(&s.comm[reg & 0xE]));
  switch (reg) {
    case 0x00: return uint16_t((s.adapter & 0x8000) | 0x200 | (s.hen ? 0x80 : 0) | c.mask);
    case 0x02: return s.standby;
    case 0x04: return s.video[5];
    case 0x06: return uint16_t((s.dreq & 7) | (s.fifoN >= 8 ? 0x8000 : 0) | (s.fifoN == 0 ? 0x4000 : 0));
    case 0x08: return s.src[0];
    case 0x0A: return s.src[1];
    case 0x0C: return s.dst[0];
    case 0x0E: return s.dst[1];
    case 0x10: return s.len;
    case 0x12: {
      quiet_ = false;
      if (!s.fifoN) return 0;
      const uint16_t v = s.fifo[0];
      std::memmove(s.fifo, s.fifo + 1, sizeof(uint16_t) * 7), --s.fifoN;
      if (s.len && !--s.len) s.dreq &= uint16_t(~4);
      return v;
    }
    default: return 0;
  }
}
void Mars::regWrite(Cpu& c, uint32_t a, uint16_t v, uint16_t mask) {
  S& s = *s_;
  const uint32_t reg = a & 0x3FE;
  if (reg >= 0x200) {
    if (mask & 0xFF00) s.colors[reg & 0x1FE] = uint8_t(v >> 8);
    if (mask & 0xFF) s.colors[(reg & 0x1FE) | 1] = uint8_t(v);
  } else if (reg >= 0x100) {
    videoWrite(reg & 0xE, v, mask);
  } else if (reg >= 0x30) {
    if (reg < 0x40) pwmWrite(reg & 0xE, v, mask);
  } else if (reg >= 0x20) {
    if (mask & 0xFF00) s.comm[reg & 0xE] = uint8_t(v >> 8);
    if (mask & 0xFF) s.comm[(reg & 0xE) | 1] = uint8_t(v);
    s.cpu[!c.which].idle = false;
  } else {
    auto clear = [&](uint8_t what) { c.pend &= uint8_t(~what); };
    switch (reg) {
      case 0x00:
        if (mask & 0xFF00) s.adapter = uint16_t((s.adapter & 0x7FFF) | (v & 0x8000));
        if (mask & 0xFF) c.mask = v & 15, s.hen = v & 0x80, c.look = true;
        break;
      case 0x02: s.standby = uint16_t((s.standby & ~mask) | (v & mask)); break;
      case 0x04: s.video[5] = v & 0xFF; break;
      case 0x16: clear(iV); break;
      case 0x18: clear(iH); break;
      case 0x1A: clear(iCmd), s.irq &= uint16_t(~(1u << c.which)); break;
      case 0x1C: clear(iPwm); break;
      default: break;
    }
  }
}

uint16_t Mars::fetch(const Cpu& c, uint32_t pc) const {
  const uint32_t area = pc >> 24 & 0xDF;
  if (area == 0x06) return uint16_t(be16(&s_->sdram[pc & (kSdram - 2)]));
  if (area == 0x02) {
    const uint32_t at = pc & 0x3FFFFE;
    return at + 1 < rom_->size() ? uint16_t(be16(&(*rom_)[at])) : 0;
  }
  if (area == 0xC0) return uint16_t(be16(&c.cache[pc & 0xFFE]));
  if (area == 0x04) return uint16_t(be16(&s_->fb[!s_->front][pc & (kPicture - 2)]));
  return 0;
}

uint32_t Mars::rd32(Cpu& c, uint32_t a) {
  a &= ~3u;
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) return be32(&s_->sdram[a & (kSdram - 4)]);
  if (area == 0x02) {
    const uint32_t at = a & 0x3FFFFC;
    c.clock += 5;
    return at + 3 < rom_->size() ? be32(&(*rom_)[at]) : 0;
  }
  if (area == 0xC0) return be32(&c.cache[a & 0xFFC]);
  if (area == 0xDF) return chipRead(c, a, 4);
  return rd16(c, a) << 16 | rd16(c, a + 2);
}
uint32_t Mars::rd16(Cpu& c, uint32_t a) {
  a &= ~1u;
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) return be16(&s_->sdram[a & (kSdram - 2)]);
  if (area == 0x02) {
    const uint32_t at = a & 0x3FFFFE;
    c.clock += 2;
    return at + 1 < rom_->size() ? be16(&(*rom_)[at]) : 0;
  }
  if (area == 0x04) return be16(&s_->fb[!s_->front][a & (kPicture - 2)]);
  if (area == 0xC0) return be16(&c.cache[a & 0xFFE]);
  if (area == 0xDF) return chipRead(c, a, 2);
  if (area == 0 && (a & 0xFFFC00) == 0x4000) return regRead(c, a);
  return 0;
}
uint32_t Mars::rd8(Cpu& c, uint32_t a) {
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) return s_->sdram[a & (kSdram - 1)];
  if (area == 0xDF) return chipRead(c, a, 1);
  const uint32_t v = rd16(c, a);
  return a & 1 ? v & 0xFF : v >> 8;
}
void Mars::wr32(Cpu& c, uint32_t a, uint32_t v) {
  a &= ~3u, quiet_ = false;
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) return s_->cpu[!c.which].idle = false, pb32(&s_->sdram[a & (kSdram - 4)], v);
  if (area == 0xC0) return pb32(&c.cache[a & 0xFFC], v);
  if (area == 0xDF) return chipWrite(c, a, v, 4);
  wr16(c, a, uint16_t(v >> 16)), wr16(c, a + 2, uint16_t(v));
}
void Mars::wr16(Cpu& c, uint32_t a, uint16_t v) {
  a &= ~1u, quiet_ = false;
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) s_->cpu[!c.which].idle = false, pb16(&s_->sdram[a & (kSdram - 2)], v);
  else if (area == 0x04) picture(a & (2 * kPicture - 1), v, 2);
  else if (area == 0xC0) pb16(&c.cache[a & 0xFFE], v);
  else if (area == 0xDF) chipWrite(c, a, v, 2);
  else if (area == 0 && (a & 0xFFFC00) == 0x4000) regWrite(c, a, v, 0xFFFF);
}
void Mars::wr8(Cpu& c, uint32_t a, uint8_t v) {
  quiet_ = false;
  const uint32_t area = a >> 24 & 0xDF;
  if (area == 0x06) s_->cpu[!c.which].idle = false, s_->sdram[a & (kSdram - 1)] = v;
  else if (area == 0x04) picture(a & (2 * kPicture - 1), v, 1);
  else if (area == 0xC0) c.cache[a & 0xFFF] = v;
  else if (area == 0xDF) chipWrite(c, a, v, 1);
  else if (area == 0 && (a & 0xFFFC00) == 0x4000) regWrite(c, a, uint16_t(a & 1 ? v : v << 8), uint16_t(a & 1 ? 0xFF : 0xFF00));
}

// --- What each SH-2 has inside: timers, the divider, the DMA ---------------------------------------------------------

// Places in Cpu::io (0xFFFFFE00 is 0): 0x10 the free timer, 0x60 / 0xE2 the levels of its interrupts, 0x80 the watchdog,
// 0x100 the divider, 0x180 / 0x190 the DMA's channels, 0x1B0 the DMA as a whole.
void Mars::timers(Cpu& c) {
  const uint64_t passed = c.clock - std::min(c.clock, c.timed);
  c.timed = c.clock;
  if (!passed) return;
  static const int by[4] = {3, 5, 7, 3};
  const int shift = by[c.io[0x16] & 3];
  uint64_t steps = (c.frcRest + passed) >> shift;
  c.frcRest = uint32_t((c.frcRest + passed) & ((1u << shift) - 1));
  if (steps) {
    const uint32_t was = c.frc;
    uint64_t now = was + steps;
    for (int k = 0; k < 2; ++k) {
      if (now > c.ocr[k] && was <= c.ocr[k]) {
        c.io[0x11] |= k ? 4 : 8;
        if (k == 0 && (c.io[0x11] & 1)) now -= uint64_t(c.ocr[0]) + 1;  // (starts again there)
        c.look = c.look || (c.io[0x10] & (k ? 4 : 8));
      }
    }
    if (now > 0xFFFF) c.io[0x11] |= 2, c.look = c.look || (c.io[0x10] & 2);
    c.frc = uint32_t(now & 0xFFFF);
  }
  if (c.io[0x80] & 0x20) {
    static const int dog[8] = {1, 6, 7, 8, 9, 10, 12, 13};
    const int d = dog[c.io[0x80] & 7];
    const uint64_t all = c.wdtRest + passed, n = c.io[0x81] + (all >> d);
    c.wdtRest = uint32_t(all & ((1u << d) - 1)), c.io[0x81] = uint8_t(n);
    if (n > 0xFF && !(c.io[0x80] & 0x40)) c.io[0x80] |= 0x80, c.look = true;
  }
}

uint32_t Mars::chipRead(Cpu& c, uint32_t a, int size) {
  if (a < 0xFFFFFE00) return 0;
  uint32_t at = a & 0x1FF;
  if (at >= 0x10 && at < 0x1A) {
    quiet_ = false;
    timers(c);
    pb16(&c.io[0x12], c.frc);
    pb16(&c.io[0x14], c.ocr[c.io[0x17] >> 4 & 1]);
  } else if (at >= 0x80 && at < 0x84) {
    quiet_ = false;
    timers(c);
  } else if (at == 4) {
    return 0x84;  // (its serial line: ready, nobody at the other end)
  } else if (at >= 0x120 && at < 0x140) {
    at -= 0x20;   // (the divider once more)
  }
  if (at >= 0x100 && at < 0x120) at = (at & ~0x1Fu) | (at & 0x1F);
  return size == 1 ? c.io[at] : size == 2 ? be16(&c.io[at & 0x1FE]) : be32(&c.io[at & 0x1FC]);
}

void Mars::divide(Cpu& c, bool wide) {
  uint8_t* d = &c.io[0x100];
  const int32_t by = int32_t(be32(d));
  const int64_t all = wide ? int64_t(uint64_t(be32(d + 0x10)) << 32 | be32(d + 0x14)) : int64_t(int32_t(be32(d + 4)));
  uint32_t quotient, rest;
  const int64_t q = by ? (by == -1 ? (all == INT64_MIN ? INT64_MAX : -all) : all / by) : 0;
  if (!by || q > INT32_MAX || q < INT32_MIN) {
    d[0x0B] |= 1;
    quotient = (all < 0) != (by < 0) ? 0x80000000u : 0x7FFFFFFFu, rest = uint32_t(uint64_t(all) >> 32);
  } else {
    quotient = uint32_t(int32_t(q)), rest = uint32_t(int32_t(all - q * by));
  }
  pb32(d + 4, quotient), pb32(d + 0x14, quotient), pb32(d + 0x1C, quotient);
  pb32(d + 0x10, rest), pb32(d + 0x18, rest);
  c.clock += 38;
}

// One unit of a channel's work; false: it could not.
bool Mars::unit(Cpu& c, int channel) {
  uint8_t* d = &c.io[0x180 + 0x10 * channel];
  uint32_t from = be32(d), to = be32(d + 4), left = be32(d + 8) & 0xFFFFFF;
  const uint32_t control = be32(d + 12);
  const int kind = control >> 10 & 3;
  auto moved = [](uint32_t a, uint32_t how, uint32_t by) { return how == 1 ? a + by : how == 2 ? a - by : a; };
  const uint32_t down = control >> 14 & 3, up = control >> 12 & 3;
  if (kind == 3) {
    for (int i = 0; i < 4; ++i) {
      wr32(c, to, rd32(c, from));
      from += 4, to = moved(to, down, 4), left = (left - 1) & 0xFFFFFF;
      if (!left) break;
    }
  } else {
    const uint32_t by = 1u << kind;
    if (kind == 0) wr8(c, to, uint8_t(rd8(c, from)));
    else if (kind == 1) wr16(c, to, uint16_t(rd16(c, from)));
    else wr32(c, to, rd32(c, from));
    from = moved(from, up, by), to = moved(to, down, by), left = (left - 1) & 0xFFFFFF;
  }
  pb32(d, from), pb32(d + 4, to), pb32(d + 8, left);
  if (!left) d[15] |= 2, c.look = true, c.idle = false;
  return true;
}
void Mars::dma(Cpu& c, int channel) {
  const uint32_t control = be32(&c.io[0x18C + 0x10 * channel]);
  if (!(be32(&c.io[0x1B0]) & 1) || (control & 3) != 1) return;
  if (!(control & 0x200)) {
    if (channel == 0) request();
    return;  // (the second one goes with the PWM)
  }
  for (uint32_t n = 0; n < 0x1000000 && !(c.io[0x18F + 0x10 * channel] & 2); ++n) unit(c, channel), c.clock += 2;
}

void Mars::chipWrite(Cpu& c, uint32_t a, uint32_t v, int size) {
  if (a < 0xFFFFFE00) return;
  uint32_t at = a & 0x1FF;
  if (at >= 0x120 && at < 0x140) at -= 0x20;
  if (at >= 0x10 && at < 0x1A) {
    timers(c);
    for (int i = 0; i < size; ++i) {
      const uint32_t p = at + uint32_t(i);
      const uint8_t b = uint8_t(v >> (8 * (size - 1 - i)));
      uint16_t& ocr = c.ocr[c.io[0x17] >> 4 & 1];
      if (p == 0x11) c.io[0x11] = uint8_t((c.io[0x11] & b & 0x8E) | (b & 1));  // (flags are only taken back)
      else if (p == 0x12) c.frc = uint32_t(b) << 8 | (c.frc & 0xFF);
      else if (p == 0x13) c.frc = (c.frc & 0xFF00) | b;
      else if (p == 0x14) ocr = uint16_t(b << 8 | (ocr & 0xFF));
      else if (p == 0x15) ocr = uint16_t((ocr & 0xFF00) | b);
      else c.io[p] = b;
    }
    c.look = true;
    return;
  }
  if (at >= 0x80 && at < 0x84) {
    timers(c);
    if (size >= 2 && at == 0x80) {
      const uint32_t w = size == 4 ? v >> 16 : v;
      if (w >> 8 == 0x5A) c.io[0x81] = uint8_t(w);
      else if (w >> 8 == 0xA5) c.io[0x80] = uint8_t(w), c.wdtRest = 0;
    }
    return;
  }
  if (size == 1) c.io[at] = uint8_t(v);
  else if (size == 2) pb16(&c.io[at & 0x1FE], v);
  else pb32(&c.io[at & 0x1FC], v);
  if (at >= 0x100 && at < 0x120) {
    if (at == 0x104) divide(c, false);
    else if (at == 0x114) divide(c, true);
  } else if (at >= 0x180 && at < 0x1B4) {
    if (at == 0x18C || at == 0x18E || at == 0x1B0) dma(c, 0);
    if (at == 0x19C || at == 0x19E || at == 0x1B0) dma(c, 1);
    c.look = true;
  } else if (at == 0x60 || at == 0xE2 || at == 0xE3 || at == 0x61) {
    c.look = true;
  }
}

bool Mars::interrupts(Cpu& c) {
  c.look = false;
  int level = 0, vector = 0;
  const uint8_t open = c.pend & c.mask;
  if (open & iV) level = 12;
  else if (open & iH) level = 10;
  else if (open & iCmd) level = 8;
  else if (open & iPwm) level = 6;
  vector = 64 + level / 2;
  auto ask = [&](int l, int v) { if (l > level) level = l, vector = v & 0x7F; };
  const uint32_t a = be16(&c.io[0xE2]), b = be16(&c.io[0x60]);
  for (int k = 0; k < 2; ++k) if ((c.io[0x18F + 0x10 * k] & 6) == 6) ask(int(a >> 8 & 15), c.io[0x1A3 + 8 * k]);
  if (c.io[0x80] & 0x80) ask(int(a >> 4 & 15), c.io[0xE4]);
  if (c.io[0x11] & c.io[0x10] & 0x0C) ask(int(b >> 8 & 15), c.io[0x67]);
  if (c.io[0x11] & c.io[0x10] & 0x02) ask(int(b >> 8 & 15), c.io[0x68]);
  if (level <= int(c.sr >> 4 & 15)) return false;
  c.sleep = c.idle = false;
  c.r[15] -= 4, wr32(c, c.r[15], c.sr);
  c.r[15] -= 4, wr32(c, c.r[15], c.pc);
  c.sr = (c.sr & ~0xF0u) | uint32_t(level) << 4;
  c.pc = rd32(c, c.vbr + uint32_t(vector) * 4);
  c.clock += 13;
  return true;
}

// --- The SH-2 --------------------------------------------------------------------------------------------------------

void Mars::go(Cpu& c, uint64_t until) {
  if (c.lost) {
    c.clock = std::max(c.clock, until);
    return;
  }
  if (c.clock >= until) return;
  timers(c);
  end_ = until;
  while (c.clock < until) {
    if (c.look) interrupts(c);
    if (c.sleep || c.idle) {
      if (c.sleep) c.idle = true;
      c.clock = until;
      break;
    }
    const uint32_t at = c.pc;
    const uint16_t op = fetch(c, at);
    c.pc = at + 2;
    ++c.clock;
    step(c, op, at + 4);
    if (c.lost) break;
  }
}

// The instruction behind a jump, carried out before it.
void Mars::slot(Cpu& c, uint32_t target) {
  const uint16_t op = fetch(c, c.pc);
  ++c.clock;
  c.pc = target;
  step(c, op, target + 2);
}

// A short jump back: when nothing at all has changed since the last time here, it is waiting for something.
void Mars::looped(Cpu& c, uint32_t from) {
  if (from - c.pc > 40) return;
  if (quiet_ && c.loopAt == c.pc && std::memcmp(c.loopR, c.r, sizeof c.r) == 0) {
    c.idle = true;
    // (Its own timers may be what it waits for: interrupts from them still wake it.)
    if ((c.io[0x10] & 0x0E) || (c.io[0x80] & 0x20)) c.idle = false, c.clock = std::max(c.clock, end_);
    return;
  }
  c.loopAt = c.pc, quiet_ = true;
  std::memcpy(c.loopR, c.r, sizeof c.r);
}

void Mars::step(Cpu& c, uint16_t op, uint32_t rel) {
  uint32_t* r = c.r;
  const int n = op >> 8 & 15, m = op >> 4 & 15;
  auto t = [&](bool on) { c.sr = (c.sr & ~1u) | (on ? 1 : 0); };
  auto s8 = [](uint32_t v) { return uint32_t(int32_t(int8_t(v))); };
  auto s16 = [](uint32_t v) { return uint32_t(int32_t(int16_t(v))); };
  auto setSR = [&](uint32_t v) { c.sr = v & 0x3F3, c.look = true; };
  switch (op >> 12) {
    case 0x0:
      switch (op & 15) {
        case 0x2:
          if (m == 0) r[n] = c.sr;
          else if (m == 1) r[n] = c.gbr;
          else if (m == 2) r[n] = c.vbr;
          else c.lost = true;
          return;
        case 0x3: {
          const uint32_t to = rel + r[n], from = rel;
          if (m == 0) c.pr = from;
          else if (m != 2) return void(c.lost = true);
          ++c.clock;
          return slot(c, to);
        }
        case 0x4: return wr8(c, r[0] + r[n], uint8_t(r[m]));
        case 0x5: return wr16(c, r[0] + r[n], uint16_t(r[m]));
        case 0x6: return wr32(c, r[0] + r[n], r[m]);
        case 0x7: c.macl = r[n] * r[m], c.clock += 1; return;
        case 0x8:
          if (m == 0) t(false);
          else if (m == 1) t(true);
          else if (m == 2) c.mach = c.macl = 0;
          return;
        case 0x9:
          if (m == 1) c.sr &= ~(Q | M | T);
          else if (m == 2) r[n] = c.sr & 1;
          return;
        case 0xA: r[n] = m == 0 ? c.mach : m == 1 ? c.macl : c.pr; return;
        case 0xB:
          if (m == 0) return ++c.clock, slot(c, c.pr);
          if (m == 1) {
            c.sleep = true;
            return;
          }
          if (m == 2) {
            const uint32_t to = rd32(c, r[15]), sr = rd32(c, r[15] + 4);
            r[15] += 8, c.clock += 3;
            slot(c, to);
            setSR(sr);
            return;
          }
          c.lost = true;
          return;
        case 0xC: r[n] = s8(rd8(c, r[0] + r[m])); return;
        case 0xD: r[n] = s16(rd16(c, r[0] + r[m])); return;
        case 0xE: r[n] = rd32(c, r[0] + r[m]); return;
        case 0xF: {
          const int64_t a = int32_t(rd32(c, r[n]));
          r[n] += 4;
          const int64_t b = int32_t(rd32(c, r[m]));
          r[m] += 4;
          int64_t sum = int64_t(uint64_t(c.mach) << 32 | c.macl) + a * b;
          if (c.sr & SatS) sum = std::clamp<int64_t>(sum, -(int64_t(1) << 47), (int64_t(1) << 47) - 1);
          c.mach = uint32_t(uint64_t(sum) >> 32), c.macl = uint32_t(sum), c.clock += 2;
          return;
        }
        default: c.lost = op != 0; return;
      }
    case 0x1: return wr32(c, r[n] + (op & 15) * 4u, r[m]);
    case 0x2:
      switch (op & 15) {
        case 0x0: return wr8(c, r[n], uint8_t(r[m]));
        case 0x1: return wr16(c, r[n], uint16_t(r[m]));
        case 0x2: return wr32(c, r[n], r[m]);
        case 0x4: { const uint32_t v = r[m]; r[n] -= 1; return wr8(c, r[n], uint8_t(v)); }
        case 0x5: { const uint32_t v = r[m]; r[n] -= 2; return wr16(c, r[n], uint16_t(v)); }
        case 0x6: { const uint32_t v = r[m]; r[n] -= 4; return wr32(c, r[n], v); }
        case 0x7: {
          const bool q = r[n] >> 31, mm = r[m] >> 31;
          c.sr = (c.sr & ~(Q | M | T)) | (q ? Q : 0) | (mm ? M : 0) | (q != mm ? T : 0);
          return;
        }
        case 0x8: return t((r[n] & r[m]) == 0);
        case 0x9: r[n] &= r[m]; return;
        case 0xA: r[n] ^= r[m]; return;
        case 0xB: r[n] |= r[m]; return;
        case 0xC: { const uint32_t x = r[n] ^ r[m]; return t(!(x & 0xFF) || !(x & 0xFF00) || !(x & 0xFF0000) || !(x & 0xFF000000)); }
        case 0xD: r[n] = r[m] << 16 | r[n] >> 16; return;
        case 0xE: c.macl = (r[n] & 0xFFFF) * (r[m] & 0xFFFF); return;
        case 0xF: c.macl = uint32_t(int32_t(int16_t(r[n])) * int32_t(int16_t(r[m]))); return;
        default: c.lost = true; return;
      }
    case 0x3:
      switch (op & 15) {
        case 0x0: return t(r[n] == r[m]);
        case 0x2: return t(r[n] >= r[m]);
        case 0x3: return t(int32_t(r[n]) >= int32_t(r[m]));
        case 0x4: {  // DIV1
          const bool oldQ = c.sr & Q, mm = c.sr & M;
          bool q = r[n] >> 31;
          r[n] = r[n] << 1 | (c.sr & 1);
          const uint32_t was = r[n];
          bool carry;
          if (oldQ == mm) r[n] -= r[m], carry = r[n] > was;
          else r[n] += r[m], carry = r[n] < was;
          q = q ^ carry ^ mm;
          c.sr = (c.sr & ~(Q | T)) | (q ? Q : 0) | (q == mm ? T : 0);
          return;
        }
        case 0x5: { const uint64_t v = uint64_t(r[n]) * r[m]; c.mach = uint32_t(v >> 32), c.macl = uint32_t(v), c.clock += 1; return; }
        case 0x6: return t(r[n] > r[m]);
        case 0x7: return t(int32_t(r[n]) > int32_t(r[m]));
        case 0x8: r[n] -= r[m]; return;
        case 0xA: { const uint64_t v = uint64_t(r[n]) - r[m] - (c.sr & 1); r[n] = uint32_t(v); return t(v >> 32); }
        case 0xB: { const int64_t v = int64_t(int32_t(r[n])) - int32_t(r[m]); r[n] = uint32_t(v); return t(v != int32_t(v)); }
        case 0xC: r[n] += r[m]; return;
        case 0xD: { const int64_t v = int64_t(int32_t(r[n])) * int32_t(r[m]); c.mach = uint32_t(uint64_t(v) >> 32), c.macl = uint32_t(v), c.clock += 1; return; }
        case 0xE: { const uint64_t v = uint64_t(r[n]) + r[m] + (c.sr & 1); r[n] = uint32_t(v); return t(v >> 32); }
        case 0xF: { const int64_t v = int64_t(int32_t(r[n])) + int32_t(r[m]); r[n] = uint32_t(v); return t(v != int32_t(v)); }
        default: c.lost = true; return;
      }
    case 0x4:
      if ((op & 15) == 15) {  // MAC.W
        const int32_t a = int16_t(rd16(c, r[n]));
        r[n] += 2;
        const int32_t b = int16_t(rd16(c, r[m]));
        r[m] += 2;
        const int64_t v = int64_t(a) * b;
        if (c.sr & SatS) {
          const int64_t sum = int64_t(int32_t(c.macl)) + v;
          if (sum != int32_t(sum)) c.mach |= 1;
          c.macl = uint32_t(int32_t(std::clamp<int64_t>(sum, INT32_MIN, INT32_MAX)));
        } else {
          const uint64_t sum = (uint64_t(c.mach) << 32 | c.macl) + uint64_t(v);
          c.mach = uint32_t(sum >> 32), c.macl = uint32_t(sum);
        }
        c.clock += 2;
        return;
      }
      switch (op & 0xFF) {
        case 0x00: case 0x20: t(r[n] >> 31), r[n] <<= 1; return;
        case 0x10: return t(--r[n] == 0);
        case 0x01: t(r[n] & 1), r[n] >>= 1; return;
        case 0x11: return t(int32_t(r[n]) >= 0);
        case 0x21: t(r[n] & 1), r[n] = uint32_t(int32_t(r[n]) >> 1); return;
        case 0x02: r[n] -= 4; return wr32(c, r[n], c.mach);
        case 0x12: r[n] -= 4; return wr32(c, r[n], c.macl);
        case 0x22: r[n] -= 4; return wr32(c, r[n], c.pr);
        case 0x03: r[n] -= 4, ++c.clock; return wr32(c, r[n], c.sr);
        case 0x13: r[n] -= 4, ++c.clock; return wr32(c, r[n], c.gbr);
        case 0x23: r[n] -= 4, ++c.clock; return wr32(c, r[n], c.vbr);
        case 0x04: t(r[n] >> 31), r[n] = r[n] << 1 | r[n] >> 31; return;
        case 0x24: { const uint32_t x = c.sr & 1; t(r[n] >> 31), r[n] = r[n] << 1 | x; return; }
        case 0x05: t(r[n] & 1), r[n] = r[n] >> 1 | r[n] << 31; return;
        case 0x15: return t(int32_t(r[n]) > 0);
        case 0x25: { const uint32_t x = c.sr & 1; t(r[n] & 1), r[n] = r[n] >> 1 | x << 31; return; }
        case 0x06: c.mach = rd32(c, r[n]), r[n] += 4; return;
        case 0x16: c.macl = rd32(c, r[n]), r[n] += 4; return;
        case 0x26: c.pr = rd32(c, r[n]), r[n] += 4; return;
        case 0x07: { const uint32_t v = rd32(c, r[n]); r[n] += 4, c.clock += 2; return setSR(v); }
        case 0x17: c.gbr = rd32(c, r[n]), r[n] += 4, c.clock += 2; return;
        case 0x27: c.vbr = rd32(c, r[n]), r[n] += 4, c.clock += 2; return;
        case 0x08: r[n] <<= 2; return;
        case 0x18: r[n] <<= 8; return;
        case 0x28: r[n] <<= 16; return;
        case 0x09: r[n] >>= 2; return;
        case 0x19: r[n] >>= 8; return;
        case 0x29: r[n] >>= 16; return;
        case 0x0A: c.mach = r[n]; return;
        case 0x1A: c.macl = r[n]; return;
        case 0x2A: c.pr = r[n]; return;
        case 0x0B: { const uint32_t to = r[n]; c.pr = rel, ++c.clock; return slot(c, to); }
        case 0x1B: { const uint32_t v = rd8(c, r[n]); t(v == 0), c.clock += 3; return wr8(c, r[n], uint8_t(v | 0x80)); }
        case 0x2B: { const uint32_t to = r[n]; ++c.clock; return slot(c, to); }
        case 0x0E: return setSR(r[n]);
        case 0x1E: c.gbr = r[n]; return;
        case 0x2E: c.vbr = r[n]; return;
        default: c.lost = true; return;
      }
    case 0x5: r[n] = rd32(c, r[m] + (op & 15) * 4u); return;
    case 0x6:
      switch (op & 15) {
        case 0x0: r[n] = s8(rd8(c, r[m])); return;
        case 0x1: r[n] = s16(rd16(c, r[m])); return;
        case 0x2: r[n] = rd32(c, r[m]); return;
        case 0x3: r[n] = r[m]; return;
        case 0x4: { const uint32_t v = s8(rd8(c, r[m])); r[m] += 1, r[n] = v; return; }
        case 0x5: { const uint32_t v = s16(rd16(c, r[m])); r[m] += 2, r[n] = v; return; }
        case 0x6: { const uint32_t v = rd32(c, r[m]); r[m] += 4, r[n] = v; return; }
        case 0x7: r[n] = ~r[m]; return;
        case 0x8: r[n] = (r[m] & 0xFFFF0000) | (r[m] & 0xFF) << 8 | (r[m] >> 8 & 0xFF); return;
        case 0x9: r[n] = r[m] << 16 | r[m] >> 16; return;
        case 0xA: { const uint64_t v = uint64_t(0) - r[m] - (c.sr & 1); r[n] = uint32_t(v); return t(v >> 32); }
        case 0xB: r[n] = 0u - r[m]; return;
        case 0xC: r[n] = r[m] & 0xFF; return;
        case 0xD: r[n] = r[m] & 0xFFFF; return;
        case 0xE: r[n] = s8(r[m]); return;
        default: r[n] = s16(r[m]); return;
      }
    case 0x7: r[n] += s8(op); return;
    case 0x8: {
      const uint32_t d = op & 15, imm = op & 0xFF;
      switch (n) {
        case 0x0: return wr8(c, r[m] + d, uint8_t(r[0]));
        case 0x1: return wr16(c, r[m] + d * 2, uint16_t(r[0]));
        case 0x4: r[0] = s8(rd8(c, r[m] + d)); return;
        case 0x5: r[0] = s16(rd16(c, r[m] + d * 2)); return;
        case 0x8: return t(r[0] == s8(imm));
        case 0x9: case 0xB: case 0xD: case 0xF: {
          if ((c.sr & 1) != (n == 0x9 || n == 0xD)) return;
          const uint32_t from = rel, to = rel + s8(imm) * 2;
          c.clock += 1 + (n < 0xC);
          if (n < 0xC) c.pc = to;
          else slot(c, to);
          if (to < from) looped(c, from);
          return;
        }
        default: c.lost = true; return;
      }
    }
    case 0x9: r[n] = s16(rd16(c, rel + (op & 0xFF) * 2u)); return;
    case 0xA: case 0xB: {
      const uint32_t to = rel + uint32_t(int32_t(uint32_t(op) << 20) >> 20) * 2, from = rel;
      if (op >> 12 == 0xB) c.pr = rel;
      ++c.clock;
      slot(c, to);
      if (op >> 12 == 0xA && to < from) looped(c, from);
      return;
    }
    case 0xC: {
      const uint32_t d = op & 0xFF;
      switch (n) {
        case 0x0: return wr8(c, c.gbr + d, uint8_t(r[0]));
        case 0x1: return wr16(c, c.gbr + d * 2, uint16_t(r[0]));
        case 0x2: return wr32(c, c.gbr + d * 4, r[0]);
        case 0x3:
          r[15] -= 4, wr32(c, r[15], c.sr);
          r[15] -= 4, wr32(c, r[15], c.pc);
          c.pc = rd32(c, c.vbr + d * 4), c.clock += 7;
          return;
        case 0x4: r[0] = s8(rd8(c, c.gbr + d)); return;
        case 0x5: r[0] = s16(rd16(c, c.gbr + d * 2)); return;
        case 0x6: r[0] = rd32(c, c.gbr + d * 4); return;
        case 0x7: r[0] = (rel & ~3u) + d * 4; return;
        case 0x8: return t((r[0] & d) == 0);
        case 0x9: r[0] &= d; return;
        case 0xA: r[0] ^= d; return;
        case 0xB: r[0] |= d; return;
        default: {
          const uint32_t a = c.gbr + r[0], v = rd8(c, a);
          c.clock += 2;
          if (n == 0xC) return t((v & d) == 0);
          return wr8(c, a, uint8_t(n == 0xD ? v & d : n == 0xE ? v ^ d : v | d));
        }
      }
    }
    case 0xD: r[n] = rd32(c, (rel & ~3u) + (op & 0xFF) * 4u); return;
    case 0xE: r[n] = s8(op); return;
    default: c.lost = true; return;
  }
}

} // namespace gamemusic
